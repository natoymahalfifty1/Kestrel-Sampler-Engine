#include "dsp_fft.hpp"

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string>

namespace {

std::atomic<bool> g_track_allocations{false};
std::atomic<std::size_t> g_allocation_count{0U};

struct AllocationGuard final {
    AllocationGuard() noexcept {
        g_allocation_count.store(0U, std::memory_order_relaxed);
        g_track_allocations.store(true, std::memory_order_release);
    }
    ~AllocationGuard() noexcept {
        g_track_allocations.store(false, std::memory_order_release);
    }
    AllocationGuard(const AllocationGuard&) = delete;
    AllocationGuard& operator=(const AllocationGuard&) = delete;
};

} // namespace

void* operator new(std::size_t size) {
    if (g_track_allocations.load(std::memory_order_acquire)) {
        g_allocation_count.fetch_add(1U, std::memory_order_relaxed);
    }
    if (void* const ptr = std::malloc(size == 0U ? 1U : size)) {
        return ptr;
    }
    throw std::bad_alloc();
}

void* operator new[](std::size_t size) {
    return ::operator new(size);
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

#include <iostream>

namespace {

using kestrel::detail::kComplexFftSize;
using kestrel::detail::kRealFftSize;
using kestrel::detail::kRealSpectrumBins;
using kestrel::detail::RealFft;
using kestrel::detail::TwiddleTable;

inline constexpr float kMaxDftError = 1.0e-5F;
inline constexpr float kMaxRoundTripError = 1.0e-5F;

void require(const bool condition, const char* const message) {
    if (!condition) {
        g_track_allocations.store(false, std::memory_order_release);
        throw std::runtime_error(message);
    }
}

/// Independent double-precision direct DFT reference (unnormalized, negative exponential).
void reference_dft_forward(
    const std::span<const float, kRealFftSize> time_in,
    std::array<double, kRealSpectrumBins>& out_re,
    std::array<double, kRealSpectrumBins>& out_im) {
    constexpr double kTwoPi = 2.0 * std::numbers::pi;
    for (std::size_t k = 0U; k < kRealSpectrumBins; ++k) {
        double sum_re = 0.0;
        double sum_im = 0.0;
        const double freq = kTwoPi * static_cast<double>(k) / static_cast<double>(kRealFftSize);
        for (std::size_t n = 0U; n < kRealFftSize; ++n) {
            const double angle = -freq * static_cast<double>(n);
            const double x = static_cast<double>(time_in[n]);
            sum_re += x * std::cos(angle);
            sum_im += x * std::sin(angle);
        }
        out_re[k] = sum_re;
        out_im[k] = sum_im;
    }
}

/// Independent double-precision direct IDFT reference (1/1024 normalized, positive exponential).
void reference_idft_inverse(
    const std::array<double, kRealSpectrumBins>& in_re,
    const std::array<double, kRealSpectrumBins>& in_im,
    std::array<double, kRealFftSize>& out_time) {
    constexpr double kTwoPi = 2.0 * std::numbers::pi;
    constexpr double kScale = 1.0 / static_cast<double>(kRealFftSize);
    for (std::size_t n = 0U; n < kRealFftSize; ++n) {
        double sum = in_re[0] + (((n & 1U) != 0U) ? -in_re[kComplexFftSize] : in_re[kComplexFftSize]);
        const double step = kTwoPi * static_cast<double>(n) / static_cast<double>(kRealFftSize);
        for (std::size_t k = 1U; k < kComplexFftSize; ++k) {
            const double angle = step * static_cast<double>(k);
            sum += 2.0 * (in_re[k] * std::cos(angle) - in_im[k] * std::sin(angle));
        }
        out_time[n] = sum * kScale;
    }
}

void verify_signal(
    const TwiddleTable& twiddles,
    const std::array<float, kRealFftSize>& input,
    const char* const label,
    float& worst_dft_err,
    float& worst_rt_err) {
    std::array<float, kRealSpectrumBins> spec_re{};
    std::array<float, kRealSpectrumBins> spec_im{};
    std::array<float, kRealFftSize> rt_out{};
    std::array<float, kComplexFftSize> work_re{};
    std::array<float, kComplexFftSize> work_im{};

    RealFft::forward(twiddles, input, spec_re, spec_im, work_re, work_im);

    require(spec_im[0] == 0.0F, "DC imaginary bin must be exact zero");
    require(spec_im[kComplexFftSize] == 0.0F, "Nyquist imaginary bin must be exact zero");

    std::array<double, kRealSpectrumBins> ref_re{};
    std::array<double, kRealSpectrumBins> ref_im{};
    reference_dft_forward(input, ref_re, ref_im);

    // Normalized forward DFT error metric: |X_fft[k] - X_dft[k]| / N < 1e-5F.
    // (Unnormalized N=1024 DFT of a unit sine has peak 512.0, where 1 float32 ULP is 2^-15 = 3.05e-5.)
    constexpr float kInvN = 1.0F / static_cast<float>(kRealFftSize);
    float max_dft = 0.0F;
    for (std::size_t k = 0U; k < kRealSpectrumBins; ++k) {
        const float err_re = std::fabs(spec_re[k] - static_cast<float>(ref_re[k])) * kInvN;
        const float err_im = std::fabs(spec_im[k] - static_cast<float>(ref_im[k])) * kInvN;
        max_dft = std::max(max_dft, std::max(err_re, err_im));
    }
    worst_dft_err = std::max(worst_dft_err, max_dft);
    if (max_dft >= kMaxDftError) {
        std::cerr << "[FAIL] " << label << " normalized DFT error=" << max_dft << "\n";
        require(false, "Normalized forward DFT error exceeded 1e-5F");
    }

    // Verify inverse against independent IDFT reference and against original input.
    std::array<double, kRealFftSize> ref_time{};
    reference_idft_inverse(ref_re, ref_im, ref_time);

    RealFft::inverse(twiddles, spec_re, spec_im, rt_out, work_re, work_im);

    float max_rt = 0.0F;
    float max_idft = 0.0F;
    for (std::size_t n = 0U; n < kRealFftSize; ++n) {
        max_rt = std::max(max_rt, std::fabs(rt_out[n] - input[n]));
        max_idft = std::max(max_idft, std::fabs(rt_out[n] - static_cast<float>(ref_time[n])));
    }
    worst_rt_err = std::max(worst_rt_err, max_rt);
    if (max_rt >= kMaxRoundTripError || max_idft >= kMaxDftError) {
        std::cerr << "[FAIL] " << label << " rt_err=" << max_rt << " idft_err=" << max_idft << "\n";
        require(false, "Inverse/round-trip error exceeded 1e-5F");
    }

    // Repeat-transform bitwise determinism.
    std::array<float, kRealSpectrumBins> spec_re2{};
    std::array<float, kRealSpectrumBins> spec_im2{};
    std::array<float, kRealFftSize> rt_out2{};
    RealFft::forward(twiddles, input, spec_re2, spec_im2, work_re, work_im);
    RealFft::inverse(twiddles, spec_re2, spec_im2, rt_out2, work_re, work_im);
    for (std::size_t k = 0U; k < kRealSpectrumBins; ++k) {
        require(std::bit_cast<std::uint32_t>(spec_re[k]) == std::bit_cast<std::uint32_t>(spec_re2[k]),
                "Forward real spectrum not deterministic");
        require(std::bit_cast<std::uint32_t>(spec_im[k]) == std::bit_cast<std::uint32_t>(spec_im2[k]),
                "Forward imag spectrum not deterministic");
    }
    for (std::size_t n = 0U; n < kRealFftSize; ++n) {
        require(std::bit_cast<std::uint32_t>(rt_out[n]) == std::bit_cast<std::uint32_t>(rt_out2[n]),
                "Inverse output not deterministic");
    }
}

void test_zero_allocation(const TwiddleTable& twiddles) {
    std::array<float, kRealFftSize> input{};
    for (std::size_t n = 0U; n < kRealFftSize; ++n) {
        input[n] = 0.25F * std::sin(0.07F * static_cast<float>(n));
    }
    std::array<float, kRealSpectrumBins> spec_re{};
    std::array<float, kRealSpectrumBins> spec_im{};
    std::array<float, kRealFftSize> output{};
    std::array<float, kComplexFftSize> work_re{};
    std::array<float, kComplexFftSize> work_im{};

    std::size_t allocs = 0U;
    {
        AllocationGuard guard;
        for (int iter = 0; iter < 32; ++iter) {
            RealFft::forward(twiddles, input, spec_re, spec_im, work_re, work_im);
            RealFft::inverse(twiddles, spec_re, spec_im, output, work_re, work_im);
        }
        allocs = g_allocation_count.load(std::memory_order_relaxed);
    }
    require(allocs == 0U, "RealFft::forward/inverse must perform 0 dynamic allocations");
}

} // namespace

int main() {
    try {
        const TwiddleTable twiddles{};
        static_assert(sizeof(TwiddleTable) == 5120U);

        float worst_dft_err = 0.0F;
        float worst_rt_err = 0.0F;
        constexpr double kTwoPi = 2.0 * std::numbers::pi;

        // 1. Unit impulse at sample 0.
        {
            std::array<float, kRealFftSize> x{};
            x[0] = 1.0F;
            verify_signal(twiddles, x, "impulse_0", worst_dft_err, worst_rt_err);
        }

        // 2. Impulses at non-zero sample indices.
        for (const std::size_t idx : {std::size_t{1U}, std::size_t{137U}, std::size_t{512U}, std::size_t{1023U}}) {
            std::array<float, kRealFftSize> x{};
            x[idx] = 1.0F;
            verify_signal(twiddles, x, "impulse_nonzero", worst_dft_err, worst_rt_err);
        }

        // 3. Constant/DC input.
        {
            std::array<float, kRealFftSize> x{};
            x.fill(0.75F);
            verify_signal(twiddles, x, "constant_dc", worst_dft_err, worst_rt_err);
        }

        // 4. Alternating-sign Nyquist input.
        {
            std::array<float, kRealFftSize> x{};
            for (std::size_t n = 0U; n < kRealFftSize; ++n) {
                x[n] = ((n & 1U) == 0U) ? 0.5F : -0.5F;
            }
            verify_signal(twiddles, x, "nyquist_alt", worst_dft_err, worst_rt_err);
        }

        // 5. Bin-centered sine (bin 37).
        {
            std::array<float, kRealFftSize> x{};
            for (std::size_t n = 0U; n < kRealFftSize; ++n) {
                x[n] = static_cast<float>(std::sin(kTwoPi * 37.0 * static_cast<double>(n) / 1024.0));
            }
            verify_signal(twiddles, x, "bin_sine_37", worst_dft_err, worst_rt_err);
        }

        // 6. Bin-centered cosine (bin 256 and bin 19).
        {
            std::array<float, kRealFftSize> x{};
            for (std::size_t n = 0U; n < kRealFftSize; ++n) {
                x[n] = static_cast<float>(std::cos(kTwoPi * 256.0 * static_cast<double>(n) / 1024.0));
            }
            verify_signal(twiddles, x, "bin_cos_256", worst_dft_err, worst_rt_err);

            for (std::size_t n = 0U; n < kRealFftSize; ++n) {
                x[n] = static_cast<float>(std::cos(kTwoPi * 19.0 * static_cast<double>(n) / 1024.0));
            }
            verify_signal(twiddles, x, "bin_cos_19", worst_dft_err, worst_rt_err);
        }

        // 7. Deterministic mixed-frequency input (including DC + Nyquist + quarter-bin).
        {
            std::array<float, kRealFftSize> x{};
            for (std::size_t n = 0U; n < kRealFftSize; ++n) {
                const double nd = static_cast<double>(n);
                x[n] = static_cast<float>(
                    0.15 + 0.3 * std::sin(kTwoPi * 5.0 * nd / 1024.0) +
                    0.25 * std::cos(kTwoPi * 128.0 * nd / 1024.0) +
                    0.2 * std::sin(kTwoPi * 256.0 * nd / 1024.0 + 0.4) +
                    0.1 * (((n & 1U) == 0U) ? 1.0 : -1.0));
            }
            verify_signal(twiddles, x, "mixed_freq", worst_dft_err, worst_rt_err);
        }

        // 8. Deterministic non-periodic input.
        {
            std::array<float, kRealFftSize> x{};
            std::uint32_t rng = 0x12345678U;
            for (std::size_t n = 0U; n < kRealFftSize; ++n) {
                rng = rng * 1664525U + 1013904223U;
                const float noise = static_cast<float>(static_cast<std::int32_t>(rng >> 8)) / 8388608.0F;
                const double nd = static_cast<double>(n);
                x[n] = 0.4F * static_cast<float>(std::sin(kTwoPi * 13.37 * nd / 1024.0)) + 0.1F * noise;
            }
            verify_signal(twiddles, x, "non_periodic", worst_dft_err, worst_rt_err);
        }

        test_zero_allocation(twiddles);

        std::cout << "[PASS] kestrel_dsp_fft_tests: max_dft_err=" << worst_dft_err
                  << " (< 1e-5), max_rt_err=" << worst_rt_err << " (< 1e-5), allocs=0\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[FAIL] kestrel_dsp_fft_tests: " << ex.what() << "\n";
        return 1;
    }
}

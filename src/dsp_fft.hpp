#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

namespace kestrel::detail {

inline constexpr std::size_t kRealFftSize = 1024U;
inline constexpr std::size_t kComplexFftSize = 512U;
inline constexpr std::size_t kRealSpectrumBins = 513U;
inline constexpr std::size_t kComplexTwiddleCount = 256U;
inline constexpr std::size_t kUnpackTwiddleCount = 256U;

/// Immutable off-RT precomputed twiddle and bit-reversal table for 1024-point
/// real-to-complex / complex-to-real FFT via a packed 512-point radix-2 FFT.
class TwiddleTable final {
public:
    TwiddleTable() noexcept;

    TwiddleTable(const TwiddleTable&) = default;
    TwiddleTable& operator=(const TwiddleTable&) = delete;
    TwiddleTable(TwiddleTable&&) = default;
    TwiddleTable& operator=(TwiddleTable&&) = delete;
    ~TwiddleTable() = default;

    [[nodiscard]] std::span<const float, kComplexTwiddleCount> fft_twiddle_re() const noexcept {
        return fft_twiddle_re_;
    }

    [[nodiscard]] std::span<const float, kComplexTwiddleCount> fft_twiddle_im() const noexcept {
        return fft_twiddle_im_;
    }

    [[nodiscard]] std::span<const float, kUnpackTwiddleCount> unpack_twiddle_re() const noexcept {
        return unpack_twiddle_re_;
    }

    [[nodiscard]] std::span<const float, kUnpackTwiddleCount> unpack_twiddle_im() const noexcept {
        return unpack_twiddle_im_;
    }

    [[nodiscard]] std::span<const std::uint16_t, kComplexFftSize> bit_reverse() const noexcept {
        return bit_reverse_;
    }

private:
    std::array<float, kComplexTwiddleCount> fft_twiddle_re_{};
    std::array<float, kComplexTwiddleCount> fft_twiddle_im_{};
    std::array<float, kUnpackTwiddleCount> unpack_twiddle_re_{};
    std::array<float, kUnpackTwiddleCount> unpack_twiddle_im_{};
    std::array<std::uint16_t, kComplexFftSize> bit_reverse_{};
};

static_assert(sizeof(TwiddleTable) == 5120U, "TwiddleTable must be exactly 5,120 bytes");
static_assert(!std::is_copy_assignable_v<TwiddleTable>, "TwiddleTable must not be copy-assignable");
static_assert(!std::is_move_assignable_v<TwiddleTable>, "TwiddleTable must not be move-assignable");

/// Allocation-free, lock-free, deterministic 1024-point real-to-complex / complex-to-real
/// radix-2 FFT operating on caller-owned fixed-extent spans.
class RealFft final {
public:
    /// Unnormalized forward real-to-complex FFT (negative exponential).
    static void forward(
        const TwiddleTable& twiddles,
        std::span<const float, kRealFftSize> time_in,
        std::span<float, kRealSpectrumBins> spec_re_out,
        std::span<float, kRealSpectrumBins> spec_im_out,
        std::span<float, kComplexFftSize> work_re,
        std::span<float, kComplexFftSize> work_im) noexcept;

    /// Normalized (1 / 1024) inverse complex-to-real FFT (positive exponential).
    static void inverse(
        const TwiddleTable& twiddles,
        std::span<const float, kRealSpectrumBins> spec_re_in,
        std::span<const float, kRealSpectrumBins> spec_im_in,
        std::span<float, kRealFftSize> time_out,
        std::span<float, kComplexFftSize> work_re,
        std::span<float, kComplexFftSize> work_im) noexcept;
};

} // namespace kestrel::detail

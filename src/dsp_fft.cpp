#include "dsp_fft.hpp"

#include <cmath>
#include <numbers>

namespace kestrel::detail {

namespace {

inline constexpr float kInverseScale = 1.0F / static_cast<float>(kRealFftSize);

/// In-place unnormalized 512-point radix-2 complex FFT on bit-reversed input.
/// When `inverse_sign` is false, uses W_512^j (negative exponential).
/// When `inverse_sign` is true, uses conj(W_512^j) (positive exponential).
void complex_fft_512_inplace(
    const TwiddleTable& twiddles,
    const std::span<float, kComplexFftSize> re,
    const std::span<float, kComplexFftSize> im,
    const bool inverse_sign) noexcept {
    const auto tw_re = twiddles.fft_twiddle_re();
    const auto tw_im = twiddles.fft_twiddle_im();
    const float im_sign = inverse_sign ? -1.0F : 1.0F;

    for (std::size_t len = 2U; len <= kComplexFftSize; len <<= 1U) {
        const std::size_t half = len >> 1U;
        const std::size_t step = kComplexFftSize / len;

        for (std::size_t start = 0U; start < kComplexFftSize; start += len) {
            for (std::size_t k = 0U; k < half; ++k) {
                const std::size_t tw_idx = k * step;
                const float wr = tw_re[tw_idx];
                const float wi = tw_im[tw_idx] * im_sign;

                const std::size_t idx0 = start + k;
                const std::size_t idx1 = idx0 + half;

                const float xr = re[idx1];
                const float xi = im[idx1];
                const float vr = (xr * wr) - (xi * wi);
                const float vi = (xr * wi) + (xi * wr);

                const float ur = re[idx0];
                const float ui = im[idx0];
                re[idx0] = ur + vr;
                im[idx0] = ui + vi;
                re[idx1] = ur - vr;
                im[idx1] = ui - vi;
            }
        }
    }
}

} // namespace

TwiddleTable::TwiddleTable() noexcept {
    constexpr double kTwoPi = 2.0 * std::numbers::pi;
    for (std::size_t j = 0U; j < kComplexTwiddleCount; ++j) {
        const double angle_c = -kTwoPi * static_cast<double>(j) / static_cast<double>(kComplexFftSize);
        fft_twiddle_re_[j] = static_cast<float>(std::cos(angle_c));
        fft_twiddle_im_[j] = static_cast<float>(std::sin(angle_c));

        const double angle_r = -kTwoPi * static_cast<double>(j) / static_cast<double>(kRealFftSize);
        unpack_twiddle_re_[j] = static_cast<float>(std::cos(angle_r));
        unpack_twiddle_im_[j] = static_cast<float>(std::sin(angle_r));
    }

    for (std::size_t i = 0U; i < kComplexFftSize; ++i) {
        std::uint16_t rev = 0U;
        std::size_t v = i;
        for (std::size_t b = 0U; b < 9U; ++b) {
            rev = static_cast<std::uint16_t>((rev << 1U) | static_cast<std::uint16_t>(v & 1U));
            v >>= 1U;
        }
        bit_reverse_[i] = rev;
    }
}

void RealFft::forward(
    const TwiddleTable& twiddles,
    const std::span<const float, kRealFftSize> time_in,
    const std::span<float, kRealSpectrumBins> spec_re_out,
    const std::span<float, kRealSpectrumBins> spec_im_out,
    const std::span<float, kComplexFftSize> work_re,
    const std::span<float, kComplexFftSize> work_im) noexcept {
    const auto bit_rev = twiddles.bit_reverse();
    for (std::size_t m = 0U; m < kComplexFftSize; ++m) {
        const std::size_t dst = static_cast<std::size_t>(bit_rev[m]);
        work_re[dst] = time_in[2U * m];
        work_im[dst] = time_in[2U * m + 1U];
    }

    complex_fft_512_inplace(twiddles, work_re, work_im, false);

    // DC (k = 0) and Nyquist (k = 512) are purely real.
    const float z0_r = work_re[0];
    const float z0_i = work_im[0];
    spec_re_out[0] = z0_r + z0_i;
    spec_im_out[0] = 0.0F;
    spec_re_out[kComplexFftSize] = z0_r - z0_i;
    spec_im_out[kComplexFftSize] = 0.0F;

    // k = 256 (N / 4): W_1024^256 = -j.
    constexpr std::size_t kQuarterBin = kComplexFftSize / 2U;
    spec_re_out[kQuarterBin] = work_re[kQuarterBin];
    spec_im_out[kQuarterBin] = -work_im[kQuarterBin];

    const auto up_re = twiddles.unpack_twiddle_re();
    const auto up_im = twiddles.unpack_twiddle_im();

    for (std::size_t k = 1U; k < kQuarterBin; ++k) {
        const std::size_t kc = kComplexFftSize - k;
        const float zk_r = work_re[k];
        const float zk_i = work_im[k];
        const float zc_r = work_re[kc];
        const float zc_i = work_im[kc];

        // Even DFT bin E[k] = 0.5 * (Z[k] + conj(Z[512 - k]))
        const float er = 0.5F * (zk_r + zc_r);
        const float ei = 0.5F * (zk_i - zc_i);

        // Odd DFT bin O[k] = -0.5j * (Z[k] - conj(Z[512 - k]))
        const float or_ = 0.5F * (zk_i + zc_i);
        const float oi = 0.5F * (zc_r - zk_r);

        // T[k] = W_1024^k * O[k]
        const float wr = up_re[k];
        const float wi = up_im[k];
        const float tr = (or_ * wr) - (oi * wi);
        const float ti = (or_ * wi) + (oi * wr);

        spec_re_out[k] = er + tr;
        spec_im_out[k] = ei + ti;
        spec_re_out[kc] = er - tr;
        spec_im_out[kc] = ti - ei;
    }
}

void RealFft::inverse(
    const TwiddleTable& twiddles,
    const std::span<const float, kRealSpectrumBins> spec_re_in,
    const std::span<const float, kRealSpectrumBins> spec_im_in,
    const std::span<float, kRealFftSize> time_out,
    const std::span<float, kComplexFftSize> work_re,
    const std::span<float, kComplexFftSize> work_im) noexcept {
    const auto bit_rev = twiddles.bit_reverse();
    const auto up_re = twiddles.unpack_twiddle_re();
    const auto up_im = twiddles.unpack_twiddle_im();

    // k = 0: Z[0] = (X[0] + X[512]) + j * (X[0] - X[512]) (pre-scaled by 2).
    {
        const std::size_t dst0 = static_cast<std::size_t>(bit_rev[0]);
        const float dc = spec_re_in[0];
        const float nyq = spec_re_in[kComplexFftSize];
        work_re[dst0] = dc + nyq;
        work_im[dst0] = dc - nyq;
    }

    // k = 256 (N / 4): 2 * Z[256] = 2 * conj(X[256]).
    constexpr std::size_t kQuarterBin = kComplexFftSize / 2U;
    {
        const std::size_t dstq = static_cast<std::size_t>(bit_rev[kQuarterBin]);
        work_re[dstq] = 2.0F * spec_re_in[kQuarterBin];
        work_im[dstq] = -2.0F * spec_im_in[kQuarterBin];
    }

    for (std::size_t k = 1U; k < kQuarterBin; ++k) {
        const std::size_t kc = kComplexFftSize - k;
        const float xk_r = spec_re_in[k];
        const float xk_i = spec_im_in[k];
        const float xc_r = spec_re_in[kc];
        const float xc_i = spec_im_in[kc];

        // 2 * E[k] = X[k] + conj(X[512 - k])
        const float er2 = xk_r + xc_r;
        const float ei2 = xk_i - xc_i;

        // 2 * W_1024^k * O[k] = X[k] - conj(X[512 - k])
        const float dr2 = xk_r - xc_r;
        const float di2 = xk_i + xc_i;

        // Multiply by conj(W_1024^k) = (up_re[k], -up_im[k]) to get 2 * O[k]
        const float wr = up_re[k];
        const float wi = -up_im[k];
        const float or2 = (dr2 * wr) - (di2 * wi);
        const float oi2 = (dr2 * wi) + (di2 * wr);

        // Z[k] = 2*E[k] + j*(2*O[k]) = (er2 - oi2, ei2 + or2)
        // Z[512-k] = conj(2*E[k] - j*(2*O[k])) = (er2 + oi2, or2 - ei2)
        const std::size_t dst_k = static_cast<std::size_t>(bit_rev[k]);
        const std::size_t dst_kc = static_cast<std::size_t>(bit_rev[kc]);
        work_re[dst_k] = er2 - oi2;
        work_im[dst_k] = ei2 + or2;
        work_re[dst_kc] = er2 + oi2;
        work_im[dst_kc] = or2 - ei2;
    }

    complex_fft_512_inplace(twiddles, work_re, work_im, true);

    for (std::size_t m = 0U; m < kComplexFftSize; ++m) {
        time_out[2U * m] = work_re[m] * kInverseScale;
        time_out[2U * m + 1U] = work_im[m] * kInverseScale;
    }
}

} // namespace kestrel::detail

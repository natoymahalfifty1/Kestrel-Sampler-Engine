#include "kestrel/audio_analysis.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

namespace kestrel {

namespace {

inline constexpr std::size_t kFftSize = 4096U;
inline constexpr std::size_t kHopSize = 2048U;
inline constexpr float kMinDbfs = -144.0F;
inline constexpr double kPowerFloor = 1.0e-14;
inline constexpr double kCentroidPowerThreshold = 1.0e-20;

struct BandEdge final {
    float low_hz;
    float high_hz;
};

inline constexpr std::array<BandEdge, 6> kSpectralBands = {{
    {20.0F, 80.0F},
    {80.0F, 250.0F},
    {250.0F, 1000.0F},
    {1000.0F, 4000.0F},
    {4000.0F, 12000.0F},
    {12000.0F, 24000.0F},
}};

[[nodiscard]] float linear_to_dbfs(const float linear) noexcept {
    if (linear <= 0.0F) {
        return kMinDbfs;
    }
    const float db = 20.0F * std::log10(std::max(linear, 1.0e-7F));
    return std::max(kMinDbfs, db);
}

[[nodiscard]] float power_to_dbfs(const double power) noexcept {
    if (power <= 0.0) {
        return kMinDbfs;
    }
    const float db = static_cast<float>(10.0 * std::log10(std::max(power, kPowerFloor)));
    return std::max(kMinDbfs, db);
}

struct ChannelStats final {
    ChannelLoudnessMetrics metrics{};
    double sum_sq{0.0};
};

[[nodiscard]] ChannelStats compute_channel_stats(
    const float* data,
    const std::size_t frame_count) noexcept {
    ChannelStats stats{};
    if (frame_count == 0U || data == nullptr) {
        return stats;
    }

    float peak = 0.0F;
    double sum_sq = 0.0;
    std::uint64_t clipped = 0U;

    for (std::size_t i = 0U; i < frame_count; ++i) {
        const float sample = data[i];
        const float abs_sample = std::fabs(sample);
        if (abs_sample > peak) {
            peak = abs_sample;
        }
        if (abs_sample > 1.0F) {
            ++clipped;
        }
        const double d = static_cast<double>(sample);
        sum_sq += d * d;
    }

    const float rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(frame_count)));
    stats.sum_sq = sum_sq;
    stats.metrics.peak_linear = peak;
    stats.metrics.rms_linear = rms;
    stats.metrics.peak_dbfs = linear_to_dbfs(peak);
    stats.metrics.rms_dbfs = linear_to_dbfs(rms);
    stats.metrics.crest_factor_db =
        (rms > 0.0F) ? (stats.metrics.peak_dbfs - stats.metrics.rms_dbfs) : 0.0F;
    stats.metrics.clipped_sample_count = clipped;
    return stats;
}

/// Iterative in-place radix-2 Cooley-Tukey FFT (forward, unnormalized).
void fft_radix2(std::vector<std::complex<double>>& x) noexcept {
    const std::size_t n = x.size();

    // Bit-reversal permutation.
    std::size_t j = 0U;
    for (std::size_t i = 1U; i < n; ++i) {
        std::size_t bit = n >> 1U;
        while ((j & bit) != 0U) {
            j ^= bit;
            bit >>= 1U;
        }
        j ^= bit;
        if (i < j) {
            std::swap(x[i], x[j]);
        }
    }

    // Butterfly stages.
    for (std::size_t len = 2U; len <= n; len <<= 1U) {
        const double angle = -2.0 * std::numbers::pi / static_cast<double>(len);
        const std::complex<double> w_len(std::cos(angle), std::sin(angle));
        const std::size_t half = len >> 1U;

        for (std::size_t start = 0U; start < n; start += len) {
            std::complex<double> w(1.0, 0.0);
            for (std::size_t k = 0U; k < half; ++k) {
                const std::complex<double> u = x[start + k];
                const std::complex<double> v = x[start + k + half] * w;
                x[start + k] = u + v;
                x[start + k + half] = u - v;
                w *= w_len;
            }
        }
    }
}

} // namespace

RenderAnalysisReport analyze_audio_buffer(
    const AudioBuffer& buffer,
    const std::uint32_t sample_rate) {
    RenderAnalysisReport report{};
    const std::size_t channels = buffer.channel_count();
    const std::size_t frames = buffer.frame_count();

    if (channels == 0U || channels > 2U || sample_rate == 0U) {
        return report;
    }

    report.valid = true;
    report.sample_rate = sample_rate;
    report.channel_count = static_cast<std::uint16_t>(channels);
    report.frame_count = static_cast<std::uint64_t>(frames);
    report.duration_seconds = static_cast<double>(frames) / static_cast<double>(sample_rate);
    report.fft_size = kFftSize;
    report.hop_size = kHopSize;

    for (std::size_t b = 0U; b < kSpectralBands.size(); ++b) {
        report.bands[b].low_hz = kSpectralBands[b].low_hz;
        report.bands[b].high_hz = kSpectralBands[b].high_hz;
        report.bands[b].energy_linear = 0.0F;
        report.bands[b].energy_dbfs = kMinDbfs;
    }

    if (frames == 0U) {
        return report;
    }

    const float* ch0 = buffer.channel_data(0U);
    const ChannelStats left_stats = compute_channel_stats(ch0, frames);
    report.left = left_stats.metrics;

    const float* ch1 = nullptr;
    if (channels == 1U) {
        report.right = ChannelLoudnessMetrics{};
        report.combined = report.left;
    } else {
        ch1 = buffer.channel_data(1U);
        const ChannelStats right_stats = compute_channel_stats(ch1, frames);
        report.right = right_stats.metrics;

        report.combined.peak_linear = std::max(report.left.peak_linear, report.right.peak_linear);
        const double combined_mean_sq =
            0.5 * (left_stats.sum_sq + right_stats.sum_sq) / static_cast<double>(frames);
        report.combined.rms_linear = static_cast<float>(std::sqrt(combined_mean_sq));
        report.combined.peak_dbfs = linear_to_dbfs(report.combined.peak_linear);
        report.combined.rms_dbfs = linear_to_dbfs(report.combined.rms_linear);
        report.combined.crest_factor_db =
            (report.combined.rms_linear > 0.0F)
                ? (report.combined.peak_dbfs - report.combined.rms_dbfs)
                : 0.0F;
        report.combined.clipped_sample_count =
            report.left.clipped_sample_count + report.right.clipped_sample_count;
    }

    // Build Hann window and coherent gain normalization: scale = 2.0 / sum(w).
    std::vector<double> window(kFftSize, 0.0);
    double window_sum = 0.0;
    const double denom = static_cast<double>(kFftSize - 1U);
    for (std::size_t n = 0U; n < kFftSize; ++n) {
        const double w = 0.5 * (1.0 - std::cos(2.0 * std::numbers::pi * static_cast<double>(n) / denom));
        window[n] = w;
        window_sum += w;
    }
    const double coherent_scale = 2.0 / window_sum;

    std::vector<std::complex<double>> fft_buf(kFftSize);
    std::vector<double> avg_power(kFftSize / 2U + 1U, 0.0);
    std::size_t fft_frames = 0U;

    auto process_frame = [&](const std::size_t start_frame) {
        for (std::size_t n = 0U; n < kFftSize; ++n) {
            const std::size_t idx = start_frame + n;
            double sample = 0.0;
            if (idx < frames) {
                if (channels == 1U) {
                    sample = static_cast<double>(ch0[idx]);
                } else {
                    sample = 0.5 * (static_cast<double>(ch0[idx]) + static_cast<double>(ch1[idx]));
                }
            }
            fft_buf[n] = std::complex<double>(sample * window[n], 0.0);
        }

        fft_radix2(fft_buf);

        for (std::size_t k = 1U; k <= kFftSize / 2U; ++k) {
            const double mag = std::hypot(fft_buf[k].real(), fft_buf[k].imag()) * coherent_scale;
            avg_power[k] += mag * mag;
        }
        ++fft_frames;
    };

    if (frames < kFftSize) {
        process_frame(0U);
    } else {
        for (std::size_t start = 0U; start + kFftSize <= frames; start += kHopSize) {
            process_frame(start);
        }
    }

    report.fft_frames_analyzed = fft_frames;
    if (fft_frames == 0U) {
        return report;
    }

    const double inv_frames = 1.0 / static_cast<double>(fft_frames);
    double total_power = 0.0;
    double weighted_freq_sum = 0.0;
    std::array<double, 6> band_power{};

    const double bin_hz = static_cast<double>(sample_rate) / static_cast<double>(kFftSize);
    for (std::size_t k = 1U; k <= kFftSize / 2U; ++k) {
        const double p = avg_power[k] * inv_frames;
        const double freq = static_cast<double>(k) * bin_hz;
        total_power += p;
        weighted_freq_sum += freq * p;

        for (std::size_t b = 0U; b < kSpectralBands.size(); ++b) {
            if (freq >= static_cast<double>(kSpectralBands[b].low_hz) &&
                freq < static_cast<double>(kSpectralBands[b].high_hz)) {
                band_power[b] += p;
                break;
            }
        }
    }

    report.spectral_centroid_hz =
        (total_power > kCentroidPowerThreshold) ? (weighted_freq_sum / total_power) : 0.0;

    for (std::size_t b = 0U; b < kSpectralBands.size(); ++b) {
        report.bands[b].energy_linear = static_cast<float>(band_power[b]);
        report.bands[b].energy_dbfs = power_to_dbfs(band_power[b]);
    }

    return report;
}

} // namespace kestrel

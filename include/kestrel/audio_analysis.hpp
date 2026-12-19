#pragma once

#include "kestrel/audio_buffer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace kestrel {

struct ChannelLoudnessMetrics final {
    float peak_linear{0.0F};
    float peak_dbfs{-144.0F};
    float rms_linear{0.0F};
    float rms_dbfs{-144.0F};
    float crest_factor_db{0.0F};
    std::uint64_t clipped_sample_count{0U};
};

struct SpectralBandReport final {
    float low_hz{0.0F};
    float high_hz{0.0F};
    float energy_linear{0.0F};
    float energy_dbfs{-144.0F};
};

struct RenderAnalysisReport final {
    bool valid{false};
    std::uint32_t sample_rate{48000U};
    std::uint16_t channel_count{0U};
    std::uint64_t frame_count{0U};
    double duration_seconds{0.0};
    ChannelLoudnessMetrics left{};
    ChannelLoudnessMetrics right{};
    ChannelLoudnessMetrics combined{};
    std::size_t fft_size{4096U};
    std::size_t hop_size{2048U};
    std::size_t fft_frames_analyzed{0U};
    double spectral_centroid_hz{0.0};
    std::array<SpectralBandReport, 6> bands{}; // 20-80, 80-250, 250-1k, 1k-4k, 4k-12k, 12k-24k Hz
};

[[nodiscard]] RenderAnalysisReport analyze_audio_buffer(
    const AudioBuffer& buffer,
    std::uint32_t sample_rate = 48000U);

} // namespace kestrel

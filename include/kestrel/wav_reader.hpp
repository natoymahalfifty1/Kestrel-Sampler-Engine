#pragma once

#include "kestrel/audio_buffer.hpp"

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <span>
#include <string>

namespace kestrel {

enum class WavSampleFormat : std::uint8_t {
    Pcm16,
    Pcm24,
    Pcm32,
    Float32,
};

enum class WavErrorCode : std::uint8_t {
    None = 0,
    IoError,
    FileTooLarge,
    TruncatedHeader,
    InvalidHeader,
    UnsupportedEndianness,
    TruncatedChunk,
    InvalidChunkSize,
    MissingFmtChunk,
    InvalidFmtChunk,
    UnsupportedFormat,
    MissingDataChunk,
    TruncatedData,
    InvalidDataAlignment,
    InvalidSampleData,
};

struct WavMetadata final {
    std::uint32_t sample_rate{0};
    std::uint16_t channel_count{0};
    std::uint16_t bits_per_sample{0};
    std::uint16_t block_align{0};
    WavSampleFormat format{WavSampleFormat::Pcm16};
    std::uint64_t frame_count{0};
    std::size_t data_offset{0};
    std::size_t data_size{0};
};

struct WavError final {
    WavErrorCode code{WavErrorCode::None};
    std::string message;
};

struct WavMetadataResult final {
    std::optional<WavMetadata> metadata;
    WavError error;

    [[nodiscard]] bool ok() const noexcept { return metadata.has_value(); }
};

struct WavDecodeResult final {
    std::optional<WavMetadata> metadata;
    std::optional<AudioBuffer> buffer;
    WavError error;

    [[nodiscard]] bool ok() const noexcept {
        return metadata.has_value() && buffer.has_value();
    }
};

struct WavDecodeSpanResult final {
    std::optional<WavMetadata> metadata;
    WavError error;

    [[nodiscard]] bool ok() const noexcept {
        return metadata.has_value();
    }
};

/// Non-real-time WAV RIFF metadata parser.
/// Must only be called on loader/worker threads, never on the audio callback.
[[nodiscard]] WavMetadataResult parse_wav_metadata(
    std::span<const std::uint8_t> bytes) noexcept;

/// Non-real-time WAV RIFF decoder producing planar float AudioBuffer.
/// Must only be called on loader/worker threads, never on the audio callback.
[[nodiscard]] WavDecodeResult decode_wav(
    std::span<const std::uint8_t> bytes);

/// Non-real-time WAV RIFF decoder writing directly into caller-owned planar float storage.
/// Must only be called on loader/worker threads, never on the audio callback.
/// Layout: out_planar_samples[ch * meta.frame_count + frame].
/// `out_planar_samples.size()` must equal `meta.channel_count * meta.frame_count`.
/// On failure, the caller must treat `out_planar_samples` contents as invalid and discard them.
[[nodiscard]] WavDecodeSpanResult decode_wav_into(
    std::span<const std::uint8_t> bytes,
    std::span<float> out_planar_samples) noexcept;

/// Non-real-time file-based WAV metadata reader with bounded file size check.
[[nodiscard]] WavMetadataResult read_wav_metadata_file(
    const std::filesystem::path& path,
    std::size_t max_file_bytes = 256ULL * 1024ULL * 1024ULL);

/// Non-real-time file-based WAV decoder with bounded file size check.
[[nodiscard]] WavDecodeResult decode_wav_file(
    const std::filesystem::path& path,
    std::size_t max_file_bytes = 256ULL * 1024ULL * 1024ULL);

/// Non-real-time bounded stream-based WAV metadata parser using caller-provided
/// `scratch` (no full-file allocation). `file_size` must be the exact stream size.
[[nodiscard]] WavMetadataResult parse_wav_metadata_stream(
    std::istream& stream,
    std::uint64_t file_size,
    std::span<std::uint8_t> scratch) noexcept;

/// Non-real-time bounded stream-based WAV decoder writing planar float samples
/// into `out_planar_samples` using caller-provided `scratch` (zero heap allocations).
[[nodiscard]] WavDecodeSpanResult decode_wav_stream_into(
    std::istream& stream,
    const WavMetadata& meta,
    std::span<std::uint8_t> scratch,
    std::span<float> out_planar_samples) noexcept;

} // namespace kestrel

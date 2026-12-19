#pragma once

#include "kestrel/audio_buffer.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kestrel {

enum class WavWriteErrorCode : std::uint8_t {
    None = 0,
    IoError,
    InvalidBuffer,
    OutputTooLarge,
    AlreadyFinalized,
};

struct WavWriteError final {
    WavWriteErrorCode code{WavWriteErrorCode::None};
    std::string message;
};

struct WavWriteResult final {
    bool success{false};
    std::uint64_t frames_written{0U};
    WavWriteError error;

    [[nodiscard]] bool ok() const noexcept { return success; }
};

struct WavStreamOpenResult;

inline constexpr std::size_t kMaxWavStreamBlockFrames = 4096U;
inline constexpr std::uint32_t kWavFloat32HeaderBytes = 56U;
inline constexpr std::uint32_t kWavRiffOverheadAfterSize = 48U;

namespace detail {

/// Overflow-safe RIFF/data/frame-count boundary check for IEEE float32 WAV output.
/// Enforces total_frames <= UINT32_MAX and 48 + (total_frames * channel_count * 4) <= UINT32_MAX.
[[nodiscard]] bool check_wav_riff_bounds(
    std::uint64_t existing_frames,
    std::uint64_t added_frames,
    std::uint16_t channel_count,
    std::uint64_t& out_total_frames,
    std::uint64_t& out_data_bytes) noexcept;

} // namespace detail

/// Bounded-block streaming 32-bit IEEE float WAV writer.
/// Preallocates staging_bytes_ once in open() sized to max_block_frames * channel_count * 4.
/// Destructor calls abort_and_remove() if opened and not finalized.
class WavFloat32StreamWriter final {
public:
    WavFloat32StreamWriter(WavFloat32StreamWriter&& other) noexcept;
    WavFloat32StreamWriter& operator=(WavFloat32StreamWriter&& other) noexcept;
    WavFloat32StreamWriter(const WavFloat32StreamWriter&) = delete;
    WavFloat32StreamWriter& operator=(const WavFloat32StreamWriter&) = delete;
    ~WavFloat32StreamWriter();

    /// Requires channel_count in {1, 2}, sample_rate > 0 (without byte_rate overflow),
    /// and max_block_frames in [1, kMaxWavStreamBlockFrames].
    [[nodiscard]] static WavStreamOpenResult open(
        const std::filesystem::path& path,
        std::uint32_t sample_rate = 48000U,
        std::uint16_t channel_count = 2U,
        std::size_t max_block_frames = kMaxWavStreamBlockFrames);

    /// Appends interleaved float32 samples.
    /// Rejects (InvalidBuffer) if interleaved_samples.size() % channel_count != 0
    /// or frame_count > max_block_frames_. Enforces 4 GiB RIFF limit; aborts on error.
    [[nodiscard]] WavWriteResult append_interleaved_block(
        std::span<const float> interleaved_samples);

    /// Seeks to tracked header offsets (4, fact_sample_length_offset_, data_size_offset_)
    /// to finalize RIFF size, fact dwSampleLength, and data size, then flushes and closes.
    [[nodiscard]] WavWriteResult finalize();

    /// Safe and idempotent. Closes stream and removes unfinalized partial file.
    void abort_and_remove() noexcept;

    [[nodiscard]] std::uint64_t frames_written() const noexcept { return frames_written_; }
    [[nodiscard]] std::size_t max_block_frames() const noexcept { return max_block_frames_; }
    [[nodiscard]] std::size_t staging_capacity_bytes() const noexcept { return staging_bytes_.size(); }

private:
    WavFloat32StreamWriter() = default;

    std::filesystem::path path_;
    std::ofstream stream_;
    std::uint32_t sample_rate_{48000U};
    std::uint16_t channel_count_{2U};
    std::size_t max_block_frames_{0U};
    std::vector<std::uint8_t> staging_bytes_;
    std::uint64_t frames_written_{0U};
    std::uint64_t fact_sample_length_offset_{44U};
    std::uint64_t data_size_offset_{52U};
    bool open_{false};
    bool finalized_{false};
};

struct WavStreamOpenResult final {
    std::optional<WavFloat32StreamWriter> writer;
    WavWriteError error;

    [[nodiscard]] bool ok() const noexcept { return writer.has_value(); }
};

[[nodiscard]] WavWriteResult write_wav_float32_file(
    const std::filesystem::path& path,
    const AudioBuffer& buffer,
    std::uint32_t sample_rate = 48000U);

} // namespace kestrel

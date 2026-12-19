#include "kestrel/wav_writer.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <new>
#include <utility>

namespace kestrel {

static_assert(
    std::numeric_limits<float>::is_iec559 && sizeof(float) == 4U,
    "WavFloat32StreamWriter requires IEEE-754 binary32 float");

namespace {

inline constexpr std::uint16_t kWaveFormatIeeeFloat = 0x0003U;
inline constexpr std::uint64_t kBytesPerFloatSample = 4ULL;
inline constexpr std::uint64_t kRiffSizeOffset = 4ULL;
inline constexpr std::uint64_t kFactSampleLengthOffset = 44ULL;
inline constexpr std::uint64_t kDataSizeOffset = 52ULL;

void write_u16_le(std::uint8_t* dst, const std::uint16_t value) noexcept {
    dst[0] = static_cast<std::uint8_t>(value & 0xFFU);
    dst[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void write_u32_le(std::uint8_t* dst, const std::uint32_t value) noexcept {
    dst[0] = static_cast<std::uint8_t>(value & 0xFFU);
    dst[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    dst[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    dst[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void write_f32_le(std::uint8_t* dst, const float value) noexcept {
    write_u32_le(dst, std::bit_cast<std::uint32_t>(value));
}

[[nodiscard]] WavWriteResult make_write_error(
    const WavWriteErrorCode code,
    std::string message,
    const std::uint64_t frames_written = 0U) {
    WavWriteResult result;
    result.success = false;
    result.frames_written = frames_written;
    result.error.code = code;
    result.error.message = std::move(message);
    return result;
}

[[nodiscard]] WavWriteResult make_write_oom_error() noexcept {
    WavWriteResult result;
    result.error.code = WavWriteErrorCode::IoError;
    return result;
}

[[nodiscard]] WavStreamOpenResult make_open_error(
    const WavWriteErrorCode code,
    std::string message) {
    WavStreamOpenResult result;
    result.error.code = code;
    result.error.message = std::move(message);
    return result;
}

[[nodiscard]] WavStreamOpenResult make_open_oom_error() noexcept {
    WavStreamOpenResult result;
    result.error.code = WavWriteErrorCode::IoError;
    return result;
}

[[nodiscard]] bool write_u32_at_offset(
    std::ofstream& stream,
    const std::uint64_t offset,
    const std::uint32_t value) {
    std::array<std::uint8_t, 4U> le_bytes{};
    write_u32_le(le_bytes.data(), value);
    stream.seekp(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!stream.good()) {
        return false;
    }
    stream.write(
        reinterpret_cast<const char*>(le_bytes.data()),
        static_cast<std::streamsize>(le_bytes.size()));
    return stream.good();
}

} // namespace

namespace detail {

bool check_wav_riff_bounds(
    const std::uint64_t existing_frames,
    const std::uint64_t added_frames,
    const std::uint16_t channel_count,
    std::uint64_t& out_total_frames,
    std::uint64_t& out_data_bytes) noexcept {
    if (channel_count != 1U && channel_count != 2U) {
        return false;
    }
    constexpr std::uint64_t kMaxU32 = std::numeric_limits<std::uint32_t>::max();
    if (existing_frames > kMaxU32 || added_frames > kMaxU32 - existing_frames) {
        return false;
    }
    const std::uint64_t total_frames = existing_frames + added_frames;
    const std::uint64_t block_align =
        static_cast<std::uint64_t>(channel_count) * kBytesPerFloatSample;
    if (total_frames > (kMaxU32 - static_cast<std::uint64_t>(kWavRiffOverheadAfterSize)) / block_align) {
        return false;
    }
    out_total_frames = total_frames;
    out_data_bytes = total_frames * block_align;
    return true;
}

} // namespace detail

WavFloat32StreamWriter::WavFloat32StreamWriter(WavFloat32StreamWriter&& other) noexcept
    : path_(std::move(other.path_)),
      stream_(std::move(other.stream_)),
      sample_rate_(other.sample_rate_),
      channel_count_(other.channel_count_),
      max_block_frames_(other.max_block_frames_),
      staging_bytes_(std::move(other.staging_bytes_)),
      frames_written_(other.frames_written_),
      fact_sample_length_offset_(other.fact_sample_length_offset_),
      data_size_offset_(other.data_size_offset_),
      open_(other.open_),
      finalized_(other.finalized_) {
    other.path_.clear();
    other.frames_written_ = 0U;
    other.max_block_frames_ = 0U;
    other.open_ = false;
    other.finalized_ = false;
}

WavFloat32StreamWriter& WavFloat32StreamWriter::operator=(
    WavFloat32StreamWriter&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    abort_and_remove();

    path_ = std::move(other.path_);
    stream_ = std::move(other.stream_);
    sample_rate_ = other.sample_rate_;
    channel_count_ = other.channel_count_;
    max_block_frames_ = other.max_block_frames_;
    staging_bytes_ = std::move(other.staging_bytes_);
    frames_written_ = other.frames_written_;
    fact_sample_length_offset_ = other.fact_sample_length_offset_;
    data_size_offset_ = other.data_size_offset_;
    open_ = other.open_;
    finalized_ = other.finalized_;

    other.path_.clear();
    other.frames_written_ = 0U;
    other.max_block_frames_ = 0U;
    other.open_ = false;
    other.finalized_ = false;
    return *this;
}

WavFloat32StreamWriter::~WavFloat32StreamWriter() {
    abort_and_remove();
}

WavStreamOpenResult WavFloat32StreamWriter::open(
    const std::filesystem::path& path,
    const std::uint32_t sample_rate,
    const std::uint16_t channel_count,
    const std::size_t max_block_frames) {
    if (path.empty()) {
        return make_open_error(WavWriteErrorCode::IoError, "Output WAV path is empty");
    }
    if (channel_count != 1U && channel_count != 2U) {
        return make_open_error(
            WavWriteErrorCode::InvalidBuffer, "channel_count must be 1 or 2");
    }
    if (sample_rate == 0U) {
        return make_open_error(
            WavWriteErrorCode::InvalidBuffer, "sample_rate must be greater than zero");
    }
    if (max_block_frames == 0U || max_block_frames > kMaxWavStreamBlockFrames) {
        return make_open_error(
            WavWriteErrorCode::InvalidBuffer,
            "max_block_frames must be in [1, kMaxWavStreamBlockFrames]");
    }

    const std::uint64_t block_align_u64 =
        static_cast<std::uint64_t>(channel_count) * kBytesPerFloatSample;
    if (static_cast<std::uint64_t>(sample_rate) >
        static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max()) / block_align_u64) {
        return make_open_error(
            WavWriteErrorCode::InvalidBuffer,
            "sample_rate * block_align overflows uint32_t byte_rate");
    }

    const std::uint16_t block_align = static_cast<std::uint16_t>(block_align_u64);
    const std::uint32_t byte_rate = sample_rate * static_cast<std::uint32_t>(block_align);

    WavFloat32StreamWriter writer;
    try {
        writer.path_ = path;
    } catch (const std::bad_alloc&) {
        return make_open_oom_error();
    }
    writer.sample_rate_ = sample_rate;
    writer.channel_count_ = channel_count;
    writer.max_block_frames_ = max_block_frames;
    writer.fact_sample_length_offset_ = kFactSampleLengthOffset;
    writer.data_size_offset_ = kDataSizeOffset;

    const std::size_t staging_size =
        max_block_frames * static_cast<std::size_t>(block_align);
    try {
        writer.staging_bytes_.resize(staging_size);
    } catch (const std::bad_alloc&) {
        return make_open_oom_error();
    }

    writer.stream_.open(path, std::ios::binary | std::ios::out | std::ios::trunc);
    if (!writer.stream_.is_open() || !writer.stream_.good()) {
        return make_open_error(
            WavWriteErrorCode::IoError, "Failed to open output WAV file for writing");
    }
    writer.open_ = true;

    // Exact 56-byte ITU-R BS.2088-1 IEEE float header (RIFF + fmt + fact + data).
    std::array<std::uint8_t, kWavFloat32HeaderBytes> header{};
    header[0] = 'R';
    header[1] = 'I';
    header[2] = 'F';
    header[3] = 'F';
    write_u32_le(header.data() + kRiffSizeOffset, 0U);
    header[8] = 'W';
    header[9] = 'A';
    header[10] = 'V';
    header[11] = 'E';

    header[12] = 'f';
    header[13] = 'm';
    header[14] = 't';
    header[15] = ' ';
    write_u32_le(header.data() + 16U, 16U);
    write_u16_le(header.data() + 20U, kWaveFormatIeeeFloat);
    write_u16_le(header.data() + 22U, channel_count);
    write_u32_le(header.data() + 24U, sample_rate);
    write_u32_le(header.data() + 28U, byte_rate);
    write_u16_le(header.data() + 32U, block_align);
    write_u16_le(header.data() + 34U, 32U);

    header[36] = 'f';
    header[37] = 'a';
    header[38] = 'c';
    header[39] = 't';
    write_u32_le(header.data() + 40U, 4U);
    write_u32_le(header.data() + kFactSampleLengthOffset, 0U);

    header[48] = 'd';
    header[49] = 'a';
    header[50] = 't';
    header[51] = 'a';
    write_u32_le(header.data() + kDataSizeOffset, 0U);

    writer.stream_.write(
        reinterpret_cast<const char*>(header.data()),
        static_cast<std::streamsize>(header.size()));
    if (!writer.stream_.good()) {
        writer.abort_and_remove();
        return make_open_error(
            WavWriteErrorCode::IoError, "Failed to write initial WAV header");
    }

    WavStreamOpenResult result;
    result.writer.emplace(std::move(writer));
    return result;
}

WavWriteResult WavFloat32StreamWriter::append_interleaved_block(
    const std::span<const float> interleaved_samples) {
    if (finalized_) {
        return make_write_error(
            WavWriteErrorCode::AlreadyFinalized,
            "WAV stream writer is already finalized",
            frames_written_);
    }
    if (!open_) {
        return make_write_error(
            WavWriteErrorCode::IoError,
            "WAV stream writer is not open",
            frames_written_);
    }

    const std::size_t ch = static_cast<std::size_t>(channel_count_);
    if (interleaved_samples.size() % ch != 0U) {
        abort_and_remove();
        return make_write_error(
            WavWriteErrorCode::InvalidBuffer,
            "Interleaved sample count is not divisible by channel_count");
    }

    const std::size_t block_frames = interleaved_samples.size() / ch;
    if (block_frames > max_block_frames_) {
        abort_and_remove();
        return make_write_error(
            WavWriteErrorCode::InvalidBuffer,
            "Block frame count exceeds configured max_block_frames");
    }

    if (block_frames == 0U) {
        return WavWriteResult{.success = true, .frames_written = frames_written_, .error = {}};
    }

    std::uint64_t new_total_frames = 0U;
    std::uint64_t new_data_bytes = 0U;
    if (!detail::check_wav_riff_bounds(
            frames_written_,
            static_cast<std::uint64_t>(block_frames),
            channel_count_,
            new_total_frames,
            new_data_bytes)) {
        abort_and_remove();
        return make_write_error(
            WavWriteErrorCode::OutputTooLarge,
            "Appending block would exceed 32-bit RIFF/data/frame-count limit");
    }

    // Host-independent IEEE-754 binary32 little-endian serialization into preallocated staging buffer.
    std::uint8_t* dst = staging_bytes_.data();
    for (const float sample : interleaved_samples) {
        write_f32_le(dst, sample);
        dst += kBytesPerFloatSample;
    }

    const std::size_t block_bytes = interleaved_samples.size() * static_cast<std::size_t>(kBytesPerFloatSample);
    stream_.write(
        reinterpret_cast<const char*>(staging_bytes_.data()),
        static_cast<std::streamsize>(block_bytes));
    if (!stream_.good()) {
        abort_and_remove();
        return make_write_error(
            WavWriteErrorCode::IoError, "Failed to write WAV sample block");
    }

    frames_written_ = new_total_frames;
    return WavWriteResult{.success = true, .frames_written = frames_written_, .error = {}};
}

WavWriteResult WavFloat32StreamWriter::finalize() {
    if (finalized_) {
        return make_write_error(
            WavWriteErrorCode::AlreadyFinalized,
            "WAV stream writer is already finalized",
            frames_written_);
    }
    if (!open_) {
        return make_write_error(
            WavWriteErrorCode::IoError,
            "WAV stream writer is not open",
            frames_written_);
    }

    std::uint64_t total_frames = 0U;
    std::uint64_t data_bytes = 0U;
    if (!detail::check_wav_riff_bounds(
            frames_written_, 0U, channel_count_, total_frames, data_bytes)) {
        abort_and_remove();
        return make_write_error(
            WavWriteErrorCode::OutputTooLarge,
            "Final WAV size exceeds 32-bit RIFF/data/frame-count limit");
    }

    const std::uint32_t riff_size =
        kWavRiffOverheadAfterSize + static_cast<std::uint32_t>(data_bytes);
    const std::uint32_t dw_sample_length = static_cast<std::uint32_t>(total_frames);
    const std::uint32_t data_size_u32 = static_cast<std::uint32_t>(data_bytes);

    if (!write_u32_at_offset(stream_, kRiffSizeOffset, riff_size) ||
        !write_u32_at_offset(stream_, fact_sample_length_offset_, dw_sample_length) ||
        !write_u32_at_offset(stream_, data_size_offset_, data_size_u32)) {
        abort_and_remove();
        return make_write_error(
            WavWriteErrorCode::IoError, "Failed to finalize WAV header sizes");
    }

    stream_.flush();
    const bool flush_ok = stream_.good();
    stream_.close();
    const bool close_ok = !stream_.fail();
    if (!flush_ok || !close_ok) {
        abort_and_remove();
        return make_write_error(
            WavWriteErrorCode::IoError, "Failed to flush or close output WAV file");
    }

    open_ = false;
    finalized_ = true;
    path_.clear();
    return WavWriteResult{.success = true, .frames_written = total_frames, .error = {}};
}

void WavFloat32StreamWriter::abort_and_remove() noexcept {
    if (stream_.is_open()) {
        stream_.close();
    }
    if (open_ && !finalized_ && !path_.empty()) {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }
    open_ = false;
    path_.clear();
}

WavWriteResult write_wav_float32_file(
    const std::filesystem::path& path,
    const AudioBuffer& buffer,
    const std::uint32_t sample_rate) {
    const std::size_t channels = buffer.channel_count();
    if (channels != 1U && channels != 2U) {
        return make_write_error(
            WavWriteErrorCode::InvalidBuffer,
            "AudioBuffer channel_count must be 1 or 2");
    }

    WavStreamOpenResult opened = WavFloat32StreamWriter::open(
        path,
        sample_rate,
        static_cast<std::uint16_t>(channels),
        kMaxWavStreamBlockFrames);
    if (!opened.ok()) {
        return make_write_error(opened.error.code, std::move(opened.error.message));
    }

    WavFloat32StreamWriter& writer = *opened.writer;
    const std::size_t total_frames = buffer.frame_count();
    if (total_frames > 0U) {
        std::vector<float> block;
        try {
            block.resize(std::min(total_frames, kMaxWavStreamBlockFrames) * channels);
        } catch (const std::bad_alloc&) {
            writer.abort_and_remove();
            return make_write_oom_error();
        }

        const float* ch0 = buffer.channel_data(0U);
        const float* ch1 = channels == 2U ? buffer.channel_data(1U) : nullptr;

        std::size_t frame = 0U;
        while (frame < total_frames) {
            const std::size_t chunk_frames = std::min(kMaxWavStreamBlockFrames, total_frames - frame);
            if (channels == 1U) {
                for (std::size_t i = 0U; i < chunk_frames; ++i) {
                    block[i] = ch0[frame + i];
                }
            } else {
                for (std::size_t i = 0U; i < chunk_frames; ++i) {
                    block[i * 2U] = ch0[frame + i];
                    block[i * 2U + 1U] = ch1[frame + i];
                }
            }

            const WavWriteResult append_res = writer.append_interleaved_block(
                std::span<const float>(block.data(), chunk_frames * channels));
            if (!append_res.ok()) {
                return append_res;
            }
            frame += chunk_frames;
        }
    }

    return writer.finalize();
}

} // namespace kestrel

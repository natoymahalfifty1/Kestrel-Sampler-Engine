#include "kestrel/wav_reader.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <vector>

namespace kestrel {
namespace {

constexpr std::uint16_t kFormatPcm = 0x0001U;
constexpr std::uint16_t kFormatIeeeFloat = 0x0003U;
constexpr std::uint16_t kFormatExtensible = 0xFFFEU;

constexpr std::uint16_t kMaxChannels = 64U;
constexpr std::uint32_t kMaxSampleRate = 384000U;

constexpr std::array<std::uint8_t, 16> kSubformatPcm = {
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
    0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
};

constexpr std::array<std::uint8_t, 16> kSubformatIeeeFloat = {
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
    0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
};

[[nodiscard]] bool tag_equals(
    const std::span<const std::uint8_t> bytes,
    const std::size_t offset,
    const char (&tag)[5]) noexcept {
    if (offset + 4U > bytes.size()) {
        return false;
    }
    return bytes[offset] == static_cast<std::uint8_t>(tag[0]) &&
           bytes[offset + 1U] == static_cast<std::uint8_t>(tag[1]) &&
           bytes[offset + 2U] == static_cast<std::uint8_t>(tag[2]) &&
           bytes[offset + 3U] == static_cast<std::uint8_t>(tag[3]);
}

[[nodiscard]] std::uint16_t read_u16_le(
    const std::span<const std::uint8_t> bytes,
    const std::size_t offset) noexcept {
    return static_cast<std::uint16_t>(bytes[offset]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset + 1U]) << 8U);
}

[[nodiscard]] std::uint32_t read_u32_le(
    const std::span<const std::uint8_t> bytes,
    const std::size_t offset) noexcept {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1U]) << 8U) |
           (static_cast<std::uint32_t>(bytes[offset + 2U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 3U]) << 24U);
}

[[nodiscard]] WavMetadataResult make_meta_error(
    const WavErrorCode code,
    const char* message) noexcept {
    return WavMetadataResult{std::nullopt, WavError{code, message}};
}

struct ParsedFmt final {
    WavSampleFormat format{WavSampleFormat::Pcm16};
    std::uint16_t channel_count{0};
    std::uint32_t sample_rate{0};
    std::uint16_t bits_per_sample{0};
    std::uint16_t block_align{0};
};

[[nodiscard]] bool parse_fmt_chunk_prefix(
    const std::span<const std::uint8_t> chunk_prefix,
    const std::uint64_t declared_chunk_size,
    ParsedFmt& out,
    WavError& error) noexcept {
    if (declared_chunk_size < 16ULL || chunk_prefix.size() < 16U) {
        error = WavError{WavErrorCode::InvalidFmtChunk, "fmt chunk smaller than 16 bytes"};
        return false;
    }

    const std::uint16_t audio_format = read_u16_le(chunk_prefix, 0U);
    const std::uint16_t channels = read_u16_le(chunk_prefix, 2U);
    const std::uint32_t sample_rate = read_u32_le(chunk_prefix, 4U);
    const std::uint16_t block_align = read_u16_le(chunk_prefix, 12U);
    const std::uint16_t bits_per_sample = read_u16_le(chunk_prefix, 14U);

    if (channels == 0U || channels > kMaxChannels) {
        error = WavError{WavErrorCode::InvalidFmtChunk, "invalid channel count"};
        return false;
    }
    if (sample_rate == 0U || sample_rate > kMaxSampleRate) {
        error = WavError{WavErrorCode::InvalidFmtChunk, "invalid sample rate"};
        return false;
    }

    std::uint16_t resolved_format = audio_format;
    std::uint16_t valid_bits = bits_per_sample;
    if (audio_format == kFormatExtensible) {
        if (declared_chunk_size < 40ULL || chunk_prefix.size() < 40U) {
            error = WavError{WavErrorCode::InvalidFmtChunk, "extensible fmt chunk smaller than 40 bytes"};
            return false;
        }
        const std::uint16_t cb_size = read_u16_le(chunk_prefix, 16U);
        valid_bits = read_u16_le(chunk_prefix, 18U);
        if (cb_size < 22U || static_cast<std::uint64_t>(cb_size) > declared_chunk_size - 18ULL) {
            error = WavError{WavErrorCode::InvalidFmtChunk, "extensible fmt cbSize inconsistent with chunk size"};
            return false;
        }
        if (valid_bits == 0U || valid_bits > bits_per_sample) {
            error = WavError{WavErrorCode::InvalidFmtChunk, "invalid extensible valid_bits"};
            return false;
        }
        std::array<std::uint8_t, 16> subformat{};
        std::memcpy(subformat.data(), chunk_prefix.data() + 24U, subformat.size());
        if (subformat == kSubformatPcm) {
            resolved_format = kFormatPcm;
            if (valid_bits != bits_per_sample) {
                error = WavError{WavErrorCode::UnsupportedFormat, "extensible PCM requires valid_bits equal to bits_per_sample"};
                return false;
            }
        } else if (subformat == kSubformatIeeeFloat) {
            resolved_format = kFormatIeeeFloat;
            if (valid_bits != 32U) {
                error = WavError{WavErrorCode::InvalidFmtChunk, "extensible IEEE float requires 32 valid bits"};
                return false;
            }
        } else {
            error = WavError{WavErrorCode::UnsupportedFormat, "unsupported extensible subformat"};
            return false;
        }
    }

    WavSampleFormat sample_format = WavSampleFormat::Pcm16;
    if (resolved_format == kFormatPcm) {
        if (bits_per_sample == 16U) {
            sample_format = WavSampleFormat::Pcm16;
        } else if (bits_per_sample == 24U) {
            sample_format = WavSampleFormat::Pcm24;
        } else if (bits_per_sample == 32U) {
            sample_format = WavSampleFormat::Pcm32;
        } else {
            error = WavError{WavErrorCode::UnsupportedFormat, "unsupported PCM bit depth"};
            return false;
        }
    } else if (resolved_format == kFormatIeeeFloat) {
        if (bits_per_sample == 32U) {
            sample_format = WavSampleFormat::Float32;
        } else {
            error = WavError{WavErrorCode::UnsupportedFormat, "unsupported IEEE float bit depth"};
            return false;
        }
    } else {
        error = WavError{WavErrorCode::UnsupportedFormat, "unsupported WAV audio format"};
        return false;
    }

    const std::uint32_t expected_block_align =
        static_cast<std::uint32_t>(channels) * static_cast<std::uint32_t>(bits_per_sample / 8U);
    if (block_align == 0U || static_cast<std::uint32_t>(block_align) != expected_block_align) {
        error = WavError{WavErrorCode::InvalidFmtChunk, "block_align does not match channel count and bit depth"};
        return false;
    }

    out.format = sample_format;
    out.channel_count = channels;
    out.sample_rate = sample_rate;
    out.bits_per_sample = bits_per_sample;
    out.block_align = block_align;
    return true;
}

[[nodiscard]] float decode_sample(
    const std::uint8_t* ptr,
    const WavSampleFormat format) noexcept {
    switch (format) {
        case WavSampleFormat::Pcm16: {
            const std::uint16_t raw = static_cast<std::uint16_t>(ptr[0]) |
                                      static_cast<std::uint16_t>(static_cast<std::uint16_t>(ptr[1]) << 8U);
            const std::int16_t signed_val = static_cast<std::int16_t>(raw);
            return static_cast<float>(signed_val) / 32768.0F;
        }
        case WavSampleFormat::Pcm24: {
            std::uint32_t raw = static_cast<std::uint32_t>(ptr[0]) |
                                (static_cast<std::uint32_t>(ptr[1]) << 8U) |
                                (static_cast<std::uint32_t>(ptr[2]) << 16U);
            if ((raw & 0x00800000U) != 0U) {
                raw |= 0xFF000000U;
            }
            const std::int32_t signed_val = static_cast<std::int32_t>(raw);
            return static_cast<float>(signed_val) / 8388608.0F;
        }
        case WavSampleFormat::Pcm32: {
            const std::uint32_t raw = static_cast<std::uint32_t>(ptr[0]) |
                                      (static_cast<std::uint32_t>(ptr[1]) << 8U) |
                                      (static_cast<std::uint32_t>(ptr[2]) << 16U) |
                                      (static_cast<std::uint32_t>(ptr[3]) << 24U);
            const std::int32_t signed_val = static_cast<std::int32_t>(raw);
            return static_cast<float>(static_cast<double>(signed_val) / 2147483648.0);
        }
        case WavSampleFormat::Float32: {
            const std::uint32_t raw = static_cast<std::uint32_t>(ptr[0]) |
                                      (static_cast<std::uint32_t>(ptr[1]) << 8U) |
                                      (static_cast<std::uint32_t>(ptr[2]) << 16U) |
                                      (static_cast<std::uint32_t>(ptr[3]) << 24U);
            return std::bit_cast<float>(raw);
        }
    }
    return 0.0F;
}

[[nodiscard]] bool read_file_bytes(
    const std::filesystem::path& path,
    const std::size_t max_file_bytes,
    std::vector<std::uint8_t>& out,
    WavError& error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        error = WavError{WavErrorCode::IoError, "failed to open WAV file"};
        return false;
    }

    const std::ifstream::pos_type end_pos = file.tellg();
    if (end_pos < 0) {
        error = WavError{WavErrorCode::IoError, "failed to determine WAV file size"};
        return false;
    }

    const std::uint64_t size_u64 = static_cast<std::uint64_t>(end_pos);
    if (size_u64 > static_cast<std::uint64_t>(max_file_bytes)) {
        error = WavError{WavErrorCode::FileTooLarge, "WAV file exceeds maximum allowed size"};
        return false;
    }

    const std::size_t size = static_cast<std::size_t>(size_u64);
    out.resize(size);
    file.seekg(0, std::ios::beg);
    if (size > 0U && !file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size))) {
        error = WavError{WavErrorCode::IoError, "failed to read WAV file bytes"};
        return false;
    }
    return true;
}

} // namespace

WavMetadataResult parse_wav_metadata(const std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.size() < 12U) {
        return make_meta_error(WavErrorCode::TruncatedHeader, "file smaller than 12-byte RIFF header");
    }

    if (tag_equals(bytes, 0U, "RIFX")) {
        return make_meta_error(WavErrorCode::UnsupportedEndianness, "big-endian RIFX container is not supported");
    }

    if (!tag_equals(bytes, 0U, "RIFF") || !tag_equals(bytes, 8U, "WAVE")) {
        return make_meta_error(WavErrorCode::InvalidHeader, "missing RIFF/WAVE header");
    }

    const std::uint32_t riff_size = read_u32_le(bytes, 4U);
    if (riff_size < 4U) {
        return make_meta_error(WavErrorCode::InvalidHeader, "RIFF chunk size smaller than 4 bytes");
    }

    const std::uint64_t declared_riff_end = 8ULL + static_cast<std::uint64_t>(riff_size);
    const std::uint64_t buffer_size_u64 = static_cast<std::uint64_t>(bytes.size());
    if (declared_riff_end > buffer_size_u64) {
        return make_meta_error(WavErrorCode::TruncatedHeader, "RIFF payload is truncated");
    }
    const std::size_t riff_end = static_cast<std::size_t>(declared_riff_end);

    bool has_fmt = false;
    ParsedFmt fmt{};
    bool has_data = false;
    std::size_t data_offset = 0U;
    std::size_t data_size = 0U;

    std::size_t offset = 12U;
    while (offset < riff_end) {
        if (riff_end - offset < 8U) {
            return make_meta_error(WavErrorCode::TruncatedChunk, "truncated RIFF chunk header");
        }

        const std::uint32_t chunk_size_u32 = read_u32_le(bytes, offset + 4U);
        const std::uint64_t payload_offset_u64 = static_cast<std::uint64_t>(offset) + 8ULL;
        const std::uint64_t chunk_size_u64 = static_cast<std::uint64_t>(chunk_size_u32);
        const std::uint64_t padded_size_u64 = chunk_size_u64 + (chunk_size_u64 & 1ULL);

        if (padded_size_u64 > static_cast<std::uint64_t>(riff_end) - payload_offset_u64) {
            return make_meta_error(WavErrorCode::TruncatedChunk, "RIFF chunk payload or pad byte extends past container boundary");
        }

        const std::size_t payload_offset = static_cast<std::size_t>(payload_offset_u64);
        const std::size_t chunk_size = static_cast<std::size_t>(chunk_size_u64);

        if (tag_equals(bytes, offset, "fmt ")) {
            if (!has_fmt) {
                WavError fmt_error;
                if (!parse_fmt_chunk_prefix(bytes.subspan(payload_offset, chunk_size), chunk_size_u64, fmt, fmt_error)) {
                    return WavMetadataResult{std::nullopt, fmt_error};
                }
                has_fmt = true;
            }
        } else if (tag_equals(bytes, offset, "data")) {
            if (!has_data) {
                has_data = true;
                data_offset = payload_offset;
                data_size = chunk_size;
            }
        }

        offset = static_cast<std::size_t>(payload_offset_u64 + padded_size_u64);
    }

    if (!has_fmt) {
        return make_meta_error(WavErrorCode::MissingFmtChunk, "missing fmt chunk");
    }
    if (!has_data) {
        return make_meta_error(WavErrorCode::MissingDataChunk, "missing data chunk");
    }
    if (data_size % static_cast<std::size_t>(fmt.block_align) != 0U) {
        return make_meta_error(WavErrorCode::InvalidDataAlignment, "data chunk size is not a multiple of block_align");
    }

    WavMetadata meta;
    meta.sample_rate = fmt.sample_rate;
    meta.channel_count = fmt.channel_count;
    meta.bits_per_sample = fmt.bits_per_sample;
    meta.block_align = fmt.block_align;
    meta.format = fmt.format;
    meta.frame_count = static_cast<std::uint64_t>(data_size / static_cast<std::size_t>(fmt.block_align));
    meta.data_offset = data_offset;
    meta.data_size = data_size;
    return WavMetadataResult{meta, WavError{WavErrorCode::None, ""}};
}

WavDecodeResult decode_wav(const std::span<const std::uint8_t> bytes) {
    const WavMetadataResult meta_result = parse_wav_metadata(bytes);
    if (!meta_result.ok()) {
        return WavDecodeResult{std::nullopt, std::nullopt, meta_result.error};
    }

    const WavMetadata& meta = *meta_result.metadata;
    if (meta.frame_count == 0U) {
        return WavDecodeResult{
            std::nullopt,
            std::nullopt,
            WavError{WavErrorCode::TruncatedData, "data chunk contains zero frames"}
        };
    }
    if (meta.frame_count > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return WavDecodeResult{
            std::nullopt,
            std::nullopt,
            WavError{WavErrorCode::InvalidChunkSize, "frame count exceeds addressable memory"}
        };
    }

    const std::size_t frames = static_cast<std::size_t>(meta.frame_count);
    const std::size_t channels = static_cast<std::size_t>(meta.channel_count);
    const std::size_t bytes_per_sample = static_cast<std::size_t>(meta.bits_per_sample / 8U);

    AudioBuffer buffer(channels, frames);
    const std::uint8_t* data_ptr = bytes.data() + meta.data_offset;

    for (std::size_t frame = 0U; frame < frames; ++frame) {
        const std::uint8_t* frame_ptr = data_ptr + (frame * static_cast<std::size_t>(meta.block_align));
        for (std::size_t ch = 0U; ch < channels; ++ch) {
            const float value = decode_sample(frame_ptr + (ch * bytes_per_sample), meta.format);
            if (meta.format == WavSampleFormat::Float32 && !std::isfinite(value)) {
                return WavDecodeResult{
                    std::nullopt,
                    std::nullopt,
                    WavError{WavErrorCode::InvalidSampleData, "non-finite IEEE float32 sample encountered"}
                };
            }
            buffer.set_sample(ch, frame, value);
        }
    }

    return WavDecodeResult{meta, std::move(buffer), WavError{WavErrorCode::None, ""}};
}

WavDecodeSpanResult decode_wav_into(
    const std::span<const std::uint8_t> bytes,
    const std::span<float> out_planar_samples) noexcept {
    const WavMetadataResult meta_result = parse_wav_metadata(bytes);
    if (!meta_result.ok()) {
        return WavDecodeSpanResult{std::nullopt, meta_result.error};
    }

    const WavMetadata& meta = *meta_result.metadata;
    if (meta.frame_count == 0U) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::TruncatedData, "data chunk contains zero frames"}
        };
    }
    if (meta.frame_count > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidChunkSize, "frame count exceeds addressable memory"}
        };
    }

    const std::size_t frames = static_cast<std::size_t>(meta.frame_count);
    const std::size_t channels = static_cast<std::size_t>(meta.channel_count);
    if (channels == 0U || frames > std::numeric_limits<std::size_t>::max() / channels) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidChunkSize, "sample count overflows size_t"}
        };
    }
    const std::size_t required_samples = channels * frames;
    if (out_planar_samples.size() != required_samples) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidSampleData, "output span size does not match channel_count * frame_count"}
        };
    }

    const std::size_t bytes_per_sample = static_cast<std::size_t>(meta.bits_per_sample / 8U);
    const std::uint8_t* data_ptr = bytes.data() + meta.data_offset;

    for (std::size_t frame = 0U; frame < frames; ++frame) {
        const std::uint8_t* frame_ptr = data_ptr + (frame * static_cast<std::size_t>(meta.block_align));
        for (std::size_t ch = 0U; ch < channels; ++ch) {
            const float value = decode_sample(frame_ptr + (ch * bytes_per_sample), meta.format);
            if (meta.format == WavSampleFormat::Float32 && !std::isfinite(value)) {
                return WavDecodeSpanResult{
                    std::nullopt,
                    WavError{WavErrorCode::InvalidSampleData, "non-finite IEEE float32 sample encountered"}
                };
            }
            out_planar_samples[(ch * frames) + frame] = value;
        }
    }

    return WavDecodeSpanResult{meta, WavError{WavErrorCode::None, ""}};
}

WavMetadataResult read_wav_metadata_file(
    const std::filesystem::path& path,
    const std::size_t max_file_bytes) {
    std::vector<std::uint8_t> bytes;
    WavError io_error;
    if (!read_file_bytes(path, max_file_bytes, bytes, io_error)) {
        return WavMetadataResult{std::nullopt, io_error};
    }
    return parse_wav_metadata(bytes);
}

WavDecodeResult decode_wav_file(
    const std::filesystem::path& path,
    const std::size_t max_file_bytes) {
    std::vector<std::uint8_t> bytes;
    WavError io_error;
    if (!read_file_bytes(path, max_file_bytes, bytes, io_error)) {
        return WavDecodeResult{std::nullopt, std::nullopt, io_error};
    }
    return decode_wav(bytes);
}

WavMetadataResult parse_wav_metadata_stream(
    std::istream& stream,
    const std::uint64_t file_size,
    const std::span<std::uint8_t> scratch) noexcept {
    if (file_size < 12ULL) {
        return make_meta_error(WavErrorCode::TruncatedHeader, "file smaller than 12-byte RIFF header");
    }
    if (scratch.size() < 12U) {
        return make_meta_error(WavErrorCode::InvalidFmtChunk, "decoder scratch smaller than 12-byte RIFF header");
    }

    stream.clear();
    stream.seekg(0, std::ios::beg);
    if (!stream || !stream.read(reinterpret_cast<char*>(scratch.data()), 12)) {
        return make_meta_error(WavErrorCode::IoError, "failed to read 12-byte RIFF/WAVE header");
    }

    const std::span<const std::uint8_t> hdr = scratch.first(12U);
    if (tag_equals(hdr, 0U, "RIFX")) {
        return make_meta_error(WavErrorCode::UnsupportedEndianness, "big-endian RIFX container is not supported");
    }
    if (!tag_equals(hdr, 0U, "RIFF") || !tag_equals(hdr, 8U, "WAVE")) {
        return make_meta_error(WavErrorCode::InvalidHeader, "missing RIFF/WAVE header");
    }

    const std::uint32_t riff_size = read_u32_le(hdr, 4U);
    if (riff_size < 4U) {
        return make_meta_error(WavErrorCode::InvalidHeader, "RIFF chunk size smaller than 4 bytes");
    }
    const std::uint64_t riff_end = 8ULL + static_cast<std::uint64_t>(riff_size);
    if (riff_end > file_size) {
        return make_meta_error(WavErrorCode::TruncatedHeader, "RIFF payload is truncated");
    }

    bool has_fmt = false;
    ParsedFmt fmt{};
    bool has_data = false;
    std::size_t data_offset = 0U;
    std::size_t data_size = 0U;

    std::uint64_t offset = 12ULL;
    while (offset < riff_end) {
        if (riff_end - offset < 8ULL) {
            return make_meta_error(WavErrorCode::TruncatedChunk, "truncated RIFF chunk header");
        }
        if (!stream.read(reinterpret_cast<char*>(scratch.data()), 8)) {
            return make_meta_error(WavErrorCode::IoError, "failed to read RIFF chunk header");
        }

        const std::span<const std::uint8_t> chunk_hdr = scratch.first(8U);
        const std::uint32_t chunk_size_u32 = read_u32_le(chunk_hdr, 4U);
        const std::uint64_t payload_offset_u64 = offset + 8ULL;
        const std::uint64_t chunk_size_u64 = static_cast<std::uint64_t>(chunk_size_u32);
        const std::uint64_t padded_size_u64 = chunk_size_u64 + (chunk_size_u64 & 1ULL);

        if (padded_size_u64 > riff_end - payload_offset_u64) {
            return make_meta_error(WavErrorCode::TruncatedChunk, "RIFF chunk payload or pad byte extends past container boundary");
        }

        if (tag_equals(chunk_hdr, 0U, "fmt ") && !has_fmt) {
            std::array<std::uint8_t, 40> fmt_prefix{};
            const std::size_t fmt_read = static_cast<std::size_t>(std::min<std::uint64_t>(chunk_size_u64, 40ULL));
            if (fmt_read > 0U &&
                (!stream.read(reinterpret_cast<char*>(fmt_prefix.data()), static_cast<std::streamsize>(fmt_read)) ||
                 static_cast<std::size_t>(stream.gcount()) != fmt_read)) {
                return make_meta_error(WavErrorCode::IoError, "failed to read fmt chunk payload");
            }
            WavError fmt_error;
            if (!parse_fmt_chunk_prefix(std::span<const std::uint8_t>(fmt_prefix.data(), fmt_read),
                                        chunk_size_u64,
                                        fmt,
                                        fmt_error)) {
                return WavMetadataResult{std::nullopt, fmt_error};
            }
            has_fmt = true;
            const std::uint64_t remaining_skip = padded_size_u64 - static_cast<std::uint64_t>(fmt_read);
            if (remaining_skip > 0ULL) {
                if (remaining_skip > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) {
                    return make_meta_error(WavErrorCode::InvalidChunkSize, "fmt chunk skip offset exceeds streamoff");
                }
                stream.seekg(static_cast<std::streamoff>(remaining_skip), std::ios::cur);
                if (!stream) {
                    return make_meta_error(WavErrorCode::IoError, "failed to skip trailing fmt chunk bytes");
                }
            }
        } else {
            if (tag_equals(chunk_hdr, 0U, "data") && !has_data) {
                if (payload_offset_u64 > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) ||
                    chunk_size_u64 > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
                    return make_meta_error(WavErrorCode::InvalidChunkSize, "data chunk offset or size exceeds size_t");
                }
                has_data = true;
                data_offset = static_cast<std::size_t>(payload_offset_u64);
                data_size = static_cast<std::size_t>(chunk_size_u64);
            }
            if (padded_size_u64 > 0ULL) {
                if (padded_size_u64 > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) {
                    return make_meta_error(WavErrorCode::InvalidChunkSize, "chunk skip offset exceeds streamoff");
                }
                stream.seekg(static_cast<std::streamoff>(padded_size_u64), std::ios::cur);
                if (!stream) {
                    return make_meta_error(WavErrorCode::IoError, "failed to seek past RIFF chunk");
                }
            }
        }

        offset = payload_offset_u64 + padded_size_u64;
    }

    if (!has_fmt) {
        return make_meta_error(WavErrorCode::MissingFmtChunk, "missing fmt chunk");
    }
    if (!has_data) {
        return make_meta_error(WavErrorCode::MissingDataChunk, "missing data chunk");
    }
    if (data_size % static_cast<std::size_t>(fmt.block_align) != 0U) {
        return make_meta_error(WavErrorCode::InvalidDataAlignment, "data chunk size is not a multiple of block_align");
    }

    WavMetadata meta;
    meta.sample_rate = fmt.sample_rate;
    meta.channel_count = fmt.channel_count;
    meta.bits_per_sample = fmt.bits_per_sample;
    meta.block_align = fmt.block_align;
    meta.format = fmt.format;
    meta.frame_count = static_cast<std::uint64_t>(data_size / static_cast<std::size_t>(fmt.block_align));
    meta.data_offset = data_offset;
    meta.data_size = data_size;
    return WavMetadataResult{meta, WavError{WavErrorCode::None, ""}};
}

WavDecodeSpanResult decode_wav_stream_into(
    std::istream& stream,
    const WavMetadata& meta,
    const std::span<std::uint8_t> scratch,
    const std::span<float> out_planar_samples) noexcept {
    std::uint16_t expected_bits = 0U;
    switch (meta.format) {
    case WavSampleFormat::Pcm16:
        expected_bits = 16U;
        break;
    case WavSampleFormat::Pcm24:
        expected_bits = 24U;
        break;
    case WavSampleFormat::Pcm32:
        expected_bits = 32U;
        break;
    case WavSampleFormat::Float32:
        expected_bits = 32U;
        break;
    default:
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::UnsupportedFormat, "unrecognized WavSampleFormat"}
        };
    }
    if (meta.bits_per_sample != expected_bits) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidFmtChunk, "WAV bits_per_sample does not match format"}
        };
    }
    if (meta.channel_count == 0U || meta.channel_count > kMaxChannels) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidFmtChunk, "invalid WAV channel_count"}
        };
    }
    const std::uint32_t expected_block_align =
        static_cast<std::uint32_t>(meta.channel_count) * static_cast<std::uint32_t>(expected_bits / 8U);
    if (meta.block_align == 0U || static_cast<std::uint32_t>(meta.block_align) != expected_block_align) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidFmtChunk, "WAV block_align does not match channel_count and bit depth"}
        };
    }
    if (meta.data_size == 0U || meta.data_size % static_cast<std::size_t>(meta.block_align) != 0U) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidDataAlignment, "WAV data_size is zero or not a multiple of block_align"}
        };
    }
    if (meta.frame_count == 0U ||
        meta.frame_count > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidChunkSize, "WAV frame_count is zero or exceeds size_t"}
        };
    }
    const std::size_t frames = static_cast<std::size_t>(meta.frame_count);
    if (frames > std::numeric_limits<std::size_t>::max() / static_cast<std::size_t>(meta.block_align) ||
        frames * static_cast<std::size_t>(meta.block_align) != meta.data_size) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidChunkSize, "WAV frame_count * block_align does not match data_size"}
        };
    }
    if (scratch.size() < static_cast<std::size_t>(meta.block_align)) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidFmtChunk, "decoder scratch smaller than WAV block_align"}
        };
    }

    const std::size_t channels = static_cast<std::size_t>(meta.channel_count);
    if (frames > std::numeric_limits<std::size_t>::max() / channels) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidChunkSize, "sample count overflows size_t"}
        };
    }
    if (out_planar_samples.size() != channels * frames) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidSampleData, "output span size does not match channel_count * frame_count"}
        };
    }

    if (meta.data_offset > std::numeric_limits<std::size_t>::max() - meta.data_size) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidChunkSize, "WAV data range overflows size_t"}
        };
    }
    const std::uint64_t data_end =
        static_cast<std::uint64_t>(meta.data_offset) + static_cast<std::uint64_t>(meta.data_size);
    if (static_cast<std::uint64_t>(meta.data_offset) >
            static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()) ||
        data_end > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidChunkSize, "WAV data range exceeds streamoff"}
        };
    }

    stream.clear();
    stream.seekg(0, std::ios::end);
    const std::istream::pos_type stream_end = stream.tellg();
    if (!stream || stream_end < 0 || data_end > static_cast<std::uint64_t>(stream_end)) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::TruncatedData, "WAV data range extends beyond stream length"}
        };
    }

    stream.seekg(static_cast<std::streamoff>(meta.data_offset), std::ios::beg);
    if (!stream) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::IoError, "failed to seek to WAV data chunk"}
        };
    }

    const std::size_t bytes_per_sample = static_cast<std::size_t>(meta.bits_per_sample / 8U);
    const std::size_t max_stream_bytes = static_cast<std::size_t>(
        std::min<std::uint64_t>(
            static_cast<std::uint64_t>(scratch.size()),
            static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max())));
    const std::size_t max_frames_per_chunk = max_stream_bytes / static_cast<std::size_t>(meta.block_align);
    if (max_frames_per_chunk == 0U) {
        return WavDecodeSpanResult{
            std::nullopt,
            WavError{WavErrorCode::InvalidFmtChunk, "decoder scratch smaller than WAV block_align"}
        };
    }

    std::size_t frame_offset = 0U;
    while (frame_offset < frames) {
        const std::size_t chunk_frames = std::min(max_frames_per_chunk, frames - frame_offset);
        const std::size_t chunk_bytes = chunk_frames * static_cast<std::size_t>(meta.block_align);
        if (!stream.read(reinterpret_cast<char*>(scratch.data()), static_cast<std::streamsize>(chunk_bytes)) ||
            static_cast<std::size_t>(stream.gcount()) != chunk_bytes) {
            return WavDecodeSpanResult{
                std::nullopt,
                WavError{WavErrorCode::IoError, "failed to read WAV PCM chunk"}
            };
        }

        for (std::size_t f = 0U; f < chunk_frames; ++f) {
            const std::uint8_t* frame_ptr = scratch.data() + (f * static_cast<std::size_t>(meta.block_align));
            for (std::size_t ch = 0U; ch < channels; ++ch) {
                const float value = decode_sample(frame_ptr + (ch * bytes_per_sample), meta.format);
                if (meta.format == WavSampleFormat::Float32 && !std::isfinite(value)) {
                    return WavDecodeSpanResult{
                        std::nullopt,
                        WavError{WavErrorCode::InvalidSampleData, "non-finite IEEE float32 sample encountered"}
                    };
                }
                out_planar_samples[(ch * frames) + frame_offset + f] = value;
            }
        }
        frame_offset += chunk_frames;
    }

    return WavDecodeSpanResult{meta, WavError{WavErrorCode::None, ""}};
}

} // namespace kestrel

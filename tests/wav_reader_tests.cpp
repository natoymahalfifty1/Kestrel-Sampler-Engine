#include "kestrel/wav_reader.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void append_u16_le(std::vector<std::uint8_t>& out, const std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void append_u32_le(std::vector<std::uint8_t>& out, const std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

void append_tag(std::vector<std::uint8_t>& out, const char (&tag)[5]) {
    out.push_back(static_cast<std::uint8_t>(tag[0]));
    out.push_back(static_cast<std::uint8_t>(tag[1]));
    out.push_back(static_cast<std::uint8_t>(tag[2]));
    out.push_back(static_cast<std::uint8_t>(tag[3]));
}

void append_fmt_chunk(
    std::vector<std::uint8_t>& out,
    const std::uint16_t format_tag,
    const std::uint16_t channels,
    const std::uint32_t sample_rate,
    const std::uint16_t bits_per_sample,
    const std::uint16_t block_align) {
    append_tag(out, "fmt ");
    append_u32_le(out, 16U);
    append_u16_le(out, format_tag);
    append_u16_le(out, channels);
    append_u32_le(out, sample_rate);
    append_u32_le(out, sample_rate * block_align);
    append_u16_le(out, block_align);
    append_u16_le(out, bits_per_sample);
}

std::vector<std::uint8_t> make_wav(const std::vector<std::uint8_t>& chunks) {
    std::vector<std::uint8_t> wav;
    append_tag(wav, "RIFF");
    append_u32_le(wav, static_cast<std::uint32_t>(4U + chunks.size()));
    append_tag(wav, "WAVE");
    wav.insert(wav.end(), chunks.begin(), chunks.end());
    return wav;
}

void test_pcm16_stereo() {
    std::vector<std::uint8_t> chunks;
    append_fmt_chunk(chunks, 1U, 2U, 44100U, 16U, 4U);
    append_tag(chunks, "data");
    append_u32_le(chunks, 8U); // 2 frames * 4 bytes
    // Frame 0: L = +16384 (0.5), R = -16384 (-0.5)
    append_u16_le(chunks, static_cast<std::uint16_t>(16384));
    append_u16_le(chunks, static_cast<std::uint16_t>(static_cast<std::int16_t>(-16384)));
    // Frame 1: L = -32768 (-1.0), R = 0 (0.0)
    append_u16_le(chunks, static_cast<std::uint16_t>(static_cast<std::int16_t>(-32768)));
    append_u16_le(chunks, 0U);

    const auto wav = make_wav(chunks);
    const auto res = kestrel::decode_wav(wav);
    require(res.ok(), "PCM16 stereo decode must succeed");
    require(res.metadata->sample_rate == 44100U, "sample rate mismatch");
    require(res.metadata->channel_count == 2U, "channel count mismatch");
    require(res.metadata->bits_per_sample == 16U, "bit depth mismatch");
    require(res.metadata->frame_count == 2U, "frame count mismatch");
    require(res.metadata->format == kestrel::WavSampleFormat::Pcm16, "format mismatch");

    require(std::abs(res.buffer->sample(0U, 0U) - 0.5F) < 1.0e-5F, "PCM16 L0 mismatch");
    require(std::abs(res.buffer->sample(1U, 0U) + 0.5F) < 1.0e-5F, "PCM16 R0 mismatch");
    require(std::abs(res.buffer->sample(0U, 1U) + 1.0F) < 1.0e-5F, "PCM16 L1 mismatch");
    require(std::abs(res.buffer->sample(1U, 1U)) < 1.0e-6F, "PCM16 R1 mismatch");
}

void test_pcm24_mono_with_odd_junk_chunk() {
    std::vector<std::uint8_t> chunks;
    // Odd-sized JUNK chunk (3 bytes + 1 pad byte)
    append_tag(chunks, "JUNK");
    append_u32_le(chunks, 3U);
    chunks.push_back(0xAAU);
    chunks.push_back(0xBBU);
    chunks.push_back(0xCCU);
    chunks.push_back(0x00U); // pad

    append_fmt_chunk(chunks, 1U, 1U, 48000U, 24U, 3U);
    append_tag(chunks, "data");
    append_u32_le(chunks, 6U); // 2 frames
    // Frame 0: +4194304 (0.5 * 2^23 = 0x400000)
    chunks.push_back(0x00U);
    chunks.push_back(0x00U);
    chunks.push_back(0x40U);
    // Frame 1: -4194304 (0xC00000)
    chunks.push_back(0x00U);
    chunks.push_back(0x00U);
    chunks.push_back(0xC0U);

    const auto wav = make_wav(chunks);
    const auto res = kestrel::decode_wav(wav);
    require(res.ok(), "PCM24 decode with odd JUNK chunk must succeed");
    require(res.metadata->format == kestrel::WavSampleFormat::Pcm24, "PCM24 format mismatch");
    require(std::abs(res.buffer->sample(0U, 0U) - 0.5F) < 1.0e-6F, "PCM24 frame 0 mismatch");
    require(std::abs(res.buffer->sample(0U, 1U) + 0.5F) < 1.0e-6F, "PCM24 frame 1 mismatch");
}

void test_pcm32_and_float32() {
    // PCM32
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 96000U, 32U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0x40000000U); // +0.5

        const auto wav = make_wav(chunks);
        const auto res = kestrel::decode_wav(wav);
        require(res.ok(), "PCM32 decode must succeed");
        require(res.metadata->format == kestrel::WavSampleFormat::Pcm32, "PCM32 format mismatch");
        require(std::abs(res.buffer->sample(0U, 0U) - 0.5F) < 1.0e-6F, "PCM32 value mismatch");
    }

    // IEEE Float32
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 3U, 1U, 48000U, 32U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        const float expected = -0.375F;
        append_u32_le(chunks, std::bit_cast<std::uint32_t>(expected));

        const auto wav = make_wav(chunks);
        const auto res = kestrel::decode_wav(wav);
        require(res.ok(), "Float32 decode must succeed");
        require(res.metadata->format == kestrel::WavSampleFormat::Float32, "Float32 format mismatch");
        require(std::abs(res.buffer->sample(0U, 0U) - expected) < 1.0e-7F, "Float32 value mismatch");
    }
}

void test_extensible_float32() {
    std::vector<std::uint8_t> chunks;
    append_tag(chunks, "fmt ");
    append_u32_le(chunks, 40U);
    append_u16_le(chunks, 0xFFFEU); // WAVE_FORMAT_EXTENSIBLE
    append_u16_le(chunks, 1U);
    append_u32_le(chunks, 48000U);
    append_u32_le(chunks, 48000U * 4U);
    append_u16_le(chunks, 4U);
    append_u16_le(chunks, 32U);
    append_u16_le(chunks, 22U); // cbSize
    append_u16_le(chunks, 32U); // validBitsPerSample
    append_u32_le(chunks, 4U);  // channelMask
    // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
    const std::uint8_t guid[16] = {
        0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
        0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
    };
    chunks.insert(chunks.end(), std::begin(guid), std::end(guid));

    append_tag(chunks, "data");
    append_u32_le(chunks, 4U);
    append_u32_le(chunks, std::bit_cast<std::uint32_t>(0.75F));

    const auto wav = make_wav(chunks);
    const auto res = kestrel::decode_wav(wav);
    require(res.ok(), "Extensible Float32 decode must succeed");
    require(res.metadata->format == kestrel::WavSampleFormat::Float32, "Extensible format mismatch");
    require(std::abs(res.buffer->sample(0U, 0U) - 0.75F) < 1.0e-7F, "Extensible sample mismatch");
}

void test_data_before_fmt_and_non_finite_float_rejection() {
    // data chunk before fmt chunk
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u16_le(chunks, 16384U);
        append_u16_le(chunks, 0U);
        append_fmt_chunk(chunks, 1U, 2U, 44100U, 16U, 4U);

        const auto wav = make_wav(chunks);
        const auto res = kestrel::decode_wav(wav);
        require(res.ok(), "data-before-fmt WAV must decode");
        require(std::abs(res.buffer->sample(0U, 0U) - 0.5F) < 1.0e-5F, "data-before-fmt sample mismatch");
    }

    // Non-finite float32 (NaN) rejected
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 3U, 1U, 48000U, 32U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0x7FC00000U); // quiet NaN

        const auto wav = make_wav(chunks);
        const auto res = kestrel::decode_wav(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::InvalidSampleData,
                "NaN float32 sample must be rejected with InvalidSampleData");
    }

    // Non-finite float32 (+Inf) rejected
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 3U, 1U, 48000U, 32U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0x7F800000U); // +Inf

        const auto wav = make_wav(chunks);
        const auto res = kestrel::decode_wav(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::InvalidSampleData,
                "+Inf float32 sample must be rejected with InvalidSampleData");
    }

    // Extensible float32 with valid_bits != 32 rejected
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "fmt ");
        append_u32_le(chunks, 40U);
        append_u16_le(chunks, 0xFFFEU);
        append_u16_le(chunks, 1U);
        append_u32_le(chunks, 48000U);
        append_u32_le(chunks, 48000U * 4U);
        append_u16_le(chunks, 4U);
        append_u16_le(chunks, 32U);
        append_u16_le(chunks, 22U);
        append_u16_le(chunks, 24U); // invalid for IEEE float32
        append_u32_le(chunks, 4U);
        const std::uint8_t guid[16] = {
            0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
            0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
        };
        chunks.insert(chunks.end(), std::begin(guid), std::end(guid));
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0U);

        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::InvalidFmtChunk,
                "extensible float32 with 24 valid bits must fail");
    }

    // Extensible PCM24 with valid_bits == 24 succeeds
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "fmt ");
        append_u32_le(chunks, 40U);
        append_u16_le(chunks, 0xFFFEU);
        append_u16_le(chunks, 1U);
        append_u32_le(chunks, 48000U);
        append_u32_le(chunks, 48000U * 3U);
        append_u16_le(chunks, 3U);
        append_u16_le(chunks, 24U);
        append_u16_le(chunks, 22U);
        append_u16_le(chunks, 24U);
        append_u32_le(chunks, 4U);
        const std::uint8_t guid[16] = {
            0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
            0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
        };
        chunks.insert(chunks.end(), std::begin(guid), std::end(guid));
        append_tag(chunks, "data");
        append_u32_le(chunks, 3U);
        chunks.push_back(0x00U);
        chunks.push_back(0x00U);
        chunks.push_back(0x40U);
        chunks.push_back(0x00U); // pad

        const auto wav = make_wav(chunks);
        const auto res = kestrel::decode_wav(wav);
        require(res.ok(), "extensible PCM24 with valid_bits == 24 must succeed");
        require(std::abs(res.buffer->sample(0U, 0U) - 0.5F) < 1.0e-6F, "extensible PCM24 value mismatch");
    }

    // Extensible PCM24 with valid_bits == 20 (non-equal valid/container bits) rejected
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "fmt ");
        append_u32_le(chunks, 40U);
        append_u16_le(chunks, 0xFFFEU);
        append_u16_le(chunks, 1U);
        append_u32_le(chunks, 48000U);
        append_u32_le(chunks, 48000U * 3U);
        append_u16_le(chunks, 3U);
        append_u16_le(chunks, 24U);
        append_u16_le(chunks, 22U);
        append_u16_le(chunks, 20U);
        append_u32_le(chunks, 4U);
        const std::uint8_t guid[16] = {
            0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
            0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
        };
        chunks.insert(chunks.end(), std::begin(guid), std::end(guid));
        append_tag(chunks, "data");
        append_u32_le(chunks, 3U);
        chunks.push_back(0x00U);
        chunks.push_back(0x00U);
        chunks.push_back(0x40U);
        chunks.push_back(0x00U);

        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::UnsupportedFormat,
                "extensible PCM with valid_bits < bits_per_sample must be rejected");
    }

    // Extensible cbSize exceeding fmt chunk size rejected
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "fmt ");
        append_u32_le(chunks, 40U);
        append_u16_le(chunks, 0xFFFEU);
        append_u16_le(chunks, 1U);
        append_u32_le(chunks, 48000U);
        append_u32_le(chunks, 48000U * 4U);
        append_u16_le(chunks, 4U);
        append_u16_le(chunks, 32U);
        append_u16_le(chunks, 30U); // 18 + 30 = 48 > 40
        append_u16_le(chunks, 32U);
        append_u32_le(chunks, 4U);
        const std::uint8_t guid[16] = {
            0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
            0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
        };
        chunks.insert(chunks.end(), std::begin(guid), std::end(guid));
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0U);

        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::InvalidFmtChunk,
                "extensible cbSize exceeding fmt chunk size must fail");
    }

    // Odd-sized final RIFF chunk missing required pad byte rejected
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 44100U, 16U, 2U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 2U);
        append_u16_le(chunks, 0U);
        append_tag(chunks, "JUNK");
        append_u32_le(chunks, 3U);
        chunks.push_back(1U);
        chunks.push_back(2U);
        chunks.push_back(3U);
        // intentionally omit 4th pad byte

        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::TruncatedChunk,
                "odd-sized RIFF chunk missing pad byte must fail with TruncatedChunk");
    }
}

void test_malformed_and_truncated_files() {
    // Empty
    {
        const std::vector<std::uint8_t> empty;
        const auto res = kestrel::parse_wav_metadata(empty);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::TruncatedHeader,
                "empty buffer must fail with TruncatedHeader");
    }

    // RIFX big-endian
    {
        const std::vector<std::uint8_t> rifx = {
            'R', 'I', 'F', 'X', 4, 0, 0, 0, 'W', 'A', 'V', 'E'
        };
        const auto res = kestrel::parse_wav_metadata(rifx);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::UnsupportedEndianness,
                "RIFX must fail with UnsupportedEndianness");
    }

    // Invalid header
    {
        const std::vector<std::uint8_t> bad = {
            'R', 'I', 'F', 'F', 4, 0, 0, 0, 'A', 'V', 'I', ' '
        };
        const auto res = kestrel::parse_wav_metadata(bad);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::InvalidHeader,
                "non-WAVE header must fail with InvalidHeader");
    }

    // Missing fmt
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0U);
        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::MissingFmtChunk,
                "missing fmt must fail with MissingFmtChunk");
    }

    // Missing data
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 44100U, 16U, 2U);
        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::MissingDataChunk,
                "missing data must fail with MissingDataChunk");
    }

    // Truncated data chunk
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 44100U, 16U, 2U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 100U); // claims 100 bytes, only 2 present
        append_u16_le(chunks, 0U);
        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::TruncatedChunk,
                "truncated data chunk must fail with TruncatedChunk");
    }

    // Overflowing chunk size (0xFFFFFFFF)
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 44100U, 16U, 2U);
        append_tag(chunks, "JUNK");
        append_u32_le(chunks, 0xFFFFFFFFU);
        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::TruncatedChunk,
                "overflowing chunk size must fail safely");
    }

    // Unaligned data size
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 2U, 44100U, 16U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 3U); // not divisible by block_align=4
        chunks.push_back(0U);
        chunks.push_back(0U);
        chunks.push_back(0U);
        chunks.push_back(0U); // pad
        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::InvalidDataAlignment,
                "unaligned data size must fail with InvalidDataAlignment");
    }

    // Unsupported format (ADPCM = 2)
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 2U, 1U, 44100U, 4U, 1U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0U);
        const auto wav = make_wav(chunks);
        const auto res = kestrel::parse_wav_metadata(wav);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::UnsupportedFormat,
                "unsupported format must fail with UnsupportedFormat");
    }
}

void verify_decode_wav_into_matches(const std::vector<std::uint8_t>& wav, const char* label) {
    const auto ref = kestrel::decode_wav(wav);
    require(ref.ok(), label);

    const std::size_t channels = static_cast<std::size_t>(ref.metadata->channel_count);
    const std::size_t frames = static_cast<std::size_t>(ref.metadata->frame_count);
    std::vector<float> out(channels * frames, 0.0F);

    const auto direct = kestrel::decode_wav_into(wav, out);
    require(direct.ok(), "decode_wav_into must succeed for valid WAV");
    require(direct.error.code == kestrel::WavErrorCode::None, "expected WavErrorCode::None");
    require(direct.metadata->sample_rate == ref.metadata->sample_rate, "sample_rate mismatch");
    require(direct.metadata->channel_count == ref.metadata->channel_count, "channel_count mismatch");
    require(direct.metadata->bits_per_sample == ref.metadata->bits_per_sample, "bits_per_sample mismatch");
    require(direct.metadata->block_align == ref.metadata->block_align, "block_align mismatch");
    require(direct.metadata->format == ref.metadata->format, "format mismatch");
    require(direct.metadata->frame_count == ref.metadata->frame_count, "frame_count mismatch");
    require(direct.metadata->data_offset == ref.metadata->data_offset, "data_offset mismatch");
    require(direct.metadata->data_size == ref.metadata->data_size, "data_size mismatch");

    for (std::size_t ch = 0U; ch < channels; ++ch) {
        for (std::size_t frame = 0U; frame < frames; ++frame) {
            const float expected = ref.buffer->sample(ch, frame);
            const float actual = out[(ch * frames) + frame];
            require(std::memcmp(&expected, &actual, sizeof(float)) == 0,
                    "decode_wav_into planar sample mismatch");
        }
    }
}

void test_decode_wav_into_valid_formats() {
    // 1. PCM16 stereo (verify explicit planar layout: L0, L1, R0, R1)
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 2U, 44100U, 16U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 8U);
        append_u16_le(chunks, static_cast<std::uint16_t>(16384));
        append_u16_le(chunks, static_cast<std::uint16_t>(static_cast<std::int16_t>(-16384)));
        append_u16_le(chunks, static_cast<std::uint16_t>(static_cast<std::int16_t>(-32768)));
        append_u16_le(chunks, 0U);
        const auto wav = make_wav(chunks);
        verify_decode_wav_into_matches(wav, "PCM16 stereo ref");
    }

    // 2. PCM24 mono with odd-sized JUNK chunk
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "JUNK");
        append_u32_le(chunks, 3U);
        chunks.push_back(0xAAU);
        chunks.push_back(0xBBU);
        chunks.push_back(0xCCU);
        chunks.push_back(0x00U);
        append_fmt_chunk(chunks, 1U, 1U, 48000U, 24U, 3U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 6U);
        chunks.push_back(0x00U);
        chunks.push_back(0x00U);
        chunks.push_back(0x40U);
        chunks.push_back(0x00U);
        chunks.push_back(0x00U);
        chunks.push_back(0xC0U);
        const auto wav = make_wav(chunks);
        verify_decode_wav_into_matches(wav, "PCM24 odd JUNK ref");
    }

    // 3. PCM32 mono
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 96000U, 32U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0x40000000U);
        const auto wav = make_wav(chunks);
        verify_decode_wav_into_matches(wav, "PCM32 mono ref");
    }

    // 4. IEEE Float32 mono
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 3U, 1U, 48000U, 32U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, std::bit_cast<std::uint32_t>(-0.375F));
        const auto wav = make_wav(chunks);
        verify_decode_wav_into_matches(wav, "Float32 mono ref");
    }

    // 5. WAVE_FORMAT_EXTENSIBLE Float32
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "fmt ");
        append_u32_le(chunks, 40U);
        append_u16_le(chunks, 0xFFFEU);
        append_u16_le(chunks, 1U);
        append_u32_le(chunks, 48000U);
        append_u32_le(chunks, 48000U * 4U);
        append_u16_le(chunks, 4U);
        append_u16_le(chunks, 32U);
        append_u16_le(chunks, 22U);
        append_u16_le(chunks, 32U);
        append_u32_le(chunks, 4U);
        const std::uint8_t guid[16] = {
            0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
            0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
        };
        chunks.insert(chunks.end(), std::begin(guid), std::end(guid));
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, std::bit_cast<std::uint32_t>(0.75F));
        const auto wav = make_wav(chunks);
        verify_decode_wav_into_matches(wav, "Extensible Float32 ref");
    }

    // 6. data chunk before fmt chunk
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u16_le(chunks, 16384U);
        append_u16_le(chunks, 0U);
        append_fmt_chunk(chunks, 1U, 2U, 44100U, 16U, 4U);
        const auto wav = make_wav(chunks);
        verify_decode_wav_into_matches(wav, "data-before-fmt ref");
    }
}

void test_decode_wav_into_invalid_inputs() {
    std::vector<float> dummy(4U, 0.0F);

    // 1. Empty / truncated input
    {
        const std::vector<std::uint8_t> empty;
        const auto res = kestrel::decode_wav_into(empty, dummy);
        require(!res.ok() && !res.metadata.has_value() &&
                    res.error.code == kestrel::WavErrorCode::TruncatedHeader,
                "empty buffer must fail decode_wav_into");
    }

    // 2. Invalid RIFF header
    {
        const std::vector<std::uint8_t> bad = {
            'R', 'I', 'F', 'F', 4, 0, 0, 0, 'A', 'V', 'I', ' '
        };
        const auto res = kestrel::decode_wav_into(bad, dummy);
        require(!res.ok() && !res.metadata.has_value() &&
                    res.error.code == kestrel::WavErrorCode::InvalidHeader,
                "invalid RIFF header must fail decode_wav_into");
    }

    // 3. Missing fmt chunk
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0U);
        const auto res = kestrel::decode_wav_into(make_wav(chunks), dummy);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::MissingFmtChunk,
                "missing fmt chunk must fail decode_wav_into");
    }

    // 4. Missing data chunk
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 44100U, 16U, 2U);
        const auto res = kestrel::decode_wav_into(make_wav(chunks), dummy);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::MissingDataChunk,
                "missing data chunk must fail decode_wav_into");
    }

    // 5. Unsupported WAV format
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 2U, 1U, 44100U, 4U, 1U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, 0U);
        const auto res = kestrel::decode_wav_into(make_wav(chunks), dummy);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::UnsupportedFormat,
                "unsupported format must fail decode_wav_into");
    }

    // 6. Truncated sample data
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 44100U, 16U, 2U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 100U);
        append_u16_le(chunks, 0U);
        const auto res = kestrel::decode_wav_into(make_wav(chunks), dummy);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::TruncatedChunk,
                "truncated data chunk must fail decode_wav_into");
    }

    // 7. Non-finite Float32 sample (NaN and +Inf)
    for (const std::uint32_t bad_bits : {0x7FC00000U, 0x7F800000U}) {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 3U, 1U, 48000U, 32U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u32_le(chunks, bad_bits);
        std::vector<float> out(1U, 0.0F);
        const auto res = kestrel::decode_wav_into(make_wav(chunks), out);
        require(!res.ok() && !res.metadata.has_value() &&
                    res.error.code == kestrel::WavErrorCode::InvalidSampleData,
                "non-finite Float32 must fail decode_wav_into with InvalidSampleData");
    }

    // 8. Zero-frame WAV
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 44100U, 16U, 2U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 0U);
        const auto res = kestrel::decode_wav_into(make_wav(chunks), {});
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::TruncatedData,
                "zero-frame WAV must fail decode_wav_into with TruncatedData");
    }

    // 9 & 10. Output span shorter and larger than required
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 2U, 44100U, 16U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 8U); // 2 frames * 2 channels = 4 samples
        append_u32_le(chunks, 0U);
        append_u32_le(chunks, 0U);
        const auto wav = make_wav(chunks);

        std::vector<float> too_short(3U, 0.0F);
        const auto res_short = kestrel::decode_wav_into(wav, too_short);
        require(!res_short.ok() && !res_short.metadata.has_value() &&
                    res_short.error.code == kestrel::WavErrorCode::InvalidSampleData,
                "shorter output span must fail with InvalidSampleData");

        std::vector<float> too_long(5U, 0.0F);
        const auto res_long = kestrel::decode_wav_into(wav, too_long);
        require(!res_long.ok() && !res_long.metadata.has_value() &&
                    res_long.error.code == kestrel::WavErrorCode::InvalidSampleData,
                "larger output span must fail with InvalidSampleData");
    }

    // 11. Overflowing chunk size rejected safely by parser
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 44100U, 16U, 2U);
        append_tag(chunks, "JUNK");
        append_u32_le(chunks, 0xFFFFFFFFU);
        const auto res = kestrel::decode_wav_into(make_wav(chunks), dummy);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::TruncatedChunk,
                "overflowing chunk size must fail safely in decode_wav_into");
    }
}

void test_streaming_wav_compatibility() {
    auto verify_valid_parity = [](const std::vector<std::uint8_t>& wav,
                                  const std::size_t scratch_size,
                                  const char* label) {
        const auto ref_meta = kestrel::parse_wav_metadata(wav);
        require(ref_meta.ok(), label);
        const std::size_t sample_count =
            static_cast<std::size_t>(ref_meta.metadata->channel_count) *
            static_cast<std::size_t>(ref_meta.metadata->frame_count);
        std::vector<float> ref_samples(sample_count, 0.0F);
        const auto ref_dec = kestrel::decode_wav_into(wav, ref_samples);
        require(ref_dec.ok(), label);

        std::string raw(reinterpret_cast<const char*>(wav.data()), wav.size());
        std::istringstream iss(raw, std::ios::binary);
        std::vector<std::uint8_t> scratch(scratch_size, 0U);
        const auto st_meta = kestrel::parse_wav_metadata_stream(iss, wav.size(), scratch);
        require(st_meta.ok(), label);
        require(st_meta.metadata->sample_rate == ref_meta.metadata->sample_rate &&
                    st_meta.metadata->channel_count == ref_meta.metadata->channel_count &&
                    st_meta.metadata->bits_per_sample == ref_meta.metadata->bits_per_sample &&
                    st_meta.metadata->block_align == ref_meta.metadata->block_align &&
                    st_meta.metadata->format == ref_meta.metadata->format &&
                    st_meta.metadata->frame_count == ref_meta.metadata->frame_count &&
                    st_meta.metadata->data_offset == ref_meta.metadata->data_offset &&
                    st_meta.metadata->data_size == ref_meta.metadata->data_size,
                label);

        std::vector<float> st_samples(sample_count, 0.0F);
        const auto st_dec = kestrel::decode_wav_stream_into(iss, *st_meta.metadata, scratch, st_samples);
        require(st_dec.ok(), label);
        for (std::size_t i = 0U; i < sample_count; ++i) {
            require(std::bit_cast<std::uint32_t>(st_samples[i]) ==
                        std::bit_cast<std::uint32_t>(ref_samples[i]),
                    label);
        }
    };

    // 1. PCM16 stereo with odd JUNK chunk + pad
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "JUNK");
        append_u32_le(chunks, 3U);
        chunks.push_back(0x11U);
        chunks.push_back(0x22U);
        chunks.push_back(0x33U);
        chunks.push_back(0x00U);
        append_fmt_chunk(chunks, 1U, 2U, 48000U, 16U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 8U);
        append_u16_le(chunks, 16384U);
        append_u16_le(chunks, static_cast<std::uint16_t>(static_cast<std::int16_t>(-16384)));
        append_u16_le(chunks, static_cast<std::uint16_t>(static_cast<std::int16_t>(-32768)));
        append_u16_le(chunks, 0U);
        verify_valid_parity(make_wav(chunks), 24U, "stream PCM16 stereo + odd JUNK");
    }

    // 2. PCM24 mono
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 44100U, 24U, 3U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 6U);
        chunks.push_back(0x00U);
        chunks.push_back(0x00U);
        chunks.push_back(0x40U);
        chunks.push_back(0x00U);
        chunks.push_back(0x00U);
        chunks.push_back(0x80U);
        verify_valid_parity(make_wav(chunks), 16U, "stream PCM24 mono");
    }

    // 3. PCM32 stereo + data placed BEFORE fmt + extra LIST chunk
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "data");
        append_u32_le(chunks, 8U);
        append_u32_le(chunks, 0x40000000U);
        append_u32_le(chunks, 0xC0000000U);
        append_tag(chunks, "LIST");
        append_u32_le(chunks, 5U);
        chunks.insert(chunks.end(), {1U, 2U, 3U, 4U, 5U, 0U});
        append_fmt_chunk(chunks, 1U, 2U, 96000U, 32U, 8U);
        verify_valid_parity(make_wav(chunks), 16U, "stream PCM32 data-before-fmt");
    }

    // 4. Float32 stereo multi-chunk decode with small scratch (16 bytes -> 2 frames per chunk)
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 3U, 2U, 48000U, 32U, 8U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 100U * 8U);
        for (std::uint32_t i = 0U; i < 200U; ++i) {
            const float v = (static_cast<float>(i % 37U) - 18.0F) * 0.025F;
            append_u32_le(chunks, std::bit_cast<std::uint32_t>(v));
        }
        verify_valid_parity(make_wav(chunks), 16U, "stream Float32 multi-chunk");
    }

    // 5. fmt chunk exceeding scratch size (64-byte fmt chunk, 20-byte scratch)
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "fmt ");
        append_u32_le(chunks, 64U);
        append_u16_le(chunks, 1U);
        append_u16_le(chunks, 1U);
        append_u32_le(chunks, 48000U);
        append_u32_le(chunks, 96000U);
        append_u16_le(chunks, 2U);
        append_u16_le(chunks, 16U);
        for (std::size_t i = 16U; i < 64U; ++i) {
            chunks.push_back(static_cast<std::uint8_t>(i));
        }
        append_tag(chunks, "data");
        append_u32_le(chunks, 4U);
        append_u16_le(chunks, 16384U);
        append_u16_le(chunks, static_cast<std::uint16_t>(static_cast<std::int16_t>(-16384)));
        verify_valid_parity(make_wav(chunks), 20U, "stream fmt > scratch");
    }

    // 6. Error cases: truncated header, truncated chunk, truncated data, invalid block align, non-finite float32
    auto expect_stream_meta_err = [](const std::vector<std::uint8_t>& wav,
                                     const kestrel::WavErrorCode expected,
                                     const char* msg) {
        std::string raw(reinterpret_cast<const char*>(wav.data()), wav.size());
        std::istringstream iss(raw, std::ios::binary);
        std::array<std::uint8_t, 64> scratch{};
        const auto res = kestrel::parse_wav_metadata_stream(iss, wav.size(), scratch);
        require(!res.ok() && res.error.code == expected, msg);
    };
    expect_stream_meta_err({0x52U, 0x49U, 0x46U}, kestrel::WavErrorCode::TruncatedHeader, "stream truncated header");
    {
        std::vector<std::uint8_t> chunks;
        append_tag(chunks, "fmt ");
        append_u32_le(chunks, 16U);
        chunks.resize(chunks.size() + 8U, 0U); // truncated fmt
        expect_stream_meta_err(make_wav(chunks), kestrel::WavErrorCode::TruncatedChunk, "stream truncated chunk");
    }
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 2U, 48000U, 16U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 6U); // not multiple of 4
        chunks.resize(chunks.size() + 6U, 0U);
        expect_stream_meta_err(make_wav(chunks), kestrel::WavErrorCode::InvalidDataAlignment, "stream invalid alignment");
    }
    {
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 3U, 1U, 48000U, 32U, 4U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 8U);
        append_u32_le(chunks, std::bit_cast<std::uint32_t>(0.5F));
        append_u32_le(chunks, 0x7FC00000U); // NaN
        const auto wav = make_wav(chunks);
        std::string raw(reinterpret_cast<const char*>(wav.data()), wav.size());
        std::istringstream iss(raw, std::ios::binary);
        std::array<std::uint8_t, 64> scratch{};
        const auto meta = kestrel::parse_wav_metadata_stream(iss, wav.size(), scratch);
        require(meta.ok(), "nan meta ok");
        std::array<float, 2> out{};
        const auto dec = kestrel::decode_wav_stream_into(iss, *meta.metadata, scratch, out);
        require(!dec.ok() && dec.error.code == kestrel::WavErrorCode::InvalidSampleData,
                "stream non-finite float32 rejected");
    }
    {
        // Truncated sample data mid-stream (data chunk header says 8 bytes, stream truncated to 4 bytes of data)
        std::vector<std::uint8_t> chunks;
        append_fmt_chunk(chunks, 1U, 1U, 48000U, 16U, 2U);
        append_tag(chunks, "data");
        append_u32_le(chunks, 8U);
        append_u16_le(chunks, 100U);
        append_u16_le(chunks, 200U);
        const auto wav = make_wav(chunks);
        std::string raw(reinterpret_cast<const char*>(wav.data()), wav.size());
        std::istringstream iss_full(raw, std::ios::binary);
        // Valid metadata when file_size matches header, then truncate stream payload before decode
        std::vector<std::uint8_t> trunc_wav = wav;
        trunc_wav.pop_back();
        std::string raw_trunc(reinterpret_cast<const char*>(trunc_wav.data()), trunc_wav.size());
        std::istringstream iss_trunc(raw_trunc, std::ios::binary);
        std::array<std::uint8_t, 64> scratch{};
        kestrel::WavMetadata meta{};
        meta.sample_rate = 48000U;
        meta.channel_count = 1U;
        meta.bits_per_sample = 16U;
        meta.block_align = 2U;
        meta.format = kestrel::WavSampleFormat::Pcm16;
        meta.frame_count = 4U;
        meta.data_offset = 44U;
        meta.data_size = 8U;
        std::array<float, 4> out{};
        const auto dec = kestrel::decode_wav_stream_into(iss_trunc, meta, scratch, out);
        require(!dec.ok() && dec.error.code == kestrel::WavErrorCode::TruncatedData,
                "truncated sample data mid-stream must fail with TruncatedData");
    }
}

void test_streaming_decoder_metadata_validation() {
    // Build a valid 2-frame mono PCM16 WAV followed by a JUNK chunk containing NaN bit patterns.
    std::vector<std::uint8_t> chunks;
    append_fmt_chunk(chunks, 1U, 1U, 48000U, 16U, 2U);
    append_tag(chunks, "data");
    append_u32_le(chunks, 4U);
    append_u16_le(chunks, 16384U);
    append_u16_le(chunks, static_cast<std::uint16_t>(static_cast<std::int16_t>(-16384)));
    append_tag(chunks, "JUNK");
    append_u32_le(chunks, 8U);
    append_u32_le(chunks, 0x7FC00000U); // NaN if mistakenly read as Float32
    append_u32_le(chunks, 0x7FC00000U);
    const auto wav = make_wav(chunks);
    const std::string raw(reinterpret_cast<const char*>(wav.data()), wav.size());
    std::array<std::uint8_t, 64> scratch{};

    auto parse_valid_meta = [&]() {
        std::istringstream iss(raw, std::ios::binary);
        const auto res = kestrel::parse_wav_metadata_stream(iss, wav.size(), scratch);
        require(res.ok(), "valid meta");
        return *res.metadata;
    };

    const kestrel::WavMetadata base_meta = parse_valid_meta();

    // 1. data_size smaller than frame_count * block_align
    {
        kestrel::WavMetadata bad = base_meta;
        bad.data_size = 2U; // frame_count is 2, block_align is 2 -> 4 expected
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        require(!kestrel::decode_wav_stream_into(iss, bad, scratch, out).ok(),
                "data_size < frame_count * block_align must fail");
    }

    // 2. data_size larger than frame_count * block_align
    {
        kestrel::WavMetadata bad = base_meta;
        bad.data_size = 6U;
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        require(!kestrel::decode_wav_stream_into(iss, bad, scratch, out).ok(),
                "data_size > frame_count * block_align must fail");
    }

    // 3. Invalid block alignment
    {
        kestrel::WavMetadata bad = base_meta;
        bad.block_align = 4U;
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        require(!kestrel::decode_wav_stream_into(iss, bad, scratch, out).ok(),
                "invalid block_align must fail");
    }

    // 4. Invalid channel count
    {
        kestrel::WavMetadata bad = base_meta;
        bad.channel_count = 0U;
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        require(!kestrel::decode_wav_stream_into(iss, bad, scratch, out).ok(),
                "zero channel_count must fail");
    }
    {
        kestrel::WavMetadata bad = base_meta;
        bad.channel_count = 65U;
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        require(!kestrel::decode_wav_stream_into(iss, bad, scratch, out).ok(),
                "excessive channel_count must fail");
    }

    // 5. Invalid sample format enum
    {
        kestrel::WavMetadata bad = base_meta;
        bad.format = static_cast<kestrel::WavSampleFormat>(99);
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        const auto res = kestrel::decode_wav_stream_into(iss, bad, scratch, out);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::UnsupportedFormat,
                "unrecognized WavSampleFormat must fail");
    }

    // 6. Mismatched sample format and bit depth
    {
        kestrel::WavMetadata bad = base_meta;
        bad.format = kestrel::WavSampleFormat::Float32; // bits_per_sample is 16
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        require(!kestrel::decode_wav_stream_into(iss, bad, scratch, out).ok(),
                "mismatched format/bits_per_sample must fail");
    }

    // 7. Invalid or overflowing data offset / range
    {
        kestrel::WavMetadata bad = base_meta;
        bad.data_offset = std::numeric_limits<std::size_t>::max() - 1U;
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        require(!kestrel::decode_wav_stream_into(iss, bad, scratch, out).ok(),
                "overflowing data_offset + data_size must fail");
    }
    {
        kestrel::WavMetadata bad = base_meta;
        bad.data_offset = wav.size() - 2U; // data_end exceeds stream length
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        const auto res = kestrel::decode_wav_stream_into(iss, bad, scratch, out);
        require(!res.ok() && res.error.code == kestrel::WavErrorCode::TruncatedData,
                "data range past stream length must fail");
    }

    // 8. data chunk followed by JUNK/LIST chunk: decoder stops at data_offset + data_size
    {
        std::istringstream iss(raw, std::ios::binary);
        std::array<float, 2> out{};
        const auto res = kestrel::decode_wav_stream_into(iss, base_meta, scratch, out);
        require(res.ok(), "valid decode before JUNK chunk must succeed");
        require(static_cast<std::size_t>(iss.tellg()) == base_meta.data_offset + base_meta.data_size,
                "stream decoder must stop at exact end of declared data chunk");
    }
}

} // namespace

int main() {
    try {
        test_pcm16_stereo();
        test_pcm24_mono_with_odd_junk_chunk();
        test_pcm32_and_float32();
        test_extensible_float32();
        test_data_before_fmt_and_non_finite_float_rejection();
        test_malformed_and_truncated_files();
        test_decode_wav_into_valid_formats();
        test_decode_wav_into_invalid_inputs();
        test_streaming_wav_compatibility();
        test_streaming_decoder_metadata_validation();
        std::cout << "All WAV reader tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TEST FAILURE: " << error.what() << '\n';
        return 1;
    }
}

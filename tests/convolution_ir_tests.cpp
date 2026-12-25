#include "kestrel/convolution_ir.hpp"
#include "kestrel/resampler_table.hpp"
#include "kestrel/wav_reader.hpp"
#include "convolution_ir_internal.hpp"
#include "dsp_fft.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace kestrel;

void require(const bool cond, const char* const msg) {
    if (!cond) {
        throw std::runtime_error(msg);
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

void write_wav_file(
    const std::filesystem::path& path,
    const std::uint32_t sample_rate,
    const std::uint16_t channels,
    const WavSampleFormat format,
    const std::vector<float>& interleaved) {
    const std::uint16_t bits =
        (format == WavSampleFormat::Pcm16) ? 16U :
        (format == WavSampleFormat::Pcm24) ? 24U : 32U;
    const std::uint16_t block_align = static_cast<std::uint16_t>(channels * (bits / 8U));
    const std::uint32_t byte_rate = sample_rate * static_cast<std::uint32_t>(block_align);
    const std::uint32_t frames = static_cast<std::uint32_t>(interleaved.size() / channels);
    const std::uint32_t data_bytes = frames * static_cast<std::uint32_t>(block_align);

    std::vector<std::uint8_t> bytes;
    bytes.reserve(44U + data_bytes);
    bytes.insert(bytes.end(), {'R', 'I', 'F', 'F'});
    append_u32_le(bytes, 36U + data_bytes);
    bytes.insert(bytes.end(), {'W', 'A', 'V', 'E'});
    bytes.insert(bytes.end(), {'f', 'm', 't', ' '});
    append_u32_le(bytes, 16U);
    append_u16_le(bytes, (format == WavSampleFormat::Float32) ? 3U : 1U);
    append_u16_le(bytes, channels);
    append_u32_le(bytes, sample_rate);
    append_u32_le(bytes, byte_rate);
    append_u16_le(bytes, block_align);
    append_u16_le(bytes, bits);
    bytes.insert(bytes.end(), {'d', 'a', 't', 'a'});
    append_u32_le(bytes, data_bytes);

    for (const float s : interleaved) {
        const float clamped = std::clamp(s, -1.0F, 1.0F);
        if (format == WavSampleFormat::Float32) {
            append_u32_le(bytes, std::bit_cast<std::uint32_t>(s));
        } else if (format == WavSampleFormat::Pcm16) {
            const auto v = static_cast<std::int16_t>(std::llround(static_cast<double>(clamped) * 32767.0));
            append_u16_le(bytes, static_cast<std::uint16_t>(v));
        } else if (format == WavSampleFormat::Pcm24) {
            const auto v = static_cast<std::int32_t>(std::llround(static_cast<double>(clamped) * 8388607.0));
            const std::uint32_t uv = static_cast<std::uint32_t>(v);
            bytes.push_back(static_cast<std::uint8_t>(uv & 0xFFU));
            bytes.push_back(static_cast<std::uint8_t>((uv >> 8U) & 0xFFU));
            bytes.push_back(static_cast<std::uint8_t>((uv >> 16U) & 0xFFU));
        } else {
            const auto v = static_cast<std::int32_t>(std::llround(static_cast<double>(clamped) * 2147483647.0));
            append_u32_le(bytes, static_cast<std::uint32_t>(v));
        }
    }

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    require(ofs.good(), "failed to open temp WAV for writing");
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(ofs.good(), "failed to write temp WAV");
}

void test_api_validation() {
    ConvolutionIrRegistry reg;

    // Missing source
    require(prepare_impulse_response(ConvolutionIrSource{}, reg).error == ConvolutionErrorCode::InvalidConfig,
            "missing source must fail");

    // Both sources
    {
        ConvolutionIrSource s;
        s.file_path = "dummy.wav";
        s.interleaved_samples = {1.0F};
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;
        require(prepare_impulse_response(s, reg).error == ConvolutionErrorCode::InvalidConfig,
                "both sources must fail");
    }

    // Invalid layout enum
    {
        ConvolutionIrSource s;
        s.interleaved_samples = {1.0F};
        s.channel_count = 1U;
        s.layout = static_cast<IrChannelLayout>(99);
        require(prepare_impulse_response(s, reg).error == ConvolutionErrorCode::InvalidChannelLayout,
                "invalid layout enum must fail");
    }

    // Invalid channel count / layout mismatch
    {
        ConvolutionIrSource s;
        s.interleaved_samples = {1.0F, 0.0F, 0.0F};
        s.channel_count = 3U;
        s.layout = IrChannelLayout::Stereo;
        require(prepare_impulse_response(s, reg).error == ConvolutionErrorCode::InvalidChannelLayout,
                "channel_count=3 must fail");
    }

    // Non-divisible inline samples
    {
        ConvolutionIrSource s;
        s.interleaved_samples = {1.0F, 0.0F, 0.5F};
        s.channel_count = 2U;
        s.layout = IrChannelLayout::Stereo;
        require(prepare_impulse_response(s, reg).error == ConvolutionErrorCode::InvalidConfig,
                "non-divisible inline samples must fail");
    }

    // Invalid sample rates
    for (const std::uint32_t bad_rate : {0U, 7999U, 192001U}) {
        ConvolutionIrSource s;
        s.interleaved_samples = {1.0F};
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;
        s.sample_rate = bad_rate;
        require(prepare_impulse_response(s, reg).error == ConvolutionErrorCode::InvalidSampleRate,
                "out-of-range sample_rate must fail");
    }

    // Invalid max_allowed_peak
    for (const float bad_peak : {0.0F, -0.5F, 1.01F, std::numeric_limits<float>::quiet_NaN()}) {
        ConvolutionIrSource s;
        s.interleaved_samples = {0.5F};
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;
        s.max_allowed_peak = bad_peak;
        require(prepare_impulse_response(s, reg).error == ConvolutionErrorCode::InvalidConfig,
                "invalid max_allowed_peak must fail");
    }

    // Non-finite inline sample
    {
        ConvolutionIrSource s;
        s.interleaved_samples = {std::numeric_limits<float>::infinity()};
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;
        require(prepare_impulse_response(s, reg).error == ConvolutionErrorCode::NonFiniteSamples,
                "non-finite sample must fail");
    }

    // Peak threshold rejection
    {
        ConvolutionIrSource s;
        s.interleaved_samples = {0.8F};
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;
        s.max_allowed_peak = 0.5F;
        require(prepare_impulse_response(s, reg).error == ConvolutionErrorCode::PeakThresholdExceeded,
                "sample > max_allowed_peak must fail");
    }
}

void test_duration_and_checked_arithmetic() {
    std::size_t dst = 0U;
    require(detail::compute_resampled_frame_count(240000U, 48000U, dst) && dst == 240000U, "48k boundary");
    require(detail::compute_resampled_frame_count(960000U, 192000U, dst) && dst == 240000U, "192k boundary");
    require(detail::compute_resampled_frame_count(220500U, 44100U, dst) && dst == 240000U, "44.1k boundary");
    require(detail::compute_resampled_frame_count(441000U, 88200U, dst) && dst == 240000U, "88.2k boundary");
    require(detail::compute_resampled_frame_count(480000U, 96000U, dst) && dst == 240000U, "96k boundary");
    require(detail::compute_resampled_frame_count(55125U, 11025U, dst) && dst == 240000U, "11.025k boundary");
    require(detail::compute_resampled_frame_count(239995U, 47999U, dst) && dst == 240000U, "47999 Hz boundary");
    require(detail::compute_resampled_frame_count(40000U, 8000U, dst) && dst == 240000U, "8k boundary");

    // Over 5.0s rejection
    require(!detail::compute_resampled_frame_count(240001U, 48000U, dst), "48k+1 must fail");
    require(!detail::compute_resampled_frame_count(960001U, 192000U, dst), "192k+1 must fail");
    require(!detail::compute_resampled_frame_count(220501U, 44100U, dst), "44.1k+1 must fail");
    require(!detail::compute_resampled_frame_count(std::numeric_limits<std::uint64_t>::max(), 48000U, dst), "overflow must fail");

    std::size_t out = 0U;
    require(!detail::checked_mul_size(std::numeric_limits<std::size_t>::max(), 2U, out), "checked_mul overflow");
    require(!detail::checked_add_size(std::numeric_limits<std::size_t>::max(), 1U, out), "checked_add overflow");

    // Verify 5.0s Mono prepares cleanly and 240,001 fails
    ConvolutionIrRegistry reg;
    {
        ConvolutionIrSource s;
        s.interleaved_samples.assign(240000U, 0.01F);
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;
        const auto res = prepare_impulse_response(s, reg);
        require(res.ok() && res.ir->metadata.ir_frames == 240000U && res.ir->metadata.partition_count == 469U,
                "5.0s Mono must succeed with 469 partitions");
    }
    {
        ConvolutionIrSource s;
        s.interleaved_samples.assign(240001U, 0.01F);
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;
        require(prepare_impulse_response(s, reg).error == ConvolutionErrorCode::IrDurationExceeded,
                "240001 frames must reject before large alloc");
    }
}

void test_wav_handling_and_toctou() {
    const auto tmp_dir = std::filesystem::temp_directory_path() / "kse_dsp007b_wav_tests";
    std::filesystem::create_directories(tmp_dir);
    ConvolutionIrRegistry reg;

    // PCM16, PCM24, PCM32, Float32 + Mono/Stereo/TrueStereo4
    for (const WavSampleFormat fmt : {WavSampleFormat::Pcm16, WavSampleFormat::Pcm24, WavSampleFormat::Pcm32, WavSampleFormat::Float32}) {
        const auto p = tmp_dir / "test_stereo.wav";
        write_wav_file(p, 48000U, 2U, fmt, {0.5F, -0.5F, 0.25F, -0.25F});
        ConvolutionIrSource s;
        s.file_path = p;
        s.layout = IrChannelLayout::Stereo;
        const auto res = prepare_impulse_response(s, reg);
        require(res.ok() && res.ir->metadata.ir_frames == 2U, "WAV format decode failed");
    }

    // 4ch TrueStereo4 Float32 + non-48kHz file with default source.sample_rate=48000 must resample
    {
        const auto p = tmp_dir / "ts4_44100.wav";
        write_wav_file(p, 44100U, 4U, WavSampleFormat::Float32, {0.2F, 0.1F, 0.05F, 0.3F, 0.0F, 0.0F, 0.0F, 0.0F});
        ConvolutionIrSource s;
        s.file_path = p;
        s.layout = IrChannelLayout::TrueStereo4;
        const auto res = prepare_impulse_response(s, reg);
        require(res.ok() && res.ir->metadata.path_count == 4U && res.ir->metadata.ir_frames == 3U,
                "44.1kHz TrueStereo4 WAV must resample cleanly when source.sample_rate is default");
    }

    // TOCTOU Pass 1 vs Pass 2 metadata mismatch via deterministic hook
    {
        const auto p = tmp_dir / "toctou.wav";
        write_wav_file(p, 48000U, 1U, WavSampleFormat::Float32, {0.5F, 0.25F});
        detail::ConvolutionIrTestHooks hooks;
        hooks.read_metadata = [](const std::filesystem::path& path, const std::size_t cap) {
            require(cap == kMaxIrWavFileBytes, "Pass 1 must pass kMaxIrWavFileBytes");
            return read_wav_metadata_file(path, cap);
        };
        hooks.decode_wav = [](const std::filesystem::path& path, const std::size_t cap) {
            require(cap == kMaxIrWavFileBytes, "Pass 2 must pass kMaxIrWavFileBytes");
            auto res = decode_wav_file(path, cap);
            if (res.ok()) {
                res.metadata->sample_rate = 44100U; // Simulate file change between passes
            }
            return res;
        };
        ConvolutionIrSource s;
        s.file_path = p;
        s.layout = IrChannelLayout::Mono;
        const auto res = detail::prepare_impulse_response_with_hooks(s, reg, &hooks);
        require(res.error == ConvolutionErrorCode::InvalidWav && reg.reserved_bytes() == 0U,
                "TOCTOU mismatch must reject with InvalidWav and 0 reserved bytes");
    }

    // Oversized WAV (> kMaxIrWavFileBytes) rejected before decode
    {
        detail::ConvolutionIrTestHooks hooks;
        bool decode_called = false;
        hooks.read_metadata = [](const std::filesystem::path&, const std::size_t cap) {
            WavMetadataResult r;
            r.error = WavError{WavErrorCode::FileTooLarge, "exceeds 16 MiB"};
            require(cap == kMaxIrWavFileBytes, "cap must be 16 MiB");
            return r;
        };
        hooks.decode_wav = [&decode_called](const std::filesystem::path&, const std::size_t) {
            decode_called = true;
            return WavDecodeResult{};
        };
        ConvolutionIrSource s;
        s.file_path = tmp_dir / "oversized.wav";
        s.layout = IrChannelLayout::Mono;
        const auto res = detail::prepare_impulse_response_with_hooks(s, reg, &hooks);
        require(res.error == ConvolutionErrorCode::MemoryBudgetExceeded && !decode_called,
                "oversized WAV must fail before decode");
    }

    std::filesystem::remove_all(tmp_dir);
}

std::vector<float> reference_sinc32_resample(
    const std::vector<float>& src,
    const std::uint32_t src_rate,
    const std::size_t dst_frames,
    const ResamplerTable& table,
    const bool reverse_taps = false,
    const bool skip_rollover = false,
    const bool zero_edges = false) {
    std::vector<float> out(dst_frames, 0.0F);
    const double inc = static_cast<double>(src_rate) / 48000.0;
    const std::size_t band = ResamplerTable::select_band(inc);
    const std::size_t max_idx = src.size() - 1U;
    for (std::size_t f = 0U; f < dst_frames; ++f) {
        const double pos = static_cast<double>(f) * inc;
        const double fl = std::floor(pos);
        const std::size_t raw_i1 = (fl >= 0.0) ? static_cast<std::size_t>(fl) : 0U;
        const std::size_t base_i1 = std::min(raw_i1, max_idx);
        const double frac = (raw_i1 <= max_idx) ? std::clamp(pos - fl, 0.0, 1.0) : 0.0;
        std::size_t phase = static_cast<std::size_t>(std::llround(frac * 256.0));
        std::size_t eff_i1 = base_i1;
        if (!skip_rollover && phase >= 256U) {
            phase = 0U;
            eff_i1 = (base_i1 < max_idx) ? (base_i1 + 1U) : max_idx;
        } else if (skip_rollover && phase >= 256U) {
            phase = 255U;
        }
        const auto coeffs = table.phase_coeffs(band, phase);
        double acc = 0.0;
        for (std::size_t k = 0U; k < kSincTaps; ++k) {
            const std::ptrdiff_t rel = reverse_taps ? (15 - static_cast<std::ptrdiff_t>(k))
                                                    : (static_cast<std::ptrdiff_t>(k) - 15);
            const std::ptrdiff_t raw_tap = static_cast<std::ptrdiff_t>(eff_i1) + rel;
            float s = 0.0F;
            if (raw_tap < 0 || raw_tap > static_cast<std::ptrdiff_t>(max_idx)) {
                s = zero_edges ? 0.0F : src[(raw_tap < 0) ? 0U : max_idx];
            } else {
                s = src[static_cast<std::size_t>(raw_tap)];
            }
            acc += static_cast<double>(s) * static_cast<double>(coeffs[k]);
        }
        out[f] = static_cast<float>(acc);
    }
    return out;
}

void verify_resampled_ir_against_reference(
    ConvolutionIrRegistry& reg,
    const ResamplerTable& ref_table,
    const std::uint32_t rate,
    const IrChannelLayout layout,
    const std::size_t src_frames) {
    const std::uint16_t ch_count =
        (layout == IrChannelLayout::Mono) ? 1U : (layout == IrChannelLayout::Stereo) ? 2U : 4U;

    ConvolutionIrSource s;
    s.sample_rate = rate;
    s.channel_count = ch_count;
    s.layout = layout;
    s.interleaved_samples.resize(src_frames * ch_count, 0.0F);

    std::vector<std::vector<float>> src_planar(ch_count, std::vector<float>(src_frames, 0.0F));
    for (std::size_t i = 0U; i < src_frames; ++i) {
        const double t = static_cast<double>(i);
        for (std::uint16_t ch = 0U; ch < ch_count; ++ch) {
            // Asymmetric signal with non-zero edge values to expose tap order, phase rollover, and edge clamping.
            const float val = static_cast<float>(
                0.35 * std::cos(0.17 * t + 0.4 * static_cast<double>(ch)) +
                0.20 * std::sin(0.53 * t - 0.25 * static_cast<double>(ch)) +
                ((i == 0U) ? 0.25 : (i == src_frames - 1U) ? -0.20 : 0.0));
            src_planar[ch][i] = val;
            s.interleaved_samples[i * ch_count + ch] = val;
        }
    }

    const auto res = prepare_impulse_response(s, reg);
    std::size_t expected_dst = 0U;
    require(detail::compute_resampled_frame_count(src_frames, rate, expected_dst), "expected_dst");
    require(res.ok() && res.ir->metadata.ir_frames == expected_dst, "resampled frame count mismatch");

    // Verify expected cutoff band selection
    const double inc = static_cast<double>(rate) / 48000.0;
    const std::size_t expected_band =
        (inc <= 1.0) ? 0U : (inc <= 1.5) ? 1U : (inc <= 2.0) ? 2U : (inc <= 3.0) ? 3U : 4U;
    require(ResamplerTable::select_band(inc) == expected_band, "unexpected cutoff band");

    const std::size_t part_count = res.ir->metadata.partition_count;
    std::array<float, kConvolutionFftSize> time_buf{};
    std::array<float, detail::kComplexFftSize> wr{}, wi{};
    std::array<float, kConvolutionComplexBins> sr{}, si{};

    for (std::uint16_t ch = 0U; ch < ch_count; ++ch) {
        const std::vector<float> ref_pcm = reference_sinc32_resample(src_planar[ch], rate, expected_dst, ref_table);
        for (std::size_t p = 0U; p < part_count; ++p) {
            time_buf.fill(0.0F);
            const std::size_t start = p * kConvolutionPartitionSize;
            const std::size_t n = std::min(kConvolutionPartitionSize, expected_dst - start);
            for (std::size_t i = 0U; i < n; ++i) {
                time_buf[i] = ref_pcm[start + i];
            }
            detail::RealFft::forward(res.ir->twiddles, time_buf, sr, si, wr, wi);
            for (std::size_t b = 0U; b < kConvolutionComplexBins; ++b) {
                const std::size_t idx = detail::ir_spectrum_index(ch, p, b, part_count);
                require(std::bit_cast<std::uint32_t>(res.ir->spectra_re[idx]) == std::bit_cast<std::uint32_t>(sr[b]) &&
                        std::bit_cast<std::uint32_t>(res.ir->spectra_im[idx]) == std::bit_cast<std::uint32_t>(si[b]),
                        "resampled spectrum mismatch vs independent WindowedSinc32 reference");
            }

            // Also recover PCM via RealFft::inverse and check < 1e-6F against ref_pcm
            std::array<float, kConvolutionFftSize> inv_pcm{};
            std::array<float, kConvolutionComplexBins> act_re{}, act_im{};
            for (std::size_t b = 0U; b < kConvolutionComplexBins; ++b) {
                const std::size_t idx = detail::ir_spectrum_index(ch, p, b, part_count);
                act_re[b] = res.ir->spectra_re[idx];
                act_im[b] = res.ir->spectra_im[idx];
            }
            detail::RealFft::inverse(res.ir->twiddles, act_re, act_im, inv_pcm, wr, wi);
            for (std::size_t i = 0U; i < n; ++i) {
                require(std::fabs(inv_pcm[i] - ref_pcm[start + i]) < 1.0e-6F,
                        "recovered resampled PCM differs from independent reference");
            }
        }
    }
}

void test_resampling_and_spectra() {
    ConvolutionIrRegistry reg;
    const auto ref_table = ResamplerTable::create();
    require(ref_table != nullptr, "failed to create reference ResamplerTable");

    // Verify mutation sensitivity: reversing taps, skipping rollover, or zero-padding edges must diverge significantly.
    {
        std::vector<float> asym_src(64U, 0.0F);
        for (std::size_t i = 0U; i < asym_src.size(); ++i) {
            asym_src[i] = 0.4F * std::cos(0.31F * static_cast<float>(i)) + ((i == 0U) ? 0.35F : 0.0F);
        }
        std::size_t dst_44k = 0U;
        require(detail::compute_resampled_frame_count(64U, 44100U, dst_44k), "dst_44k");
        const auto good = reference_sinc32_resample(asym_src, 44100U, dst_44k, *ref_table, false, false, false);
        const auto bad_tap = reference_sinc32_resample(asym_src, 44100U, dst_44k, *ref_table, true, false, false);
        const auto bad_edge = reference_sinc32_resample(asym_src, 44100U, dst_44k, *ref_table, false, false, true);
        float max_diff_tap = 0.0F;
        float max_diff_edge = 0.0F;
        for (std::size_t i = 0U; i < dst_44k; ++i) {
            max_diff_tap = std::max(max_diff_tap, std::fabs(good[i] - bad_tap[i]));
            max_diff_edge = std::max(max_diff_edge, std::fabs(good[i] - bad_edge[i]));
        }
        require(max_diff_tap > 1.0e-2F && max_diff_edge > 1.0e-2F,
                "reference fixture must be sensitive to tap order and edge clamping");

        std::size_t dst_47999 = 0U;
        require(detail::compute_resampled_frame_count(256U, 47999U, dst_47999), "dst_47999");
        std::vector<float> ramp_src(256U, 0.0F);
        for (std::size_t i = 0U; i < ramp_src.size(); ++i) {
            ramp_src[i] = static_cast<float>(i) / 256.0F;
        }
        const auto good_r = reference_sinc32_resample(ramp_src, 47999U, dst_47999, *ref_table, false, false, false);
        const auto bad_roll = reference_sinc32_resample(ramp_src, 47999U, dst_47999, *ref_table, false, true, false);
        float max_diff_roll = 0.0F;
        for (std::size_t i = 0U; i < dst_47999; ++i) {
            max_diff_roll = std::max(max_diff_roll, std::fabs(good_r[i] - bad_roll[i]));
        }
        require(max_diff_roll > 1.0e-5F, "47999 Hz ramp must expose phase rollover");
    }

    // All representative rates across Mono, Stereo, and TrueStereo4 + allow_resample == false
    for (const std::uint32_t rate : {8000U, 11025U, 44100U, 47999U, 88200U, 96000U, 192000U}) {
        ConvolutionIrSource reject_src;
        reject_src.interleaved_samples.assign(64U, 0.1F);
        reject_src.sample_rate = rate;
        reject_src.channel_count = 1U;
        reject_src.layout = IrChannelLayout::Mono;
        reject_src.allow_resample = false;
        require(prepare_impulse_response(reject_src, reg).error == ConvolutionErrorCode::InvalidSampleRate,
                "allow_resample=false must reject non-48kHz");

        verify_resampled_ir_against_reference(reg, *ref_table, rate, IrChannelLayout::Mono, 64U);
        verify_resampled_ir_against_reference(reg, *ref_table, rate, IrChannelLayout::Stereo, 128U);
    }
    verify_resampled_ir_against_reference(reg, *ref_table, 44100U, IrChannelLayout::TrueStereo4, 96U);
    verify_resampled_ir_against_reference(reg, *ref_table, 96000U, IrChannelLayout::TrueStereo4, 128U);
    verify_resampled_ir_against_reference(reg, *ref_table, 47999U, IrChannelLayout::Mono, 256U);

    // Partition counts at 1, 511, 512, 513 frames + independent RealFft::forward reference check
    for (const std::size_t frames : {std::size_t{1U}, std::size_t{511U}, std::size_t{512U}, std::size_t{513U}}) {
        ConvolutionIrSource s;
        s.interleaved_samples.resize(frames, 0.0F);
        for (std::size_t i = 0U; i < frames; ++i) {
            s.interleaved_samples[i] = 0.3F * std::cos(0.05F * static_cast<float>(i));
        }
        s.sample_rate = 48000U;
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;

        const auto res1 = prepare_impulse_response(s, reg);
        const auto res2 = prepare_impulse_response(s, reg);
        require(res1.ok() && res2.ok(), "prep failed");
        const std::size_t expected_parts = (frames + 511U) / 512U;
        require(res1.ir->metadata.partition_count == expected_parts, "partition_count mismatch");
        require(res1.ir->spectra_re.size() == expected_parts * 513U, "spectra_re size mismatch");

        // Independent DSP-007a reference
        std::array<float, kConvolutionFftSize> time_buf{};
        std::array<float, detail::kComplexFftSize> wr{}, wi{};
        std::array<float, kConvolutionComplexBins> sr{}, si{};
        for (std::size_t p = 0U; p < expected_parts; ++p) {
            time_buf.fill(0.0F);
            const std::size_t start = p * 512U;
            const std::size_t n = std::min<std::size_t>(512U, frames - start);
            for (std::size_t i = 0U; i < n; ++i) {
                time_buf[i] = s.interleaved_samples[start + i];
            }
            detail::RealFft::forward(res1.ir->twiddles, time_buf, sr, si, wr, wi);
            for (std::size_t b = 0U; b < kConvolutionComplexBins; ++b) {
                const std::size_t idx = detail::ir_spectrum_index(0U, p, b, expected_parts);
                require(std::bit_cast<std::uint32_t>(res1.ir->spectra_re[idx]) == std::bit_cast<std::uint32_t>(sr[b]) &&
                        std::bit_cast<std::uint32_t>(res1.ir->spectra_im[idx]) == std::bit_cast<std::uint32_t>(si[b]),
                        "spectrum mismatch vs DSP-007a reference");
                require(std::bit_cast<std::uint32_t>(res1.ir->spectra_re[idx]) == std::bit_cast<std::uint32_t>(res2.ir->spectra_re[idx]),
                        "repeat preparation not deterministic");
            }
        }
    }
}

void test_registry_lifetime_failures_and_concurrency() {
    // Capacity clamp
    {
        ConvolutionIrRegistry big(kMaxConvolutionIrBytes * 4U);
        require(big.capacity_bytes() == kMaxConvolutionIrBytes, "capacity must clamp to 32 MiB");
    }

    // Moved-from registry fails safely
    {
        ConvolutionIrRegistry a;
        ConvolutionIrRegistry b = std::move(a);
        ConvolutionIrSource s;
        s.interleaved_samples = {1.0F};
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;
        require(prepare_impulse_response(s, a).error == ConvolutionErrorCode::InvalidConfig,
                "moved-from registry must fail safely");
    }

    // Shared handles + root destruction + exact byte release
    {
        std::shared_ptr<const PreparedImpulseResponse> handle;
        auto root = std::make_unique<ConvolutionIrRegistry>();
        ConvolutionIrRegistry alias = *root;

        ConvolutionIrSource s;
        s.interleaved_samples.assign(240000U * 4U, 0.01F); // 5.0s TrueStereo4 = 7,704,256 B
        s.channel_count = 4U;
        s.layout = IrChannelLayout::TrueStereo4;

        {
            const auto res = prepare_impulse_response(s, alias);
            require(res.ok(), "5.0s TrueStereo4 prep failed");
            handle = res.ir;
        }
        require(root->reserved_bytes() == 7704256U && alias.reserved_bytes() == 7704256U,
                "copied handles must share reserved_bytes == 7,704,256 B");
        auto copy_handle = handle;
        require(root->reserved_bytes() == 7704256U, "shared_ptr copy must not double-count");

        // 4 * 7,704,256 = 30,817,024 <= 32 MiB; 5th exceeds 32 MiB
        std::vector<std::shared_ptr<const PreparedImpulseResponse>> keep;
        for (int i = 0; i < 3; ++i) {
            const auto r = prepare_impulse_response(s, (i % 2 == 0) ? *root : alias);
            require(r.ok(), "IR within 32 MiB budget failed");
            keep.push_back(r.ir);
        }
        require(prepare_impulse_response(s, alias).error == ConvolutionErrorCode::MemoryBudgetExceeded,
                "5th 5s TrueStereo4 IR must exceed 32 MiB");

        // Destroy root registry while handles remain alive
        root.reset();
        require(alias.reserved_bytes() == 4U * 7704256U, "reserved bytes must persist");
        keep.clear();
        require(alias.reserved_bytes() == 7704256U, "3 releases must leave 1 IR reserved");
        copy_handle.reset();
        require(alias.reserved_bytes() == 7704256U, "non-final shared_ptr reset must not release");
        handle.reset();
        require(alias.reserved_bytes() == 0U, "final handle destruction must release to 0");
    }

    // Failure injection: candidate alloc, spectrum alloc, FFT prep, shared_ptr control block
    {
        ConvolutionIrRegistry reg;
        ConvolutionIrSource s;
        s.interleaved_samples.assign(512U, 0.1F);
        s.channel_count = 1U;
        s.layout = IrChannelLayout::Mono;

        for (int mode = 0; mode < 4; ++mode) {
            detail::ConvolutionIrTestHooks hooks;
            hooks.fail_candidate_alloc = (mode == 0);
            hooks.fail_spectrum_alloc = (mode == 1);
            hooks.fail_fft_prep = (mode == 2);
            hooks.fail_shared_ptr_control_block = (mode == 3);
            const auto res = detail::prepare_impulse_response_with_hooks(s, reg, &hooks);
            require(!res.ok() && reg.reserved_bytes() == 0U,
                    "failure path must rollback reservation cleanly to 0");
        }
    }

    // Concurrency: two threads sharing a registry serialize via prep_mutex
    {
        ConvolutionIrRegistry reg;
        std::atomic<int> active_preps{0};
        std::atomic<int> max_concurrent{0};

        auto worker = [&]() {
            ConvolutionIrSource s;
            s.interleaved_samples.assign(1024U, 0.1F);
            s.channel_count = 1U;
            s.layout = IrChannelLayout::Mono;
            detail::ConvolutionIrTestHooks hooks;
            hooks.on_prep_lock_acquired = [&]() {
                const int cur = active_preps.fetch_add(1, std::memory_order_acq_rel) + 1;
                int prev = max_concurrent.load(std::memory_order_relaxed);
                while (cur > prev && !max_concurrent.compare_exchange_weak(prev, cur)) {}
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                active_preps.fetch_sub(1, std::memory_order_release);
            };
            const auto res = detail::prepare_impulse_response_with_hooks(s, reg, &hooks);
            require(res.ok(), "concurrent prep failed");
        };

        std::thread t1(worker);
        std::thread t2(worker);
        t1.join();
        t2.join();
        require(max_concurrent.load() == 1, "prep_mutex must serialize concurrent preparations to 1");
        require(reg.reserved_bytes() == 0U, "temporary IRs released after worker exit");
    }
}

} // namespace

int main() {
    try {
        test_api_validation();
        test_duration_and_checked_arithmetic();
        test_wav_handling_and_toctou();
        test_resampling_and_spectra();
        test_registry_lifetime_failures_and_concurrency();
        std::cout << "[PASS] kestrel_convolution_ir_tests: all DSP-007b validation, WAV, resampling, spectrum, registry, rollback, and concurrency tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[FAIL] kestrel_convolution_ir_tests: " << ex.what() << "\n";
        return 1;
    }
}

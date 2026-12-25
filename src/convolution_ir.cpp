#include "convolution_ir_internal.hpp"
#include "kestrel/resampler_table.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <limits>
#include <mutex>
#include <new>
#include <utility>

namespace kestrel {

struct ConvolutionIrRegistry::RegistryState final {
    std::mutex prep_mutex;
    std::mutex budget_mutex;
    std::size_t capacity_bytes{0U};
    std::atomic<std::size_t> reserved_bytes{0U};

    explicit RegistryState(const std::size_t cap) noexcept
        : capacity_bytes(std::min(cap, kMaxConvolutionIrBytes)) {}
};

namespace {

[[nodiscard]] PrepareIrResult make_ir_error(
    const ConvolutionErrorCode code,
    std::string message) {
    return PrepareIrResult{nullptr, code, std::move(message)};
}

[[nodiscard]] ConvolutionErrorCode map_wav_error(const WavErrorCode code) noexcept {
    switch (code) {
    case WavErrorCode::None:
        return ConvolutionErrorCode::None;
    case WavErrorCode::IoError:
        return ConvolutionErrorCode::IoError;
    case WavErrorCode::FileTooLarge:
        return ConvolutionErrorCode::MemoryBudgetExceeded;
    case WavErrorCode::UnsupportedFormat:
    case WavErrorCode::UnsupportedEndianness:
        return ConvolutionErrorCode::UnsupportedFormat;
    case WavErrorCode::InvalidSampleData:
        return ConvolutionErrorCode::NonFiniteSamples;
    case WavErrorCode::TruncatedHeader:
    case WavErrorCode::InvalidHeader:
    case WavErrorCode::TruncatedChunk:
    case WavErrorCode::InvalidChunkSize:
    case WavErrorCode::MissingFmtChunk:
    case WavErrorCode::InvalidFmtChunk:
    case WavErrorCode::MissingDataChunk:
    case WavErrorCode::TruncatedData:
    case WavErrorCode::InvalidDataAlignment:
        return ConvolutionErrorCode::InvalidWav;
    }
    return ConvolutionErrorCode::InvalidWav;
}

[[nodiscard]] bool is_valid_layout(const IrChannelLayout layout) noexcept {
    return layout == IrChannelLayout::Mono ||
           layout == IrChannelLayout::Stereo ||
           layout == IrChannelLayout::TrueStereo4;
}

[[nodiscard]] std::uint16_t expected_channels_for_layout(const IrChannelLayout layout) noexcept {
    switch (layout) {
    case IrChannelLayout::Mono:
        return 1U;
    case IrChannelLayout::Stereo:
        return 2U;
    case IrChannelLayout::TrueStereo4:
        return 4U;
    }
    return 0U;
}

void release_reserved_bytes(
    ConvolutionIrRegistry::RegistryState& state,
    const std::size_t bytes) noexcept {
    if (bytes == 0U) {
        return;
    }
    std::lock_guard<std::mutex> lock(state.budget_mutex);
    const std::size_t cur = state.reserved_bytes.load(std::memory_order_relaxed);
    assert(cur >= bytes);
    const std::size_t next = (cur >= bytes) ? (cur - bytes) : 0U;
    state.reserved_bytes.store(next, std::memory_order_release);
}

class ReservationToken final {
public:
    ReservationToken() noexcept = default;
    ReservationToken(
        std::shared_ptr<ConvolutionIrRegistry::RegistryState> state,
        const std::size_t bytes) noexcept
        : state_(std::move(state)), bytes_(bytes) {}

    ReservationToken(const ReservationToken&) = delete;
    ReservationToken& operator=(const ReservationToken&) = delete;

    ReservationToken(ReservationToken&& other) noexcept
        : state_(std::move(other.state_)), bytes_(std::exchange(other.bytes_, 0U)) {}

    ReservationToken& operator=(ReservationToken&& other) noexcept {
        if (this != &other) {
            release();
            state_ = std::move(other.state_);
            bytes_ = std::exchange(other.bytes_, 0U);
        }
        return *this;
    }

    ~ReservationToken() noexcept {
        release();
    }

    void release() noexcept {
        if (state_ && bytes_ > 0U) {
            release_reserved_bytes(*state_, bytes_);
            bytes_ = 0U;
        }
        state_.reset();
    }

    [[nodiscard]] std::shared_ptr<ConvolutionIrRegistry::RegistryState> release_state() noexcept {
        return std::move(state_);
    }

    [[nodiscard]] std::size_t release_bytes() noexcept {
        return std::exchange(bytes_, 0U);
    }

private:
    std::shared_ptr<ConvolutionIrRegistry::RegistryState> state_;
    std::size_t bytes_{0U};
};

struct IrDeleter final {
    std::shared_ptr<ConvolutionIrRegistry::RegistryState> state;
    std::size_t bytes{0U};

    void operator()(const PreparedImpulseResponse* const ptr) noexcept {
        delete ptr;
        if (state && bytes > 0U) {
            release_reserved_bytes(*state, bytes);
            bytes = 0U;
        }
    }
};

[[nodiscard]] bool try_reserve_bytes(
    const std::shared_ptr<ConvolutionIrRegistry::RegistryState>& state,
    const std::size_t bytes,
    ReservationToken& out_token) noexcept {
    if (!state || bytes == 0U) {
        return false;
    }
    std::lock_guard<std::mutex> lock(state->budget_mutex);
    const std::size_t cur = state->reserved_bytes.load(std::memory_order_relaxed);
    std::size_t next = 0U;
    if (!detail::checked_add_size(cur, bytes, next) || next > state->capacity_bytes) {
        return false;
    }
    state->reserved_bytes.store(next, std::memory_order_release);
    out_token = ReservationToken(state, bytes);
    return true;
}

[[nodiscard]] ConvolutionErrorCode validate_channel_samples(
    const std::span<const float> samples,
    const float max_allowed_peak) noexcept {
    for (const float s : samples) {
        if (!std::isfinite(s)) {
            return ConvolutionErrorCode::NonFiniteSamples;
        }
        if (std::fabs(s) > max_allowed_peak) {
            return ConvolutionErrorCode::PeakThresholdExceeded;
        }
    }
    return ConvolutionErrorCode::None;
}

[[nodiscard]] ConvolutionErrorCode resample_ir_channel(
    const std::span<const float> src,
    const std::uint32_t src_rate,
    const std::size_t dst_frames,
    const float max_allowed_peak,
    const ResamplerTable& table,
    std::vector<float>& dst) {
    dst.assign(dst_frames, 0.0F);
    const std::size_t src_frames = src.size();
    const double phase_increment =
        static_cast<double>(src_rate) / static_cast<double>(kConvolutionSampleRate);
    const std::size_t band = ResamplerTable::select_band(phase_increment);

    for (std::size_t out_f = 0U; out_f < dst_frames; ++out_f) {
        const double pos = static_cast<double>(out_f) * phase_increment;
        const std::size_t max_idx = src_frames - 1U;
        const double floor_pos = std::floor(pos);
        const std::size_t raw_i1 = (floor_pos >= 0.0) ? static_cast<std::size_t>(floor_pos) : 0U;
        const std::size_t base_i1 = std::min(raw_i1, max_idx);
        const double frac = (raw_i1 <= max_idx)
                                ? std::clamp(pos - floor_pos, 0.0, 1.0)
                                : 0.0;

        std::size_t phase = static_cast<std::size_t>(
            std::llround(frac * static_cast<double>(kSincPhases)));
        std::size_t eff_i1 = base_i1;
        if (phase >= kSincPhases) {
            phase = 0U;
            eff_i1 = (base_i1 < max_idx) ? (base_i1 + 1U) : max_idx;
        }

        const std::span<const float, kSincTaps> coeffs = table.phase_coeffs(band, phase);
        double acc = 0.0;
        for (std::size_t k = 0U; k < kSincTaps; ++k) {
            const std::ptrdiff_t rel = static_cast<std::ptrdiff_t>(k) - 15;
            std::size_t tap_idx = eff_i1;
            if (rel >= 0) {
                const std::size_t urel = static_cast<std::size_t>(rel);
                const std::size_t rem = max_idx - eff_i1;
                tap_idx = (urel <= rem) ? (eff_i1 + urel) : max_idx;
            } else {
                const std::size_t urel = static_cast<std::size_t>(-rel);
                tap_idx = (urel <= eff_i1) ? (eff_i1 - urel) : 0U;
            }
            const float raw = src[tap_idx];
            if (!std::isfinite(raw)) {
                return ConvolutionErrorCode::NonFiniteSamples;
            }
            acc += static_cast<double>(raw) * static_cast<double>(coeffs[k]);
        }

        const float out_sample = static_cast<float>(acc);
        if (!std::isfinite(out_sample)) {
            return ConvolutionErrorCode::NonFiniteSamples;
        }
        if (std::fabs(out_sample) > max_allowed_peak) {
            return ConvolutionErrorCode::PeakThresholdExceeded;
        }
        dst[out_f] = out_sample;
    }
    return ConvolutionErrorCode::None;
}

} // namespace

ConvolutionIrRegistry::ConvolutionIrRegistry(const std::size_t max_bytes)
    : state_(std::make_shared<RegistryState>(max_bytes)) {}

std::size_t ConvolutionIrRegistry::capacity_bytes() const noexcept {
    return state_ ? state_->capacity_bytes : 0U;
}

std::size_t ConvolutionIrRegistry::reserved_bytes() const noexcept {
    return state_ ? state_->reserved_bytes.load(std::memory_order_acquire) : 0U;
}

namespace detail {

bool checked_mul_size(const std::size_t a, const std::size_t b, std::size_t& out) noexcept {
    if (a != 0U && b > std::numeric_limits<std::size_t>::max() / a) {
        return false;
    }
    out = a * b;
    return true;
}

bool checked_add_size(const std::size_t a, const std::size_t b, std::size_t& out) noexcept {
    if (b > std::numeric_limits<std::size_t>::max() - a) {
        return false;
    }
    out = a + b;
    return true;
}

bool compute_resampled_frame_count(
    const std::uint64_t src_frames,
    const std::uint32_t src_rate,
    std::size_t& out_dst_frames) noexcept {
    if (src_frames == 0U || src_rate < kMinIrSampleRate || src_rate > kMaxIrSampleRate) {
        return false;
    }
    if (src_frames > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return false;
    }
    if (src_rate == kConvolutionSampleRate) {
        out_dst_frames = static_cast<std::size_t>(src_frames);
        return out_dst_frames <= kMaxIrFrames;
    }

    const std::uint64_t rate_u64 = static_cast<std::uint64_t>(src_rate);
    const std::uint64_t target_u64 = static_cast<std::uint64_t>(kConvolutionSampleRate);
    if (src_frames > std::numeric_limits<std::uint64_t>::max() / target_u64) {
        return false;
    }
    const std::uint64_t prod = src_frames * target_u64;
    const std::uint64_t add_term = rate_u64 - 1U;
    if (add_term > std::numeric_limits<std::uint64_t>::max() - prod) {
        return false;
    }
    const std::uint64_t dst_u64 = (prod + add_term) / rate_u64;
    if (dst_u64 == 0U || dst_u64 > static_cast<std::uint64_t>(kMaxIrFrames)) {
        return false;
    }
    out_dst_frames = static_cast<std::size_t>(dst_u64);
    return true;
}

bool compute_persistent_ir_bytes(
    const std::size_t path_count,
    const std::size_t partition_count,
    std::size_t& out_bytes) noexcept {
    if (path_count == 0U || partition_count == 0U) {
        return false;
    }
    std::size_t path_parts = 0U;
    std::size_t total_bins = 0U;
    std::size_t spectra_bytes = 0U;
    std::size_t with_twiddles = 0U;
    if (!checked_mul_size(path_count, partition_count, path_parts) ||
        !checked_mul_size(path_parts, kConvolutionComplexBins, total_bins) ||
        !checked_mul_size(total_bins, 2U * sizeof(float), spectra_bytes) ||
        !checked_add_size(spectra_bytes, sizeof(TwiddleTable), with_twiddles) ||
        !checked_add_size(with_twiddles, sizeof(PreparedIrMetadata), out_bytes)) {
        return false;
    }
    return true;
}

bool wav_metadata_matches(const WavMetadata& a, const WavMetadata& b) noexcept {
    return a.sample_rate == b.sample_rate &&
           a.channel_count == b.channel_count &&
           a.bits_per_sample == b.bits_per_sample &&
           a.block_align == b.block_align &&
           a.format == b.format &&
           a.frame_count == b.frame_count &&
           a.data_offset == b.data_offset &&
           a.data_size == b.data_size;
}

struct ConvolutionIrRegistryAccess final {
    static const std::shared_ptr<ConvolutionIrRegistry::RegistryState>& state(
        const ConvolutionIrRegistry& reg) noexcept {
        return reg.state_;
    }
};

PrepareIrResult prepare_impulse_response_with_hooks(
    const ConvolutionIrSource& source,
    ConvolutionIrRegistry& registry,
    const ConvolutionIrTestHooks* const hooks) {
    const auto& reg_state = ConvolutionIrRegistryAccess::state(registry);
    // Step 1: Validate registry and source configuration before acquiring locks or allocating.
    if (!reg_state) {
        return make_ir_error(ConvolutionErrorCode::InvalidConfig, "invalid or moved-from ConvolutionIrRegistry");
    }
    const bool has_file = !source.file_path.empty();
    const bool has_inline = !source.interleaved_samples.empty();
    if (has_file == has_inline) {
        return make_ir_error(ConvolutionErrorCode::InvalidConfig, "exactly one of file_path or interleaved_samples must be provided");
    }
    if (!is_valid_layout(source.layout)) {
        return make_ir_error(ConvolutionErrorCode::InvalidChannelLayout, "invalid IrChannelLayout enum");
    }
    if (!std::isfinite(source.max_allowed_peak) || source.max_allowed_peak <= 0.0F || source.max_allowed_peak > 1.0F) {
        return make_ir_error(ConvolutionErrorCode::InvalidConfig, "max_allowed_peak must be finite and in (0, 1]");
    }
    const std::uint16_t layout_channels = expected_channels_for_layout(source.layout);

    if (has_inline) {
        if (source.channel_count != layout_channels) {
            return make_ir_error(ConvolutionErrorCode::InvalidChannelLayout, "inline channel_count must match IrChannelLayout");
        }
        if (source.sample_rate < kMinIrSampleRate || source.sample_rate > kMaxIrSampleRate) {
            return make_ir_error(ConvolutionErrorCode::InvalidSampleRate, "inline sample_rate out of [8000, 192000]");
        }
        if (source.sample_rate != kConvolutionSampleRate && !source.allow_resample) {
            return make_ir_error(ConvolutionErrorCode::InvalidSampleRate, "non-48kHz IR rejected when allow_resample is false");
        }
        if (source.interleaved_samples.size() % static_cast<std::size_t>(source.channel_count) != 0U) {
            return make_ir_error(ConvolutionErrorCode::InvalidConfig, "inline sample count not divisible by channel_count");
        }
        const std::uint64_t inline_frames =
            static_cast<std::uint64_t>(source.interleaved_samples.size() / static_cast<std::size_t>(source.channel_count));
        if (inline_frames == 0U) {
            return make_ir_error(ConvolutionErrorCode::EmptyImpulseResponse, "inline IR has zero frames");
        }
        std::size_t predicted_dst = 0U;
        if (!compute_resampled_frame_count(inline_frames, source.sample_rate, predicted_dst)) {
            return make_ir_error(ConvolutionErrorCode::IrDurationExceeded, "inline IR exceeds 5.0 s / 240,000 frame bound");
        }
    }

    // Step 2: Acquire shared per-engine preparation lock.
    std::lock_guard<std::mutex> prep_lock(reg_state->prep_mutex);
    if (hooks != nullptr && hooks->on_prep_lock_acquired) {
        hooks->on_prep_lock_acquired();
    }

    try {
        std::vector<std::vector<float>> planar_channels(layout_channels);
        std::uint32_t effective_rate = source.sample_rate;
        std::size_t dst_frames = 0U;

        if (has_file) {
            // Step 3: Pass 1 bounded metadata validation before decoding PCM.
            const WavMetadataResult meta_res = (hooks != nullptr && hooks->read_metadata)
                                                   ? hooks->read_metadata(source.file_path, kMaxIrWavFileBytes)
                                                   : read_wav_metadata_file(source.file_path, kMaxIrWavFileBytes);
            if (!meta_res.ok()) {
                if (meta_res.error.code == WavErrorCode::IoError &&
                    !std::filesystem::exists(source.file_path)) {
                    return make_ir_error(ConvolutionErrorCode::FileNotFound, meta_res.error.message);
                }
                return make_ir_error(map_wav_error(meta_res.error.code), meta_res.error.message);
            }
            const WavMetadata& meta = *meta_res.metadata;
            if (meta.channel_count != layout_channels) {
                return make_ir_error(ConvolutionErrorCode::InvalidChannelLayout, "WAV channel_count does not match IrChannelLayout");
            }
            if (source.channel_count != 0U && source.channel_count != meta.channel_count) {
                return make_ir_error(ConvolutionErrorCode::InvalidChannelLayout, "explicit source.channel_count conflicts with WAV metadata");
            }
            if (meta.sample_rate < kMinIrSampleRate || meta.sample_rate > kMaxIrSampleRate) {
                return make_ir_error(ConvolutionErrorCode::InvalidSampleRate, "WAV sample_rate out of [8000, 192000]");
            }
            if (source.sample_rate != kConvolutionSampleRate && source.sample_rate != meta.sample_rate) {
                return make_ir_error(ConvolutionErrorCode::InvalidSampleRate, "explicit source.sample_rate conflicts with WAV metadata");
            }
            if (meta.sample_rate != kConvolutionSampleRate && !source.allow_resample) {
                return make_ir_error(ConvolutionErrorCode::InvalidSampleRate, "non-48kHz WAV rejected when allow_resample is false");
            }
            if (meta.frame_count == 0U) {
                return make_ir_error(ConvolutionErrorCode::EmptyImpulseResponse, "WAV IR has zero frames");
            }
            if (!compute_resampled_frame_count(meta.frame_count, meta.sample_rate, dst_frames)) {
                return make_ir_error(ConvolutionErrorCode::IrDurationExceeded, "WAV IR exceeds 5.0 s / 240,000 frame bound");
            }

            // Step 4: Pass 2 bounded WAV decode with explicit kMaxIrWavFileBytes cap.
            const WavDecodeResult dec_res = (hooks != nullptr && hooks->decode_wav)
                                                ? hooks->decode_wav(source.file_path, kMaxIrWavFileBytes)
                                                : decode_wav_file(source.file_path, kMaxIrWavFileBytes);
            if (!dec_res.ok()) {
                return make_ir_error(map_wav_error(dec_res.error.code), dec_res.error.message);
            }
            // Step 5: Revalidate Pass 2 metadata against Pass 1 (TOCTOU guard).
            if (!wav_metadata_matches(meta, *dec_res.metadata)) {
                return make_ir_error(ConvolutionErrorCode::InvalidWav, "WAV metadata changed between metadata inspection and decode");
            }
            effective_rate = meta.sample_rate;
            const std::size_t src_frames = dec_res.buffer->frame_count();
            for (std::uint16_t ch = 0U; ch < layout_channels; ++ch) {
                const float* const ch_ptr = dec_res.buffer->channel_data(ch);
                planar_channels[ch].assign(ch_ptr, ch_ptr + src_frames);
            }
        } else {
            const std::size_t src_frames =
                source.interleaved_samples.size() / static_cast<std::size_t>(layout_channels);
            if (!compute_resampled_frame_count(static_cast<std::uint64_t>(src_frames), source.sample_rate, dst_frames)) {
                return make_ir_error(ConvolutionErrorCode::IrDurationExceeded, "inline IR exceeds 5.0 s / 240,000 frame bound");
            }
            for (std::uint16_t ch = 0U; ch < layout_channels; ++ch) {
                planar_channels[ch].resize(src_frames);
            }
            for (std::size_t f = 0U; f < src_frames; ++f) {
                for (std::uint16_t ch = 0U; ch < layout_channels; ++ch) {
                    planar_channels[ch][f] =
                        source.interleaved_samples[f * static_cast<std::size_t>(layout_channels) + ch];
                }
            }
        }

        // Step 6 & 7: Validate source samples, resample if needed, and validate resampled samples.
        for (std::uint16_t ch = 0U; ch < layout_channels; ++ch) {
            const ConvolutionErrorCode err = validate_channel_samples(planar_channels[ch], source.max_allowed_peak);
            if (err != ConvolutionErrorCode::None) {
                return make_ir_error(err, "source IR contains non-finite or peak-exceeding samples");
            }
        }

        if (effective_rate != kConvolutionSampleRate) {
            const std::unique_ptr<const ResamplerTable> resampler = ResamplerTable::create();
            if (!resampler) {
                return make_ir_error(ConvolutionErrorCode::AllocationFailed, "failed to create ResamplerTable");
            }
            for (std::uint16_t ch = 0U; ch < layout_channels; ++ch) {
                std::vector<float> resampled;
                const ConvolutionErrorCode err = resample_ir_channel(
                    planar_channels[ch], effective_rate, dst_frames, source.max_allowed_peak, *resampler, resampled);
                if (err != ConvolutionErrorCode::None) {
                    return make_ir_error(err, "resampled IR failed finite/peak validation");
                }
                planar_channels[ch] = std::move(resampled);
            }
        }

        // Step 8: Compute partition count and checked persistent IR byte budget.
        const std::size_t path_count = static_cast<std::size_t>(layout_channels);
        const std::size_t partition_count =
            (dst_frames + kConvolutionPartitionSize - 1U) / kConvolutionPartitionSize;
        std::size_t ir_total_bytes = 0U;
        if (!compute_persistent_ir_bytes(path_count, partition_count, ir_total_bytes)) {
            return make_ir_error(ConvolutionErrorCode::InvalidPartitionDimensions, "persistent IR byte calculation overflow");
        }

        // Step 9: Reserve engine-wide IR budget before persistent allocation.
        ReservationToken token;
        if (!try_reserve_bytes(reg_state, ir_total_bytes, token)) {
            return make_ir_error(ConvolutionErrorCode::MemoryBudgetExceeded, "IR exceeds engine-wide kMaxConvolutionIrBytes budget");
        }

        // Step 10: Allocate candidate under std::unique_ptr.
        if (hooks != nullptr && hooks->fail_candidate_alloc) {
            throw std::bad_alloc();
        }
        auto candidate = std::make_unique<PreparedImpulseResponse>();
        candidate->metadata.ir_frames = dst_frames;
        candidate->metadata.partition_count = partition_count;
        candidate->metadata.logical_bytes = ir_total_bytes;
        candidate->metadata.sample_rate = kConvolutionSampleRate;
        candidate->metadata.layout = source.layout;
        candidate->metadata.path_count = static_cast<std::uint8_t>(path_count);

        if (hooks != nullptr && hooks->fail_spectrum_alloc) {
            throw std::bad_alloc();
        }
        std::size_t total_bins = 0U;
        if (!checked_mul_size(path_count, partition_count, total_bins) ||
            !checked_mul_size(total_bins, kConvolutionComplexBins, total_bins)) {
            return make_ir_error(ConvolutionErrorCode::InvalidPartitionDimensions, "spectrum bin count overflow");
        }
        candidate->spectra_re.assign(total_bins, 0.0F);
        candidate->spectra_im.assign(total_bins, 0.0F);

        // Step 11: Generate all partition spectra using DSP-007a RealFft (12,296 B fixed scratch).
        if (hooks != nullptr && hooks->fail_fft_prep) {
            return make_ir_error(ConvolutionErrorCode::FftPreparationFailed, "injected FFT preparation failure");
        }
        std::array<float, kConvolutionFftSize> time_scratch{};
        std::array<float, detail::kComplexFftSize> work_re{};
        std::array<float, detail::kComplexFftSize> work_im{};
        std::array<float, kConvolutionComplexBins> spec_re{};
        std::array<float, kConvolutionComplexBins> spec_im{};

        for (std::size_t path = 0U; path < path_count; ++path) {
            const auto& src_ch = planar_channels[path];
            for (std::size_t p = 0U; p < partition_count; ++p) {
                time_scratch.fill(0.0F);
                const std::size_t start = p * kConvolutionPartitionSize;
                const std::size_t copy_len = std::min(kConvolutionPartitionSize, dst_frames - start);
                for (std::size_t i = 0U; i < copy_len; ++i) {
                    time_scratch[i] = src_ch[start + i];
                }
                detail::RealFft::forward(
                    candidate->twiddles, time_scratch, spec_re, spec_im, work_re, work_im);
                for (std::size_t b = 0U; b < kConvolutionComplexBins; ++b) {
                    const float sr = spec_re[b];
                    const float si = spec_im[b];
                    if (!std::isfinite(sr) || !std::isfinite(si)) {
                        return make_ir_error(ConvolutionErrorCode::NonFiniteSamples, "non-finite prepared spectrum bin");
                    }
                    const std::size_t idx = ir_spectrum_index(path, p, b, partition_count);
                    candidate->spectra_re[idx] = sr;
                    candidate->spectra_im[idx] = si;
                }
            }
        }

        // Step 12: Release temporary PCM before publication.
        std::vector<std::vector<float>>().swap(planar_channels);

        // Step 13: Publish atomically, transferring candidate + reservation ownership to IrDeleter.
        IrDeleter deleter{token.release_state(), token.release_bytes()};
        if (hooks != nullptr && hooks->fail_shared_ptr_control_block) {
            PreparedImpulseResponse* const raw = candidate.release();
            try {
                throw std::bad_alloc();
            } catch (...) {
                deleter(raw);
                throw;
            }
        }
        std::shared_ptr<const PreparedImpulseResponse> published(candidate.release(), std::move(deleter));
        return PrepareIrResult{std::move(published), ConvolutionErrorCode::None, {}};
    } catch (const std::bad_alloc&) {
        return make_ir_error(ConvolutionErrorCode::AllocationFailed, "memory allocation failed during IR preparation");
    } catch (const std::length_error&) {
        return make_ir_error(ConvolutionErrorCode::MemoryBudgetExceeded, "length_error during IR preparation");
    }
}

} // namespace detail

PrepareIrResult prepare_impulse_response(
    const ConvolutionIrSource& source,
    ConvolutionIrRegistry& registry) {
    return detail::prepare_impulse_response_with_hooks(source, registry, nullptr);
}

} // namespace kestrel

#include "kestrel/sample_cursor.hpp"
#include "kestrel/bus_mixer.hpp"
#include "kestrel/resampler_table.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace kestrel {

namespace {

[[nodiscard]] PlaybackErrorCode validate_binding_and_asset(
    const SampleBank& bank,
    const std::size_t zone_index,
    const std::size_t expected_asset_index,
    const ZoneAssetBinding*& out_binding,
    const BoundedSampleAsset*& out_asset) noexcept {
    const ZoneAssetBinding* binding = bank.zone_binding(zone_index);
    if (binding == nullptr) {
        return PlaybackErrorCode::InvalidSampleBounds;
    }
    if (binding->asset_index != expected_asset_index) {
        return PlaybackErrorCode::InvalidAsset;
    }

    const BoundedSampleAsset* asset = bank.asset(binding->asset_index);
    if (asset == nullptr || asset->planar_samples == nullptr || asset->sample_rate == 0U ||
        asset->frame_count == 0U) {
        return PlaybackErrorCode::InvalidAsset;
    }
    if (asset->channel_count != 1U && asset->channel_count != 2U) {
        return PlaybackErrorCode::UnsupportedChannelCount;
    }

    const std::uint64_t channels = static_cast<std::uint64_t>(asset->channel_count);
    if (asset->frame_count >
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) / channels) {
        return PlaybackErrorCode::InvalidAsset;
    }
    const std::size_t expected_samples =
        static_cast<std::size_t>(asset->frame_count) * static_cast<std::size_t>(asset->channel_count);
    if (asset->sample_count != expected_samples) {
        return PlaybackErrorCode::InvalidAsset;
    }

    if (binding->sample_start >= asset->frame_count ||
        binding->effective_end > asset->frame_count ||
        binding->sample_start >= binding->effective_end) {
        return PlaybackErrorCode::InvalidSampleBounds;
    }

    if (binding->loop_enabled) {
        if (binding->loop_start_frame >= binding->loop_end_frame ||
            binding->loop_end_frame > asset->frame_count) {
            return PlaybackErrorCode::InvalidSampleBounds;
        }
    }

    out_binding = binding;
    out_asset = asset;
    return PlaybackErrorCode::None;
}

[[nodiscard]] bool lerp_channel_sample(
    const float* channel_data,
    const std::size_t idx0,
    const std::size_t idx1,
    const double frac,
    float& out_sample) noexcept {
    const float s0 = channel_data[idx0];
    const float s1 = channel_data[idx1];
    if (!std::isfinite(s0) || !std::isfinite(s1)) {
        return false;
    }
    const double interpolated =
        static_cast<double>(s0) + frac * (static_cast<double>(s1) - static_cast<double>(s0));
    out_sample = static_cast<float>(interpolated);
    return std::isfinite(out_sample);
}

[[nodiscard]] bool hermite4_channel_sample(
    const float* channel_data,
    const std::size_t idx0,
    const std::size_t idx1,
    const std::size_t idx2,
    const std::size_t idx3,
    const double frac,
    float& out_sample) noexcept {
    const float raw0 = channel_data[idx0];
    const float raw1 = channel_data[idx1];
    const float raw2 = channel_data[idx2];
    const float raw3 = channel_data[idx3];
    if (!std::isfinite(raw0) || !std::isfinite(raw1) ||
        !std::isfinite(raw2) || !std::isfinite(raw3)) {
        return false;
    }
    const double y0 = static_cast<double>(raw0);
    const double y1 = static_cast<double>(raw1);
    const double y2 = static_cast<double>(raw2);
    const double y3 = static_cast<double>(raw3);
    const double c0 = y1;
    const double c1 = 0.5 * (y2 - y0);
    const double c2 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
    const double c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2);
    const double interpolated = ((c3 * frac + c2) * frac + c1) * frac + c0;
    out_sample = static_cast<float>(interpolated);
    return std::isfinite(out_sample);
}

void compute_clamped_hermite_taps(
    const std::size_t start,
    const std::size_t end,
    const std::size_t i1,
    std::size_t& i0,
    std::size_t& i2,
    std::size_t& i3) noexcept {
    const std::size_t rem = (end - 1U) - i1;
    i0 = (i1 > start) ? (i1 - 1U) : start;
    i2 = (rem >= 1U) ? (i1 + 1U) : (end - 1U);
    i3 = (rem >= 2U) ? (i1 + 2U) : (end - 1U);
}

void compute_loop_hermite_taps(
    const std::size_t lstart,
    const std::size_t lend,
    const std::size_t i1,
    std::size_t& i0,
    std::size_t& i2,
    std::size_t& i3) noexcept {
    const std::size_t llen = lend - lstart;
    const std::size_t offset = i1 - lstart;
    const std::size_t rem_after = (llen - 1U) - offset;
    const std::size_t off0 = (offset > 0U) ? (offset - 1U) : (llen - 1U);
    const std::size_t off2 = (rem_after >= 1U) ? (offset + 1U) : 0U;
    const std::size_t off3 = (rem_after >= 2U)
        ? (offset + 2U)
        : ((rem_after == 1U) ? 0U : ((llen >= 2U) ? 1U : 0U));
    i0 = lstart + off0;
    i2 = lstart + off2;
    i3 = lstart + off3;
}

[[nodiscard]] bool is_valid_interpolation_mode(const InterpolationMode mode) noexcept {
    return mode == InterpolationMode::Linear ||
           mode == InterpolationMode::CubicHermite4 ||
           mode == InterpolationMode::WindowedSinc32;
}

[[nodiscard]] bool sinc32_channel_sample(
    const float* channel_data,
    const std::size_t start_u,
    const std::size_t end_u,
    const std::size_t lstart_u,
    const std::size_t lend_u,
    const bool loop_enabled,
    const std::size_t base_i1,
    const double frac,
    const std::size_t band,
    const ResamplerTable& table,
    float& out_sample) noexcept {
    std::size_t phase = static_cast<std::size_t>(
        std::llround(frac * static_cast<double>(kSincPhases)));
    std::size_t eff_i1 = base_i1;
    const bool in_loop = loop_enabled && base_i1 >= lstart_u && base_i1 < lend_u;
    if (phase >= kSincPhases) {
        phase = 0U;
        if (in_loop) {
            const std::size_t llen = lend_u - lstart_u;
            const std::size_t offset = base_i1 - lstart_u;
            eff_i1 = (offset + 1U < llen) ? (base_i1 + 1U) : lstart_u;
        } else {
            const std::size_t rem = (end_u - 1U) - base_i1;
            eff_i1 = (rem >= 1U) ? (base_i1 + 1U) : (end_u - 1U);
        }
    }

    const std::span<const float, kSincTaps> coeffs = table.phase_coeffs(band, phase);
    const bool eff_in_loop = loop_enabled && eff_i1 >= lstart_u && eff_i1 < lend_u;
    double acc = 0.0;

    if (eff_in_loop) {
        const std::size_t llen = lend_u - lstart_u;
        const std::size_t offset = eff_i1 - lstart_u;
        for (std::size_t k = 0U; k < kSincTaps; ++k) {
            const std::ptrdiff_t rel = static_cast<std::ptrdiff_t>(k) - 15;
            std::size_t off_k = offset;
            if (rel >= 0) {
                const std::size_t dist = static_cast<std::size_t>(rel) % llen;
                const std::size_t rem_to_end = llen - offset;
                off_k = (dist < rem_to_end) ? (offset + dist) : (dist - rem_to_end);
            } else {
                const std::size_t dist = static_cast<std::size_t>(-rel) % llen;
                off_k = (dist <= offset) ? (offset - dist) : (llen - (dist - offset));
            }
            const float raw = channel_data[lstart_u + off_k];
            if (!std::isfinite(raw)) {
                return false;
            }
            acc += static_cast<double>(raw) * static_cast<double>(coeffs[k]);
        }
    } else {
        for (std::size_t k = 0U; k < kSincTaps; ++k) {
            const std::ptrdiff_t rel = static_cast<std::ptrdiff_t>(k) - 15;
            std::size_t tap_idx = eff_i1;
            if (rel >= 0) {
                const std::size_t rem = (end_u - 1U) - eff_i1;
                const std::size_t urel = static_cast<std::size_t>(rel);
                tap_idx = (urel <= rem) ? (eff_i1 + urel) : (end_u - 1U);
            } else {
                const std::size_t back = eff_i1 - start_u;
                const std::size_t urel = static_cast<std::size_t>(-rel);
                tap_idx = (urel <= back) ? (eff_i1 - urel) : start_u;
            }
            const float raw = channel_data[tap_idx];
            if (!std::isfinite(raw)) {
                return false;
            }
            acc += static_cast<double>(raw) * static_cast<double>(coeffs[k]);
        }
    }

    out_sample = static_cast<float>(acc);
    return std::isfinite(out_sample);
}

} // namespace

PlaybackErrorCode validate_velocity_curve_config(
    const VelocityCurveConfig& config) noexcept {
    if (config.curve != VelocityCurve::Bypass &&
        config.curve != VelocityCurve::Linear &&
        config.curve != VelocityCurve::Power) {
        return PlaybackErrorCode::InvalidVelocityCurve;
    }
    if (!std::isfinite(config.gamma) ||
        config.gamma < kMinVelocityGamma ||
        config.gamma > kMaxVelocityGamma) {
        return PlaybackErrorCode::InvalidVelocityCurve;
    }
    return PlaybackErrorCode::None;
}

PlaybackErrorCode evaluate_velocity_gain(
    const std::uint8_t midi_velocity,
    const VelocityCurveConfig& config,
    float& out_gain) noexcept {
    const PlaybackErrorCode cfg_err = validate_velocity_curve_config(config);
    if (cfg_err != PlaybackErrorCode::None) {
        return cfg_err;
    }
    if (midi_velocity == 0U || midi_velocity > 127U) {
        return PlaybackErrorCode::InvalidVelocity;
    }

    float gain = 1.0F;
    if (config.curve == VelocityCurve::Bypass) {
        gain = 1.0F;
    } else {
        const double v = static_cast<double>(midi_velocity) / 127.0;
        const double evaluated =
            (config.curve == VelocityCurve::Linear)
                ? v
                : std::pow(v, static_cast<double>(config.gamma));
        if (!std::isfinite(evaluated)) {
            return PlaybackErrorCode::InvalidVelocityCurve;
        }
        gain = static_cast<float>(evaluated);
    }

    out_gain = gain;
    return PlaybackErrorCode::None;
}

PlaybackErrorCode compute_base_phase_increment(
    const VoiceSnapshot& snapshot,
    const SampleBank& bank,
    double& out_phase_increment) noexcept {
    if (!snapshot.active || snapshot.voice_id == 0U) {
        return PlaybackErrorCode::InvalidCursorState;
    }

    const ZoneAssetBinding* binding = bank.zone_binding(snapshot.zone.zone_index);
    if (binding == nullptr) {
        return PlaybackErrorCode::InvalidSampleBounds;
    }

    const BoundedSampleAsset* asset = nullptr;
    const PlaybackErrorCode validate_err = validate_binding_and_asset(
        bank, snapshot.zone.zone_index, binding->asset_index, binding, asset);
    if (validate_err != PlaybackErrorCode::None) {
        return validate_err;
    }

    const double semitones =
        static_cast<double>(snapshot.zone.semitone_offset) +
        static_cast<double>(snapshot.zone.tuning_cents) / 100.0;
    const double phase_increment =
        (static_cast<double>(asset->sample_rate) /
         static_cast<double>(kOfflineOutputSampleRate)) *
        std::exp2(semitones / 12.0);
    if (!std::isfinite(phase_increment) || phase_increment < 0.0) {
        return PlaybackErrorCode::InvalidCursorState;
    }

    out_phase_increment = phase_increment;
    return PlaybackErrorCode::None;
}

PlaybackErrorCode initialize_sample_cursor(
    SampleCursor& cursor,
    const VoiceSnapshot& snapshot,
    const SampleBank& bank,
    const VelocityCurveConfig& velocity_config) noexcept {
    cursor = SampleCursor{};

    const PlaybackErrorCode vel_cfg_err = validate_velocity_curve_config(velocity_config);
    if (vel_cfg_err != PlaybackErrorCode::None) {
        return vel_cfg_err;
    }

    if (!snapshot.active || snapshot.voice_id == 0U) {
        return PlaybackErrorCode::InvalidCursorState;
    }

    if (snapshot.note_on_velocity == 0U || snapshot.note_on_velocity > 127U) {
        return PlaybackErrorCode::InvalidVelocity;
    }

    const ZoneAssetBinding* binding = bank.zone_binding(snapshot.zone.zone_index);
    if (binding == nullptr) {
        return PlaybackErrorCode::InvalidSampleBounds;
    }

    const BoundedSampleAsset* asset = nullptr;
    const PlaybackErrorCode validate_err = validate_binding_and_asset(
        bank, snapshot.zone.zone_index, binding->asset_index, binding, asset);
    if (validate_err != PlaybackErrorCode::None) {
        return validate_err;
    }

    const double position_frames = static_cast<double>(binding->sample_start);
    double phase_increment = 0.0;
    const PlaybackErrorCode inc_err =
        compute_base_phase_increment(snapshot, bank, phase_increment);
    if (inc_err != PlaybackErrorCode::None) {
        return inc_err;
    }
    if (!std::isfinite(snapshot.pitch_ratio) || snapshot.pitch_ratio <= 0.0) {
        return PlaybackErrorCode::InvalidCursorState;
    }
    if (snapshot.pitch_ratio != 1.0) {
        phase_increment *= snapshot.pitch_ratio;
    }

    // Exact F-07 precision contract:
    // Bypass preserves the exact legacy float expression with no extra arithmetic.
    // Linear/Power combine base_gain and velocity_gain in double and narrow once to float.
    float linear_gain = 0.0F;
    if (velocity_config.curve == VelocityCurve::Bypass) {
        linear_gain = std::pow(
            10.0F, (snapshot.zone.zone_gain_db + snapshot.zone.group_gain_db) / 20.0F);
    } else {
        float velocity_gain = 1.0F;
        const PlaybackErrorCode vel_err =
            evaluate_velocity_gain(snapshot.note_on_velocity, velocity_config, velocity_gain);
        if (vel_err != PlaybackErrorCode::None) {
            return vel_err;
        }
        const double base_gain = std::pow(
            10.0,
            (static_cast<double>(snapshot.zone.zone_gain_db) +
             static_cast<double>(snapshot.zone.group_gain_db)) / 20.0);
        const double combined_gain = base_gain * static_cast<double>(velocity_gain);
        linear_gain = static_cast<float>(combined_gain);
    }

    const float raw_pan = snapshot.zone.zone_pan + snapshot.zone.group_pan;

    if (!std::isfinite(position_frames) || !std::isfinite(phase_increment) ||
        phase_increment < 0.0 || !std::isfinite(linear_gain) || !std::isfinite(raw_pan)) {
        return PlaybackErrorCode::InvalidCursorState;
    }

    cursor.voice_id = snapshot.voice_id;
    cursor.zone_index = snapshot.zone.zone_index;
    cursor.asset_index = binding->asset_index;
    cursor.position_frames = position_frames;
    cursor.phase_increment = phase_increment;
    cursor.linear_gain = linear_gain;
    cursor.pan = std::clamp(raw_pan, -1.0F, 1.0F);
    return PlaybackErrorCode::None;
}

PlaybackErrorCode render_active_voices_block(
    VoiceEngine& engine,
    const SampleBank& bank,
    const std::span<SampleCursor> cursors,
    const std::span<float> envelope_scratch,
    const std::span<float> out_left,
    const std::span<float> out_right,
    const InterpolationMode interpolation_mode,
    const ResamplerTable* const resampler_table,
    const VelocityCurveConfig& velocity_config,
    const std::span<VoiceFilterState> filter_states,
    const VoiceFilterConfig& filter_config) noexcept {
    // Unconditional entry validation before clearing outputs, mutating cursors
    // or filter states, or returning early for zero frames / zero active voices.
    if (validate_filter_config(filter_config) != FilterErrorCode::None) {
        return PlaybackErrorCode::InvalidFilterConfig;
    }
    const PlaybackErrorCode vel_cfg_err = validate_velocity_curve_config(velocity_config);
    if (vel_cfg_err != PlaybackErrorCode::None) {
        return vel_cfg_err;
    }
    if (!is_valid_interpolation_mode(interpolation_mode)) {
        return PlaybackErrorCode::InvalidInterpolationMode;
    }
    if (interpolation_mode == InterpolationMode::WindowedSinc32 && resampler_table == nullptr) {
        return PlaybackErrorCode::MissingResamplerTable;
    }
    if (engine.sample_rate() != static_cast<double>(kOfflineOutputSampleRate)) {
        return PlaybackErrorCode::UnsupportedSampleRate;
    }

    const bool filter_enabled = filter_config.enabled;
    const std::size_t frame_count = out_left.size();
    if (out_right.size() != frame_count ||
        envelope_scratch.size() < frame_count ||
        cursors.size() != engine.max_voices() ||
        (filter_enabled && filter_states.size() != engine.max_voices())) {
        return PlaybackErrorCode::InvalidBufferSize;
    }

    std::fill(out_left.begin(), out_left.end(), 0.0F);
    std::fill(out_right.begin(), out_right.end(), 0.0F);

    if (frame_count == 0U) {
        return PlaybackErrorCode::None;
    }

    const std::span<float> env_span = envelope_scratch.first(frame_count);
    const std::size_t max_voices = engine.max_voices();

    for (std::size_t slot_index = 0U; slot_index < max_voices; ++slot_index) {
        const VoiceId current_id = engine.slot_voice_id(slot_index);
        SampleCursor& cursor = cursors[slot_index];

        if (current_id == 0U) {
            if (cursor.voice_id != 0U) {
                cursor = SampleCursor{};
            }
            if (filter_enabled && filter_states[slot_index].voice_id != 0U) {
                filter_states[slot_index] = VoiceFilterState{};
            }
            continue;
        }

        std::optional<VoiceSnapshot> slot_snapshot;
        // Immediate replacement on VoiceId change (hard-cut steal policy, Section 6.4).
        if (cursor.voice_id != current_id) {
            slot_snapshot = engine.voice_snapshot_at_slot(slot_index);
            if (!slot_snapshot.has_value()) {
                cursor = SampleCursor{};
                if (filter_enabled) {
                    filter_states[slot_index] = VoiceFilterState{};
                }
                return PlaybackErrorCode::InvalidCursorState;
            }
            const PlaybackErrorCode init_err =
                initialize_sample_cursor(cursor, *slot_snapshot, bank, velocity_config);
            if (init_err != PlaybackErrorCode::None) {
                return init_err;
            }
            if (filter_enabled) {
                filter_states[slot_index] = VoiceFilterState{};
                filter_states[slot_index].voice_id = current_id;
            }
        } else if (filter_enabled && filter_states[slot_index].voice_id != current_id) {
            filter_states[slot_index] = VoiceFilterState{};
            filter_states[slot_index].voice_id = current_id;
        }

        std::uint8_t voice_velocity = 127U;
        std::uint8_t voice_midi_key = 60U;
        std::uint8_t voice_root_key = 60U;
        VoiceFilterState* filter_state = nullptr;
        if (filter_enabled) {
            if (!slot_snapshot.has_value()) {
                slot_snapshot = engine.voice_snapshot_at_slot(slot_index);
                if (!slot_snapshot.has_value()) {
                    return PlaybackErrorCode::InvalidCursorState;
                }
            }
            voice_velocity = slot_snapshot->note_on_velocity;
            voice_midi_key = slot_snapshot->midi_key;
            voice_root_key = slot_snapshot->zone.root_key;
            filter_state = &filter_states[slot_index];
        }

        const ZoneAssetBinding* binding = nullptr;
        const BoundedSampleAsset* asset = nullptr;
        const PlaybackErrorCode validate_err = validate_binding_and_asset(
            bank, cursor.zone_index, cursor.asset_index, binding, asset);
        if (validate_err != PlaybackErrorCode::None) {
            return validate_err;
        }

        if (!std::isfinite(cursor.position_frames) || cursor.position_frames < 0.0 ||
            !std::isfinite(cursor.phase_increment) || cursor.phase_increment < 0.0 ||
            !std::isfinite(cursor.linear_gain) || !std::isfinite(cursor.pan)) {
            return PlaybackErrorCode::InvalidCursorState;
        }

        if (!engine.advance_slot_envelope(slot_index, env_span)) {
            cursor = SampleCursor{};
            return PlaybackErrorCode::InvalidCursorState;
        }

        const float* ch0 = bank.asset_channel_data(cursor.asset_index, 0U);
        const float* ch1 = asset->channel_count == 2U
            ? bank.asset_channel_data(cursor.asset_index, 1U)
            : nullptr;
        if (ch0 == nullptr || (asset->channel_count == 2U && ch1 == nullptr)) {
            return PlaybackErrorCode::InvalidAsset;
        }

        const double effective_end = static_cast<double>(binding->effective_end);
        const double loop_start = static_cast<double>(binding->loop_start_frame);
        const double loop_end = static_cast<double>(binding->loop_end_frame);
        const double loop_len = loop_end - loop_start;
        const std::size_t start_u = static_cast<std::size_t>(binding->sample_start);
        const std::size_t end_u = static_cast<std::size_t>(binding->effective_end);
        const std::size_t lstart_u = static_cast<std::size_t>(binding->loop_start_frame);
        const std::size_t lend_u = static_cast<std::size_t>(binding->loop_end_frame);
        const bool use_hermite = (interpolation_mode == InterpolationMode::CubicHermite4);
        const bool use_sinc32 = (interpolation_mode == InterpolationMode::WindowedSinc32);
        const std::size_t sinc_band =
            use_sinc32 ? ResamplerTable::select_band(cursor.phase_increment) : 0U;

        // Precompute constant pan gains (Section 6.3).
        float mono_gain_l = 0.0F;
        float mono_gain_r = 0.0F;
        float stereo_gain_l = 0.0F;
        float stereo_gain_r = 0.0F;
        if (asset->channel_count == 1U) {
            const double angle =
                (static_cast<double>(cursor.pan) + 1.0) * (std::numbers::pi / 4.0);
            mono_gain_l = static_cast<float>(std::cos(angle));
            mono_gain_r = static_cast<float>(std::sin(angle));
        } else {
            stereo_gain_l = std::min(1.0F, 1.0F - cursor.pan);
            stereo_gain_r = std::min(1.0F, 1.0F + cursor.pan);
        }

        const auto map_filter_error = [](const FilterErrorCode err) noexcept {
            return err == FilterErrorCode::InvalidConfig
                ? PlaybackErrorCode::InvalidFilterConfig
                : PlaybackErrorCode::NonFiniteOutput;
        };
        double pos = cursor.position_frames;

        const auto run_frame_loop = [&]<bool FilterEnabled>() noexcept -> PlaybackErrorCode {
            const auto filter_mono = [&](float& sample, const float env) noexcept -> PlaybackErrorCode {
                if constexpr (!FilterEnabled) {
                    (void)sample;
                    (void)env;
                    return PlaybackErrorCode::None;
                } else {
                    const double fc_hz = compute_target_cutoff_hz(
                        filter_config, voice_velocity, env, voice_midi_key, voice_root_key);
                    const FilterErrorCode f_err = process_svf_sample(
                        sample, filter_state->ch[0], filter_config.mode,
                        fc_hz, static_cast<double>(filter_config.resonance_q), sample);
                    return f_err == FilterErrorCode::None
                        ? PlaybackErrorCode::None
                        : map_filter_error(f_err);
                }
            };
            const auto filter_stereo = [&](float& sample_l, float& sample_r, const float env) noexcept -> PlaybackErrorCode {
                if constexpr (!FilterEnabled) {
                    (void)sample_l;
                    (void)sample_r;
                    (void)env;
                    return PlaybackErrorCode::None;
                } else {
                    const double fc_hz = compute_target_cutoff_hz(
                        filter_config, voice_velocity, env, voice_midi_key, voice_root_key);
                    const double q = static_cast<double>(filter_config.resonance_q);
                    const FilterErrorCode err_l = process_svf_sample(
                        sample_l, filter_state->ch[0], filter_config.mode, fc_hz, q, sample_l);
                    if (err_l != FilterErrorCode::None) {
                        return map_filter_error(err_l);
                    }
                    const FilterErrorCode err_r = process_svf_sample(
                        sample_r, filter_state->ch[1], filter_config.mode, fc_hz, q, sample_r);
                    return err_r == FilterErrorCode::None
                        ? PlaybackErrorCode::None
                        : map_filter_error(err_r);
                }
            };

            for (std::size_t f = 0U; f < frame_count; ++f) {
            const float env = env_span[f];
            if (!std::isfinite(env)) {
                return PlaybackErrorCode::NonFiniteOutput;
            }

            float left = 0.0F;
            float right = 0.0F;

            if (binding->loop_enabled) {
                if (pos >= loop_end) {
                    pos = loop_start + std::fmod(pos - loop_start, loop_len);
                    if (pos >= loop_end || pos < loop_start) {
                        pos = loop_start;
                    }
                }

                const std::size_t idx0 = static_cast<std::size_t>(pos);
                const double frac = pos - static_cast<double>(idx0);

                if (use_sinc32) {
                    if (asset->channel_count == 1U) {
                        float sample = 0.0F;
                        if (!sinc32_channel_sample(
                                ch0, start_u, end_u, lstart_u, lend_u, true,
                                idx0, frac, sinc_band, *resampler_table, sample)) {
                            return PlaybackErrorCode::NonFiniteSample;
                        }
                        const PlaybackErrorCode f_err = filter_mono(sample, env);
                        if (f_err != PlaybackErrorCode::None) {
                            return f_err;
                        }
                        const float scaled = sample * cursor.linear_gain * env;
                        left = scaled * mono_gain_l;
                        right = scaled * mono_gain_r;
                    } else {
                        float sample_l = 0.0F;
                        float sample_r = 0.0F;
                        if (!sinc32_channel_sample(
                                ch0, start_u, end_u, lstart_u, lend_u, true,
                                idx0, frac, sinc_band, *resampler_table, sample_l) ||
                            !sinc32_channel_sample(
                                ch1, start_u, end_u, lstart_u, lend_u, true,
                                idx0, frac, sinc_band, *resampler_table, sample_r)) {
                            return PlaybackErrorCode::NonFiniteSample;
                        }
                        const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                        if (f_err != PlaybackErrorCode::None) {
                            return f_err;
                        }
                        const float scale = cursor.linear_gain * env;
                        left = sample_l * scale * stereo_gain_l;
                        right = sample_r * scale * stereo_gain_r;
                    }
                } else if (!use_hermite) {
                    const std::size_t idx1 =
                        (idx0 + 1U < lend_u) ? (idx0 + 1U) : lstart_u;
                    if (asset->channel_count == 1U) {
                        float sample = 0.0F;
                        if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample)) {
                            return PlaybackErrorCode::NonFiniteSample;
                        }
                        const PlaybackErrorCode f_err = filter_mono(sample, env);
                        if (f_err != PlaybackErrorCode::None) {
                            return f_err;
                        }
                        const float scaled = sample * cursor.linear_gain * env;
                        left = scaled * mono_gain_l;
                        right = scaled * mono_gain_r;
                    } else {
                        float sample_l = 0.0F;
                        float sample_r = 0.0F;
                        if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample_l) ||
                            !lerp_channel_sample(ch1, idx0, idx1, frac, sample_r)) {
                            return PlaybackErrorCode::NonFiniteSample;
                        }
                        const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                        if (f_err != PlaybackErrorCode::None) {
                            return f_err;
                        }
                        const float scale = cursor.linear_gain * env;
                        left = sample_l * scale * stereo_gain_l;
                        right = sample_r * scale * stereo_gain_r;
                    }
                } else {
                    std::size_t h0 = 0U;
                    std::size_t h2 = 0U;
                    std::size_t h3 = 0U;
                    if (idx0 >= lstart_u && idx0 < lend_u) {
                        compute_loop_hermite_taps(lstart_u, lend_u, idx0, h0, h2, h3);
                    } else {
                        compute_clamped_hermite_taps(start_u, end_u, idx0, h0, h2, h3);
                    }
                    if (asset->channel_count == 1U) {
                        float sample = 0.0F;
                        if (!hermite4_channel_sample(ch0, h0, idx0, h2, h3, frac, sample)) {
                            return PlaybackErrorCode::NonFiniteSample;
                        }
                        const PlaybackErrorCode f_err = filter_mono(sample, env);
                        if (f_err != PlaybackErrorCode::None) {
                            return f_err;
                        }
                        const float scaled = sample * cursor.linear_gain * env;
                        left = scaled * mono_gain_l;
                        right = scaled * mono_gain_r;
                    } else {
                        float sample_l = 0.0F;
                        float sample_r = 0.0F;
                        if (!hermite4_channel_sample(ch0, h0, idx0, h2, h3, frac, sample_l) ||
                            !hermite4_channel_sample(ch1, h0, idx0, h2, h3, frac, sample_r)) {
                            return PlaybackErrorCode::NonFiniteSample;
                        }
                        const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                        if (f_err != PlaybackErrorCode::None) {
                            return f_err;
                        }
                        const float scale = cursor.linear_gain * env;
                        left = sample_l * scale * stereo_gain_l;
                        right = sample_r * scale * stereo_gain_r;
                    }
                }

                pos += cursor.phase_increment;
            } else {
                if (pos < effective_end) {
                    const std::size_t idx0 = static_cast<std::size_t>(pos);
                    const double frac = pos - static_cast<double>(idx0);

                    if (use_sinc32) {
                        if (asset->channel_count == 1U) {
                            float sample = 0.0F;
                            if (!sinc32_channel_sample(
                                    ch0, start_u, end_u, lstart_u, lend_u, false,
                                    idx0, frac, sinc_band, *resampler_table, sample)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_mono(sample, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scaled = sample * cursor.linear_gain * env;
                            left = scaled * mono_gain_l;
                            right = scaled * mono_gain_r;
                        } else {
                            float sample_l = 0.0F;
                            float sample_r = 0.0F;
                            if (!sinc32_channel_sample(
                                    ch0, start_u, end_u, lstart_u, lend_u, false,
                                    idx0, frac, sinc_band, *resampler_table, sample_l) ||
                                !sinc32_channel_sample(
                                    ch1, start_u, end_u, lstart_u, lend_u, false,
                                    idx0, frac, sinc_band, *resampler_table, sample_r)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scale = cursor.linear_gain * env;
                            left = sample_l * scale * stereo_gain_l;
                            right = sample_r * scale * stereo_gain_r;
                        }
                    } else if (!use_hermite) {
                        const std::size_t idx1 =
                            (idx0 + 1U < end_u) ? (idx0 + 1U) : idx0;
                        if (asset->channel_count == 1U) {
                            float sample = 0.0F;
                            if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_mono(sample, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scaled = sample * cursor.linear_gain * env;
                            left = scaled * mono_gain_l;
                            right = scaled * mono_gain_r;
                        } else {
                            float sample_l = 0.0F;
                            float sample_r = 0.0F;
                            if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample_l) ||
                                !lerp_channel_sample(ch1, idx0, idx1, frac, sample_r)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scale = cursor.linear_gain * env;
                            left = sample_l * scale * stereo_gain_l;
                            right = sample_r * scale * stereo_gain_r;
                        }
                    } else {
                        std::size_t h0 = 0U;
                        std::size_t h2 = 0U;
                        std::size_t h3 = 0U;
                        compute_clamped_hermite_taps(start_u, end_u, idx0, h0, h2, h3);
                        if (asset->channel_count == 1U) {
                            float sample = 0.0F;
                            if (!hermite4_channel_sample(ch0, h0, idx0, h2, h3, frac, sample)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_mono(sample, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scaled = sample * cursor.linear_gain * env;
                            left = scaled * mono_gain_l;
                            right = scaled * mono_gain_r;
                        } else {
                            float sample_l = 0.0F;
                            float sample_r = 0.0F;
                            if (!hermite4_channel_sample(ch0, h0, idx0, h2, h3, frac, sample_l) ||
                                !hermite4_channel_sample(ch1, h0, idx0, h2, h3, frac, sample_r)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scale = cursor.linear_gain * env;
                            left = sample_l * scale * stereo_gain_l;
                            right = sample_r * scale * stereo_gain_r;
                        }
                    }

                    pos += cursor.phase_increment;
                    if (pos > effective_end) {
                        pos = effective_end;
                    }
                } else if constexpr (FilterEnabled) {
                    // B-01: Preserve SVF resonant tail after non-looping sample exhaustion
                    // by continuing to clock the filter with zero input while the slot is active.
                    if (asset->channel_count == 1U) {
                        float sample = 0.0F;
                        const PlaybackErrorCode f_err = filter_mono(sample, env);
                        if (f_err != PlaybackErrorCode::None) {
                            return f_err;
                        }
                        const float scaled = sample * cursor.linear_gain * env;
                        left = scaled * mono_gain_l;
                        right = scaled * mono_gain_r;
                    } else {
                        float sample_l = 0.0F;
                        float sample_r = 0.0F;
                        const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                        if (f_err != PlaybackErrorCode::None) {
                            return f_err;
                        }
                        const float scale = cursor.linear_gain * env;
                        left = sample_l * scale * stereo_gain_l;
                        right = sample_r * scale * stereo_gain_r;
                    }
                }
            }

            if (!std::isfinite(left) || !std::isfinite(right)) {
                return PlaybackErrorCode::NonFiniteOutput;
            }
            const float sum_l = out_left[f] + left;
            const float sum_r = out_right[f] + right;
            if (!std::isfinite(sum_l) || !std::isfinite(sum_r)) {
                return PlaybackErrorCode::NonFiniteOutput;
            }

            out_left[f] = sum_l;
            out_right[f] = sum_r;
            }
            return PlaybackErrorCode::None;
        };

        const PlaybackErrorCode loop_err = filter_enabled
            ? run_frame_loop.template operator()<true>()
            : run_frame_loop.template operator()<false>();
        if (loop_err != PlaybackErrorCode::None) {
            return loop_err;
        }

        cursor.position_frames = pos;

        if (engine.slot_voice_id(slot_index) == 0U) {
            cursor = SampleCursor{};
        }
    }

    return PlaybackErrorCode::None;
}

PlaybackErrorCode render_active_voices_routed(
    VoiceEngine& engine,
    const SampleBank& bank,
    const std::span<SampleCursor> cursors,
    const std::span<float> envelope_scratch,
    const BusRoutingPlan& routing_plan,
    BusMixerState& mixer_state,
    const std::size_t frame_count,
    const InterpolationMode interpolation_mode,
    const ResamplerTable* const resampler_table,
    const VelocityCurveConfig& velocity_config,
    const std::span<VoiceFilterState> filter_states,
    const VoiceFilterConfig& filter_config) noexcept {
    if (validate_filter_config(filter_config) != FilterErrorCode::None) {
        return PlaybackErrorCode::InvalidFilterConfig;
    }
    const PlaybackErrorCode vel_cfg_err = validate_velocity_curve_config(velocity_config);
    if (vel_cfg_err != PlaybackErrorCode::None) {
        return vel_cfg_err;
    }
    if (!is_valid_interpolation_mode(interpolation_mode)) {
        return PlaybackErrorCode::InvalidInterpolationMode;
    }
    if (interpolation_mode == InterpolationMode::WindowedSinc32 && resampler_table == nullptr) {
        return PlaybackErrorCode::MissingResamplerTable;
    }
    if (engine.sample_rate() != static_cast<double>(kOfflineOutputSampleRate)) {
        return PlaybackErrorCode::UnsupportedSampleRate;
    }

    const BusMixerErrorCode plan_err =
        detail::validate_bus_routing_plan_and_state(routing_plan, mixer_state, true);
    if (plan_err != BusMixerErrorCode::None) {
        if (plan_err == BusMixerErrorCode::NonFiniteOutput) {
            return PlaybackErrorCode::NonFiniteOutput;
        }
        if (plan_err == BusMixerErrorCode::AuxProcessingUnavailable) {
            return PlaybackErrorCode::AuxProcessingUnavailable;
        }
        return PlaybackErrorCode::InvalidBufferSize;
    }

    const bool filter_enabled = filter_config.enabled;
    const std::size_t max_voices = engine.max_voices();
    if (cursors.size() != max_voices ||
        mixer_state.voice_routing.size() != max_voices ||
        envelope_scratch.size() < frame_count ||
        frame_count > mixer_state.block_size ||
        (filter_enabled && filter_states.size() != max_voices)) {
        return PlaybackErrorCode::InvalidBufferSize;
    }

    // Pass 1: Strict zero-mutation preflight across every slot.
    for (std::size_t slot_index = 0U; slot_index < max_voices; ++slot_index) {
        const VoiceId current_id = engine.slot_voice_id(slot_index);
        if (current_id == 0U) {
            continue;
        }

        const std::optional<VoiceSnapshot> snapshot = engine.voice_snapshot_at_slot(slot_index);
        if (!detail::is_valid_active_voice_snapshot(snapshot, slot_index, current_id)) {
            return PlaybackErrorCode::InvalidCursorState;
        }

        const std::size_t group_index = snapshot->zone.group_index;
        if (group_index >= routing_plan.group_count ||
            static_cast<std::size_t>(routing_plan.group_to_bus[group_index]) >= routing_plan.source_bus_count) {
            return PlaybackErrorCode::InvalidCursorState;
        }

        const SampleCursor& cursor = cursors[slot_index];
        const VoiceRoutingState& routing = mixer_state.voice_routing[slot_index];
        if (cursor.voice_id != routing.voice_id) {
            return PlaybackErrorCode::InvalidCursorState;
        }

        if (cursor.voice_id != current_id) {
            SampleCursor candidate{};
            const PlaybackErrorCode init_err =
                initialize_sample_cursor(candidate, *snapshot, bank, velocity_config);
            if (init_err != PlaybackErrorCode::None) {
                return init_err;
            }
        } else {
            if (routing.group_index != group_index) {
                return PlaybackErrorCode::InvalidCursorState;
            }
            if (!std::isfinite(cursor.position_frames) || cursor.position_frames < 0.0 ||
                !std::isfinite(cursor.phase_increment) || cursor.phase_increment < 0.0 ||
                !std::isfinite(cursor.linear_gain) || cursor.linear_gain < 0.0F ||
                !std::isfinite(cursor.pan) || cursor.pan < -1.0F || cursor.pan > 1.0F) {
                return PlaybackErrorCode::InvalidCursorState;
            }
            if (cursor.zone_index != snapshot->zone.zone_index) {
                return PlaybackErrorCode::InvalidCursorState;
            }

            const ZoneAssetBinding* binding = nullptr;
            const BoundedSampleAsset* asset = nullptr;
            const PlaybackErrorCode validate_err = validate_binding_and_asset(
                bank, cursor.zone_index, cursor.asset_index, binding, asset);
            if (validate_err != PlaybackErrorCode::None) {
                return validate_err;
            }

            const float* ch0 = bank.asset_channel_data(cursor.asset_index, 0U);
            const float* ch1 = asset->channel_count == 2U
                ? bank.asset_channel_data(cursor.asset_index, 1U)
                : nullptr;
            if (ch0 == nullptr || (asset->channel_count == 2U && ch1 == nullptr)) {
                return PlaybackErrorCode::InvalidAsset;
            }

            if (filter_enabled && filter_states[slot_index].voice_id == current_id) {
                const VoiceFilterState& fs = filter_states[slot_index];
                if (!std::isfinite(fs.ch[0].ic1eq) || !std::isfinite(fs.ch[0].ic2eq)) {
                    return PlaybackErrorCode::NonFiniteOutput;
                }
                if (asset->channel_count == 2U &&
                    (!std::isfinite(fs.ch[1].ic1eq) || !std::isfinite(fs.ch[1].ic2eq))) {
                    return PlaybackErrorCode::NonFiniteOutput;
                }
            }
        }
    }

    // Pass 2: Clear scratch buffers and render all slots.
    if (routing_plan.any_group_filter_enabled) {
        for (std::size_t g = 0U; g < routing_plan.group_count; ++g) {
            const std::size_t offset = g * mixer_state.block_size;
            std::fill_n(mixer_state.group_left.data() + offset, frame_count, 0.0F);
            std::fill_n(mixer_state.group_right.data() + offset, frame_count, 0.0F);
        }
    }
    for (std::size_t b = 0U; b < routing_plan.source_bus_count; ++b) {
        const std::size_t offset = b * mixer_state.block_size;
        std::fill_n(mixer_state.bus_left.data() + offset, frame_count, 0.0F);
        std::fill_n(mixer_state.bus_right.data() + offset, frame_count, 0.0F);
    }

    if (frame_count == 0U) {
        return PlaybackErrorCode::None;
    }

    const std::span<float> env_span = envelope_scratch.first(frame_count);

    for (std::size_t slot_index = 0U; slot_index < max_voices; ++slot_index) {
        const VoiceId current_id = engine.slot_voice_id(slot_index);
        SampleCursor& cursor = cursors[slot_index];
        VoiceRoutingState& routing = mixer_state.voice_routing[slot_index];

        if (current_id == 0U) {
            cursor = SampleCursor{};
            routing = VoiceRoutingState{};
            if (filter_enabled) {
                filter_states[slot_index] = VoiceFilterState{};
            }
            continue;
        }

        const std::optional<VoiceSnapshot> snapshot = engine.voice_snapshot_at_slot(slot_index);
        const bool needs_replace =
            (cursor.voice_id != current_id) || (routing.voice_id != current_id);
        if (needs_replace) {
            const PlaybackErrorCode init_err =
                initialize_sample_cursor(cursor, *snapshot, bank, velocity_config);
            if (init_err != PlaybackErrorCode::None) {
                return init_err;
            }
            routing.voice_id = current_id;
            routing.group_index = snapshot->zone.group_index;
            if (filter_enabled) {
                filter_states[slot_index] = VoiceFilterState{};
                filter_states[slot_index].voice_id = current_id;
            }
        } else if (filter_enabled && filter_states[slot_index].voice_id != current_id) {
            filter_states[slot_index] = VoiceFilterState{};
            filter_states[slot_index].voice_id = current_id;
        }

        std::uint8_t voice_velocity = 127U;
        std::uint8_t voice_midi_key = 60U;
        std::uint8_t voice_root_key = 60U;
        VoiceFilterState* filter_state = nullptr;
        if (filter_enabled) {
            voice_velocity = snapshot->note_on_velocity;
            voice_midi_key = snapshot->midi_key;
            voice_root_key = snapshot->zone.root_key;
            filter_state = &filter_states[slot_index];
        }

        const ZoneAssetBinding* binding = nullptr;
        const BoundedSampleAsset* asset = nullptr;
        const PlaybackErrorCode validate_err = validate_binding_and_asset(
            bank, cursor.zone_index, cursor.asset_index, binding, asset);
        if (validate_err != PlaybackErrorCode::None) {
            return validate_err;
        }

        if (!engine.advance_slot_envelope(slot_index, env_span)) {
            cursor = SampleCursor{};
            routing = VoiceRoutingState{};
            return PlaybackErrorCode::InvalidCursorState;
        }

        const float* ch0 = bank.asset_channel_data(cursor.asset_index, 0U);
        const float* ch1 = asset->channel_count == 2U
            ? bank.asset_channel_data(cursor.asset_index, 1U)
            : nullptr;
        if (ch0 == nullptr || (asset->channel_count == 2U && ch1 == nullptr)) {
            return PlaybackErrorCode::InvalidAsset;
        }

        float* dest_left = nullptr;
        float* dest_right = nullptr;
        if (routing_plan.any_group_filter_enabled) {
            const std::size_t g_offset = routing.group_index * mixer_state.block_size;
            dest_left = mixer_state.group_left.data() + g_offset;
            dest_right = mixer_state.group_right.data() + g_offset;
        } else {
            const std::size_t bus_index =
                static_cast<std::size_t>(routing_plan.group_to_bus[routing.group_index]);
            const std::size_t b_offset = bus_index * mixer_state.block_size;
            dest_left = mixer_state.bus_left.data() + b_offset;
            dest_right = mixer_state.bus_right.data() + b_offset;
        }

        const double effective_end = static_cast<double>(binding->effective_end);
        const double loop_start = static_cast<double>(binding->loop_start_frame);
        const double loop_end = static_cast<double>(binding->loop_end_frame);
        const double loop_len = loop_end - loop_start;
        const std::size_t start_u = static_cast<std::size_t>(binding->sample_start);
        const std::size_t end_u = static_cast<std::size_t>(binding->effective_end);
        const std::size_t lstart_u = static_cast<std::size_t>(binding->loop_start_frame);
        const std::size_t lend_u = static_cast<std::size_t>(binding->loop_end_frame);
        const bool use_hermite = (interpolation_mode == InterpolationMode::CubicHermite4);
        const bool use_sinc32 = (interpolation_mode == InterpolationMode::WindowedSinc32);
        const std::size_t sinc_band =
            use_sinc32 ? ResamplerTable::select_band(cursor.phase_increment) : 0U;

        float mono_gain_l = 0.0F;
        float mono_gain_r = 0.0F;
        float stereo_gain_l = 0.0F;
        float stereo_gain_r = 0.0F;
        if (asset->channel_count == 1U) {
            const double angle =
                (static_cast<double>(cursor.pan) + 1.0) * (std::numbers::pi / 4.0);
            mono_gain_l = static_cast<float>(std::cos(angle));
            mono_gain_r = static_cast<float>(std::sin(angle));
        } else {
            stereo_gain_l = std::min(1.0F, 1.0F - cursor.pan);
            stereo_gain_r = std::min(1.0F, 1.0F + cursor.pan);
        }

        const auto map_filter_error = [](const FilterErrorCode err) noexcept {
            return err == FilterErrorCode::InvalidConfig
                ? PlaybackErrorCode::InvalidFilterConfig
                : PlaybackErrorCode::NonFiniteOutput;
        };
        double pos = cursor.position_frames;

        const auto run_frame_loop = [&]<bool FilterEnabled>() noexcept -> PlaybackErrorCode {
            const auto filter_mono = [&](float& sample, const float env) noexcept -> PlaybackErrorCode {
                if constexpr (!FilterEnabled) {
                    (void)sample;
                    (void)env;
                    return PlaybackErrorCode::None;
                } else {
                    const double fc_hz = compute_target_cutoff_hz(
                        filter_config, voice_velocity, env, voice_midi_key, voice_root_key);
                    const FilterErrorCode f_err = process_svf_sample(
                        sample, filter_state->ch[0], filter_config.mode,
                        fc_hz, static_cast<double>(filter_config.resonance_q), sample);
                    return f_err == FilterErrorCode::None
                        ? PlaybackErrorCode::None
                        : map_filter_error(f_err);
                }
            };
            const auto filter_stereo = [&](float& sample_l, float& sample_r, const float env) noexcept -> PlaybackErrorCode {
                if constexpr (!FilterEnabled) {
                    (void)sample_l;
                    (void)sample_r;
                    (void)env;
                    return PlaybackErrorCode::None;
                } else {
                    const double fc_hz = compute_target_cutoff_hz(
                        filter_config, voice_velocity, env, voice_midi_key, voice_root_key);
                    const double q = static_cast<double>(filter_config.resonance_q);
                    const FilterErrorCode err_l = process_svf_sample(
                        sample_l, filter_state->ch[0], filter_config.mode, fc_hz, q, sample_l);
                    if (err_l != FilterErrorCode::None) {
                        return map_filter_error(err_l);
                    }
                    const FilterErrorCode err_r = process_svf_sample(
                        sample_r, filter_state->ch[1], filter_config.mode, fc_hz, q, sample_r);
                    return err_r == FilterErrorCode::None
                        ? PlaybackErrorCode::None
                        : map_filter_error(err_r);
                }
            };

            for (std::size_t f = 0U; f < frame_count; ++f) {
                const float env = env_span[f];
                if (!std::isfinite(env)) {
                    return PlaybackErrorCode::NonFiniteOutput;
                }

                float left = 0.0F;
                float right = 0.0F;

                if (binding->loop_enabled) {
                    if (pos >= loop_end) {
                        pos = loop_start + std::fmod(pos - loop_start, loop_len);
                        if (pos >= loop_end || pos < loop_start) {
                            pos = loop_start;
                        }
                    }

                    const std::size_t idx0 = static_cast<std::size_t>(pos);
                    const double frac = pos - static_cast<double>(idx0);

                    if (use_sinc32) {
                        if (asset->channel_count == 1U) {
                            float sample = 0.0F;
                            if (!sinc32_channel_sample(
                                    ch0, start_u, end_u, lstart_u, lend_u, true,
                                    idx0, frac, sinc_band, *resampler_table, sample)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_mono(sample, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scaled = sample * cursor.linear_gain * env;
                            left = scaled * mono_gain_l;
                            right = scaled * mono_gain_r;
                        } else {
                            float sample_l = 0.0F;
                            float sample_r = 0.0F;
                            if (!sinc32_channel_sample(
                                    ch0, start_u, end_u, lstart_u, lend_u, true,
                                    idx0, frac, sinc_band, *resampler_table, sample_l) ||
                                !sinc32_channel_sample(
                                    ch1, start_u, end_u, lstart_u, lend_u, true,
                                    idx0, frac, sinc_band, *resampler_table, sample_r)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scale = cursor.linear_gain * env;
                            left = sample_l * scale * stereo_gain_l;
                            right = sample_r * scale * stereo_gain_r;
                        }
                    } else if (!use_hermite) {
                        const std::size_t idx1 =
                            (idx0 + 1U < lend_u) ? (idx0 + 1U) : lstart_u;
                        if (asset->channel_count == 1U) {
                            float sample = 0.0F;
                            if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_mono(sample, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scaled = sample * cursor.linear_gain * env;
                            left = scaled * mono_gain_l;
                            right = scaled * mono_gain_r;
                        } else {
                            float sample_l = 0.0F;
                            float sample_r = 0.0F;
                            if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample_l) ||
                                !lerp_channel_sample(ch1, idx0, idx1, frac, sample_r)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scale = cursor.linear_gain * env;
                            left = sample_l * scale * stereo_gain_l;
                            right = sample_r * scale * stereo_gain_r;
                        }
                    } else {
                        std::size_t h0 = 0U;
                        std::size_t h2 = 0U;
                        std::size_t h3 = 0U;
                        if (idx0 >= lstart_u && idx0 < lend_u) {
                            compute_loop_hermite_taps(lstart_u, lend_u, idx0, h0, h2, h3);
                        } else {
                            compute_clamped_hermite_taps(start_u, end_u, idx0, h0, h2, h3);
                        }
                        if (asset->channel_count == 1U) {
                            float sample = 0.0F;
                            if (!hermite4_channel_sample(ch0, h0, idx0, h2, h3, frac, sample)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_mono(sample, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scaled = sample * cursor.linear_gain * env;
                            left = scaled * mono_gain_l;
                            right = scaled * mono_gain_r;
                        } else {
                            float sample_l = 0.0F;
                            float sample_r = 0.0F;
                            if (!hermite4_channel_sample(ch0, h0, idx0, h2, h3, frac, sample_l) ||
                                !hermite4_channel_sample(ch1, h0, idx0, h2, h3, frac, sample_r)) {
                                return PlaybackErrorCode::NonFiniteSample;
                            }
                            const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scale = cursor.linear_gain * env;
                            left = sample_l * scale * stereo_gain_l;
                            right = sample_r * scale * stereo_gain_r;
                        }
                    }

                    pos += cursor.phase_increment;
                } else {
                    if (pos < effective_end) {
                        const std::size_t idx0 = static_cast<std::size_t>(pos);
                        const double frac = pos - static_cast<double>(idx0);

                        if (use_sinc32) {
                            if (asset->channel_count == 1U) {
                                float sample = 0.0F;
                                if (!sinc32_channel_sample(
                                        ch0, start_u, end_u, lstart_u, lend_u, false,
                                        idx0, frac, sinc_band, *resampler_table, sample)) {
                                    return PlaybackErrorCode::NonFiniteSample;
                                }
                                const PlaybackErrorCode f_err = filter_mono(sample, env);
                                if (f_err != PlaybackErrorCode::None) {
                                    return f_err;
                                }
                                const float scaled = sample * cursor.linear_gain * env;
                                left = scaled * mono_gain_l;
                                right = scaled * mono_gain_r;
                            } else {
                                float sample_l = 0.0F;
                                float sample_r = 0.0F;
                                if (!sinc32_channel_sample(
                                        ch0, start_u, end_u, lstart_u, lend_u, false,
                                        idx0, frac, sinc_band, *resampler_table, sample_l) ||
                                    !sinc32_channel_sample(
                                        ch1, start_u, end_u, lstart_u, lend_u, false,
                                        idx0, frac, sinc_band, *resampler_table, sample_r)) {
                                    return PlaybackErrorCode::NonFiniteSample;
                                }
                                const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                                if (f_err != PlaybackErrorCode::None) {
                                    return f_err;
                                }
                                const float scale = cursor.linear_gain * env;
                                left = sample_l * scale * stereo_gain_l;
                                right = sample_r * scale * stereo_gain_r;
                            }
                        } else if (!use_hermite) {
                            const std::size_t idx1 =
                                (idx0 + 1U < end_u) ? (idx0 + 1U) : idx0;
                            if (asset->channel_count == 1U) {
                                float sample = 0.0F;
                                if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample)) {
                                    return PlaybackErrorCode::NonFiniteSample;
                                }
                                const PlaybackErrorCode f_err = filter_mono(sample, env);
                                if (f_err != PlaybackErrorCode::None) {
                                    return f_err;
                                }
                                const float scaled = sample * cursor.linear_gain * env;
                                left = scaled * mono_gain_l;
                                right = scaled * mono_gain_r;
                            } else {
                                float sample_l = 0.0F;
                                float sample_r = 0.0F;
                                if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample_l) ||
                                    !lerp_channel_sample(ch1, idx0, idx1, frac, sample_r)) {
                                    return PlaybackErrorCode::NonFiniteSample;
                                }
                                const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                                if (f_err != PlaybackErrorCode::None) {
                                    return f_err;
                                }
                                const float scale = cursor.linear_gain * env;
                                left = sample_l * scale * stereo_gain_l;
                                right = sample_r * scale * stereo_gain_r;
                            }
                        } else {
                            std::size_t h0 = 0U;
                            std::size_t h2 = 0U;
                            std::size_t h3 = 0U;
                            compute_clamped_hermite_taps(start_u, end_u, idx0, h0, h2, h3);
                            if (asset->channel_count == 1U) {
                                float sample = 0.0F;
                                if (!hermite4_channel_sample(ch0, h0, idx0, h2, h3, frac, sample)) {
                                    return PlaybackErrorCode::NonFiniteSample;
                                }
                                const PlaybackErrorCode f_err = filter_mono(sample, env);
                                if (f_err != PlaybackErrorCode::None) {
                                    return f_err;
                                }
                                const float scaled = sample * cursor.linear_gain * env;
                                left = scaled * mono_gain_l;
                                right = scaled * mono_gain_r;
                            } else {
                                float sample_l = 0.0F;
                                float sample_r = 0.0F;
                                if (!hermite4_channel_sample(ch0, h0, idx0, h2, h3, frac, sample_l) ||
                                    !hermite4_channel_sample(ch1, h0, idx0, h2, h3, frac, sample_r)) {
                                    return PlaybackErrorCode::NonFiniteSample;
                                }
                                const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                                if (f_err != PlaybackErrorCode::None) {
                                    return f_err;
                                }
                                const float scale = cursor.linear_gain * env;
                                left = sample_l * scale * stereo_gain_l;
                                right = sample_r * scale * stereo_gain_r;
                            }
                        }

                        pos += cursor.phase_increment;
                        if (pos > effective_end) {
                            pos = effective_end;
                        }
                    } else if constexpr (FilterEnabled) {
                        if (asset->channel_count == 1U) {
                            float sample = 0.0F;
                            const PlaybackErrorCode f_err = filter_mono(sample, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scaled = sample * cursor.linear_gain * env;
                            left = scaled * mono_gain_l;
                            right = scaled * mono_gain_r;
                        } else {
                            float sample_l = 0.0F;
                            float sample_r = 0.0F;
                            const PlaybackErrorCode f_err = filter_stereo(sample_l, sample_r, env);
                            if (f_err != PlaybackErrorCode::None) {
                                return f_err;
                            }
                            const float scale = cursor.linear_gain * env;
                            left = sample_l * scale * stereo_gain_l;
                            right = sample_r * scale * stereo_gain_r;
                        }
                    }
                }

                if (!std::isfinite(left) || !std::isfinite(right)) {
                    return PlaybackErrorCode::NonFiniteOutput;
                }
                const float sum_l = dest_left[f] + left;
                const float sum_r = dest_right[f] + right;
                if (!std::isfinite(sum_l) || !std::isfinite(sum_r)) {
                    return PlaybackErrorCode::NonFiniteOutput;
                }

                dest_left[f] = sum_l;
                dest_right[f] = sum_r;
            }
            return PlaybackErrorCode::None;
        };

        const PlaybackErrorCode loop_err = filter_enabled
            ? run_frame_loop.template operator()<true>()
            : run_frame_loop.template operator()<false>();
        if (loop_err != PlaybackErrorCode::None) {
            return loop_err;
        }

        cursor.position_frames = pos;

        if (engine.slot_voice_id(slot_index) == 0U) {
            cursor = SampleCursor{};
            routing = VoiceRoutingState{};
        }
    }

    return PlaybackErrorCode::None;
}

} // namespace kestrel

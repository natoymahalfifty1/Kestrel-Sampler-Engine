#include "kestrel/sample_cursor.hpp"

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

} // namespace

PlaybackErrorCode initialize_sample_cursor(
    SampleCursor& cursor,
    const VoiceSnapshot& snapshot,
    const SampleBank& bank,
    const double output_sample_rate) noexcept {
    cursor = SampleCursor{};

    if (!snapshot.active || snapshot.voice_id == 0U ||
        !std::isfinite(output_sample_rate) || output_sample_rate <= 0.0) {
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

    const double position_frames = static_cast<double>(binding->sample_start);
    const double semitones =
        static_cast<double>(snapshot.zone.semitone_offset) +
        static_cast<double>(snapshot.zone.tuning_cents) / 100.0;
    const double phase_increment =
        (static_cast<double>(asset->sample_rate) / output_sample_rate) *
        std::exp2(semitones / 12.0);
    const float linear_gain = std::pow(
        10.0F, (snapshot.zone.zone_gain_db + snapshot.zone.group_gain_db) / 20.0F);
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
    const double output_sample_rate) noexcept {
    const std::size_t frame_count = out_left.size();
    if (out_right.size() != frame_count ||
        envelope_scratch.size() < frame_count ||
        cursors.size() != engine.max_voices() ||
        !std::isfinite(output_sample_rate) || output_sample_rate <= 0.0) {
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
            continue;
        }

        // Immediate replacement on VoiceId change (hard-cut steal policy, Section 6.4).
        if (cursor.voice_id != current_id) {
            const std::optional<VoiceSnapshot> snapshot = engine.voice_snapshot_at_slot(slot_index);
            if (!snapshot.has_value()) {
                cursor = SampleCursor{};
                return PlaybackErrorCode::InvalidCursorState;
            }
            const PlaybackErrorCode init_err =
                initialize_sample_cursor(cursor, *snapshot, bank, output_sample_rate);
            if (init_err != PlaybackErrorCode::None) {
                return init_err;
            }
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

        double pos = cursor.position_frames;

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
                const std::size_t idx1 =
                    (idx0 + 1U < static_cast<std::size_t>(binding->loop_end_frame))
                        ? (idx0 + 1U)
                        : static_cast<std::size_t>(binding->loop_start_frame);

                if (asset->channel_count == 1U) {
                    float sample = 0.0F;
                    if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample)) {
                        return PlaybackErrorCode::NonFiniteSample;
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
                    const float scale = cursor.linear_gain * env;
                    left = sample_l * scale * stereo_gain_l;
                    right = sample_r * scale * stereo_gain_r;
                }

                pos += cursor.phase_increment;
            } else {
                if (pos < effective_end) {
                    const std::size_t idx0 = static_cast<std::size_t>(pos);
                    const double frac = pos - static_cast<double>(idx0);
                    const std::size_t idx1 =
                        (idx0 + 1U < static_cast<std::size_t>(binding->effective_end))
                            ? (idx0 + 1U)
                            : idx0;

                    if (asset->channel_count == 1U) {
                        float sample = 0.0F;
                        if (!lerp_channel_sample(ch0, idx0, idx1, frac, sample)) {
                            return PlaybackErrorCode::NonFiniteSample;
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
                        const float scale = cursor.linear_gain * env;
                        left = sample_l * scale * stereo_gain_l;
                        right = sample_r * scale * stereo_gain_r;
                    }

                    pos += cursor.phase_increment;
                    if (pos > effective_end) {
                        pos = effective_end;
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

        cursor.position_frames = pos;

        if (engine.slot_voice_id(slot_index) == 0U) {
            cursor = SampleCursor{};
        }
    }

    return PlaybackErrorCode::None;
}

} // namespace kestrel

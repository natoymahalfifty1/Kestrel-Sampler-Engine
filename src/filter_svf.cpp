#include "kestrel/filter_svf.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kestrel {

namespace {

[[nodiscard]] bool is_valid_filter_mode(const FilterMode mode) noexcept {
    return mode == FilterMode::LowPass ||
           mode == FilterMode::HighPass ||
           mode == FilterMode::BandPass;
}

} // namespace

FilterErrorCode validate_filter_config(const VoiceFilterConfig& config) noexcept {
    if (!is_valid_filter_mode(config.mode)) {
        return FilterErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.cutoff_hz) ||
        config.cutoff_hz < kMinFilterCutoffHz ||
        config.cutoff_hz > kMaxFilterCutoffHz) {
        return FilterErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.resonance_q) ||
        config.resonance_q < kMinFilterQ ||
        config.resonance_q > kMaxFilterQ) {
        return FilterErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.velocity_to_cutoff_oct) ||
        config.velocity_to_cutoff_oct < -kMaxFilterModOctaves ||
        config.velocity_to_cutoff_oct > kMaxFilterModOctaves) {
        return FilterErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.envelope_to_cutoff_oct) ||
        config.envelope_to_cutoff_oct < -kMaxFilterModOctaves ||
        config.envelope_to_cutoff_oct > kMaxFilterModOctaves) {
        return FilterErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.key_track) ||
        config.key_track < kMinFilterKeyTrack ||
        config.key_track > kMaxFilterKeyTrack) {
        return FilterErrorCode::InvalidConfig;
    }
    return FilterErrorCode::None;
}

FilterErrorCode validate_static_filter_config(const StaticFilterConfig& config) noexcept {
    if (!is_valid_filter_mode(config.mode)) {
        return FilterErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.cutoff_hz) ||
        config.cutoff_hz < kMinFilterCutoffHz ||
        config.cutoff_hz > kMaxFilterCutoffHz) {
        return FilterErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.resonance_q) ||
        config.resonance_q < kMinFilterQ ||
        config.resonance_q > kMaxFilterQ) {
        return FilterErrorCode::InvalidConfig;
    }
    return FilterErrorCode::None;
}

double compute_target_cutoff_hz(
    const VoiceFilterConfig& config,
    const std::uint8_t midi_velocity,
    const float envelope_level,
    const std::uint8_t midi_key,
    const std::uint8_t root_key) noexcept {
    const double v_norm = static_cast<double>(midi_velocity) / 127.0;
    const double e = static_cast<double>(envelope_level);
    const double key_oct =
        static_cast<double>(static_cast<int>(midi_key) - static_cast<int>(root_key)) / 12.0;

    const double mod_oct =
        static_cast<double>(config.velocity_to_cutoff_oct) * v_norm +
        static_cast<double>(config.envelope_to_cutoff_oct) * e +
        static_cast<double>(config.key_track) * key_oct;

    const double fc_raw = static_cast<double>(config.cutoff_hz) * std::exp2(mod_oct);
    return std::clamp(
        fc_raw,
        static_cast<double>(kMinFilterCutoffHz),
        static_cast<double>(kMaxFilterCutoffHz));
}

FilterErrorCode process_svf_sample(
    const float input,
    SvfChannelState& state,
    const FilterMode mode,
    const double cutoff_hz,
    const double resonance_q,
    float& out_sample) noexcept {
    if (!is_valid_filter_mode(mode)) {
        return FilterErrorCode::InvalidConfig;
    }
    if (!std::isfinite(input) ||
        !std::isfinite(cutoff_hz) ||
        !std::isfinite(resonance_q) ||
        !std::isfinite(state.ic1eq) ||
        !std::isfinite(state.ic2eq)) {
        return FilterErrorCode::NonFinite;
    }
    if (cutoff_hz < static_cast<double>(kMinFilterCutoffHz) ||
        cutoff_hz > static_cast<double>(kMaxFilterCutoffHz) ||
        resonance_q < static_cast<double>(kMinFilterQ) ||
        resonance_q > static_cast<double>(kMaxFilterQ)) {
        return FilterErrorCode::InvalidConfig;
    }

    const double v0 = static_cast<double>(input);
    const double g = std::tan(std::numbers::pi * cutoff_hz / kFilterSampleRateHz);
    const double k = 1.0 / resonance_q;
    const double a1 = 1.0 / (1.0 + g * (g + k));
    const double a2 = g * a1;
    const double a3 = g * a2;

    const double v3 = v0 - state.ic2eq;
    const double v1 = a1 * state.ic1eq + a2 * v3;
    const double v2 = state.ic2eq + a2 * state.ic1eq + a3 * v3;

    double next_ic1 = 2.0 * v1 - state.ic1eq;
    double next_ic2 = 2.0 * v2 - state.ic2eq;

    double y = 0.0;
    switch (mode) {
    case FilterMode::LowPass:
        y = v2;
        break;
    case FilterMode::HighPass:
        y = v0 - k * v1 - v2;
        break;
    case FilterMode::BandPass:
        y = k * v1;
        break;
    }

    if (!std::isfinite(next_ic1) || !std::isfinite(next_ic2) || !std::isfinite(y)) {
        return FilterErrorCode::NonFinite;
    }

    if (std::fabs(next_ic1) < kFilterDenormalThreshold) {
        next_ic1 = 0.0;
    }
    if (std::fabs(next_ic2) < kFilterDenormalThreshold) {
        next_ic2 = 0.0;
    }

    const float out_f = static_cast<float>(y);
    if (!std::isfinite(out_f)) {
        return FilterErrorCode::NonFinite;
    }

    state.ic1eq = next_ic1;
    state.ic2eq = next_ic2;
    out_sample = out_f;
    return FilterErrorCode::None;
}

} // namespace kestrel

#include "kestrel/dsp_compressor.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace kestrel {
namespace {

constexpr double kLog10Of2 = 0.30102999566398119521;
constexpr double kLog2Of10Div20 = 0.16609640474436811739;
constexpr double kDenormalFlushThreshold = 1e-30;

} // namespace

CompressorErrorCode validate_compressor_config(const CompressorConfig& config) noexcept {
    if (!std::isfinite(config.threshold_db) ||
        config.threshold_db < kMinCompThresholdDb ||
        config.threshold_db > kMaxCompThresholdDb) {
        return CompressorErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.ratio) ||
        config.ratio < kMinCompRatio ||
        config.ratio > kMaxCompRatio) {
        return CompressorErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.attack_ms) ||
        config.attack_ms < kMinCompAttackMs ||
        config.attack_ms > kMaxCompAttackMs) {
        return CompressorErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.release_ms) ||
        config.release_ms < kMinCompReleaseMs ||
        config.release_ms > kMaxCompReleaseMs) {
        return CompressorErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.knee_width_db) ||
        config.knee_width_db < kMinCompKneeDb ||
        config.knee_width_db > kMaxCompKneeDb) {
        return CompressorErrorCode::InvalidConfig;
    }
    if (!std::isfinite(config.makeup_gain_db) ||
        config.makeup_gain_db < kMinCompMakeupDb ||
        config.makeup_gain_db > kMaxCompMakeupDb) {
        return CompressorErrorCode::InvalidConfig;
    }
    return CompressorErrorCode::None;
}

CompressorErrorCode resolve_compressor_config(
    const CompressorConfig& config,
    ResolvedCompressorConfig& out_resolved) noexcept {
    if (validate_compressor_config(config) != CompressorErrorCode::None) {
        return CompressorErrorCode::InvalidConfig;
    }

    ResolvedCompressorConfig resolved{};
    resolved.enabled = config.enabled;
    resolved.threshold_db = static_cast<double>(config.threshold_db);
    resolved.ratio = static_cast<double>(config.ratio);
    resolved.slope_factor = 1.0 - 1.0 / resolved.ratio;
    resolved.knee_width_db = static_cast<double>(config.knee_width_db);
    resolved.alpha_attack = std::exp(
        -1.0 / (static_cast<double>(kCompSampleRateHz) * static_cast<double>(config.attack_ms) * 1e-3));
    resolved.alpha_release = std::exp(
        -1.0 / (static_cast<double>(kCompSampleRateHz) * static_cast<double>(config.release_ms) * 1e-3));
    resolved.makeup_linear = std::pow(10.0, static_cast<double>(config.makeup_gain_db) / 20.0);

    if (validate_resolved_compressor(resolved) != CompressorErrorCode::None) {
        return CompressorErrorCode::InvalidConfig;
    }
    out_resolved = resolved;
    return CompressorErrorCode::None;
}

CompressorErrorCode validate_resolved_compressor(
    const ResolvedCompressorConfig& resolved) noexcept {
    if (!std::isfinite(resolved.threshold_db) ||
        resolved.threshold_db < static_cast<double>(kMinCompThresholdDb) ||
        resolved.threshold_db > static_cast<double>(kMaxCompThresholdDb)) {
        return CompressorErrorCode::InvalidConfig;
    }
    if (!std::isfinite(resolved.ratio) ||
        resolved.ratio < static_cast<double>(kMinCompRatio) ||
        resolved.ratio > static_cast<double>(kMaxCompRatio)) {
        return CompressorErrorCode::InvalidConfig;
    }
    const double expected_slope = 1.0 - 1.0 / resolved.ratio;
    if (!std::isfinite(resolved.slope_factor) ||
        std::abs(resolved.slope_factor - expected_slope) > 1e-12) {
        return CompressorErrorCode::InvalidConfig;
    }
    if (!std::isfinite(resolved.knee_width_db) ||
        resolved.knee_width_db < static_cast<double>(kMinCompKneeDb) ||
        resolved.knee_width_db > static_cast<double>(kMaxCompKneeDb)) {
        return CompressorErrorCode::InvalidConfig;
    }

    const double min_alpha_atk = std::exp(
        -1.0 / (static_cast<double>(kCompSampleRateHz) * static_cast<double>(kMinCompAttackMs) * 1e-3));
    const double max_alpha_atk = std::exp(
        -1.0 / (static_cast<double>(kCompSampleRateHz) * static_cast<double>(kMaxCompAttackMs) * 1e-3));
    if (!std::isfinite(resolved.alpha_attack) ||
        resolved.alpha_attack < min_alpha_atk - 1e-12 ||
        resolved.alpha_attack > max_alpha_atk + 1e-12 ||
        resolved.alpha_attack <= 0.0 ||
        resolved.alpha_attack >= 1.0) {
        return CompressorErrorCode::InvalidConfig;
    }

    const double min_alpha_rel = std::exp(
        -1.0 / (static_cast<double>(kCompSampleRateHz) * static_cast<double>(kMinCompReleaseMs) * 1e-3));
    const double max_alpha_rel = std::exp(
        -1.0 / (static_cast<double>(kCompSampleRateHz) * static_cast<double>(kMaxCompReleaseMs) * 1e-3));
    if (!std::isfinite(resolved.alpha_release) ||
        resolved.alpha_release < min_alpha_rel - 1e-12 ||
        resolved.alpha_release > max_alpha_rel + 1e-12 ||
        resolved.alpha_release <= 0.0 ||
        resolved.alpha_release >= 1.0) {
        return CompressorErrorCode::InvalidConfig;
    }

    const double min_makeup = std::pow(10.0, static_cast<double>(kMinCompMakeupDb) / 20.0);
    const double max_makeup = std::pow(10.0, static_cast<double>(kMaxCompMakeupDb) / 20.0);
    if (!std::isfinite(resolved.makeup_linear) ||
        resolved.makeup_linear < min_makeup * (1.0 - 1e-12) ||
        resolved.makeup_linear > max_makeup * (1.0 + 1e-12) ||
        resolved.makeup_linear <= 0.0) {
        return CompressorErrorCode::InvalidConfig;
    }
    return CompressorErrorCode::None;
}

bool is_finite_compressor_state(const CompressorState& state) noexcept {
    return std::isfinite(state.env_db);
}

void reset_compressor_state(CompressorState& state) noexcept {
    state.env_db = 0.0;
}

double fast_log2_approx(double x) noexcept {
    x = std::clamp(x, 1e-12, 1e6);
    const std::uint64_t u = std::bit_cast<std::uint64_t>(x);
    const int e = static_cast<int>((u >> 52U) & 0x7FFU) - 1023;
    const double m = std::bit_cast<double>(
        (u & 0x000FFFFFFFFFFFFFULL) | 0x3FF0000000000000ULL);

    constexpr double c0 = -3.02915153887888877e+00;
    constexpr double c1 =  6.06687145146394347e+00;
    constexpr double c2 = -5.26168250767231260e+00;
    constexpr double c3 =  3.21280028704711507e+00;
    constexpr double c4 = -1.22929100629904831e+00;
    constexpr double c5 =  2.65024292521427396e-01;
    constexpr double c6 = -2.45685347435136391e-02;

    const double p = ((((((c6 * m + c5) * m + c4) * m + c3) * m + c2) * m + c1) * m + c0);
    return static_cast<double>(e) + p;
}

double fast_exp2_approx(double y) noexcept {
    y = std::clamp(y, -40.0, 0.0);
    const std::int64_t k = static_cast<std::int64_t>(std::floor(y));
    const double f = y - static_cast<double>(k);

    constexpr double d0 = 1.00000000253074517e+00;
    constexpr double d1 = 6.93146932758870626e-01;
    constexpr double d2 = 2.40230454412262512e-01;
    constexpr double d3 = 5.54806301968877244e-02;
    constexpr double d4 = 9.68418630999384571e-03;
    constexpr double d5 = 1.23913318375007387e-03;
    constexpr double d6 = 2.18657847762545145e-04;

    const double p = ((((((d6 * f + d5) * f + d4) * f + d3) * f + d2) * f + d1) * f + d0);
    const double scale = std::bit_cast<double>(
        static_cast<std::uint64_t>(k + 1023) << 52U);
    return scale * p;
}

CompressorErrorCode process_stereo_compressor_frame(
    float& left,
    float& right,
    CompressorState& state,
    const ResolvedCompressorConfig& config) noexcept {
    if (!config.enabled) {
        return CompressorErrorCode::None;
    }

    if (!std::isfinite(left) || !std::isfinite(right) || !std::isfinite(state.env_db)) {
        return CompressorErrorCode::NonFiniteOutput;
    }

    const double det = std::max(
        std::abs(static_cast<double>(left)),
        std::abs(static_cast<double>(right)));
    const double det_clamped = std::clamp(det, 1e-12, 1e6);
    const double l_in = 20.0 * kLog10Of2 * fast_log2_approx(det_clamped);

    const double d = l_in - config.threshold_db;
    double l_out = l_in;
    if (config.knee_width_db == 0.0) {
        l_out = (d <= 0.0) ? l_in : (config.threshold_db + d / config.ratio);
    } else {
        if (2.0 * d <= -config.knee_width_db) {
            l_out = l_in;
        } else if (2.0 * d < config.knee_width_db) {
            const double u = d + 0.5 * config.knee_width_db;
            l_out = l_in - config.slope_factor * (u * u) / (2.0 * config.knee_width_db);
        } else {
            l_out = config.threshold_db + d / config.ratio;
        }
    }

    const double g_target = std::min(0.0, l_out - l_in);
    const double alpha = (g_target < state.env_db) ? config.alpha_attack : config.alpha_release;
    double next_env = alpha * state.env_db + (1.0 - alpha) * g_target;
    if (std::abs(next_env) < kDenormalFlushThreshold) {
        next_env = 0.0;
    }

    const double gr_linear = fast_exp2_approx(next_env * kLog2Of10Div20);
    const double total_gain = gr_linear * config.makeup_linear;
    const float out_l = static_cast<float>(static_cast<double>(left) * total_gain);
    const float out_r = static_cast<float>(static_cast<double>(right) * total_gain);
    if (!std::isfinite(next_env) || !std::isfinite(out_l) || !std::isfinite(out_r)) {
        return CompressorErrorCode::NonFiniteOutput;
    }

    state.env_db = next_env;
    left = out_l;
    right = out_r;
    return CompressorErrorCode::None;
}

} // namespace kestrel

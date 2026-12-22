#include "kestrel/dsp_eq.hpp"

#include <cmath>
#include <numbers>

namespace kestrel {
namespace {

constexpr double kDenormalFlushThreshold = 1e-30;

[[nodiscard]] bool is_valid_band_type(const EqBandType type) noexcept {
    switch (type) {
    case EqBandType::LowShelf:
    case EqBandType::Peaking:
    case EqBandType::HighShelf:
    case EqBandType::HighPass:
    case EqBandType::LowPass:
        return true;
    }
    return false;
}

[[nodiscard]] bool are_finite_coeffs(const BiquadCoefficients& c) noexcept {
    return std::isfinite(c.b0) &&
           std::isfinite(c.b1) &&
           std::isfinite(c.b2) &&
           std::isfinite(c.a1) &&
           std::isfinite(c.a2);
}

} // namespace

EqErrorCode validate_eq_band_config(const EqBandConfig& band) noexcept {
    if (!is_valid_band_type(band.type)) {
        return EqErrorCode::InvalidConfig;
    }
    if (!std::isfinite(band.frequency_hz) ||
        band.frequency_hz < kMinEqFreqHz ||
        band.frequency_hz > kMaxEqFreqHz) {
        return EqErrorCode::InvalidConfig;
    }
    if (!std::isfinite(band.gain_db) ||
        band.gain_db < kMinEqGainDb ||
        band.gain_db > kMaxEqGainDb) {
        return EqErrorCode::InvalidConfig;
    }
    if (!std::isfinite(band.q) ||
        band.q < kMinEqQ ||
        band.q > kMaxEqQ) {
        return EqErrorCode::InvalidConfig;
    }
    if (!std::isfinite(band.slope) ||
        band.slope < kMinEqSlope ||
        band.slope > kMaxEqSlope) {
        return EqErrorCode::InvalidConfig;
    }

    if (band.type == EqBandType::LowShelf || band.type == EqBandType::HighShelf) {
        const double A = std::pow(10.0, static_cast<double>(band.gain_db) / 40.0);
        const double S = static_cast<double>(band.slope);
        const double radicand = (A + 1.0 / A) * (1.0 / S - 1.0) + 2.0;
        if (!std::isfinite(radicand) || radicand < 0.0) {
            return EqErrorCode::InvalidConfig;
        }
    }

    return EqErrorCode::None;
}

EqErrorCode validate_parametric_eq_config(const ParametricEqConfig& config) noexcept {
    for (const EqBandConfig& band : config.bands) {
        if (validate_eq_band_config(band) != EqErrorCode::None) {
            return EqErrorCode::InvalidConfig;
        }
    }
    return EqErrorCode::None;
}

EqErrorCode resolve_eq_band(
    const EqBandConfig& band,
    ResolvedEqBand& out_resolved) noexcept {
    if (validate_eq_band_config(band) != EqErrorCode::None) {
        return EqErrorCode::InvalidConfig;
    }

    const double w0 = (2.0 * std::numbers::pi * static_cast<double>(band.frequency_hz)) /
                      static_cast<double>(kEqSampleRateHz);
    const double c = std::cos(w0);
    const double s = std::sin(w0);
    const double A = std::pow(10.0, static_cast<double>(band.gain_db) / 40.0);
    const double alpha_q = s / (2.0 * static_cast<double>(band.q));

    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a0 = 1.0;
    double a1 = 0.0;
    double a2 = 0.0;

    switch (band.type) {
    case EqBandType::LowPass: {
        b0 = (1.0 - c) * 0.5;
        b1 = 1.0 - c;
        b2 = (1.0 - c) * 0.5;
        a0 = 1.0 + alpha_q;
        a1 = -2.0 * c;
        a2 = 1.0 - alpha_q;
        break;
    }
    case EqBandType::HighPass: {
        b0 = (1.0 + c) * 0.5;
        b1 = -(1.0 + c);
        b2 = (1.0 + c) * 0.5;
        a0 = 1.0 + alpha_q;
        a1 = -2.0 * c;
        a2 = 1.0 - alpha_q;
        break;
    }
    case EqBandType::Peaking: {
        b0 = 1.0 + alpha_q * A;
        b1 = -2.0 * c;
        b2 = 1.0 - alpha_q * A;
        a0 = 1.0 + alpha_q / A;
        a1 = -2.0 * c;
        a2 = 1.0 - alpha_q / A;
        break;
    }
    case EqBandType::LowShelf: {
        const double S = static_cast<double>(band.slope);
        const double radicand = (A + 1.0 / A) * (1.0 / S - 1.0) + 2.0;
        const double alpha_s = (s * 0.5) * std::sqrt(radicand);
        const double beta = 2.0 * std::sqrt(A) * alpha_s;
        b0 = A * ((A + 1.0) - (A - 1.0) * c + beta);
        b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * c);
        b2 = A * ((A + 1.0) - (A - 1.0) * c - beta);
        a0 = (A + 1.0) + (A - 1.0) * c + beta;
        a1 = -2.0 * ((A - 1.0) + (A + 1.0) * c);
        a2 = (A + 1.0) + (A - 1.0) * c - beta;
        break;
    }
    case EqBandType::HighShelf: {
        const double S = static_cast<double>(band.slope);
        const double radicand = (A + 1.0 / A) * (1.0 / S - 1.0) + 2.0;
        const double alpha_s = (s * 0.5) * std::sqrt(radicand);
        const double beta = 2.0 * std::sqrt(A) * alpha_s;
        b0 = A * ((A + 1.0) + (A - 1.0) * c + beta);
        b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * c);
        b2 = A * ((A + 1.0) + (A - 1.0) * c - beta);
        a0 = (A + 1.0) - (A - 1.0) * c + beta;
        a1 = 2.0 * ((A - 1.0) - (A + 1.0) * c);
        a2 = (A + 1.0) - (A - 1.0) * c - beta;
        break;
    }
    }

    if (!std::isfinite(a0) || a0 == 0.0) {
        return EqErrorCode::InvalidConfig;
    }

    const double inv_a0 = 1.0 / a0;
    BiquadCoefficients coeffs{};
    coeffs.b0 = b0 * inv_a0;
    coeffs.b1 = b1 * inv_a0;
    coeffs.b2 = b2 * inv_a0;
    coeffs.a1 = a1 * inv_a0;
    coeffs.a2 = a2 * inv_a0;
    if (!are_finite_coeffs(coeffs)) {
        return EqErrorCode::InvalidConfig;
    }

    out_resolved.enabled = band.enabled;
    out_resolved.coeffs = coeffs;
    return EqErrorCode::None;
}

EqErrorCode resolve_parametric_eq(
    const ParametricEqConfig& config,
    ResolvedParametricEq& out_resolved) noexcept {
    ResolvedParametricEq resolved{};
    resolved.enabled = config.enabled;
    for (std::size_t i = 0U; i < kMaxEqBands; ++i) {
        if (resolve_eq_band(config.bands[i], resolved.bands[i]) != EqErrorCode::None) {
            return EqErrorCode::InvalidConfig;
        }
    }
    out_resolved = resolved;
    return EqErrorCode::None;
}

EqErrorCode validate_resolved_eq(const ResolvedParametricEq& resolved) noexcept {
    for (const ResolvedEqBand& band : resolved.bands) {
        if (!are_finite_coeffs(band.coeffs)) {
            return EqErrorCode::InvalidConfig;
        }
    }
    return EqErrorCode::None;
}

bool is_finite_stereo_eq_state(const StereoEqState& state) noexcept {
    for (const StereoEqBandState& band : state.bands) {
        for (const BiquadChannelState& ch : band.ch) {
            if (!std::isfinite(ch.s1) || !std::isfinite(ch.s2)) {
                return false;
            }
        }
    }
    return true;
}

bool is_non_zero_stereo_eq_state(
    const StereoEqState& state,
    const ResolvedParametricEq& eq) noexcept {
    if (!eq.enabled) {
        return false;
    }
    for (std::size_t i = 0U; i < kMaxEqBands; ++i) {
        if (!eq.bands[i].enabled) {
            continue;
        }
        const StereoEqBandState& band = state.bands[i];
        if (band.ch[0].s1 != 0.0 || band.ch[0].s2 != 0.0 ||
            band.ch[1].s1 != 0.0 || band.ch[1].s2 != 0.0) {
            return true;
        }
    }
    return false;
}

void reset_stereo_eq_state(StereoEqState& state) noexcept {
    state = StereoEqState{};
}

EqErrorCode process_biquad_sample(
    const float input,
    BiquadChannelState& state,
    const BiquadCoefficients& coeffs,
    float& out_sample) noexcept {
    if (!std::isfinite(input) || !std::isfinite(state.s1) || !std::isfinite(state.s2)) {
        return EqErrorCode::NonFiniteOutput;
    }

    const double x = static_cast<double>(input);
    const double y = coeffs.b0 * x + state.s1;
    double next_s1 = coeffs.b1 * x - coeffs.a1 * y + state.s2;
    double next_s2 = coeffs.b2 * x - coeffs.a2 * y;

    if (std::abs(next_s1) < kDenormalFlushThreshold) {
        next_s1 = 0.0;
    }
    if (std::abs(next_s2) < kDenormalFlushThreshold) {
        next_s2 = 0.0;
    }

    const float out_f = static_cast<float>(y);
    if (!std::isfinite(y) || !std::isfinite(next_s1) || !std::isfinite(next_s2) || !std::isfinite(out_f)) {
        return EqErrorCode::NonFiniteOutput;
    }

    state.s1 = next_s1;
    state.s2 = next_s2;
    out_sample = out_f;
    return EqErrorCode::None;
}

EqErrorCode process_stereo_eq_frame(
    float& left,
    float& right,
    StereoEqState& state,
    const ResolvedParametricEq& eq) noexcept {
    if (!eq.enabled) {
        return EqErrorCode::None;
    }

    float cur_l = left;
    float cur_r = right;
    for (std::size_t i = 0U; i < kMaxEqBands; ++i) {
        if (!eq.bands[i].enabled) {
            continue;
        }
        float next_l = 0.0F;
        const EqErrorCode err_l =
            process_biquad_sample(cur_l, state.bands[i].ch[0], eq.bands[i].coeffs, next_l);
        if (err_l != EqErrorCode::None) {
            return err_l;
        }
        float next_r = 0.0F;
        const EqErrorCode err_r =
            process_biquad_sample(cur_r, state.bands[i].ch[1], eq.bands[i].coeffs, next_r);
        if (err_r != EqErrorCode::None) {
            return err_r;
        }
        cur_l = next_l;
        cur_r = next_r;
    }

    left = cur_l;
    right = cur_r;
    return EqErrorCode::None;
}

} // namespace kestrel

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace kestrel {

inline constexpr std::size_t kMaxEqBands = 4U;
inline constexpr float kEqSampleRateHz = 48000.0F;
inline constexpr float kMinEqFreqHz = 20.0F;
inline constexpr float kMaxEqFreqHz = 21600.0F;
inline constexpr float kMinEqGainDb = -24.0F;
inline constexpr float kMaxEqGainDb = 24.0F;
inline constexpr float kMinEqQ = 0.1F;
inline constexpr float kMaxEqQ = 18.0F;
inline constexpr float kMinEqSlope = 0.1F;
inline constexpr float kMaxEqSlope = 2.0F;

enum class EqErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    NonFiniteOutput,
};

enum class EqBandType : std::uint8_t {
    LowShelf = 0,
    Peaking,
    HighShelf,
    HighPass,
    LowPass,
};

struct EqBandConfig final {
    bool enabled{false};
    EqBandType type{EqBandType::Peaking};
    float frequency_hz{1000.0F};
    float gain_db{0.0F};
    float q{0.70710677F};
    float slope{1.0F};
};

struct ParametricEqConfig final {
    bool enabled{false};
    std::array<EqBandConfig, kMaxEqBands> bands{};
};

struct BiquadCoefficients final {
    double b0{1.0};
    double b1{0.0};
    double b2{0.0};
    double a1{0.0};
    double a2{0.0};
};

struct ResolvedEqBand final {
    bool enabled{false};
    BiquadCoefficients coeffs{};
};

struct ResolvedParametricEq final {
    bool enabled{false};
    std::array<ResolvedEqBand, kMaxEqBands> bands{};
};

struct BiquadChannelState final {
    double s1{0.0};
    double s2{0.0};
};

struct StereoEqBandState final {
    BiquadChannelState ch[2]{};
};

struct StereoEqState final {
    std::array<StereoEqBandState, kMaxEqBands> bands{};
};

static_assert(sizeof(BiquadChannelState) == 16U, "BiquadChannelState must be 16 bytes");
static_assert(sizeof(StereoEqBandState) == 32U, "StereoEqBandState must be 32 bytes");
static_assert(sizeof(StereoEqState) == 128U, "StereoEqState must be 128 bytes");
static_assert(std::is_trivially_copyable_v<StereoEqState>, "StereoEqState must be trivially copyable");
static_assert(std::is_trivially_destructible_v<StereoEqState>, "StereoEqState must be trivially destructible");

/// Off-RT: validates a single EQ band configuration unconditionally (including unused fields).
[[nodiscard]] EqErrorCode validate_eq_band_config(const EqBandConfig& band) noexcept;

/// Off-RT: validates all bands of a ParametricEqConfig unconditionally.
[[nodiscard]] EqErrorCode validate_parametric_eq_config(const ParametricEqConfig& config) noexcept;

/// Off-RT: validates and precomputes normalized Audio EQ Cookbook biquad coefficients for one band.
[[nodiscard]] EqErrorCode resolve_eq_band(
    const EqBandConfig& band,
    ResolvedEqBand& out_resolved) noexcept;

/// Off-RT: validates and precomputes all 4 bands of a ParametricEqConfig.
[[nodiscard]] EqErrorCode resolve_parametric_eq(
    const ParametricEqConfig& config,
    ResolvedParametricEq& out_resolved) noexcept;

/// RT-safe: verifies all resolved biquad coefficients are finite.
[[nodiscard]] EqErrorCode validate_resolved_eq(const ResolvedParametricEq& resolved) noexcept;

/// RT-safe: returns true iff all DF2T state variables in StereoEqState are finite.
[[nodiscard]] bool is_finite_stereo_eq_state(const StereoEqState& state) noexcept;

/// RT-safe: returns true iff any enabled band in an enabled EQ has non-zero DF2T state.
[[nodiscard]] bool is_non_zero_stereo_eq_state(
    const StereoEqState& state,
    const ResolvedParametricEq& eq) noexcept;

/// RT-safe: resets all DF2T state variables to zero.
void reset_stereo_eq_state(StereoEqState& state) noexcept;

/// RT-safe: processes one sample through a double-precision DF2T biquad with denormal flushing.
[[nodiscard]] EqErrorCode process_biquad_sample(
    float input,
    BiquadChannelState& state,
    const BiquadCoefficients& coeffs,
    float& out_sample) noexcept;

/// RT-safe: processes one stereo frame through an enabled 4-band Parametric EQ (0-ULP bypass when disabled).
[[nodiscard]] EqErrorCode process_stereo_eq_frame(
    float& left,
    float& right,
    StereoEqState& state,
    const ResolvedParametricEq& eq) noexcept;

} // namespace kestrel

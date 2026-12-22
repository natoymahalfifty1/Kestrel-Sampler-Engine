#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace kestrel {

inline constexpr float kCompSampleRateHz = 48000.0F;
inline constexpr float kMinCompThresholdDb = -60.0F;
inline constexpr float kMaxCompThresholdDb = 0.0F;
inline constexpr float kMinCompRatio = 1.0F;
inline constexpr float kMaxCompRatio = 100.0F;
inline constexpr float kMinCompAttackMs = 0.05F;
inline constexpr float kMaxCompAttackMs = 500.0F;
inline constexpr float kMinCompReleaseMs = 5.0F;
inline constexpr float kMaxCompReleaseMs = 5000.0F;
inline constexpr float kMinCompKneeDb = 0.0F;
inline constexpr float kMaxCompKneeDb = 24.0F;
inline constexpr float kMinCompMakeupDb = -24.0F;
inline constexpr float kMaxCompMakeupDb = 24.0F;

enum class CompressorErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    NonFiniteOutput,
};

struct CompressorConfig final {
    bool enabled{false};
    float threshold_db{-12.0F};
    float ratio{4.0F};
    float attack_ms{10.0F};
    float release_ms{100.0F};
    float knee_width_db{6.0F};
    float makeup_gain_db{0.0F};
};

struct ResolvedCompressorConfig final {
    bool enabled{false};
    double threshold_db{-12.0};
    double ratio{4.0};
    double slope_factor{0.75};
    double knee_width_db{6.0};
    double alpha_attack{0.0};
    double alpha_release{0.0};
    double makeup_linear{1.0};
};

struct CompressorState final {
    double env_db{0.0};
};

static_assert(sizeof(CompressorState) == 8U, "CompressorState must be 8 bytes");
static_assert(std::is_trivially_copyable_v<CompressorState>, "CompressorState must be trivially copyable");
static_assert(std::is_trivially_destructible_v<CompressorState>, "CompressorState must be trivially destructible");

/// Off-RT: validates CompressorConfig unconditionally (even when disabled).
[[nodiscard]] CompressorErrorCode validate_compressor_config(
    const CompressorConfig& config) noexcept;

/// Off-RT: validates and precomputes attack/release coefficients and linear makeup gain.
[[nodiscard]] CompressorErrorCode resolve_compressor_config(
    const CompressorConfig& config,
    ResolvedCompressorConfig& out_resolved) noexcept;

/// RT-safe: verifies resolved compressor parameters are finite and in valid domain.
[[nodiscard]] CompressorErrorCode validate_resolved_compressor(
    const ResolvedCompressorConfig& resolved) noexcept;

/// RT-safe: returns true iff env_db is finite.
[[nodiscard]] bool is_finite_compressor_state(const CompressorState& state) noexcept;

/// RT-safe: resets compressor envelope state to 0.0 dB.
void reset_compressor_state(CompressorState& state) noexcept;

/// RT-safe: degree-6 Chebyshev log2(x) for finite x clamped to [1e-12, 1e6].
[[nodiscard]] double fast_log2_approx(double x) noexcept;

/// RT-safe: degree-6 Chebyshev exp2(y) for finite y clamped to [-40.0, 0.0].
[[nodiscard]] double fast_exp2_approx(double y) noexcept;

/// RT-safe: processes one stereo frame through peak-only stereo-linked feed-forward compressor.
/// Returns CompressorErrorCode::None with 0-ULP bypass when disabled.
[[nodiscard]] CompressorErrorCode process_stereo_compressor_frame(
    float& left,
    float& right,
    CompressorState& state,
    const ResolvedCompressorConfig& config) noexcept;

} // namespace kestrel

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace kestrel {

inline constexpr double kFilterSampleRateHz = 48000.0;
inline constexpr float kMinFilterCutoffHz = 20.0F;
inline constexpr float kMaxFilterCutoffHz = 21600.0F; // 0.45 * 48000 Hz
inline constexpr float kDefaultFilterCutoffHz = 20000.0F;
inline constexpr float kMinFilterQ = 0.5F;
inline constexpr float kMaxFilterQ = 10.0F;
inline constexpr float kDefaultFilterQ = 0.70710678F; // Butterworth 1/sqrt(2)
inline constexpr float kMaxFilterModOctaves = 8.0F;   // [-8.0, +8.0] octaves
inline constexpr float kMinFilterKeyTrack = 0.0F;
inline constexpr float kMaxFilterKeyTrack = 2.0F;
inline constexpr double kFilterDenormalThreshold = 1e-30;

enum class FilterMode : std::uint8_t {
    LowPass = 0,
    HighPass = 1,
    BandPass = 2,
};

enum class FilterErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    NonFinite,
};

struct VoiceFilterConfig final {
    bool enabled{false};
    FilterMode mode{FilterMode::LowPass};
    float cutoff_hz{kDefaultFilterCutoffHz};
    float resonance_q{kDefaultFilterQ};
    float velocity_to_cutoff_oct{0.0F};
    float envelope_to_cutoff_oct{0.0F};
    float key_track{0.0F};
};

struct SvfChannelState final {
    double ic1eq{0.0}; // Integrator 1 state (band-pass capacitor)
    double ic2eq{0.0}; // Integrator 2 state (low-pass capacitor)
};

struct VoiceFilterState final {
    std::uint64_t voice_id{0U};           // Matches kestrel::VoiceId (verified via static_assert in sample_cursor.hpp)
    std::array<SvfChannelState, 2U> ch{}; // Independent L (ch[0]) & R (ch[1]) integrators
};

static_assert(sizeof(SvfChannelState) == 16U, "SvfChannelState must be 16 bytes");
static_assert(sizeof(VoiceFilterState) == 40U, "VoiceFilterState must be 40 bytes");
static_assert(
    std::is_trivially_copyable_v<VoiceFilterState>,
    "VoiceFilterState must be trivially copyable");
static_assert(
    std::is_standard_layout_v<VoiceFilterState>,
    "VoiceFilterState must have standard layout");
static_assert(
    std::is_trivially_destructible_v<VoiceFilterState>,
    "VoiceFilterState must be trivially destructible");

/// Validates VoiceFilterConfig unconditionally (even when enabled == false).
/// Allocation-free, lock-free, and noexcept.
[[nodiscard]] FilterErrorCode validate_filter_config(
    const VoiceFilterConfig& config) noexcept;

struct StaticFilterConfig final {
    bool enabled{false};
    FilterMode mode{FilterMode::LowPass};
    float cutoff_hz{kDefaultFilterCutoffHz};
    float resonance_q{kDefaultFilterQ};
};

static_assert(sizeof(StaticFilterConfig) == 12U, "StaticFilterConfig must be 12 bytes");

struct StereoFilterState final {
    std::array<SvfChannelState, 2U> ch{}; // 32 B -- ch[0] = L, ch[1] = R
};

static_assert(sizeof(StereoFilterState) == 32U, "StereoFilterState must be 32 bytes");
static_assert(
    std::is_trivially_copyable_v<StereoFilterState>,
    "StereoFilterState must be trivially copyable");
static_assert(
    std::is_standard_layout_v<StereoFilterState>,
    "StereoFilterState must have standard layout");
static_assert(
    std::is_trivially_destructible_v<StereoFilterState>,
    "StereoFilterState must be trivially destructible");

/// Validates StaticFilterConfig unconditionally (even when enabled == false).
/// Allocation-free, lock-free, and noexcept.
[[nodiscard]] FilterErrorCode validate_static_filter_config(
    const StaticFilterConfig& config) noexcept;

/// Computes the clamped per-sample target cutoff frequency in Hz [20.0, 21600.0]
/// from base cutoff_hz and octave-domain velocity, envelope, and key-tracking modulation.
/// Assumes config has already been validated.
/// Allocation-free, lock-free, and noexcept.
[[nodiscard]] double compute_target_cutoff_hz(
    const VoiceFilterConfig& config,
    std::uint8_t midi_velocity,
    float envelope_level,
    std::uint8_t midi_key,
    std::uint8_t root_key) noexcept;

/// Processes one sample through the Cytomic / Andy Simper TPT/ZDF State-Variable Filter
/// at the fixed 48 kHz output sample rate using double internal state and arithmetic.
/// Mode outputs:
/// - LowPass:  y = v2
/// - HighPass: y = v0 - k * v1 - v2
/// - BandPass: y = k * v1 (peak-normalized, unity gain at fc)
/// Allocation-free, lock-free, and noexcept.
[[nodiscard]] FilterErrorCode process_svf_sample(
    float input,
    SvfChannelState& state,
    FilterMode mode,
    double cutoff_hz,
    double resonance_q,
    float& out_sample) noexcept;

} // namespace kestrel

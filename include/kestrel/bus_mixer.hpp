#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "kestrel/convolution_ir.hpp"
#include "kestrel/dsp_compressor.hpp"
#include "kestrel/dsp_eq.hpp"
#include "kestrel/filter_svf.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/sample_cursor.hpp"
#include "kestrel/voice_engine.hpp"

namespace kestrel {

inline constexpr std::size_t kMaxBuses = 8U;
inline constexpr std::size_t kMaxMixerGroups = 256U;
inline constexpr std::size_t kMaxMixerScratchBytes = 16ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxAuxSendDefinitions = 16U;

enum class BusMixerErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    DuplicateIdentifier,
    UnknownBusReference,
    UnknownGroupReference,
    BusLimitExceeded,
    GroupLimitExceeded,
    AuxProcessingUnavailable,
    MemoryBudgetExceeded,
    AllocationFailed,
    InvalidBufferSize,
    NonFiniteOutput,
};

struct BusMixerError final {
    BusMixerErrorCode code{BusMixerErrorCode::None};
    std::string message;
};

struct GroupFilterSetting final {
    std::string group_id;          // must match a manifest group id; unique
    StaticFilterConfig filter{};   // validated unconditionally
};

struct AuxBusDefinition final {
    BusDefinition processing{};
    AuxConvolutionConfig convolution{};
};

enum class SendTapPoint : std::uint8_t {
    PreFader = 0,
    PostFader,
};

struct AuxSendDefinition final {
    std::string id;
    std::string source_bus_id;
    std::string destination_aux_id;
    float gain_db{0.0F};
    SendTapPoint tap_point{SendTapPoint::PreFader};
    bool enabled{true};
};

struct BusMixerConfig final {
    bool enabled{false};
    std::vector<BusDefinition> buses;              // optional override; falls back to manifest.buses -> "bus_1"
    std::vector<GroupFilterSetting> group_filters; // optional per-group static filters
    ParametricEqConfig master_eq{};                // optional master 4-band parametric EQ
    CompressorConfig master_compressor{};          // optional master dynamics compressor
    std::vector<AuxBusDefinition> aux_buses;        // API-only auxiliary return definitions
    std::vector<AuxSendDefinition> aux_sends;       // API-only bus-owned sends
};

struct VoiceRoutingState final {
    std::uint64_t voice_id{0U};    // matches kestrel::VoiceId
    std::size_t group_index{0U};   // resolved index into [0, group_count)
};

static_assert(std::is_same_v<VoiceId, std::uint64_t>, "VoiceId must be uint64_t");
static_assert(sizeof(std::size_t) != 8U || sizeof(VoiceRoutingState) == 16U, "VoiceRoutingState must be 16 bytes on 64-bit");
static_assert(std::is_trivially_copyable_v<VoiceRoutingState>, "VoiceRoutingState must be trivially copyable");
static_assert(std::is_standard_layout_v<VoiceRoutingState>, "VoiceRoutingState must have standard layout");
static_assert(std::is_trivially_destructible_v<VoiceRoutingState>, "VoiceRoutingState must be trivially destructible");

struct ResolvedBusConfig final {
    float linear_gain{1.0F};
    float pan_gain_l{1.0F};
    float pan_gain_r{1.0F};
    bool muted{false};
    StaticFilterConfig filter{};
    ResolvedParametricEq eq{};
    ResolvedCompressorConfig compressor{};
    bool convolution_enabled{false};
    std::shared_ptr<const PreparedImpulseResponse> convolution_ir{};
    float convolution_wet_trim_linear{1.0F};
};

struct ResolvedAuxSend final {
    std::uint8_t source_bus_index{0U};
    std::uint8_t aux_bus_index{0U};
    float linear_gain{1.0F};
    SendTapPoint tap_point{SendTapPoint::PreFader};
    bool enabled{false};
};

struct BusRoutingPlan final {
    bool use_legacy_fast_path{true};
    bool requires_aux_processing{false};
    bool any_group_filter_enabled{false};
    bool any_bus_filter_enabled{false};
    bool any_bus_eq_enabled{false};
    bool any_bus_comp_enabled{false};
    bool any_aux_filter_enabled{false};
    bool any_aux_eq_enabled{false};
    bool any_aux_comp_enabled{false};
    bool any_aux_convolution_enabled{false};
    std::size_t group_count{0U};
    std::size_t source_bus_count{0U};
    std::size_t aux_bus_count{0U};
    std::vector<std::uint8_t> group_to_bus;          // size = group_count
    std::vector<StaticFilterConfig> group_filters;   // size = group_count
    std::vector<ResolvedBusConfig> source_buses;      // source domain; size = source_bus_count
    std::vector<ResolvedBusConfig> aux_buses;         // aux domain; size = aux_bus_count
    std::vector<ResolvedAuxSend> sends;               // configured definitions, in declaration order
    ResolvedParametricEq master_eq{};
    ResolvedCompressorConfig master_compressor{};
};

struct BusMixerState final {
    std::size_t block_size{0U};
    std::vector<VoiceRoutingState> voice_routing;    // size = max_voices (0 on fast path)
    std::vector<float> group_left;                   // size = any_group_filter ? group_count * block_size : 0
    std::vector<float> group_right;                  // size = any_group_filter ? group_count * block_size : 0
    std::vector<float> bus_left;                     // size = source_bus_count * block_size (0 on fast path)
    std::vector<float> bus_right;                    // size = source_bus_count * block_size (0 on fast path)
    std::vector<float> aux_left;                     // size = aux_bus_count * block_size when routing is active
    std::vector<float> aux_right;                    // size = aux_bus_count * block_size when routing is active
    std::vector<StereoFilterState> group_states;     // size = any_group_filter ? group_count : 0
    std::vector<StereoFilterState> bus_states;       // size = any_bus_filter ? source_bus_count : 0
    std::vector<StereoEqState> bus_eq_states;        // size = any_bus_eq_enabled ? source_bus_count : 0
    std::vector<StereoEqState> master_eq_state;      // size = master_eq.enabled ? 1 : 0
    std::vector<CompressorState> bus_comp_states;    // size = any_bus_comp_enabled ? source_bus_count : 0
    std::vector<CompressorState> master_comp_state;  // size = master_compressor.enabled ? 1 : 0
    std::vector<StereoFilterState> aux_states;       // size = any_aux_filter_enabled ? aux_bus_count : 0
    std::vector<StereoEqState> aux_eq_states;        // size = any_aux_eq_enabled ? aux_bus_count : 0
    std::vector<CompressorState> aux_comp_states;    // size = any_aux_comp_enabled ? aux_bus_count : 0
    std::vector<AuxConvolverState> aux_convolver_states; // size = any_aux_convolution_enabled ? aux_bus_count : 0

    void swap(BusMixerState& other) noexcept {
        using std::swap;
        swap(block_size, other.block_size);
        voice_routing.swap(other.voice_routing);
        group_left.swap(other.group_left);
        group_right.swap(other.group_right);
        bus_left.swap(other.bus_left);
        bus_right.swap(other.bus_right);
        aux_left.swap(other.aux_left);
        aux_right.swap(other.aux_right);
        group_states.swap(other.group_states);
        bus_states.swap(other.bus_states);
        bus_eq_states.swap(other.bus_eq_states);
        master_eq_state.swap(other.master_eq_state);
        bus_comp_states.swap(other.bus_comp_states);
        master_comp_state.swap(other.master_comp_state);
        aux_states.swap(other.aux_states);
        aux_eq_states.swap(other.aux_eq_states);
        aux_comp_states.swap(other.aux_comp_states);
        aux_convolver_states.swap(other.aux_convolver_states);
    }
};

static_assert(noexcept(std::declval<BusMixerState&>().swap(std::declval<BusMixerState&>())));

struct BusRoutingPlanResult final {
    std::optional<BusRoutingPlan> plan;
    BusMixerError error;

    [[nodiscard]] bool ok() const noexcept { return plan.has_value(); }
};

/// Off-RT: validates manifest/config, resolves all string IDs to integer indices,
/// precomputes linear gain and stereo balance pan gains, and sets use_legacy_fast_path.
[[nodiscard]] BusRoutingPlanResult build_bus_routing_plan(
    const InstrumentManifest& manifest,
    const BusMixerConfig& config);

/// Off-RT: performs overflow-checked byte accounting against kMaxMixerScratchBytes
/// and allocates all required BusMixerState vectors once.
[[nodiscard]] BusMixerError allocate_bus_mixer_state(
    const BusRoutingPlan& plan,
    std::size_t max_voices,
    std::size_t block_size,
    BusMixerState& out_state);

/// RT-safe (allocation-free, lock-free, noexcept): processes group SVFs (ascending group_index),
/// sums groups into buses, processes non-muted bus SVFs + gain + pan (ascending bus_index),
/// and sums into out_left/out_right.
[[nodiscard]] BusMixerErrorCode mix_and_process_buses(
    const BusRoutingPlan& plan,
    BusMixerState& state,
    std::span<float> out_left,
    std::span<float> out_right) noexcept;

/// Self-contained bounds-safe public preflight helper:
/// allocation-free, lock-free, noexcept.
[[nodiscard]] BusMixerErrorCode validate_enabled_mixer_filter_states(
    const BusRoutingPlan& plan,
    const BusMixerState& state) noexcept;

/// RT-safe (allocation-free, lock-free, noexcept): validates plan/state contract and
/// calls validate_enabled_mixer_filter_states() first. Returns true iff any enabled
/// group filter (targeting a non-muted bus) or non-muted enabled bus filter has non-zero
/// integrator state.
[[nodiscard]] bool has_pending_mixer_tail(
    const BusRoutingPlan& plan,
    const BusMixerState& state) noexcept;

/// RT-safe (allocation-free, lock-free, noexcept): returns the maximum remaining
/// convolution tail frames across all enabled, non-muted aux returns.
[[nodiscard]] std::uint64_t max_pending_convolution_tail_frames(
    const BusRoutingPlan& plan,
    const BusMixerState& state) noexcept;

/// RT-safe (allocation-free, lock-free, noexcept): renders all active VoiceEngine slots
/// for frame_count frames in ascending slot_index order into BusMixerState group or bus
/// scratch buffers, ready for mix_and_process_buses().
[[nodiscard]] PlaybackErrorCode render_active_voices_routed(
    VoiceEngine& engine,
    const SampleBank& bank,
    std::span<SampleCursor> cursors,
    std::span<float> envelope_scratch,
    const BusRoutingPlan& routing_plan,
    BusMixerState& mixer_state,
    std::size_t frame_count,
    InterpolationMode interpolation_mode = InterpolationMode::Linear,
    const ResamplerTable* resampler_table = nullptr,
    const VelocityCurveConfig& velocity_config = {},
    std::span<VoiceFilterState> filter_states = {},
    const VoiceFilterConfig& filter_config = {}) noexcept;

namespace detail {

[[nodiscard]] bool checked_mul(std::size_t a, std::size_t b, std::size_t& out) noexcept;

[[nodiscard]] bool is_valid_active_voice_snapshot(
    const std::optional<VoiceSnapshot>& snapshot,
    std::size_t slot_index,
    VoiceId current_id) noexcept;

[[nodiscard]] BusMixerErrorCode validate_bus_routing_plan_and_state(
    const BusRoutingPlan& plan,
    const BusMixerState& state,
    bool check_scratch_buffers) noexcept;

[[nodiscard]] BusMixerError allocate_bus_mixer_state_with_budget(
    const BusRoutingPlan& plan,
    std::size_t max_voices,
    std::size_t block_size,
    std::size_t max_scratch_bytes,
    std::size_t max_convolution_state_bytes,
    BusMixerState& out_state);

} // namespace detail

} // namespace kestrel

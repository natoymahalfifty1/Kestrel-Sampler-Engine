#include "kestrel/bus_mixer.hpp"
#include "bus_mixer_internal.hpp"
#include "convolution_ir_internal.hpp"
#include "dsp_convolution.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <new>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace kestrel {

namespace {

[[nodiscard]] BusRoutingPlanResult make_plan_error(
    const BusMixerErrorCode code,
    std::string message) {
    return BusRoutingPlanResult{std::nullopt, BusMixerError{code, std::move(message)}};
}

[[nodiscard]] bool checked_add(const std::size_t a, const std::size_t b, std::size_t& out) noexcept {
    if (a > std::numeric_limits<std::size_t>::max() - b) {
        return false;
    }
    out = a + b;
    return true;
}

inline constexpr float kMinAuxWetTrimLinear = 0.06309573F;

[[nodiscard]] bool is_valid_prepared_ir(const PreparedImpulseResponse& ir) noexcept {
    if (ir.metadata.ir_frames == 0U || ir.metadata.ir_frames > kMaxIrFrames ||
        ir.metadata.partition_count == 0U ||
        ir.metadata.sample_rate != kConvolutionSampleRate) {
        return false;
    }
    const std::size_t expected_partitions =
        (ir.metadata.ir_frames + kConvolutionPartitionSize - 1U) / kConvolutionPartitionSize;
    if (ir.metadata.partition_count != expected_partitions) {
        return false;
    }
    std::uint8_t expected_paths = 0U;
    switch (ir.metadata.layout) {
        case IrChannelLayout::Mono: expected_paths = 1U; break;
        case IrChannelLayout::Stereo: expected_paths = 2U; break;
        case IrChannelLayout::TrueStereo4: expected_paths = 4U; break;
        default: return false;
    }
    if (ir.metadata.path_count != expected_paths) {
        return false;
    }
    std::size_t expected_spec_elems = 0U;
    if (!detail::checked_mul_size(static_cast<std::size_t>(expected_paths), ir.metadata.partition_count, expected_spec_elems) ||
        !detail::checked_mul_size(expected_spec_elems, kConvolutionComplexBins, expected_spec_elems) ||
        ir.spectra_re.size() != expected_spec_elems ||
        ir.spectra_im.size() != expected_spec_elems) {
        return false;
    }
    std::size_t expected_logical_bytes = 0U;
    if (!detail::compute_persistent_ir_bytes(expected_paths, ir.metadata.partition_count, expected_logical_bytes) ||
        ir.metadata.logical_bytes != expected_logical_bytes ||
        ir.metadata.logical_bytes > kMaxConvolutionIrBytes) {
        return false;
    }
    return true;
}

[[nodiscard]] bool is_finite_stereo_state(const StereoFilterState& state) noexcept {
    return std::isfinite(state.ch[0].ic1eq) &&
           std::isfinite(state.ch[0].ic2eq) &&
           std::isfinite(state.ch[1].ic1eq) &&
           std::isfinite(state.ch[1].ic2eq);
}

[[nodiscard]] bool is_non_zero_stereo_state(const StereoFilterState& state) noexcept {
    return state.ch[0].ic1eq != 0.0 ||
           state.ch[0].ic2eq != 0.0 ||
           state.ch[1].ic1eq != 0.0 ||
           state.ch[1].ic2eq != 0.0;
}

[[nodiscard]] BusMixerErrorCode process_stereo_static_svf_frame(
    float& left,
    float& right,
    StereoFilterState& state,
    const StaticFilterConfig& config) noexcept {
    const double cutoff_hz = static_cast<double>(config.cutoff_hz);
    const double resonance_q = static_cast<double>(config.resonance_q);
    float filtered_l = 0.0F;
    float filtered_r = 0.0F;

    const FilterErrorCode err_l = process_svf_sample(
        left,
        state.ch[0],
        config.mode,
        cutoff_hz,
        resonance_q,
        filtered_l);
    if (err_l != FilterErrorCode::None) {
        return BusMixerErrorCode::NonFiniteOutput;
    }

    const FilterErrorCode err_r = process_svf_sample(
        right,
        state.ch[1],
        config.mode,
        cutoff_hz,
        resonance_q,
        filtered_r);
    if (err_r != FilterErrorCode::None) {
        return BusMixerErrorCode::NonFiniteOutput;
    }

    left = filtered_l;
    right = filtered_r;
    return BusMixerErrorCode::None;
}

} // namespace

namespace detail {

bool is_valid_active_voice_snapshot(
    const std::optional<VoiceSnapshot>& snapshot,
    const std::size_t slot_index,
    const VoiceId current_id) noexcept {
    return snapshot.has_value() &&
           snapshot->active &&
           snapshot->slot_index == slot_index &&
           snapshot->voice_id == current_id;
}

bool checked_mul(const std::size_t a, const std::size_t b, std::size_t& out) noexcept {
    if (a == 0U || b == 0U) {
        out = 0U;
        return true;
    }
    if (a > std::numeric_limits<std::size_t>::max() / b) {
        return false;
    }
    out = a * b;
    return true;
}

BusMixerErrorCode validate_bus_routing_plan_and_state(
    const BusRoutingPlan& plan,
    const BusMixerState& state,
    const bool check_scratch_buffers) noexcept {
    if (plan.source_bus_count == 0U || plan.source_bus_count > kMaxBuses ||
        plan.aux_bus_count > kMaxBuses - plan.source_bus_count ||
        plan.aux_buses.size() != plan.aux_bus_count || plan.sends.size() > kMaxAuxSendDefinitions) {
        return BusMixerErrorCode::InvalidBufferSize;
    }
    for (const ResolvedAuxSend& send : plan.sends) {
        if (static_cast<std::size_t>(send.source_bus_index) >= plan.source_bus_count ||
            static_cast<std::size_t>(send.aux_bus_index) >= plan.aux_bus_count ||
            !std::isfinite(send.linear_gain) || send.linear_gain < kMinBusLinearGain ||
            send.linear_gain > kMaxBusLinearGain ||
            (send.tap_point != SendTapPoint::PreFader && send.tap_point != SendTapPoint::PostFader)) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
    }
    if (plan.use_legacy_fast_path) {
        return BusMixerErrorCode::InvalidBufferSize;
    }
    if (plan.group_count > kMaxMixerGroups ||
        plan.source_bus_count == 0U ||
        plan.source_bus_count > kMaxBuses) {
        return BusMixerErrorCode::InvalidBufferSize;
    }
    if (plan.group_to_bus.size() != plan.group_count ||
        plan.group_filters.size() != plan.group_count ||
        plan.source_buses.size() != plan.source_bus_count) {
        return BusMixerErrorCode::InvalidBufferSize;
    }

    bool computed_any_group = false;
    for (std::size_t g = 0U; g < plan.group_count; ++g) {
        if (static_cast<std::size_t>(plan.group_to_bus[g]) >= plan.source_bus_count) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (validate_static_filter_config(plan.group_filters[g]) != FilterErrorCode::None) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (plan.group_filters[g].enabled) {
            computed_any_group = true;
        }
    }
    if (plan.any_group_filter_enabled != computed_any_group) {
        return BusMixerErrorCode::InvalidBufferSize;
    }

    bool computed_any_bus = false;
    bool computed_any_bus_eq = false;
    bool computed_any_bus_comp = false;
    for (std::size_t b = 0U; b < plan.source_bus_count; ++b) {
        const ResolvedBusConfig& bus = plan.source_buses[b];
        if (validate_static_filter_config(bus.filter) != FilterErrorCode::None) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (validate_resolved_eq(bus.eq) != EqErrorCode::None) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (validate_resolved_compressor(bus.compressor) != CompressorErrorCode::None) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (!std::isfinite(bus.linear_gain) ||
            bus.linear_gain < kMinBusLinearGain ||
            bus.linear_gain > kMaxBusLinearGain) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (!std::isfinite(bus.pan_gain_l) ||
            bus.pan_gain_l < 0.0F ||
            bus.pan_gain_l > 1.0F ||
            !std::isfinite(bus.pan_gain_r) ||
            bus.pan_gain_r < 0.0F ||
            bus.pan_gain_r > 1.0F ||
            std::max(bus.pan_gain_l, bus.pan_gain_r) != 1.0F) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (bus.filter.enabled) {
            computed_any_bus = true;
        }
        if (bus.eq.enabled) {
            computed_any_bus_eq = true;
        }
        if (bus.compressor.enabled) {
            computed_any_bus_comp = true;
        }
    }
    if (plan.any_bus_filter_enabled != computed_any_bus ||
        plan.any_bus_eq_enabled != computed_any_bus_eq ||
        plan.any_bus_comp_enabled != computed_any_bus_comp) {
        return BusMixerErrorCode::InvalidBufferSize;
    }
    if (validate_resolved_eq(plan.master_eq) != EqErrorCode::None) {
        return BusMixerErrorCode::InvalidBufferSize;
    }
    if (validate_resolved_compressor(plan.master_compressor) != CompressorErrorCode::None) {
        return BusMixerErrorCode::InvalidBufferSize;
    }

    if (check_scratch_buffers) {
        std::size_t expected_bus_samples = 0U;
        std::size_t expected_aux_samples = 0U;
        if (!checked_mul(plan.source_bus_count, state.block_size, expected_bus_samples) ||
            !checked_mul(plan.use_legacy_fast_path ? 0U : plan.aux_bus_count, state.block_size, expected_aux_samples)) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (state.bus_left.size() != expected_bus_samples || state.bus_right.size() != expected_bus_samples ||
            state.aux_left.size() != expected_aux_samples || state.aux_right.size() != expected_aux_samples) {
            return BusMixerErrorCode::InvalidBufferSize;
        }

        if (plan.any_group_filter_enabled) {
            std::size_t expected_group_samples = 0U;
            if (!checked_mul(plan.group_count, state.block_size, expected_group_samples)) {
                return BusMixerErrorCode::InvalidBufferSize;
            }
            if (state.group_left.size() != expected_group_samples ||
                state.group_right.size() != expected_group_samples) {
                return BusMixerErrorCode::InvalidBufferSize;
            }
        } else if (!state.group_left.empty() || !state.group_right.empty()) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
    }

    return validate_enabled_mixer_filter_states(plan, state);
}

BusMixerError allocate_bus_mixer_state_with_budget(
    const BusRoutingPlan& plan,
    const std::size_t max_voices,
    const std::size_t block_size,
    const std::size_t max_scratch_bytes,
    const std::size_t max_convolution_state_bytes,
    BusMixerState& out_state) {
    if (plan.use_legacy_fast_path) {
        BusMixerState candidate{};
        out_state.swap(candidate);
        return BusMixerError{BusMixerErrorCode::None, {}};
    }
    if (plan.source_bus_count == 0U || plan.source_bus_count > kMaxBuses ||
        plan.aux_bus_count > kMaxBuses - plan.source_bus_count ||
        plan.aux_buses.size() != plan.aux_bus_count || plan.sends.size() > kMaxAuxSendDefinitions) {
        return BusMixerError{BusMixerErrorCode::InvalidConfig, "invalid source/aux routing plan dimensions"};
    }
    if (!plan.use_legacy_fast_path && (block_size == 0U ||
        plan.group_count > kMaxMixerGroups ||
        plan.group_to_bus.size() != plan.group_count ||
        plan.group_filters.size() != plan.group_count ||
        plan.source_buses.size() != plan.source_bus_count)) {
        return BusMixerError{BusMixerErrorCode::InvalidConfig, "invalid BusRoutingPlan or zero block_size"};
    }
    std::size_t voice_routing_bytes = 0U, bus_samples = 0U, group_samples = 0U, aux_samples = 0U;
    std::size_t source_buffer_bytes = 0U, group_buffer_bytes = 0U, aux_buffer_bytes = 0U;
    std::size_t group_state_bytes = 0U, bus_state_bytes = 0U, bus_eq_bytes = 0U, bus_comp_bytes = 0U;
    std::size_t aux_state_bytes = 0U, aux_eq_bytes = 0U, aux_comp_bytes = 0U, total_bytes = 0U;
    const std::size_t runtime_aux_count = plan.use_legacy_fast_path ? 0U : plan.aux_bus_count;
    auto add_payload = [&total_bytes](const std::size_t bytes) noexcept {
        return checked_add(total_bytes, bytes, total_bytes);
    };
    if (!detail::checked_mul(max_voices, sizeof(VoiceRoutingState), voice_routing_bytes) ||
        !detail::checked_mul(plan.source_bus_count, block_size, bus_samples) ||
        !detail::checked_mul(bus_samples, 2U * sizeof(float), source_buffer_bytes) ||
        (plan.any_group_filter_enabled &&
         (!detail::checked_mul(plan.group_count, block_size, group_samples) ||
          !detail::checked_mul(group_samples, 2U * sizeof(float), group_buffer_bytes) ||
          !detail::checked_mul(plan.group_count, sizeof(StereoFilterState), group_state_bytes))) ||
        !detail::checked_mul(runtime_aux_count, block_size, aux_samples) ||
        !detail::checked_mul(aux_samples, 2U * sizeof(float), aux_buffer_bytes) ||
        (plan.any_bus_filter_enabled && !detail::checked_mul(plan.source_bus_count, sizeof(StereoFilterState), bus_state_bytes)) ||
        (plan.any_bus_eq_enabled && !detail::checked_mul(plan.source_bus_count, sizeof(StereoEqState), bus_eq_bytes)) ||
        (plan.any_bus_comp_enabled && !detail::checked_mul(plan.source_bus_count, sizeof(CompressorState), bus_comp_bytes)) ||
        (plan.any_aux_filter_enabled && !detail::checked_mul(runtime_aux_count, sizeof(StereoFilterState), aux_state_bytes)) ||
        (plan.any_aux_eq_enabled && !detail::checked_mul(runtime_aux_count, sizeof(StereoEqState), aux_eq_bytes)) ||
        (plan.any_aux_comp_enabled && !detail::checked_mul(runtime_aux_count, sizeof(CompressorState), aux_comp_bytes))) {
        return BusMixerError{BusMixerErrorCode::MemoryBudgetExceeded, "mixer scratch size overflow"};
    }
    const std::size_t master_eq_bytes = plan.master_eq.enabled ? sizeof(StereoEqState) : 0U;
    const std::size_t master_comp_bytes = plan.master_compressor.enabled ? sizeof(CompressorState) : 0U;
    if (!add_payload(voice_routing_bytes) || !add_payload(source_buffer_bytes) ||
        !add_payload(group_buffer_bytes) || !add_payload(aux_buffer_bytes) ||
        !add_payload(group_state_bytes) || !add_payload(bus_state_bytes) || !add_payload(bus_eq_bytes) ||
        !add_payload(bus_comp_bytes) || !add_payload(master_eq_bytes) || !add_payload(master_comp_bytes) ||
        !add_payload(aux_state_bytes) || !add_payload(aux_eq_bytes) || !add_payload(aux_comp_bytes) ||
        total_bytes > max_scratch_bytes) {
        return BusMixerError{BusMixerErrorCode::MemoryBudgetExceeded, "mixer scratch allocation exceeds kMaxMixerScratchBytes"};
    }

    std::size_t conv_state_bytes = 0U;
    if (!plan.use_legacy_fast_path && plan.any_aux_convolution_enabled) {
        for (std::size_t a = 0U; a < runtime_aux_count; ++a) {
            const ResolvedBusConfig& aux = plan.aux_buses[a];
            if (!aux.convolution_enabled) {
                continue;
            }
            if (aux.convolution_ir == nullptr || !is_valid_prepared_ir(*aux.convolution_ir)) {
                return BusMixerError{BusMixerErrorCode::InvalidConfig, "invalid prepared IR in BusRoutingPlan"};
            }
            std::size_t aux_conv_bytes = 0U;
            if (!detail::compute_aux_convolver_state_bytes(
                    aux.convolution_ir->metadata.partition_count, aux_conv_bytes) ||
                !checked_add(conv_state_bytes, aux_conv_bytes, conv_state_bytes) ||
                conv_state_bytes > max_convolution_state_bytes) {
                return BusMixerError{
                    BusMixerErrorCode::MemoryBudgetExceeded,
                    "convolution state allocation exceeds kMaxConvolutionStateBytes"};
            }
        }
    }

    BusMixerState candidate{};
    try {
        if (!plan.use_legacy_fast_path) {
            candidate.block_size = block_size;
            candidate.voice_routing.assign(max_voices, VoiceRoutingState{});
            candidate.bus_left.assign(bus_samples, 0.0F);
            candidate.bus_right.assign(bus_samples, 0.0F);
            candidate.aux_left.assign(aux_samples, 0.0F);
            candidate.aux_right.assign(aux_samples, 0.0F);
            if (plan.any_group_filter_enabled) {
                candidate.group_left.assign(group_samples, 0.0F);
                candidate.group_right.assign(group_samples, 0.0F);
                candidate.group_states.assign(plan.group_count, StereoFilterState{});
            }
            if (plan.any_bus_filter_enabled) candidate.bus_states.assign(plan.source_bus_count, StereoFilterState{});
            if (plan.any_bus_eq_enabled) candidate.bus_eq_states.assign(plan.source_bus_count, StereoEqState{});
            if (plan.master_eq.enabled) candidate.master_eq_state.assign(1U, StereoEqState{});
            if (plan.any_bus_comp_enabled) candidate.bus_comp_states.assign(plan.source_bus_count, CompressorState{});
            if (plan.master_compressor.enabled) candidate.master_comp_state.assign(1U, CompressorState{});
            if (plan.any_aux_filter_enabled) candidate.aux_states.assign(runtime_aux_count, StereoFilterState{});
            if (plan.any_aux_eq_enabled) candidate.aux_eq_states.assign(runtime_aux_count, StereoEqState{});
            if (plan.any_aux_comp_enabled) candidate.aux_comp_states.assign(runtime_aux_count, CompressorState{});
            if (plan.any_aux_convolution_enabled) {
                candidate.aux_convolver_states.resize(runtime_aux_count);
                for (std::size_t a = 0U; a < runtime_aux_count; ++a) {
                    const ResolvedBusConfig& aux = plan.aux_buses[a];
                    if (!aux.convolution_enabled) {
                        continue;
                    }
                    if (!detail::allocate_aux_convolver_state(
                            *aux.convolution_ir,
                            aux.convolution_wet_trim_linear,
                            candidate.aux_convolver_states[a])) {
                        return BusMixerError{BusMixerErrorCode::AllocationFailed, {}};
                    }
                }
            }
        }
    } catch (const std::bad_alloc&) {
        return BusMixerError{BusMixerErrorCode::AllocationFailed, {}};
    } catch (const std::length_error&) {
        return BusMixerError{BusMixerErrorCode::MemoryBudgetExceeded, {}};
    }
    out_state.swap(candidate);
    return BusMixerError{BusMixerErrorCode::None, {}};
}

} // namespace detail

BusRoutingPlanResult build_bus_routing_plan(
    const InstrumentManifest& manifest,
    const BusMixerConfig& config) {
    ResolvedParametricEq resolved_master_eq{};
    if (resolve_parametric_eq(config.master_eq, resolved_master_eq) != EqErrorCode::None) {
        return make_plan_error(
            BusMixerErrorCode::InvalidConfig,
            "invalid master parametric EQ config");
    }
    ResolvedCompressorConfig resolved_master_comp{};
    if (resolve_compressor_config(config.master_compressor, resolved_master_comp) != CompressorErrorCode::None) {
        return make_plan_error(
            BusMixerErrorCode::InvalidConfig,
            "invalid master compressor config");
    }

    if (!config.enabled && (!config.aux_buses.empty() || !config.aux_sends.empty())) {
        return make_plan_error(
            BusMixerErrorCode::InvalidConfig,
            "auxiliary configuration requires BusMixerConfig::enabled == true");
    }

    if (!config.enabled) {
        if (config.master_eq.enabled || config.master_compressor.enabled) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "master DSP requires BusMixerConfig::enabled == true");
        }
        for (const BusDefinition& bus : manifest.buses) {
            if (validate_parametric_eq_config(bus.eq) != EqErrorCode::None) {
                return make_plan_error(
                    BusMixerErrorCode::InvalidConfig,
                    "invalid per-bus EQ config in manifest.buses");
            }
            if (validate_compressor_config(bus.compressor) != CompressorErrorCode::None) {
                return make_plan_error(
                    BusMixerErrorCode::InvalidConfig,
                    "invalid per-bus compressor config in manifest.buses");
            }
            if (bus.eq.enabled || bus.compressor.enabled) {
                return make_plan_error(
                    BusMixerErrorCode::InvalidConfig,
                    "per-bus DSP in manifest.buses requires BusMixerConfig::enabled == true");
            }
        }
        for (const BusDefinition& bus : config.buses) {
            if (validate_parametric_eq_config(bus.eq) != EqErrorCode::None) {
                return make_plan_error(
                    BusMixerErrorCode::InvalidConfig,
                    "invalid per-bus EQ config in config.buses");
            }
            if (validate_compressor_config(bus.compressor) != CompressorErrorCode::None) {
                return make_plan_error(
                    BusMixerErrorCode::InvalidConfig,
                    "invalid per-bus compressor config in config.buses");
            }
            if (bus.eq.enabled || bus.compressor.enabled) {
                return make_plan_error(
                    BusMixerErrorCode::InvalidConfig,
                    "per-bus DSP in config.buses requires BusMixerConfig::enabled == true");
            }
        }
        BusRoutingPlan plan{};
        plan.use_legacy_fast_path = true;
        return BusRoutingPlanResult{std::move(plan), BusMixerError{BusMixerErrorCode::None, ""}};
    }

    if (manifest.groups.size() > kMaxMixerGroups) {
        return make_plan_error(
            BusMixerErrorCode::GroupLimitExceeded,
            "manifest group count exceeds kMaxMixerGroups");
    }

    std::unordered_map<std::string, std::size_t> group_id_to_index;
    group_id_to_index.reserve(manifest.groups.size());
    for (std::size_t g = 0U; g < manifest.groups.size(); ++g) {
        const std::string& gid = manifest.groups[g].id;
        if (gid.empty()) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "manifest group id must not be empty");
        }
        if (!group_id_to_index.emplace(gid, g).second) {
            return make_plan_error(
                BusMixerErrorCode::DuplicateIdentifier,
                "duplicate group id in manifest: " + gid);
        }
    }

    std::vector<BusDefinition> fallback_default_buses;
    const std::vector<BusDefinition>* effective_buses = nullptr;
    if (!config.buses.empty()) {
        effective_buses = &config.buses;
    } else if (!manifest.buses.empty()) {
        effective_buses = &manifest.buses;
    } else {
        fallback_default_buses.push_back(BusDefinition{"bus_1", 0.0F, 0.0F, false, StaticFilterConfig{}});
        effective_buses = &fallback_default_buses;
    }

    if (effective_buses->size() > kMaxBuses) {
        return make_plan_error(
            BusMixerErrorCode::BusLimitExceeded,
            "bus count exceeds kMaxBuses");
    }

    if (effective_buses->empty()) {
        return make_plan_error(BusMixerErrorCode::InvalidConfig, "at least one source bus is required");
    }
    if (config.aux_buses.size() > kMaxBuses - effective_buses->size()) {
        return make_plan_error(BusMixerErrorCode::BusLimitExceeded, "source plus auxiliary bus count exceeds kMaxBuses");
    }
    const std::size_t maximum_send_definitions = std::min(
        kMaxAuxSendDefinitions,
        2U * effective_buses->size() * config.aux_buses.size());
    if (config.aux_sends.size() > maximum_send_definitions) {
        return make_plan_error(BusMixerErrorCode::InvalidConfig, "auxiliary send definition capacity exceeded");
    }
    if (!config.aux_sends.empty() && config.aux_buses.empty()) {
        return make_plan_error(BusMixerErrorCode::InvalidConfig, "auxiliary sends require at least one aux return");
    }

    BusRoutingPlan plan{};
    plan.use_legacy_fast_path = false;
    plan.group_count = manifest.groups.size();
    plan.source_bus_count = effective_buses->size();
    plan.aux_bus_count = config.aux_buses.size();
    plan.group_to_bus.assign(plan.group_count, 0U);
    plan.group_filters.assign(plan.group_count, StaticFilterConfig{});
    plan.source_buses.reserve(plan.source_bus_count);
    plan.aux_buses.reserve(plan.aux_bus_count);
    plan.sends.reserve(config.aux_sends.size());
    plan.master_eq = resolved_master_eq;
    plan.master_compressor = resolved_master_comp;

    std::unordered_map<std::string, std::size_t> bus_id_to_index;
    bus_id_to_index.reserve(plan.source_bus_count);
    for (std::size_t b = 0U; b < effective_buses->size(); ++b) {
        const BusDefinition& src = (*effective_buses)[b];
        if (src.id.empty()) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "bus id must not be empty");
        }
        if (!bus_id_to_index.emplace(src.id, b).second) {
            return make_plan_error(
                BusMixerErrorCode::DuplicateIdentifier,
                "duplicate bus id: " + src.id);
        }
        if (!std::isfinite(src.gain_db) ||
            src.gain_db < kMinBusGainDb ||
            src.gain_db > kMaxBusGainDb) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "bus gain_db must be finite and in [-96.0, 24.0]");
        }
        if (!std::isfinite(src.pan) ||
            src.pan < -1.0F ||
            src.pan > 1.0F) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "bus pan must be finite and in [-1.0, 1.0]");
        }
        if (validate_static_filter_config(src.filter) != FilterErrorCode::None) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "invalid bus static filter config");
        }
        ResolvedParametricEq resolved_bus_eq{};
        if (resolve_parametric_eq(src.eq, resolved_bus_eq) != EqErrorCode::None) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "invalid bus parametric EQ config");
        }
        ResolvedCompressorConfig resolved_bus_comp{};
        if (resolve_compressor_config(src.compressor, resolved_bus_comp) != CompressorErrorCode::None) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "invalid bus compressor config");
        }

        const float linear_gain = static_cast<float>(
            std::pow(10.0, static_cast<double>(src.gain_db) / 20.0));
        if (!std::isfinite(linear_gain) ||
            linear_gain < kMinBusLinearGain ||
            linear_gain > kMaxBusLinearGain) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "resolved bus linear_gain out of range");
        }

        ResolvedBusConfig resolved{};
        resolved.linear_gain = linear_gain;
        resolved.pan_gain_l = std::min(1.0F, 1.0F - src.pan);
        resolved.pan_gain_r = std::min(1.0F, 1.0F + src.pan);
        resolved.muted = src.muted;
        resolved.filter = src.filter;
        resolved.eq = resolved_bus_eq;
        resolved.compressor = resolved_bus_comp;
        if (resolved.filter.enabled) {
            plan.any_bus_filter_enabled = true;
        }
        if (resolved.eq.enabled) {
            plan.any_bus_eq_enabled = true;
        }
        if (resolved.compressor.enabled) {
            plan.any_bus_comp_enabled = true;
        }
        plan.source_buses.push_back(resolved);
    }

    std::unordered_set<std::string> all_bus_ids;
    all_bus_ids.reserve(plan.source_bus_count + plan.aux_bus_count);
    for (const BusDefinition& source : *effective_buses) {
        all_bus_ids.insert(source.id);
    }
    std::unordered_map<std::string, std::size_t> aux_id_to_index;
    aux_id_to_index.reserve(plan.aux_bus_count);
    for (std::size_t a = 0U; a < plan.aux_bus_count; ++a) {
        const AuxBusDefinition& aux_def = config.aux_buses[a];
        const BusDefinition& src = aux_def.processing;
        if (src.id.empty()) {
            return make_plan_error(BusMixerErrorCode::InvalidConfig, "aux bus id must not be empty");
        }
        if (!all_bus_ids.insert(src.id).second) {
            return make_plan_error(BusMixerErrorCode::DuplicateIdentifier, "duplicate or cross-role bus id: " + src.id);
        }
        aux_id_to_index.emplace(src.id, a);
        if (!std::isfinite(src.gain_db) || src.gain_db < kMinBusGainDb || src.gain_db > kMaxBusGainDb ||
            !std::isfinite(src.pan) || src.pan < -1.0F || src.pan > 1.0F ||
            validate_static_filter_config(src.filter) != FilterErrorCode::None) {
            return make_plan_error(BusMixerErrorCode::InvalidConfig, "invalid auxiliary bus gain, pan, or static filter");
        }
        ResolvedBusConfig resolved{};
        if (resolve_parametric_eq(src.eq, resolved.eq) != EqErrorCode::None ||
            resolve_compressor_config(src.compressor, resolved.compressor) != CompressorErrorCode::None) {
            return make_plan_error(BusMixerErrorCode::InvalidConfig, "invalid auxiliary bus EQ or compressor config");
        }
        resolved.linear_gain = static_cast<float>(std::pow(10.0, static_cast<double>(src.gain_db) / 20.0));
        if (!std::isfinite(resolved.linear_gain) || resolved.linear_gain < kMinBusLinearGain ||
            resolved.linear_gain > kMaxBusLinearGain) {
            return make_plan_error(BusMixerErrorCode::InvalidConfig, "resolved auxiliary bus gain out of range");
        }
        resolved.pan_gain_l = std::min(1.0F, 1.0F - src.pan);
        resolved.pan_gain_r = std::min(1.0F, 1.0F + src.pan);
        resolved.muted = src.muted;
        resolved.filter = src.filter;
        if (!std::isfinite(aux_def.convolution.wet_trim_db) ||
            aux_def.convolution.wet_trim_db < -kMaxAuxConvolutionWetTrimDb ||
            aux_def.convolution.wet_trim_db > kMaxAuxConvolutionWetTrimDb) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "auxiliary convolution wet_trim_db must be finite and in [-24.0, 24.0]");
        }
        if (aux_def.convolution.enabled) {
            if (aux_def.convolution.ir == nullptr || !is_valid_prepared_ir(*aux_def.convolution.ir)) {
                return make_plan_error(
                    BusMixerErrorCode::InvalidConfig,
                    "enabled auxiliary convolution requires a valid prepared IR");
            }
            const float wet_trim_linear = static_cast<float>(
                std::pow(10.0, static_cast<double>(aux_def.convolution.wet_trim_db) / 20.0));
            if (!std::isfinite(wet_trim_linear) ||
                wet_trim_linear < kMinAuxWetTrimLinear ||
                wet_trim_linear > kMaxBusLinearGain) {
                return make_plan_error(
                    BusMixerErrorCode::InvalidConfig,
                    "resolved auxiliary convolution wet trim out of range");
            }
            resolved.convolution_enabled = true;
            resolved.convolution_ir = aux_def.convolution.ir;
            resolved.convolution_wet_trim_linear = wet_trim_linear;
        }
        plan.any_aux_filter_enabled = plan.any_aux_filter_enabled || resolved.filter.enabled;
        plan.any_aux_eq_enabled = plan.any_aux_eq_enabled || resolved.eq.enabled;
        plan.any_aux_comp_enabled = plan.any_aux_comp_enabled || resolved.compressor.enabled;
        plan.any_aux_convolution_enabled = plan.any_aux_convolution_enabled || resolved.convolution_enabled;
        if (resolved.filter.enabled || resolved.eq.enabled || resolved.compressor.enabled ||
            resolved.convolution_enabled ||
            resolved.linear_gain != 1.0F || resolved.pan_gain_l != 1.0F || resolved.pan_gain_r != 1.0F || resolved.muted) {
            plan.requires_aux_processing = true;
        }
        plan.aux_buses.push_back(resolved);
    }

    std::unordered_set<std::string> send_ids;
    send_ids.reserve(config.aux_sends.size());
    std::set<std::tuple<std::size_t, std::size_t, SendTapPoint>> send_routes;
    for (const AuxSendDefinition& send : config.aux_sends) {
        if (send.id.empty() || !send_ids.insert(send.id).second) {
            return make_plan_error(BusMixerErrorCode::DuplicateIdentifier, "send id must be non-empty and unique");
        }
        const auto source_it = bus_id_to_index.find(send.source_bus_id);
        const auto aux_it = aux_id_to_index.find(send.destination_aux_id);
        if (source_it == bus_id_to_index.end()) {
            return make_plan_error(BusMixerErrorCode::UnknownBusReference, "send source must name an effective source bus");
        }
        if (aux_it == aux_id_to_index.end()) {
            return make_plan_error(BusMixerErrorCode::UnknownBusReference, "send destination must name an auxiliary return");
        }
        if (send.tap_point != SendTapPoint::PreFader && send.tap_point != SendTapPoint::PostFader) {
            return make_plan_error(BusMixerErrorCode::InvalidConfig, "invalid auxiliary send tap point");
        }
        if (!std::isfinite(send.gain_db) || send.gain_db < kMinBusGainDb || send.gain_db > kMaxBusGainDb) {
            return make_plan_error(BusMixerErrorCode::InvalidConfig, "send gain_db must be finite and in [-96.0, 24.0]");
        }
        if (!send_routes.emplace(source_it->second, aux_it->second, send.tap_point).second) {
            return make_plan_error(BusMixerErrorCode::DuplicateIdentifier, "duplicate source/destination/tap send route");
        }
        const float send_gain = static_cast<float>(std::pow(10.0, static_cast<double>(send.gain_db) / 20.0));
        if (!std::isfinite(send_gain) || send_gain < kMinBusLinearGain || send_gain > kMaxBusLinearGain) {
            return make_plan_error(BusMixerErrorCode::InvalidConfig, "resolved send gain out of range");
        }
        plan.sends.push_back(ResolvedAuxSend{
            static_cast<std::uint8_t>(source_it->second),
            static_cast<std::uint8_t>(aux_it->second),
            send_gain,
            send.tap_point,
            send.enabled});
        if (send.enabled) {
            plan.requires_aux_processing = true;
        }
    }

    std::unordered_set<std::size_t> configured_group_indices;
    configured_group_indices.reserve(config.group_filters.size());
    for (const GroupFilterSetting& gf : config.group_filters) {
        if (validate_static_filter_config(gf.filter) != FilterErrorCode::None) {
            return make_plan_error(
                BusMixerErrorCode::InvalidConfig,
                "invalid group static filter config");
        }
        const auto git = group_id_to_index.find(gf.group_id);
        if (git == group_id_to_index.end()) {
            return make_plan_error(
                BusMixerErrorCode::UnknownGroupReference,
                "group filter references unknown group_id: " + gf.group_id);
        }
        if (!configured_group_indices.insert(git->second).second) {
            return make_plan_error(
                BusMixerErrorCode::DuplicateIdentifier,
                "duplicate group filter setting for group_id: " + gf.group_id);
        }
        plan.group_filters[git->second] = gf.filter;
        if (gf.filter.enabled) {
            plan.any_group_filter_enabled = true;
        }
    }

    bool all_groups_bus_zero = true;
    for (std::size_t g = 0U; g < manifest.groups.size(); ++g) {
        const std::string& bus_id = manifest.groups[g].output_bus;
        const auto bit = bus_id_to_index.find(bus_id);
        if (bit == bus_id_to_index.end()) {
            return make_plan_error(
                BusMixerErrorCode::UnknownBusReference,
                "group references unknown output_bus: " + bus_id);
        }
        plan.group_to_bus[g] = static_cast<std::uint8_t>(bit->second);
        if (bit->second != 0U) {
            all_groups_bus_zero = false;
        }
    }

    const BusDefinition& first_bus = (*effective_buses)[0];
    const bool neutral_single_bus =
        (plan.source_bus_count == 1U) &&
        (first_bus.id == "bus_1") &&
        all_groups_bus_zero &&
        !plan.any_group_filter_enabled &&
        (first_bus.gain_db == 0.0F) &&
        (first_bus.pan == 0.0F) &&
        !first_bus.muted &&
        !first_bus.filter.enabled &&
        !first_bus.eq.enabled &&
        !first_bus.compressor.enabled &&
        !plan.master_eq.enabled &&
        !plan.master_compressor.enabled;

    plan.use_legacy_fast_path = neutral_single_bus && !plan.requires_aux_processing;
    return BusRoutingPlanResult{std::move(plan), BusMixerError{BusMixerErrorCode::None, ""}};
}

BusMixerError allocate_bus_mixer_state(
    const BusRoutingPlan& plan,
    const std::size_t max_voices,
    const std::size_t block_size,
    BusMixerState& out_state) {
    return detail::allocate_bus_mixer_state_with_budget(
        plan, max_voices, block_size, kMaxMixerScratchBytes, kMaxConvolutionStateBytes, out_state);
}

BusMixerErrorCode validate_enabled_mixer_filter_states(
    const BusRoutingPlan& plan,
    const BusMixerState& state) noexcept {
    if (plan.group_count > kMaxMixerGroups ||
        plan.source_bus_count == 0U || plan.source_bus_count > kMaxBuses ||
        plan.aux_bus_count > kMaxBuses - plan.source_bus_count ||
        plan.group_filters.size() != plan.group_count ||
        plan.source_buses.size() != plan.source_bus_count ||
        plan.aux_buses.size() != plan.aux_bus_count ||
        plan.sends.size() > kMaxAuxSendDefinitions) {
        return BusMixerErrorCode::InvalidBufferSize;
    }

    const std::size_t max_send_count = std::min(
        kMaxAuxSendDefinitions, 2U * plan.source_bus_count * plan.aux_bus_count);
    if (plan.sends.size() > max_send_count) {
        return BusMixerErrorCode::InvalidBufferSize;
    }
    bool expected_aux_processing = false;
    bool computed_aux_filter = false;
    bool computed_aux_eq = false;
    bool computed_aux_comp = false;
    bool computed_aux_conv = false;
    for (const ResolvedBusConfig& aux : plan.aux_buses) {
        if (validate_static_filter_config(aux.filter) != FilterErrorCode::None ||
            validate_resolved_eq(aux.eq) != EqErrorCode::None ||
            validate_resolved_compressor(aux.compressor) != CompressorErrorCode::None ||
            !std::isfinite(aux.linear_gain) || aux.linear_gain < kMinBusLinearGain ||
            aux.linear_gain > kMaxBusLinearGain || !std::isfinite(aux.pan_gain_l) ||
            aux.pan_gain_l < 0.0F || aux.pan_gain_l > 1.0F || !std::isfinite(aux.pan_gain_r) ||
            aux.pan_gain_r < 0.0F || aux.pan_gain_r > 1.0F ||
            std::max(aux.pan_gain_l, aux.pan_gain_r) != 1.0F) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (aux.convolution_enabled) {
            if (aux.convolution_ir == nullptr || !is_valid_prepared_ir(*aux.convolution_ir) ||
                !std::isfinite(aux.convolution_wet_trim_linear) ||
                aux.convolution_wet_trim_linear < kMinAuxWetTrimLinear ||
                aux.convolution_wet_trim_linear > kMaxBusLinearGain) {
                return BusMixerErrorCode::InvalidBufferSize;
            }
        } else if (aux.convolution_ir != nullptr) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        expected_aux_processing = expected_aux_processing || aux.filter.enabled || aux.eq.enabled ||
                                  aux.compressor.enabled || aux.convolution_enabled || aux.muted ||
                                  aux.linear_gain != 1.0F || aux.pan_gain_l != 1.0F || aux.pan_gain_r != 1.0F;
        computed_aux_filter = computed_aux_filter || aux.filter.enabled;
        computed_aux_eq = computed_aux_eq || aux.eq.enabled;
        computed_aux_comp = computed_aux_comp || aux.compressor.enabled;
        computed_aux_conv = computed_aux_conv || aux.convolution_enabled;
    }
    for (std::size_t i = 0U; i < plan.sends.size(); ++i) {
        const ResolvedAuxSend& send = plan.sends[i];
        if (static_cast<std::size_t>(send.source_bus_index) >= plan.source_bus_count ||
            static_cast<std::size_t>(send.aux_bus_index) >= plan.aux_bus_count ||
            !std::isfinite(send.linear_gain) || send.linear_gain < kMinBusLinearGain ||
            send.linear_gain > kMaxBusLinearGain ||
            (send.tap_point != SendTapPoint::PreFader && send.tap_point != SendTapPoint::PostFader)) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        expected_aux_processing = expected_aux_processing || send.enabled;
        for (std::size_t j = 0U; j < i; ++j) {
            const ResolvedAuxSend& prior = plan.sends[j];
            if (send.source_bus_index == prior.source_bus_index &&
                send.aux_bus_index == prior.aux_bus_index && send.tap_point == prior.tap_point) {
                return BusMixerErrorCode::InvalidBufferSize;
            }
        }
    }
    if (plan.requires_aux_processing != expected_aux_processing) {
        return BusMixerErrorCode::InvalidBufferSize;
    }
    if (plan.any_aux_filter_enabled != computed_aux_filter ||
        plan.any_aux_eq_enabled != computed_aux_eq ||
        plan.any_aux_comp_enabled != computed_aux_comp ||
        plan.any_aux_convolution_enabled != computed_aux_conv) return BusMixerErrorCode::InvalidBufferSize;

    bool computed_any_group = false;
    for (std::size_t g = 0U; g < plan.group_count; ++g) {
        if (plan.group_filters[g].enabled) {
            computed_any_group = true;
            break;
        }
    }
    if (plan.any_group_filter_enabled != computed_any_group) {
        return BusMixerErrorCode::InvalidBufferSize;
    }

    bool computed_any_bus = false;
    bool computed_any_bus_eq = false;
    bool computed_any_bus_comp = false;
    for (std::size_t b = 0U; b < plan.source_bus_count; ++b) {
        if (plan.source_buses[b].filter.enabled) {
            computed_any_bus = true;
        }
        if (plan.source_buses[b].eq.enabled) {
            computed_any_bus_eq = true;
        }
        if (plan.source_buses[b].compressor.enabled) {
            computed_any_bus_comp = true;
        }
    }
    if (plan.any_bus_filter_enabled != computed_any_bus ||
        plan.any_bus_eq_enabled != computed_any_bus_eq ||
        plan.any_bus_comp_enabled != computed_any_bus_comp) {
        return BusMixerErrorCode::InvalidBufferSize;
    }

    if (state.group_states.size() != (plan.any_group_filter_enabled ? plan.group_count : 0U)) return BusMixerErrorCode::InvalidBufferSize;
    if (plan.any_group_filter_enabled) {
        for (std::size_t g = 0U; g < plan.group_count; ++g) {
            if (plan.group_filters[g].enabled && !is_finite_stereo_state(state.group_states[g])) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
        }
    }

    if (state.bus_states.size() != (plan.any_bus_filter_enabled ? plan.source_bus_count : 0U)) return BusMixerErrorCode::InvalidBufferSize;
    if (plan.any_bus_filter_enabled) {
        for (std::size_t b = 0U; b < plan.source_bus_count; ++b) {
            if (!plan.source_buses[b].muted &&
                plan.source_buses[b].filter.enabled &&
                !is_finite_stereo_state(state.bus_states[b])) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
        }
    }

    if (state.bus_eq_states.size() != (plan.any_bus_eq_enabled ? plan.source_bus_count : 0U)) return BusMixerErrorCode::InvalidBufferSize;
    if (plan.any_bus_eq_enabled) {
        for (std::size_t b = 0U; b < plan.source_bus_count; ++b) {
            if (!plan.source_buses[b].muted &&
                plan.source_buses[b].eq.enabled &&
                !is_finite_stereo_eq_state(state.bus_eq_states[b])) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
        }
    }

    if (state.master_eq_state.size() != (plan.master_eq.enabled ? 1U : 0U)) return BusMixerErrorCode::InvalidBufferSize;
    if (plan.master_eq.enabled) {
        if (!is_finite_stereo_eq_state(state.master_eq_state[0])) {
            return BusMixerErrorCode::NonFiniteOutput;
        }
    }

    if (state.bus_comp_states.size() != (plan.any_bus_comp_enabled ? plan.source_bus_count : 0U)) return BusMixerErrorCode::InvalidBufferSize;
    if (plan.any_bus_comp_enabled) {
        for (std::size_t b = 0U; b < plan.source_bus_count; ++b) {
            if (!plan.source_buses[b].muted &&
                plan.source_buses[b].compressor.enabled &&
                !is_finite_compressor_state(state.bus_comp_states[b])) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
        }
    }

    if (state.master_comp_state.size() != (plan.master_compressor.enabled ? 1U : 0U)) return BusMixerErrorCode::InvalidBufferSize;
    if (plan.master_compressor.enabled) {
        if (!is_finite_compressor_state(state.master_comp_state[0])) {
            return BusMixerErrorCode::NonFiniteOutput;
        }
    }

    const std::size_t runtime_aux_count = plan.use_legacy_fast_path ? 0U : plan.aux_bus_count;
    std::size_t expected_aux_samples = 0U;
    if (!detail::checked_mul(runtime_aux_count, state.block_size, expected_aux_samples) ||
        state.aux_left.size() != expected_aux_samples ||
        state.aux_right.size() != expected_aux_samples ||
        state.aux_states.size() != (plan.any_aux_filter_enabled ? runtime_aux_count : 0U) ||
        state.aux_eq_states.size() != (plan.any_aux_eq_enabled ? runtime_aux_count : 0U) ||
        state.aux_comp_states.size() != (plan.any_aux_comp_enabled ? runtime_aux_count : 0U) ||
        state.aux_convolver_states.size() != (plan.any_aux_convolution_enabled ? runtime_aux_count : 0U)) {
        return BusMixerErrorCode::InvalidBufferSize;
    }
    for (std::size_t a = 0U; a < runtime_aux_count; ++a) {
        if (plan.any_aux_convolution_enabled && plan.aux_buses[a].convolution_enabled &&
            !detail::validate_aux_convolver_state(*plan.aux_buses[a].convolution_ir, state.aux_convolver_states[a])) {
            return BusMixerErrorCode::InvalidBufferSize;
        }
        if (plan.any_aux_filter_enabled && !plan.aux_buses[a].muted &&
            plan.aux_buses[a].filter.enabled && !is_finite_stereo_state(state.aux_states[a])) return BusMixerErrorCode::NonFiniteOutput;
        if (plan.any_aux_eq_enabled && !plan.aux_buses[a].muted &&
            plan.aux_buses[a].eq.enabled && !is_finite_stereo_eq_state(state.aux_eq_states[a])) return BusMixerErrorCode::NonFiniteOutput;
        if (plan.any_aux_comp_enabled && !plan.aux_buses[a].muted &&
            plan.aux_buses[a].compressor.enabled && !is_finite_compressor_state(state.aux_comp_states[a])) return BusMixerErrorCode::NonFiniteOutput;
    }

    return BusMixerErrorCode::None;
}

bool has_pending_mixer_tail(
    const BusRoutingPlan& plan,
    const BusMixerState& state) noexcept {
    if (detail::validate_bus_routing_plan_and_state(plan, state, false) != BusMixerErrorCode::None) {
        return false;
    }

    if (plan.any_group_filter_enabled) {
        for (std::size_t g = 0U; g < plan.group_count; ++g) {
            if (!plan.group_filters[g].enabled) {
                continue;
            }
            const std::size_t bus_index = static_cast<std::size_t>(plan.group_to_bus[g]);
            if (!plan.source_buses[bus_index].muted && is_non_zero_stereo_state(state.group_states[g])) {
                return true;
            }
        }
    }

    if (plan.any_bus_filter_enabled) {
        for (std::size_t b = 0U; b < plan.source_bus_count; ++b) {
            if (!plan.source_buses[b].muted &&
                plan.source_buses[b].filter.enabled &&
                is_non_zero_stereo_state(state.bus_states[b])) {
                return true;
            }
        }
    }

    if (plan.any_bus_eq_enabled) {
        for (std::size_t b = 0U; b < plan.source_bus_count; ++b) {
            if (!plan.source_buses[b].muted &&
                is_non_zero_stereo_eq_state(state.bus_eq_states[b], plan.source_buses[b].eq)) {
                return true;
            }
        }
    }

    if (plan.master_eq.enabled &&
        is_non_zero_stereo_eq_state(state.master_eq_state[0], plan.master_eq)) {
        return true;
    }

    for (std::size_t a = 0U; a < plan.aux_bus_count; ++a) {
        const ResolvedBusConfig& aux = plan.aux_buses[a];
        if (aux.muted) continue;
        if (aux.convolution_enabled && state.aux_convolver_states[a].metadata.remaining_tail_frames > 0U) return true;
        if (aux.filter.enabled && is_non_zero_stereo_state(state.aux_states[a])) return true;
        if (aux.eq.enabled && is_non_zero_stereo_eq_state(state.aux_eq_states[a], aux.eq)) return true;
    }

    return false;
}

std::uint64_t max_pending_convolution_tail_frames(
    const BusRoutingPlan& plan,
    const BusMixerState& state) noexcept {
    if (detail::validate_bus_routing_plan_and_state(plan, state, false) != BusMixerErrorCode::None) {
        return 0U;
    }
    if (plan.use_legacy_fast_path || !plan.any_aux_convolution_enabled) {
        return 0U;
    }
    std::uint64_t max_tail = 0U;
    for (std::size_t a = 0U; a < plan.aux_bus_count; ++a) {
        const ResolvedBusConfig& aux = plan.aux_buses[a];
        if (aux.muted || !aux.convolution_enabled) {
            continue;
        }
        max_tail = std::max(max_tail, state.aux_convolver_states[a].metadata.remaining_tail_frames);
    }
    return max_tail;
}

BusMixerErrorCode mix_and_process_buses(
    const BusRoutingPlan& plan,
    BusMixerState& state,
    const std::span<float> out_left,
    const std::span<float> out_right) noexcept {
    const std::size_t frame_count = out_left.size();
    if (out_right.size() != frame_count || frame_count > state.block_size) {
        return BusMixerErrorCode::InvalidBufferSize;
    }

    const BusMixerErrorCode preflight =
        detail::validate_bus_routing_plan_and_state(plan, state, true);
    if (preflight != BusMixerErrorCode::None) {
        return preflight;
    }
    // Tier 3 bounded input-buffer finiteness preflight before clearing outputs or mutating state.
    if (plan.any_group_filter_enabled) {
        for (std::size_t g = 0U; g < plan.group_count; ++g) {
            const std::size_t g_offset = g * state.block_size;
            for (std::size_t f = 0U; f < frame_count; ++f) {
                if (!std::isfinite(state.group_left[g_offset + f]) ||
                    !std::isfinite(state.group_right[g_offset + f])) {
                    return BusMixerErrorCode::NonFiniteOutput;
                }
            }
        }
    }
    for (std::size_t b = 0U; b < plan.source_bus_count; ++b) {
        if (plan.source_buses[b].muted) {
            continue;
        }
        const std::size_t b_offset = b * state.block_size;
        for (std::size_t f = 0U; f < frame_count; ++f) {
            if (!std::isfinite(state.bus_left[b_offset + f]) ||
                !std::isfinite(state.bus_right[b_offset + f])) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
        }
    }

    std::fill_n(out_left.data(), frame_count, 0.0F);
    std::fill_n(out_right.data(), frame_count, 0.0F);
    std::fill(state.aux_left.begin(), state.aux_left.end(), 0.0F);
    std::fill(state.aux_right.begin(), state.aux_right.end(), 0.0F);

    if (plan.any_group_filter_enabled) {
        for (std::size_t g = 0U; g < plan.group_count; ++g) {
            const std::size_t g_offset = g * state.block_size;
            const std::size_t bus_index = static_cast<std::size_t>(plan.group_to_bus[g]);
            const std::size_t b_offset = bus_index * state.block_size;
            const StaticFilterConfig& gf = plan.group_filters[g];

            for (std::size_t f = 0U; f < frame_count; ++f) {
                float gl = state.group_left[g_offset + f];
                float gr = state.group_right[g_offset + f];
                if (!std::isfinite(gl) || !std::isfinite(gr)) {
                    return BusMixerErrorCode::NonFiniteOutput;
                }
                if (gf.enabled) {
                    const BusMixerErrorCode svf_err =
                        process_stereo_static_svf_frame(gl, gr, state.group_states[g], gf);
                    if (svf_err != BusMixerErrorCode::None) {
                        return svf_err;
                    }
                }
                const float bl = state.bus_left[b_offset + f] + gl;
                const float br = state.bus_right[b_offset + f] + gr;
                if (!std::isfinite(bl) || !std::isfinite(br)) {
                    return BusMixerErrorCode::NonFiniteOutput;
                }
                state.bus_left[b_offset + f] = bl;
                state.bus_right[b_offset + f] = br;
            }
        }
    }

    for (std::size_t b = 0U; b < plan.source_bus_count; ++b) {
        const ResolvedBusConfig& bus = plan.source_buses[b];
        if (bus.muted) {
            continue;
        }
        const std::size_t b_offset = b * state.block_size;
        for (std::size_t f = 0U; f < frame_count; ++f) {
            float bl = state.bus_left[b_offset + f];
            float br = state.bus_right[b_offset + f];
            if (!std::isfinite(bl) || !std::isfinite(br)) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
            if (bus.filter.enabled) {
                const BusMixerErrorCode svf_err =
                    process_stereo_static_svf_frame(bl, br, state.bus_states[b], bus.filter);
                if (svf_err != BusMixerErrorCode::None) {
                    return svf_err;
                }
            }
            if (bus.eq.enabled) {
                if (process_stereo_eq_frame(bl, br, state.bus_eq_states[b], bus.eq) != EqErrorCode::None) {
                    return BusMixerErrorCode::NonFiniteOutput;
                }
            }
            if (bus.compressor.enabled) {
                if (process_stereo_compressor_frame(
                        bl, br, state.bus_comp_states[b], bus.compressor) != CompressorErrorCode::None) {
                    return BusMixerErrorCode::NonFiniteOutput;
                }
            }

            const float scaled_l = bl * bus.linear_gain * bus.pan_gain_l;
            const float scaled_r = br * bus.linear_gain * bus.pan_gain_r;

            // Sends copy post-insert audio. Iterate declaration order inside the
            // ascending source-bus loop to make accumulation reproducible.
            for (std::size_t send_index = 0U; send_index < plan.sends.size(); ++send_index) {
                const ResolvedAuxSend& send = plan.sends[send_index];
                if (!send.enabled || static_cast<std::size_t>(send.source_bus_index) != b) continue;
                const std::size_t aux_offset = static_cast<std::size_t>(send.aux_bus_index) * state.block_size;
                const float tap_l = send.tap_point == SendTapPoint::PreFader ? bl : scaled_l;
                const float tap_r = send.tap_point == SendTapPoint::PreFader ? br : scaled_r;
                const float send_l = tap_l * send.linear_gain;
                const float send_r = tap_r * send.linear_gain;
                const float aux_sum_l = state.aux_left[aux_offset + f] + send_l;
                const float aux_sum_r = state.aux_right[aux_offset + f] + send_r;
                if (!std::isfinite(send_l) || !std::isfinite(send_r) ||
                    !std::isfinite(aux_sum_l) || !std::isfinite(aux_sum_r)) {
                    return BusMixerErrorCode::NonFiniteOutput;
                }
                state.aux_left[aux_offset + f] = aux_sum_l;
                state.aux_right[aux_offset + f] = aux_sum_r;
            }

            const float sum_l = out_left[f] + scaled_l;
            const float sum_r = out_right[f] + scaled_r;
            if (!std::isfinite(sum_l) || !std::isfinite(sum_r)) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
            out_left[f] = sum_l;
            out_right[f] = sum_r;
        }
    }

    // Process and add returns in declaration order after all direct source sums.
    for (std::size_t a = 0U; a < plan.aux_bus_count; ++a) {
        const ResolvedBusConfig& aux = plan.aux_buses[a];
        if (aux.muted) continue; // Static mute: exact silence and frozen DSP state.
        const std::size_t aux_offset = a * state.block_size;
        if (aux.convolution_enabled) {
            const std::span<float> aux_l_span(state.aux_left.data() + aux_offset, frame_count);
            const std::span<float> aux_r_span(state.aux_right.data() + aux_offset, frame_count);
            const detail::ConvolverProcessStatus conv_status = detail::process_aux_convolver_block(
                *aux.convolution_ir,
                state.aux_convolver_states[a],
                aux_l_span,
                aux_r_span,
                aux_l_span,
                aux_r_span);
            if (conv_status == detail::ConvolverProcessStatus::InvalidState) {
                return BusMixerErrorCode::InvalidBufferSize;
            }
            if (conv_status != detail::ConvolverProcessStatus::Ok) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
        }
        for (std::size_t f = 0U; f < frame_count; ++f) {
            float al = state.aux_left[aux_offset + f];
            float ar = state.aux_right[aux_offset + f];
            if (!std::isfinite(al) || !std::isfinite(ar)) return BusMixerErrorCode::NonFiniteOutput;
            if (aux.filter.enabled) {
                const BusMixerErrorCode svf_err = process_stereo_static_svf_frame(al, ar, state.aux_states[a], aux.filter);
                if (svf_err != BusMixerErrorCode::None) return svf_err;
            }
            if (aux.eq.enabled && process_stereo_eq_frame(al, ar, state.aux_eq_states[a], aux.eq) != EqErrorCode::None) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
            if (aux.compressor.enabled &&
                process_stereo_compressor_frame(al, ar, state.aux_comp_states[a], aux.compressor) != CompressorErrorCode::None) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
            const float returned_l = al * aux.linear_gain * aux.pan_gain_l;
            const float returned_r = ar * aux.linear_gain * aux.pan_gain_r;
            const float sum_l = out_left[f] + returned_l;
            const float sum_r = out_right[f] + returned_r;
            if (!std::isfinite(returned_l) || !std::isfinite(returned_r) ||
                !std::isfinite(sum_l) || !std::isfinite(sum_r)) return BusMixerErrorCode::NonFiniteOutput;
            out_left[f] = sum_l;
            out_right[f] = sum_r;
        }
    }

    if (plan.master_eq.enabled) {
        for (std::size_t f = 0U; f < frame_count; ++f) {
            float ml = out_left[f];
            float mr = out_right[f];
            if (process_stereo_eq_frame(ml, mr, state.master_eq_state[0], plan.master_eq) != EqErrorCode::None) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
            out_left[f] = ml;
            out_right[f] = mr;
        }
    }

    if (plan.master_compressor.enabled) {
        for (std::size_t f = 0U; f < frame_count; ++f) {
            float ml = out_left[f];
            float mr = out_right[f];
            if (process_stereo_compressor_frame(
                    ml, mr, state.master_comp_state[0], plan.master_compressor) != CompressorErrorCode::None) {
                return BusMixerErrorCode::NonFiniteOutput;
            }
            out_left[f] = ml;
            out_right[f] = mr;
        }
    }

    return BusMixerErrorCode::None;
}

} // namespace kestrel

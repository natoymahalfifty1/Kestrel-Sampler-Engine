#pragma once

#include "kestrel/bus_mixer.hpp"
#include "kestrel/filter_svf.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/live_midi_event.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sample_cursor.hpp"
#include "kestrel/spsc_ring_buffer.hpp"
#include "kestrel/voice_engine.hpp"
#include "kestrel/zone_selector.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kestrel {

class ResamplerTable;

inline constexpr std::size_t kDefaultRenderBlockSize = 128U;
inline constexpr std::size_t kMaxRenderBlockSize = 4096U;

enum class SamplerSessionErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    EngineCreateFailed,
    SelectorBuildFailed,
    SampleBankMismatch,
    VoiceEventFailed,
    MemoryBudgetExceeded,
    NonFiniteOutput,
    LiveConvolutionRejected,
};

struct SamplerSessionError final {
    SamplerSessionErrorCode code{SamplerSessionErrorCode::None};
    std::string message;
};

struct SamplerSessionConfig final {
    std::size_t max_block_size{kDefaultRenderBlockSize};
    bool fail_on_missing_or_ambiguous_zone{true};
    ZoneSelectorLimits selector_limits{};
    VoiceEngineConfig voice_config{};
    InterpolationMode interpolation_mode{InterpolationMode::Linear};
    VelocityCurveConfig velocity_config{};
    VoiceFilterConfig filter_config{};
    BusMixerConfig bus_config{};
    double pitch_bend_range_semitones{2.0};
};

/// Computes the asymmetric 14-bit MIDI Pitch Bend ratio around center 8192:
/// - raw < 8192:  norm = (raw - 8192) / 8192.0
/// - raw >= 8192: norm = (raw - 8192) / 8191.0
/// - pitch_ratio = exp2((norm * bend_semitones) / 12.0)
/// Allocation-free, lock-free, and noexcept.
[[nodiscard]] double compute_pitch_bend_ratio(
    std::uint8_t lsb_data1,
    std::uint8_t msb_data2,
    double bend_semitones = 2.0) noexcept;

struct RenderBlockTelemetry final {
    std::size_t rendered_frames{0U};
    std::size_t events_processed{0U};
    std::size_t stale_events_discarded{0U};
    std::size_t active_voices{0U};
    std::size_t peak_active_voices{0U};
    std::uint64_t stolen_voice_count{0U};
    std::uint64_t clipped_sample_count{0U};
    std::uint64_t no_zone_match_count{0U};
    std::uint64_t ambiguous_zone_count{0U};
    std::uint64_t voice_id_exhausted_count{0U};
    std::uint64_t overflow_recoveries{0U};
    bool source_disabled{false};
    bool non_finite_output{false};
    SamplerSessionErrorCode error_code{SamplerSessionErrorCode::None};
};

class SamplerSession;

struct SamplerSessionCreateResult final {
    std::unique_ptr<SamplerSession> session;
    SamplerSessionError error;

    [[nodiscard]] bool ok() const noexcept {
        return session != nullptr && error.code == SamplerSessionErrorCode::None;
    }
};

/// Preallocated, real-time-safe sampler session sharing the exact block-rendering
/// path used by offline_renderer.
class SamplerSession final {
public:
    ~SamplerSession();

    SamplerSession(const SamplerSession&) = delete;
    SamplerSession& operator=(const SamplerSession&) = delete;
    SamplerSession(SamplerSession&&) = delete;
    SamplerSession& operator=(SamplerSession&&) = delete;

    /// Off-RT factory for live and general sessions.
    /// Rejects any configuration with enabled auxiliary convolution during preflight.
    [[nodiscard]] static SamplerSessionCreateResult create(
        const InstrumentManifest& manifest,
        std::shared_ptr<const SampleBank> samples,
        const SamplerSessionConfig& config = {});

    /// Renders `out_left.size()` frames (must equal `out_right.size()` and be in
    /// `[1, max_block_size()]`), applying `events` ordered by `target_frame` at
    /// their exact frame offsets within `[current_frame(), current_frame() + frames)`.
    /// Allocation-free, lock-free, and noexcept.
    [[nodiscard]] bool render_block(
        std::span<const LiveMidiEvent> events,
        std::span<float> out_left,
        std::span<float> out_right,
        RenderBlockTelemetry& telemetry) noexcept;

    /// Drains bounded events from `event_queue` using the R4 hardened
    /// generation-based overflow recovery protocol, then renders `out_left.size()` frames.
    /// Allocation-free, lock-free, and noexcept.
    [[nodiscard]] bool render_block(
        LiveMidiEventQueue& event_queue,
        std::span<float> out_left,
        std::span<float> out_right,
        RenderBlockTelemetry& telemetry) noexcept;

    /// Applies `events` immediately without advancing `current_frame()`.
    /// Allocation-free, lock-free, and noexcept.
    [[nodiscard]] bool apply_events(
        std::span<const LiveMidiEvent> events,
        RenderBlockTelemetry& telemetry) noexcept;

    /// Applies the KSE-005 v14 EOT release sequence (releases CC64 sustain on all
    /// channels, issues note_off for non-releasing non-one-shot voices, and sweeps
    /// all_notes_off). Allocation-free, lock-free, and noexcept.
    void apply_eot_release(
        std::uint64_t& stolen_voice_count,
        std::uint64_t& voice_id_exhausted_count) noexcept;

    /// Resets all active voices and channel sustain state immediately (panic).
    /// Preserves per-channel pitch-bend state per KSE-007 R4 recovery semantics.
    /// Allocation-free, lock-free, and noexcept.
    void reset_voices_and_sustain() noexcept;

    [[nodiscard]] std::size_t max_block_size() const noexcept {
        return config_.max_block_size;
    }

    [[nodiscard]] std::size_t max_voices() const noexcept;
    [[nodiscard]] std::size_t active_voice_count() const noexcept;
    [[nodiscard]] std::uint64_t current_frame() const noexcept {
        return current_frame_;
    }

    /// Thread-safe acquire load of the engine's latest rendered frame position.
    [[nodiscard]] std::uint64_t published_frame() const noexcept {
        return published_frame_.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool has_pending_tail() const noexcept;
    [[nodiscard]] std::uint64_t max_pending_convolution_tail_frames() const noexcept;

    /// Returns the preallocated slot-indexed base_phase_increment sidecar size.
    [[nodiscard]] std::size_t base_phase_increment_capacity() const noexcept {
        return base_phase_increment_.size();
    }

    /// Returns the cached unbent base phase increment for `slot` (0.0 if inactive or out of range).
    [[nodiscard]] double base_phase_increment_for_slot(const std::size_t slot) const noexcept {
        return (slot < base_phase_increment_.size()) ? base_phase_increment_[slot] : 0.0;
    }

    /// Returns the VoiceId associated with `base_phase_increment_for_slot(slot)` (0 if inactive).
    [[nodiscard]] VoiceId base_phase_increment_voice_id_for_slot(const std::size_t slot) const noexcept {
        return (slot < base_phase_increment_voice_ids_.size()) ? base_phase_increment_voice_ids_[slot] : 0U;
    }

    /// Returns the current pitch ratio for `channel` (1.0 if out of range).
    [[nodiscard]] double channel_pitch_ratio(std::uint8_t channel) const noexcept;

private:
    friend struct OfflineSessionAccess;
    friend struct SamplerSessionTestAccess;

    enum class RenderConcurrencyStage : std::uint8_t {
        AfterDrainBeforeFirstEvent = 0,
        BeforeEventValidation,
        AfterEventCommitBeforeSegmentRender,
        DuringAudioSegment,
    };

    struct RenderConcurrencyTestHook final {
        void (*on_stage)(RenderConcurrencyStage stage, std::size_t index, void* user_data) noexcept{nullptr};
        void* user_data{nullptr};
    };

    SamplerSession() = default;

    [[nodiscard]] static SamplerSessionCreateResult create_internal(
        const InstrumentManifest& manifest,
        std::shared_ptr<const SampleBank> samples,
        const SamplerSessionConfig& config,
        bool allow_convolution);

    [[nodiscard]] bool render_block_with_queue_internal(
        LiveMidiEventQueue* event_queue,
        std::span<const LiveMidiEvent> span_events,
        std::span<float> out_left,
        std::span<float> out_right,
        RenderBlockTelemetry& telemetry,
        const RenderConcurrencyTestHook* hook) noexcept;

    [[nodiscard]] bool sync_queue_generation(
        LiveMidiEventQueue& event_queue,
        RenderBlockTelemetry& telemetry) noexcept;

    [[nodiscard]] bool apply_live_event(
        const LiveMidiEvent& ev,
        RenderBlockTelemetry& telemetry) noexcept;

    [[nodiscard]] bool render_subblock(
        std::size_t offset,
        std::size_t chunk,
        std::span<float> out_left,
        std::span<float> out_right,
        RenderBlockTelemetry& telemetry) noexcept;

    void sync_base_phase_increment_slots() noexcept;

    SamplerSessionConfig config_{};
    std::unique_ptr<BoundedZoneSelector> selector_;
    std::shared_ptr<const SampleBank> samples_;
    std::unique_ptr<VoiceEngine> engine_;
    BusRoutingPlan routing_plan_{};
    BusMixerState mixer_state_{};
    std::unique_ptr<const ResamplerTable> resampler_table_;

    std::vector<SampleCursor> cursors_;
    std::vector<double> base_phase_increment_;
    std::vector<VoiceId> base_phase_increment_voice_ids_;
    std::vector<VoiceFilterState> filter_states_;
    std::vector<float> env_scratch_;
    std::vector<float> block_left_;
    std::vector<float> block_right_;
    std::vector<VoiceSnapshot> eot_snapshots_;
    std::array<LiveMidiEvent, kMaxEventsPerRenderBlock> drained_events_{};

    std::uint64_t current_frame_{0U};
    std::atomic<std::uint64_t> published_frame_{0U};
};

} // namespace kestrel

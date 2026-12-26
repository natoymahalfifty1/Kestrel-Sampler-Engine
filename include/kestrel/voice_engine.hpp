#pragma once

#include "kestrel/instrument_manifest.hpp"
#include "kestrel/zone_selector.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kestrel {

namespace test {
struct VoiceEngineTestAccess;
} // namespace test

inline constexpr std::size_t kMidiChannelCount = 16U;
inline constexpr std::size_t kDefaultMaxVoices = 64U;
inline constexpr std::size_t kMaxConfiguredVoices = 512U;
inline constexpr double kMinVoiceSampleRate = 1.0;
inline constexpr double kMaxVoiceSampleRate = 384000.0;
inline constexpr float kMaxEnvelopeStageMs = 600000.0F;
inline constexpr std::uint64_t kMaxEnvelopeStageSamples = 230400000ULL;

using VoiceId = std::uint64_t; // 0 is reserved as invalid/empty sentinel; valid IDs are 1..UINT64_MAX

enum class EnvelopeStage : std::uint8_t {
    Idle = 0,
    Attack,
    Decay,
    Sustain,
    Release,
};

enum class VoiceEngineErrorCode : std::uint8_t {
    None = 0,
    InvalidSampleRate,
    InvalidMaxVoices,
    InvalidEnvelopeParameters,
};

enum class VoiceEventStatus : std::uint8_t {
    Ok = 0,
    InvalidInput,
    NoZoneMatch,
    AmbiguousZone,
    VoiceIdExhausted,
};

struct EnvelopeParameters final {
    float attack_ms{0.0F};
    float decay_ms{0.0F};
    float sustain_level{1.0F};
    float release_ms{10.0F};
};

/// Dedicated finite one-shot envelope for internally spawned auxiliary Release voices.
/// Never enters Decay or Sustain; guaranteed to reach Idle without a MIDI note_off.
struct OneShotEnvelopeParameters final {
    float attack_ms{0.0F};
    float release_ms{10.0F};
};

struct VoiceEngineConfig final {
    double sample_rate{48000.0};
    std::size_t max_voices{kDefaultMaxVoices};
    EnvelopeParameters default_envelope{};
    bool use_damper_when_sustain_down{false};
    bool trigger_release_articulation{false};
    OneShotEnvelopeParameters release_articulation_envelope{};
};

struct VoiceEngineError final {
    VoiceEngineErrorCode code{VoiceEngineErrorCode::None};
    std::string message;
};

/// Bounded, trivially copyable snapshot of zone/group metadata.
/// Contains NO strings, NO filesystem paths, and NO raw pointers or references.
struct VoiceZoneSnapshot final {
    std::size_t zone_index{0U};
    std::size_t group_index{0U};
    std::uint8_t root_key{60U};
    std::int16_t semitone_offset{0};
    float zone_gain_db{0.0F};
    float group_gain_db{0.0F};
    float tuning_cents{0.0F};
    float zone_pan{0.0F};
    float group_pan{0.0F};
    ArticulationType articulation{ArticulationType::Normal};
    bool has_sample_rate{false};
    std::uint32_t sample_rate{0U};
    bool has_channel_count{false};
    std::uint16_t channel_count{0U};
    bool has_frame_count{false};
    std::uint64_t frame_count{0U};
    std::uint64_t sample_start{0U};
    bool has_sample_end{false};
    std::uint64_t sample_end{0U};
    bool loop_enabled{false};
    std::uint64_t loop_start_frame{0U};
    std::uint64_t loop_end_frame{0U};
};

struct VoiceStealInfo final {
    VoiceId stolen_voice_id{0U};
    std::uint8_t channel{0U};
    std::uint8_t midi_key{0U};
};

struct NoteOnResult final {
    VoiceEventStatus status{VoiceEventStatus::Ok};
    VoiceId voice_id{0U};
    std::size_t slot_index{0U};
    std::optional<VoiceStealInfo> stolen;
    std::optional<ZoneSelectionStatus> release_zone_status;
};

struct NoteOffResult final {
    VoiceEventStatus status{VoiceEventStatus::Ok};
    VoiceId released_voice_id{0U};
    bool deferred_by_sustain{false};
    std::optional<VoiceId> release_trigger_voice_id;
    std::optional<VoiceStealInfo> release_trigger_stolen;
    bool release_trigger_id_exhausted{false};
};

struct SustainResult final {
    VoiceEventStatus status{VoiceEventStatus::Ok};
    std::size_t released_count{0U};
    std::size_t release_trigger_spawned_count{0U};
    bool release_trigger_id_exhausted{false};
};

struct AllNotesOffResult final {
    VoiceEventStatus status{VoiceEventStatus::Ok};
    std::size_t affected_count{0U};
};

struct ChannelAllNotesOffResult final {
    VoiceEventStatus status{VoiceEventStatus::Ok};
    std::size_t affected_count{0U};
    std::size_t release_trigger_spawned_count{0U};
    std::size_t release_trigger_stolen_count{0U};
    bool release_trigger_id_exhausted{false};
};

struct VoiceSnapshot final {
    bool active{false};
    VoiceId voice_id{0U};
    std::size_t slot_index{0U};
    std::uint8_t channel{0U};
    std::uint8_t midi_key{0U};
    std::uint8_t note_on_velocity{0U};
    bool sustain_deferred{false};
    bool has_release_zone{false};
    bool is_one_shot{false};
    EnvelopeStage stage{EnvelopeStage::Idle};
    float envelope_level{0.0F};
    double pitch_ratio{1.0};
    VoiceZoneSnapshot zone{};
};

struct VoiceEngineCreateResult;

class VoiceEngine final {
public:
    /// Off-RT factory. Allocates fixed voice and pending-release pools once and validates config.
    [[nodiscard]] static VoiceEngineCreateResult create(const VoiceEngineConfig& config);

    /// Real-time safe (no allocation, no locks, bounded O(zones_at_key + max_voices)).
    [[nodiscard]] NoteOnResult note_on(
        const ZoneSelector& selector,
        std::uint8_t channel,
        std::uint8_t midi_key,
        std::uint8_t midi_velocity,
        std::optional<ArticulationType> articulation_override = std::nullopt) noexcept;

    /// Real-time safe overload using arena-backed BoundedZoneSelector.
    /// (no allocation, no locks, bounded O(zones_at_key + max_voices)).
    [[nodiscard]] NoteOnResult note_on(
        const BoundedZoneSelector& selector,
        std::uint8_t channel,
        std::uint8_t midi_key,
        std::uint8_t midi_velocity,
        std::optional<ArticulationType> articulation_override = std::nullopt) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] NoteOffResult note_off(
        std::uint8_t channel,
        std::uint8_t midi_key) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] SustainResult set_sustain(
        std::uint8_t channel,
        std::uint8_t cc64_value) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] AllNotesOffResult channel_all_notes_off(std::uint8_t channel) noexcept;

    /// MIDI CC120 All Sound Off: immediately stops all active voices on `channel`,
    /// clears `channel` sustain state and deferred flags, and does NOT trigger
    /// release articulations or affect other channels.
    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] AllNotesOffResult channel_all_sound_off(std::uint8_t channel) noexcept;

    /// MIDI CC123 All Notes Off: applies normal note-off semantics to all active
    /// non-releasing non-one-shot voices on `channel`, respecting CC64 sustain
    /// and configured release articulations without affecting other channels.
    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] ChannelAllNotesOffResult channel_cc123_all_notes_off(std::uint8_t channel) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(1)).
    [[nodiscard]] VoiceEventStatus set_pitch_bend(
        std::uint8_t channel,
        double pitch_ratio) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(1)).
    [[nodiscard]] double channel_pitch_ratio(std::uint8_t channel) const noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] std::size_t all_notes_off() noexcept;

    /// Terminates all active voices and clears sustain state across all channels.
    /// Preserves per-channel pitch-bend state (not Reset All Controllers).
    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] std::size_t panic() noexcept;

    /// Real-time safe (no allocation, no locks, strictly O(max_voices) regardless of frames).
    void advance(std::uint64_t frames) noexcept;

    /// Returns the active VoiceId at slot_index, or 0 if inactive or out of range.
    /// Real-time safe (no allocation, no locks, O(1)).
    [[nodiscard]] VoiceId slot_voice_id(std::size_t slot_index) const noexcept;

    /// Advances only slot_index by out_levels.size() samples, writing the post-advance
    /// envelope level for each sample. Zero-fills remaining elements once Idle.
    /// If slot_index is invalid or inactive at block start, zero-fills out_levels and returns false.
    /// Sample-for-sample identical to repeated advance(1) + voice_snapshot_at_slot(slot_index).
    /// Real-time safe (no allocation, no locks, O(out_levels.size())).
    bool advance_slot_envelope(
        std::size_t slot_index,
        std::span<float> out_levels) noexcept;

    [[nodiscard]] double sample_rate() const noexcept { return config_.sample_rate; }
    [[nodiscard]] std::size_t max_voices() const noexcept { return voices_.size(); }
    [[nodiscard]] std::size_t active_voice_count() const noexcept;
    [[nodiscard]] std::size_t sustain_pending_count() const noexcept;
    [[nodiscard]] bool is_sustain_down(std::uint8_t channel) const noexcept;
    [[nodiscard]] std::optional<VoiceSnapshot> voice_snapshot_by_id(VoiceId id) const noexcept;
    [[nodiscard]] std::optional<VoiceSnapshot> voice_snapshot_at_slot(std::size_t slot_index) const noexcept;
    [[nodiscard]] std::size_t copy_active_snapshots(std::span<VoiceSnapshot> out) const noexcept;

private:
    friend struct test::VoiceEngineTestAccess;

    struct CompiledEnvelope final {
        std::uint64_t attack_samples{0U};
        std::uint64_t decay_samples{0U};
        float sustain_level{1.0F};
        std::uint64_t release_samples{0U};
    };

    struct CompiledOneShotEnvelope final {
        std::uint64_t attack_samples{0U};
        std::uint64_t release_samples{0U};
    };

    struct VoiceSlot final {
        bool active{false};
        VoiceId voice_id{0U};
        std::uint8_t channel{0U};
        std::uint8_t midi_key{0U};
        std::uint8_t note_on_velocity{0U};
        bool sustain_deferred{false};
        bool has_release_zone{false};
        bool is_one_shot{false};
        EnvelopeStage stage{EnvelopeStage::Idle};
        std::uint64_t stage_sample_pos{0U};
        float envelope_level{0.0F};
        float release_start_level{0.0F};
        VoiceZoneSnapshot zone{};
        VoiceZoneSnapshot release_zone{};
    };

    struct PendingRelease final {
        std::uint8_t channel{0U};
        std::uint8_t midi_key{0U};
        std::uint8_t note_on_velocity{0U};
        VoiceZoneSnapshot release_zone{};
    };

    struct ReleaseSpawnOutcome final {
        std::optional<VoiceId> voice_id;
        std::optional<VoiceStealInfo> stolen;
        bool id_exhausted{false};
    };

    [[nodiscard]] VoiceId allocate_voice_id() noexcept;
    [[nodiscard]] std::size_t acquire_slot(std::optional<VoiceStealInfo>& out_stolen) noexcept;
    void trigger_slot_release(VoiceSlot& slot) noexcept;
    [[nodiscard]] ReleaseSpawnOutcome spawn_release_voice(const PendingRelease& pending) noexcept;
    void advance_adsr_slot(VoiceSlot& slot, std::uint64_t frames) const noexcept;
    void advance_one_shot_slot(VoiceSlot& slot, std::uint64_t frames) const noexcept;
    [[nodiscard]] VoiceSnapshot make_snapshot(const VoiceSlot& slot, std::size_t slot_index) const noexcept;

    VoiceEngineConfig config_{};
    CompiledEnvelope compiled_adsr_{};
    CompiledOneShotEnvelope compiled_one_shot_{};
    std::array<bool, kMidiChannelCount> sustain_down_{};
    std::array<double, kMidiChannelCount> channel_pitch_ratio_{};
    std::vector<VoiceSlot> voices_;
    std::vector<PendingRelease> pending_releases_;
    VoiceId next_voice_id_{1U};
    bool voice_id_exhausted_{false};
};

struct VoiceEngineCreateResult final {
    std::optional<VoiceEngine> engine;
    VoiceEngineError error;

    [[nodiscard]] bool ok() const noexcept { return engine.has_value(); }
};

} // namespace kestrel

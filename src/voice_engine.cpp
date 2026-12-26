#include "kestrel/voice_engine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace kestrel {
namespace {

[[nodiscard]] VoiceEngineCreateResult make_create_error(
    const VoiceEngineErrorCode code,
    const char* message) {
    return VoiceEngineCreateResult{std::nullopt, VoiceEngineError{code, message}};
}

[[nodiscard]] bool convert_duration_ms(
    const float duration_ms,
    const double sample_rate,
    std::uint64_t& out_samples) noexcept {
    if (!std::isfinite(duration_ms) || duration_ms < 0.0F || duration_ms > kMaxEnvelopeStageMs) {
        return false;
    }
    if (duration_ms == 0.0F) {
        out_samples = 0ULL;
        return true;
    }
    const double exact = static_cast<double>(duration_ms) * 0.001 * sample_rate;
    if (!std::isfinite(exact) || exact < 0.0) {
        return false;
    }
    const long long rounded = std::llround(exact);
    if (rounded < 0 || static_cast<std::uint64_t>(rounded) > kMaxEnvelopeStageSamples) {
        return false;
    }
    out_samples = static_cast<std::uint64_t>(rounded);
    return true;
}

[[nodiscard]] VoiceZoneSnapshot copy_selected_zone(const SelectedZone& selected) noexcept {
    VoiceZoneSnapshot snap{};
    snap.zone_index = selected.zone_index;
    snap.group_index = selected.group_index;
    snap.semitone_offset = selected.semitone_offset;

    if (selected.zone != nullptr) {
        const ZoneDefinition& z = *selected.zone;
        snap.root_key = z.root_key;
        snap.zone_gain_db = z.gain_db;
        snap.tuning_cents = z.tuning_cents;
        snap.zone_pan = z.pan;
        snap.has_sample_rate = z.sample_rate.has_value();
        snap.sample_rate = z.sample_rate.value_or(0U);
        snap.has_channel_count = z.channel_count.has_value();
        snap.channel_count = z.channel_count.value_or(0U);
        snap.has_frame_count = z.frame_count.has_value();
        snap.frame_count = z.frame_count.value_or(0U);
        snap.sample_start = z.sample_start;
        snap.has_sample_end = z.sample_end.has_value();
        snap.sample_end = z.sample_end.value_or(0U);
        snap.loop_enabled = z.loop.enabled;
        snap.loop_start_frame = z.loop.start_frame;
        snap.loop_end_frame = z.loop.end_frame;
    }

    if (selected.group != nullptr) {
        const GroupDefinition& g = *selected.group;
        snap.group_gain_db = g.gain_db;
        snap.group_pan = g.pan;
        snap.articulation = g.articulation;
    }
    return snap;
}

[[nodiscard]] VoiceZoneSnapshot copy_selected_zone(const BoundedSelectedZone& selected) noexcept {
    VoiceZoneSnapshot snap{};
    snap.zone_index = selected.zone_index;
    snap.group_index = selected.group_index;
    snap.semitone_offset = selected.semitone_offset;

    if (selected.zone != nullptr) {
        const BoundedZone& z = *selected.zone;
        snap.root_key = z.root_key;
        snap.zone_gain_db = z.gain_db;
        snap.tuning_cents = z.tuning_cents;
        snap.zone_pan = z.pan;
        snap.has_sample_rate = z.has_sample_rate;
        snap.sample_rate = z.sample_rate;
        snap.has_channel_count = z.has_channel_count;
        snap.channel_count = z.channel_count;
        snap.has_frame_count = z.has_frame_count;
        snap.frame_count = z.frame_count;
        snap.sample_start = z.sample_start;
        snap.has_sample_end = z.has_sample_end;
        snap.sample_end = z.sample_end;
        snap.loop_enabled = z.loop_enabled;
        snap.loop_start_frame = z.loop_start_frame;
        snap.loop_end_frame = z.loop_end_frame;
    }

    if (selected.group != nullptr) {
        const BoundedGroup& g = *selected.group;
        snap.group_gain_db = g.gain_db;
        snap.group_pan = g.pan;
        snap.articulation = g.articulation;
    }
    return snap;
}

[[nodiscard]] float sanitize_level_for_compare(const float level) noexcept {
    return std::isfinite(level) ? level : 0.0F;
}

} // namespace

VoiceEngineCreateResult VoiceEngine::create(const VoiceEngineConfig& config) {
    if (!std::isfinite(config.sample_rate) ||
        config.sample_rate < kMinVoiceSampleRate ||
        config.sample_rate > kMaxVoiceSampleRate) {
        return make_create_error(
            VoiceEngineErrorCode::InvalidSampleRate,
            "sample_rate must be finite and within [1.0, 384000.0]");
    }

    if (config.max_voices == 0U || config.max_voices > kMaxConfiguredVoices) {
        return make_create_error(
            VoiceEngineErrorCode::InvalidMaxVoices,
            "max_voices must be within [1, 512]");
    }

    if (!std::isfinite(config.default_envelope.sustain_level) ||
        config.default_envelope.sustain_level < 0.0F ||
        config.default_envelope.sustain_level > 1.0F) {
        return make_create_error(
            VoiceEngineErrorCode::InvalidEnvelopeParameters,
            "default_envelope.sustain_level must be finite and within [0.0, 1.0]");
    }

    CompiledEnvelope adsr{};
    adsr.sustain_level = config.default_envelope.sustain_level;
    if (!convert_duration_ms(config.default_envelope.attack_ms, config.sample_rate, adsr.attack_samples) ||
        !convert_duration_ms(config.default_envelope.decay_ms, config.sample_rate, adsr.decay_samples) ||
        !convert_duration_ms(config.default_envelope.release_ms, config.sample_rate, adsr.release_samples)) {
        return make_create_error(
            VoiceEngineErrorCode::InvalidEnvelopeParameters,
            "default_envelope stage duration invalid or exceeds maximum sample count");
    }

    CompiledOneShotEnvelope one_shot{};
    if (!convert_duration_ms(
            config.release_articulation_envelope.attack_ms,
            config.sample_rate,
            one_shot.attack_samples) ||
        !convert_duration_ms(
            config.release_articulation_envelope.release_ms,
            config.sample_rate,
            one_shot.release_samples)) {
        return make_create_error(
            VoiceEngineErrorCode::InvalidEnvelopeParameters,
            "release_articulation_envelope stage duration invalid or exceeds maximum sample count");
    }

    VoiceEngine engine;
    engine.config_ = config;
    engine.compiled_adsr_ = adsr;
    engine.compiled_one_shot_ = one_shot;
    engine.channel_pitch_ratio_.fill(1.0);
    engine.voices_.resize(config.max_voices);
    engine.pending_releases_.resize(config.max_voices);

    return VoiceEngineCreateResult{std::move(engine), VoiceEngineError{VoiceEngineErrorCode::None, ""}};
}

VoiceId VoiceEngine::allocate_voice_id() noexcept {
    if (voice_id_exhausted_) {
        return 0U;
    }
    const VoiceId id = next_voice_id_;
    if (next_voice_id_ == std::numeric_limits<std::uint64_t>::max()) {
        voice_id_exhausted_ = true;
    } else {
        ++next_voice_id_;
    }
    return id;
}

std::size_t VoiceEngine::acquire_slot(std::optional<VoiceStealInfo>& out_stolen) noexcept {
    out_stolen.reset();
    for (std::size_t i = 0U; i < voices_.size(); ++i) {
        if (!voices_[i].active) {
            return i;
        }
    }

    auto steal_tier = [](const VoiceSlot& slot) noexcept -> std::uint8_t {
        if (slot.stage == EnvelopeStage::Release) {
            return 0U;
        }
        if (slot.sustain_deferred) {
            return 1U;
        }
        return 2U;
    };

    std::size_t victim_idx = 0U;
    std::uint8_t victim_tier = steal_tier(voices_[0U]);
    float victim_level = sanitize_level_for_compare(voices_[0U].envelope_level);
    VoiceId victim_id = voices_[0U].voice_id;

    for (std::size_t i = 1U; i < voices_.size(); ++i) {
        const VoiceSlot& cand = voices_[i];
        const std::uint8_t cand_tier = steal_tier(cand);
        const float cand_level = sanitize_level_for_compare(cand.envelope_level);
        const VoiceId cand_id = cand.voice_id;

        bool better = false;
        if (cand_tier != victim_tier) {
            better = (cand_tier < victim_tier);
        } else if (cand_level != victim_level) {
            better = (cand_level < victim_level);
        } else {
            better = (cand_id < victim_id);
        }

        if (better) {
            victim_idx = i;
            victim_tier = cand_tier;
            victim_level = cand_level;
            victim_id = cand_id;
        }
    }

    const VoiceSlot& victim = voices_[victim_idx];
    out_stolen = VoiceStealInfo{victim.voice_id, victim.channel, victim.midi_key};
    return victim_idx;
}

void VoiceEngine::trigger_slot_release(VoiceSlot& slot) noexcept {
    slot.sustain_deferred = false;
    slot.stage_sample_pos = 0U;
    slot.release_start_level = slot.envelope_level;

    if (compiled_adsr_.release_samples == 0U) {
        slot.envelope_level = 0.0F;
        slot.stage = EnvelopeStage::Idle;
        slot.active = false;
        slot.has_release_zone = false;
    } else {
        slot.stage = EnvelopeStage::Release;
    }
}

VoiceEngine::ReleaseSpawnOutcome VoiceEngine::spawn_release_voice(
    const PendingRelease& pending) noexcept {
    ReleaseSpawnOutcome outcome{};

    if (compiled_one_shot_.attack_samples == 0U && compiled_one_shot_.release_samples == 0U) {
        return outcome;
    }

    const VoiceId new_id = allocate_voice_id();
    if (new_id == 0U) {
        outcome.id_exhausted = true;
        return outcome;
    }

    const std::size_t slot_idx = acquire_slot(outcome.stolen);
    VoiceSlot& slot = voices_[slot_idx];
    slot = VoiceSlot{};
    slot.active = true;
    slot.voice_id = new_id;
    slot.channel = pending.channel;
    slot.midi_key = pending.midi_key;
    slot.note_on_velocity = pending.note_on_velocity;
    slot.sustain_deferred = false;
    slot.has_release_zone = false;
    slot.is_one_shot = true;
    slot.zone = pending.release_zone;
    slot.stage_sample_pos = 0U;

    if (compiled_one_shot_.attack_samples > 0U) {
        slot.stage = EnvelopeStage::Attack;
        slot.envelope_level = 0.0F;
        slot.release_start_level = 1.0F;
    } else {
        slot.stage = EnvelopeStage::Release;
        slot.envelope_level = 1.0F;
        slot.release_start_level = 1.0F;
    }

    outcome.voice_id = new_id;
    return outcome;
}

NoteOnResult VoiceEngine::note_on(
    const ZoneSelector& selector,
    const std::uint8_t channel,
    const std::uint8_t midi_key,
    const std::uint8_t midi_velocity,
    const std::optional<ArticulationType> articulation_override) noexcept {
    if (channel >= kMidiChannelCount || midi_key > 127U ||
        midi_velocity == 0U || midi_velocity > 127U) {
        return NoteOnResult{VoiceEventStatus::InvalidInput, 0U, 0U, std::nullopt, std::nullopt};
    }

    ArticulationType target_articulation = ArticulationType::Normal;
    if (articulation_override.has_value()) {
        if (*articulation_override != ArticulationType::Normal &&
            *articulation_override != ArticulationType::Damper) {
            return NoteOnResult{VoiceEventStatus::InvalidInput, 0U, 0U, std::nullopt, std::nullopt};
        }
        target_articulation = *articulation_override;
    } else if (config_.use_damper_when_sustain_down && sustain_down_[channel]) {
        target_articulation = ArticulationType::Damper;
    }

    const ZoneSelectionResult primary = selector.select(midi_key, midi_velocity, target_articulation);
    if (primary.status == ZoneSelectionStatus::NoMatch) {
        return NoteOnResult{VoiceEventStatus::NoZoneMatch, 0U, 0U, std::nullopt, std::nullopt};
    }
    if (primary.status == ZoneSelectionStatus::Ambiguous) {
        return NoteOnResult{VoiceEventStatus::AmbiguousZone, 0U, 0U, std::nullopt, std::nullopt};
    }
    if (primary.status != ZoneSelectionStatus::Matched || !primary.selected.has_value()) {
        return NoteOnResult{VoiceEventStatus::InvalidInput, 0U, 0U, std::nullopt, std::nullopt};
    }

    if (voice_id_exhausted_) {
        return NoteOnResult{VoiceEventStatus::VoiceIdExhausted, 0U, 0U, std::nullopt, std::nullopt};
    }

    const VoiceZoneSnapshot primary_snap = copy_selected_zone(*primary.selected);

    bool has_release_zone = false;
    VoiceZoneSnapshot release_snap{};
    std::optional<ZoneSelectionStatus> release_status;

    if (config_.trigger_release_articulation) {
        const ZoneSelectionResult rel =
            selector.select(midi_key, midi_velocity, ArticulationType::Release);
        release_status = rel.status;
        if (rel.status == ZoneSelectionStatus::Matched && rel.selected.has_value()) {
            has_release_zone = true;
            release_snap = copy_selected_zone(*rel.selected);
        }
    }

    const VoiceId new_id = allocate_voice_id();
    std::optional<VoiceStealInfo> stolen;
    const std::size_t slot_idx = acquire_slot(stolen);

    VoiceSlot& slot = voices_[slot_idx];
    slot = VoiceSlot{};
    slot.active = true;
    slot.voice_id = new_id;
    slot.channel = channel;
    slot.midi_key = midi_key;
    slot.note_on_velocity = midi_velocity;
    slot.sustain_deferred = false;
    slot.has_release_zone = has_release_zone;
    slot.is_one_shot = false;
    slot.zone = primary_snap;
    slot.release_zone = release_snap;
    slot.stage_sample_pos = 0U;

    if (compiled_adsr_.attack_samples > 0U) {
        slot.stage = EnvelopeStage::Attack;
        slot.envelope_level = 0.0F;
    } else if (compiled_adsr_.decay_samples > 0U) {
        slot.stage = EnvelopeStage::Decay;
        slot.envelope_level = 1.0F;
    } else {
        slot.stage = EnvelopeStage::Sustain;
        slot.envelope_level = compiled_adsr_.sustain_level;
    }

    return NoteOnResult{VoiceEventStatus::Ok, new_id, slot_idx, stolen, release_status};
}

NoteOnResult VoiceEngine::note_on(
    const BoundedZoneSelector& selector,
    const std::uint8_t channel,
    const std::uint8_t midi_key,
    const std::uint8_t midi_velocity,
    const std::optional<ArticulationType> articulation_override) noexcept {
    if (channel >= kMidiChannelCount || midi_key > 127U ||
        midi_velocity == 0U || midi_velocity > 127U) {
        return NoteOnResult{VoiceEventStatus::InvalidInput, 0U, 0U, std::nullopt, std::nullopt};
    }

    ArticulationType target_articulation = ArticulationType::Normal;
    if (articulation_override.has_value()) {
        if (*articulation_override != ArticulationType::Normal &&
            *articulation_override != ArticulationType::Damper) {
            return NoteOnResult{VoiceEventStatus::InvalidInput, 0U, 0U, std::nullopt, std::nullopt};
        }
        target_articulation = *articulation_override;
    } else if (config_.use_damper_when_sustain_down && sustain_down_[channel]) {
        target_articulation = ArticulationType::Damper;
    }

    const BoundedZoneSelectionResult primary = selector.select(midi_key, midi_velocity, target_articulation);
    if (primary.status == ZoneSelectionStatus::NoMatch) {
        return NoteOnResult{VoiceEventStatus::NoZoneMatch, 0U, 0U, std::nullopt, std::nullopt};
    }
    if (primary.status == ZoneSelectionStatus::Ambiguous) {
        return NoteOnResult{VoiceEventStatus::AmbiguousZone, 0U, 0U, std::nullopt, std::nullopt};
    }
    if (primary.status != ZoneSelectionStatus::Matched || !primary.selected.has_value()) {
        return NoteOnResult{VoiceEventStatus::InvalidInput, 0U, 0U, std::nullopt, std::nullopt};
    }

    if (voice_id_exhausted_) {
        return NoteOnResult{VoiceEventStatus::VoiceIdExhausted, 0U, 0U, std::nullopt, std::nullopt};
    }

    const VoiceZoneSnapshot primary_snap = copy_selected_zone(*primary.selected);

    bool has_release_zone = false;
    VoiceZoneSnapshot release_snap{};
    std::optional<ZoneSelectionStatus> release_status;

    if (config_.trigger_release_articulation) {
        const BoundedZoneSelectionResult rel =
            selector.select(midi_key, midi_velocity, ArticulationType::Release);
        release_status = rel.status;
        if (rel.status == ZoneSelectionStatus::Matched && rel.selected.has_value()) {
            has_release_zone = true;
            release_snap = copy_selected_zone(*rel.selected);
        }
    }

    const VoiceId new_id = allocate_voice_id();
    std::optional<VoiceStealInfo> stolen;
    const std::size_t slot_idx = acquire_slot(stolen);

    VoiceSlot& slot = voices_[slot_idx];
    slot = VoiceSlot{};
    slot.active = true;
    slot.voice_id = new_id;
    slot.channel = channel;
    slot.midi_key = midi_key;
    slot.note_on_velocity = midi_velocity;
    slot.sustain_deferred = false;
    slot.has_release_zone = has_release_zone;
    slot.is_one_shot = false;
    slot.zone = primary_snap;
    slot.release_zone = release_snap;
    slot.stage_sample_pos = 0U;

    if (compiled_adsr_.attack_samples > 0U) {
        slot.stage = EnvelopeStage::Attack;
        slot.envelope_level = 0.0F;
    } else if (compiled_adsr_.decay_samples > 0U) {
        slot.stage = EnvelopeStage::Decay;
        slot.envelope_level = 1.0F;
    } else {
        slot.stage = EnvelopeStage::Sustain;
        slot.envelope_level = compiled_adsr_.sustain_level;
    }

    return NoteOnResult{VoiceEventStatus::Ok, new_id, slot_idx, stolen, release_status};
}

NoteOffResult VoiceEngine::note_off(
    const std::uint8_t channel,
    const std::uint8_t midi_key) noexcept {
    if (channel >= kMidiChannelCount || midi_key > 127U) {
        return NoteOffResult{
            VoiceEventStatus::InvalidInput, 0U, false, std::nullopt, std::nullopt, false
        };
    }

    bool found = false;
    std::size_t best_idx = 0U;
    VoiceId best_id = 0U;

    for (std::size_t i = 0U; i < voices_.size(); ++i) {
        const VoiceSlot& slot = voices_[i];
        if (slot.active &&
            slot.channel == channel &&
            slot.midi_key == midi_key &&
            !slot.sustain_deferred &&
            slot.stage != EnvelopeStage::Idle &&
            slot.stage != EnvelopeStage::Release &&
            slot.zone.articulation != ArticulationType::Release) {
            if (!found || slot.voice_id < best_id) {
                found = true;
                best_idx = i;
                best_id = slot.voice_id;
            }
        }
    }

    if (!found) {
        return NoteOffResult{VoiceEventStatus::Ok, 0U, false, std::nullopt, std::nullopt, false};
    }

    VoiceSlot& matched = voices_[best_idx];
    if (sustain_down_[channel]) {
        matched.sustain_deferred = true;
        return NoteOffResult{
            VoiceEventStatus::Ok, matched.voice_id, true, std::nullopt, std::nullopt, false
        };
    }

    const bool spawn_rel = matched.has_release_zone;
    PendingRelease pending{};
    if (spawn_rel) {
        pending = PendingRelease{
            matched.channel, matched.midi_key, matched.note_on_velocity, matched.release_zone
        };
    }

    const VoiceId released_id = matched.voice_id;
    trigger_slot_release(matched);

    NoteOffResult result{
        VoiceEventStatus::Ok, released_id, false, std::nullopt, std::nullopt, false
    };
    if (spawn_rel) {
        const ReleaseSpawnOutcome rel_out = spawn_release_voice(pending);
        result.release_trigger_voice_id = rel_out.voice_id;
        result.release_trigger_stolen = rel_out.stolen;
        result.release_trigger_id_exhausted = rel_out.id_exhausted;
    }
    return result;
}

SustainResult VoiceEngine::set_sustain(
    const std::uint8_t channel,
    const std::uint8_t cc64_value) noexcept {
    if (channel >= kMidiChannelCount || cc64_value > 127U) {
        return SustainResult{VoiceEventStatus::InvalidInput, 0U, 0U, false};
    }

    const bool new_down = (cc64_value >= 64U);
    const bool was_down = sustain_down_[channel];
    sustain_down_[channel] = new_down;

    if (!was_down || new_down) {
        return SustainResult{VoiceEventStatus::Ok, 0U, 0U, false};
    }

    std::size_t released_count = 0U;
    std::size_t pending_count = 0U;

    for (std::size_t i = 0U; i < voices_.size(); ++i) {
        VoiceSlot& slot = voices_[i];
        if (slot.active && slot.channel == channel && slot.sustain_deferred) {
            if (slot.has_release_zone) {
                pending_releases_[pending_count++] = PendingRelease{
                    slot.channel, slot.midi_key, slot.note_on_velocity, slot.release_zone
                };
            }
            trigger_slot_release(slot);
            ++released_count;
        }
    }

    std::size_t spawned_count = 0U;
    bool id_exhausted = false;
    for (std::size_t i = 0U; i < pending_count; ++i) {
        const ReleaseSpawnOutcome rel_out = spawn_release_voice(pending_releases_[i]);
        if (rel_out.voice_id.has_value()) {
            ++spawned_count;
        }
        if (rel_out.id_exhausted) {
            id_exhausted = true;
        }
    }

    return SustainResult{VoiceEventStatus::Ok, released_count, spawned_count, id_exhausted};
}

AllNotesOffResult VoiceEngine::channel_all_notes_off(const std::uint8_t channel) noexcept {
    if (channel >= kMidiChannelCount) {
        return AllNotesOffResult{VoiceEventStatus::InvalidInput, 0U};
    }

    sustain_down_[channel] = false;
    std::size_t affected = 0U;
    for (VoiceSlot& slot : voices_) {
        if (slot.active &&
            slot.channel == channel &&
            slot.stage != EnvelopeStage::Idle &&
            slot.stage != EnvelopeStage::Release &&
            slot.zone.articulation != ArticulationType::Release) {
            trigger_slot_release(slot);
            ++affected;
        }
    }
    return AllNotesOffResult{VoiceEventStatus::Ok, affected};
}

AllNotesOffResult VoiceEngine::channel_all_sound_off(const std::uint8_t channel) noexcept {
    if (channel >= kMidiChannelCount) {
        return AllNotesOffResult{VoiceEventStatus::InvalidInput, 0U};
    }

    sustain_down_[channel] = false;
    std::size_t terminated = 0U;
    for (VoiceSlot& slot : voices_) {
        if (slot.active && slot.channel == channel) {
            slot = VoiceSlot{};
            ++terminated;
        }
    }
    return AllNotesOffResult{VoiceEventStatus::Ok, terminated};
}

ChannelAllNotesOffResult VoiceEngine::channel_cc123_all_notes_off(
    const std::uint8_t channel) noexcept {
    if (channel >= kMidiChannelCount) {
        return ChannelAllNotesOffResult{VoiceEventStatus::InvalidInput, 0U, 0U, false, false};
    }

    std::size_t affected = 0U;
    std::size_t pending_count = 0U;
    const bool sustain_held = sustain_down_[channel];

    for (VoiceSlot& slot : voices_) {
        if (slot.active &&
            slot.channel == channel &&
            slot.stage != EnvelopeStage::Idle &&
            slot.stage != EnvelopeStage::Release &&
            !slot.is_one_shot) {
            if (sustain_held) {
                slot.sustain_deferred = true;
            } else {
                if (slot.has_release_zone) {
                    pending_releases_[pending_count++] = PendingRelease{
                        slot.channel, slot.midi_key, slot.note_on_velocity, slot.release_zone
                    };
                }
                trigger_slot_release(slot);
            }
            ++affected;
        }
    }

    std::size_t spawned_count = 0U;
    std::size_t stolen_count = 0U;
    bool id_exhausted = false;
    for (std::size_t i = 0U; i < pending_count; ++i) {
        const ReleaseSpawnOutcome rel_out = spawn_release_voice(pending_releases_[i]);
        if (rel_out.voice_id.has_value()) {
            ++spawned_count;
        }
        if (rel_out.stolen.has_value()) {
            ++stolen_count;
        }
        if (rel_out.id_exhausted) {
            id_exhausted = true;
        }
    }

    return ChannelAllNotesOffResult{
        VoiceEventStatus::Ok, affected, spawned_count, stolen_count, id_exhausted
    };
}

VoiceEventStatus VoiceEngine::set_pitch_bend(
    const std::uint8_t channel,
    const double pitch_ratio) noexcept {
    if (channel >= kMidiChannelCount || !std::isfinite(pitch_ratio) || pitch_ratio <= 0.0) {
        return VoiceEventStatus::InvalidInput;
    }
    channel_pitch_ratio_[channel] = pitch_ratio;
    return VoiceEventStatus::Ok;
}

double VoiceEngine::channel_pitch_ratio(const std::uint8_t channel) const noexcept {
    if (channel >= kMidiChannelCount) {
        return 1.0;
    }
    return channel_pitch_ratio_[channel];
}

std::size_t VoiceEngine::all_notes_off() noexcept {
    sustain_down_.fill(false);
    std::size_t affected = 0U;
    for (VoiceSlot& slot : voices_) {
        if (slot.active &&
            slot.stage != EnvelopeStage::Idle &&
            slot.stage != EnvelopeStage::Release &&
            slot.zone.articulation != ArticulationType::Release) {
            trigger_slot_release(slot);
            ++affected;
        }
    }
    return affected;
}

std::size_t VoiceEngine::panic() noexcept {
    sustain_down_.fill(false);
    std::size_t terminated = 0U;
    for (VoiceSlot& slot : voices_) {
        if (slot.active) {
            slot = VoiceSlot{};
            ++terminated;
        }
    }
    return terminated;
}

void VoiceEngine::advance_adsr_slot(VoiceSlot& slot, std::uint64_t remaining) const noexcept {
    while (remaining > 0U && slot.active) {
        switch (slot.stage) {
            case EnvelopeStage::Attack: {
                const std::uint64_t stage_rem =
                    compiled_adsr_.attack_samples - slot.stage_sample_pos;
                if (remaining < stage_rem) {
                    slot.stage_sample_pos += remaining;
                    slot.envelope_level = static_cast<float>(
                        static_cast<double>(slot.stage_sample_pos) /
                        static_cast<double>(compiled_adsr_.attack_samples));
                    remaining = 0U;
                } else {
                    remaining -= stage_rem;
                    slot.stage_sample_pos = 0U;
                    if (compiled_adsr_.decay_samples > 0U) {
                        slot.stage = EnvelopeStage::Decay;
                        slot.envelope_level = 1.0F;
                    } else {
                        slot.stage = EnvelopeStage::Sustain;
                        slot.envelope_level = compiled_adsr_.sustain_level;
                    }
                }
                break;
            }
            case EnvelopeStage::Decay: {
                const std::uint64_t stage_rem =
                    compiled_adsr_.decay_samples - slot.stage_sample_pos;
                if (remaining < stage_rem) {
                    slot.stage_sample_pos += remaining;
                    const double frac =
                        static_cast<double>(slot.stage_sample_pos) /
                        static_cast<double>(compiled_adsr_.decay_samples);
                    slot.envelope_level = static_cast<float>(
                        1.0 + (static_cast<double>(compiled_adsr_.sustain_level) - 1.0) * frac);
                    remaining = 0U;
                } else {
                    remaining -= stage_rem;
                    slot.stage_sample_pos = 0U;
                    slot.stage = EnvelopeStage::Sustain;
                    slot.envelope_level = compiled_adsr_.sustain_level;
                }
                break;
            }
            case EnvelopeStage::Sustain: {
                slot.envelope_level = compiled_adsr_.sustain_level;
                remaining = 0U;
                break;
            }
            case EnvelopeStage::Release: {
                const std::uint64_t stage_rem =
                    compiled_adsr_.release_samples - slot.stage_sample_pos;
                if (remaining < stage_rem) {
                    slot.stage_sample_pos += remaining;
                    const double frac =
                        static_cast<double>(slot.stage_sample_pos) /
                        static_cast<double>(compiled_adsr_.release_samples);
                    slot.envelope_level = static_cast<float>(
                        static_cast<double>(slot.release_start_level) * (1.0 - frac));
                    remaining = 0U;
                } else {
                    remaining = 0U;
                    slot.stage_sample_pos = 0U;
                    slot.envelope_level = 0.0F;
                    slot.stage = EnvelopeStage::Idle;
                    slot.active = false;
                    slot.sustain_deferred = false;
                    slot.has_release_zone = false;
                }
                break;
            }
            case EnvelopeStage::Idle: {
                remaining = 0U;
                break;
            }
        }
    }
}

void VoiceEngine::advance_one_shot_slot(VoiceSlot& slot, std::uint64_t remaining) const noexcept {
    while (remaining > 0U && slot.active) {
        switch (slot.stage) {
            case EnvelopeStage::Attack: {
                const std::uint64_t stage_rem =
                    compiled_one_shot_.attack_samples - slot.stage_sample_pos;
                if (remaining < stage_rem) {
                    slot.stage_sample_pos += remaining;
                    slot.envelope_level = static_cast<float>(
                        static_cast<double>(slot.stage_sample_pos) /
                        static_cast<double>(compiled_one_shot_.attack_samples));
                    remaining = 0U;
                } else {
                    remaining -= stage_rem;
                    slot.stage_sample_pos = 0U;
                    if (compiled_one_shot_.release_samples > 0U) {
                        slot.stage = EnvelopeStage::Release;
                        slot.release_start_level = 1.0F;
                        slot.envelope_level = 1.0F;
                    } else {
                        slot.envelope_level = 0.0F;
                        slot.stage = EnvelopeStage::Idle;
                        slot.active = false;
                        remaining = 0U;
                    }
                }
                break;
            }
            case EnvelopeStage::Release: {
                const std::uint64_t stage_rem =
                    compiled_one_shot_.release_samples - slot.stage_sample_pos;
                if (remaining < stage_rem) {
                    slot.stage_sample_pos += remaining;
                    const double frac =
                        static_cast<double>(slot.stage_sample_pos) /
                        static_cast<double>(compiled_one_shot_.release_samples);
                    slot.envelope_level = static_cast<float>(1.0 - frac);
                    remaining = 0U;
                } else {
                    remaining = 0U;
                    slot.stage_sample_pos = 0U;
                    slot.envelope_level = 0.0F;
                    slot.stage = EnvelopeStage::Idle;
                    slot.active = false;
                }
                break;
            }
            case EnvelopeStage::Decay:
            case EnvelopeStage::Sustain:
            case EnvelopeStage::Idle: {
                remaining = 0U;
                break;
            }
        }
    }
}

void VoiceEngine::advance(const std::uint64_t frames) noexcept {
    if (frames == 0U) {
        return;
    }
    for (VoiceSlot& slot : voices_) {
        if (!slot.active) {
            continue;
        }
        if (slot.is_one_shot) {
            advance_one_shot_slot(slot, frames);
        } else {
            advance_adsr_slot(slot, frames);
        }
    }
}

VoiceId VoiceEngine::slot_voice_id(const std::size_t slot_index) const noexcept {
    if (slot_index >= voices_.size()) {
        return 0U;
    }
    const VoiceSlot& slot = voices_[slot_index];
    return slot.active ? slot.voice_id : 0U;
}

bool VoiceEngine::advance_slot_envelope(
    const std::size_t slot_index,
    const std::span<float> out_levels) noexcept {
    if (slot_index >= voices_.size() || !voices_[slot_index].active) {
        std::fill(out_levels.begin(), out_levels.end(), 0.0F);
        return false;
    }
    VoiceSlot& slot = voices_[slot_index];
    for (float& level : out_levels) {
        if (!slot.active) {
            level = 0.0F;
            continue;
        }
        if (slot.is_one_shot) {
            advance_one_shot_slot(slot, 1U);
        } else {
            advance_adsr_slot(slot, 1U);
        }
        level = slot.active ? slot.envelope_level : 0.0F;
    }
    return true;
}

std::size_t VoiceEngine::active_voice_count() const noexcept {
    std::size_t count = 0U;
    for (const VoiceSlot& slot : voices_) {
        if (slot.active) {
            ++count;
        }
    }
    return count;
}

std::size_t VoiceEngine::sustain_pending_count() const noexcept {
    std::size_t count = 0U;
    for (const VoiceSlot& slot : voices_) {
        if (slot.active && slot.sustain_deferred) {
            ++count;
        }
    }
    return count;
}

bool VoiceEngine::is_sustain_down(const std::uint8_t channel) const noexcept {
    if (channel >= kMidiChannelCount) {
        return false;
    }
    return sustain_down_[channel];
}

VoiceSnapshot VoiceEngine::make_snapshot(
    const VoiceSlot& slot,
    const std::size_t slot_index) const noexcept {
    return VoiceSnapshot{
        slot.active,
        slot.voice_id,
        slot_index,
        slot.channel,
        slot.midi_key,
        slot.note_on_velocity,
        slot.sustain_deferred,
        slot.has_release_zone,
        slot.is_one_shot,
        slot.stage,
        slot.envelope_level,
        channel_pitch_ratio(slot.channel),
        slot.zone
    };
}

std::optional<VoiceSnapshot> VoiceEngine::voice_snapshot_by_id(const VoiceId id) const noexcept {
    if (id == 0U) {
        return std::nullopt;
    }
    for (std::size_t i = 0U; i < voices_.size(); ++i) {
        if (voices_[i].active && voices_[i].voice_id == id) {
            return make_snapshot(voices_[i], i);
        }
    }
    return std::nullopt;
}

std::optional<VoiceSnapshot> VoiceEngine::voice_snapshot_at_slot(
    const std::size_t slot_index) const noexcept {
    if (slot_index >= voices_.size()) {
        return std::nullopt;
    }
    return make_snapshot(voices_[slot_index], slot_index);
}

std::size_t VoiceEngine::copy_active_snapshots(std::span<VoiceSnapshot> out) const noexcept {
    std::size_t written = 0U;
    for (std::size_t i = 0U; i < voices_.size() && written < out.size(); ++i) {
        if (voices_[i].active) {
            out[written++] = make_snapshot(voices_[i], i);
        }
    }
    return written;
}

} // namespace kestrel

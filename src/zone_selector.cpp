#include "kestrel/zone_selector.hpp"

#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace kestrel {
namespace {

[[nodiscard]] constexpr std::optional<std::size_t> articulation_index(const ArticulationType art) noexcept {
    switch (art) {
        case ArticulationType::Normal: return 0U;
        case ArticulationType::Damper: return 1U;
        case ArticulationType::Release: return 2U;
        case ArticulationType::RoundRobin: return 3U;
    }
    return std::nullopt;
}

[[nodiscard]] ZoneSelectorBuildResult make_build_error(
    const ZoneSelectorErrorCode code,
    const std::string& message) {
    return ZoneSelectorBuildResult{std::nullopt, ZoneSelectorError{code, message}};
}

} // namespace

ZoneSelectorBuildResult ZoneSelector::create(const InstrumentManifest& manifest) {
    ZoneSelector selector;
    selector.groups_.reserve(manifest.groups.size());

    std::unordered_map<std::string, std::size_t> group_map;
    group_map.reserve(manifest.groups.size());

    for (const GroupDefinition& group : manifest.groups) {
        if (!articulation_index(group.articulation).has_value()) {
            return make_build_error(
                ZoneSelectorErrorCode::InvalidArticulation,
                "invalid articulation in group: " + group.id);
        }
        if (!group_map.emplace(group.id, selector.groups_.size()).second) {
            return make_build_error(
                ZoneSelectorErrorCode::DuplicateIdentifier,
                "duplicate group id: " + group.id);
        }
        selector.groups_.push_back(group);
    }

    std::unordered_set<std::string> zone_ids;
    zone_ids.reserve(manifest.zones.size());
    selector.zones_.reserve(manifest.zones.size());

    std::array<std::array<std::vector<std::size_t>, kMidiKeyCount>, kArticulationCount> temp_buckets;

    for (const ZoneDefinition& zone : manifest.zones) {
        if (!zone_ids.insert(zone.id).second) {
            return make_build_error(
                ZoneSelectorErrorCode::DuplicateIdentifier,
                "duplicate zone id: " + zone.id);
        }

        const auto group_it = group_map.find(zone.group_id);
        if (group_it == group_map.end()) {
            return make_build_error(
                ZoneSelectorErrorCode::UnknownGroupReference,
                "zone references unknown group_id: " + zone.group_id);
        }

        if (zone.key_low > 127U || zone.key_high > 127U || zone.key_low > zone.key_high) {
            return make_build_error(
                ZoneSelectorErrorCode::InvalidKeyRange,
                "invalid key range in zone: " + zone.id);
        }
        if (zone.root_key > 127U) {
            return make_build_error(
                ZoneSelectorErrorCode::InvalidRootKey,
                "root_key out of MIDI range 0..127 in zone: " + zone.id);
        }
        if (zone.velocity_low > 127U || zone.velocity_high > 127U || zone.velocity_low > zone.velocity_high) {
            return make_build_error(
                ZoneSelectorErrorCode::InvalidVelocityRange,
                "invalid velocity range in zone: " + zone.id);
        }
        if (!std::isfinite(zone.tuning_cents) ||
            zone.tuning_cents < kMinTuningCents ||
            zone.tuning_cents > kMaxTuningCents) {
            return make_build_error(
                ZoneSelectorErrorCode::InvalidTuning,
                "tuning_cents must be finite and in [-1200, 1200] in zone: " + zone.id);
        }

        const std::size_t zone_idx = selector.zones_.size();
        const std::size_t group_idx = group_it->second;
        selector.zones_.push_back(ZoneEntry{zone, group_idx});

        const std::optional<std::size_t> art_idx =
            articulation_index(selector.groups_[group_idx].articulation);
        if (!art_idx.has_value()) {
            return make_build_error(
                ZoneSelectorErrorCode::InvalidArticulation,
                "invalid group articulation for zone: " + zone.id);
        }
        for (std::size_t k = zone.key_low; k <= static_cast<std::size_t>(zone.key_high); ++k) {
            temp_buckets[*art_idx][k].push_back(zone_idx);
        }
    }

    std::size_t total_indices = 0U;
    for (std::size_t a = 0U; a < kArticulationCount; ++a) {
        for (std::size_t k = 0U; k < kMidiKeyCount; ++k) {
            total_indices += temp_buckets[a][k].size();
        }
    }
    selector.bucket_indices_.reserve(total_indices);

    for (std::size_t a = 0U; a < kArticulationCount; ++a) {
        for (std::size_t k = 0U; k < kMidiKeyCount; ++k) {
            const auto& vec = temp_buckets[a][k];
            const std::size_t offset = selector.bucket_indices_.size();
            selector.bucket_indices_.insert(selector.bucket_indices_.end(), vec.begin(), vec.end());
            selector.buckets_[a][k] = BucketRange{offset, vec.size()};
        }
    }

    return ZoneSelectorBuildResult{std::move(selector), ZoneSelectorError{ZoneSelectorErrorCode::None, ""}};
}

ZoneSelectionResult ZoneSelector::select(
    const std::uint8_t midi_key,
    const std::uint8_t midi_velocity,
    const ArticulationType articulation) const noexcept {
    if (midi_key > 127U || midi_velocity == 0U || midi_velocity > 127U) {
        return ZoneSelectionResult{ZoneSelectionStatus::InvalidInput, 0U, std::nullopt};
    }

    const std::optional<std::size_t> art_idx = articulation_index(articulation);
    if (!art_idx.has_value()) {
        return ZoneSelectionResult{ZoneSelectionStatus::InvalidInput, 0U, std::nullopt};
    }
    const BucketRange range = buckets_[*art_idx][midi_key];

    std::size_t match_count = 0U;
    std::size_t matched_zone_idx = 0U;

    for (std::size_t i = 0U; i < range.count; ++i) {
        const std::size_t zone_idx = bucket_indices_[range.offset + i];
        const ZoneDefinition& zone = zones_[zone_idx].zone;
        if (zone.velocity_low <= midi_velocity && midi_velocity <= zone.velocity_high) {
            ++match_count;
            matched_zone_idx = zone_idx;
        }
    }

    if (match_count == 0U) {
        return ZoneSelectionResult{ZoneSelectionStatus::NoMatch, 0U, std::nullopt};
    }
    if (match_count > 1U) {
        return ZoneSelectionResult{ZoneSelectionStatus::Ambiguous, match_count, std::nullopt};
    }

    const ZoneEntry& entry = zones_[matched_zone_idx];
    const std::int16_t semitone_offset =
        static_cast<std::int16_t>(midi_key) - static_cast<std::int16_t>(entry.zone.root_key);

    return ZoneSelectionResult{
        ZoneSelectionStatus::Matched,
        1U,
        SelectedZone{
            matched_zone_idx,
            entry.group_index,
            &entry.zone,
            &groups_[entry.group_index],
            semitone_offset
        }
    };
}

} // namespace kestrel

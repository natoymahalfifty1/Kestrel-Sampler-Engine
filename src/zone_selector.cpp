#include "kestrel/zone_selector.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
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

[[nodiscard]] BoundedZoneSelectorBuildResult make_bounded_build_error(
    const ZoneSelectorErrorCode code,
    const std::string& message) {
    return BoundedZoneSelectorBuildResult{std::nullopt, ZoneSelectorError{code, message}};
}

[[nodiscard]] bool checked_add(
    const std::size_t a,
    const std::size_t b,
    std::size_t& out) noexcept {
    if (b > std::numeric_limits<std::size_t>::max() - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] bool checked_mul(
    const std::size_t a,
    const std::size_t b,
    std::size_t& out) noexcept {
    if (a != 0U && b > std::numeric_limits<std::size_t>::max() / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] bool checked_align_add(
    std::size_t& offset,
    const std::size_t alignment,
    const std::size_t count,
    const std::size_t elem_size) noexcept {
    if (alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
        return false;
    }
    const std::size_t rem = offset % alignment;
    const std::size_t pad = (rem == 0U) ? 0U : (alignment - rem);
    std::size_t bytes = 0U;
    if (!checked_mul(count, elem_size, bytes)) {
        return false;
    }
    std::size_t next = 0U;
    if (!checked_add(offset, pad, next) || !checked_add(next, bytes, next)) {
        return false;
    }
    offset = next;
    return true;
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

BoundedZoneSelectorBuildResult ZoneSelector::create_bounded(
    const InstrumentManifest& manifest,
    const ZoneSelectorLimits& limits) {
    const std::size_t group_count = manifest.groups.size();
    const std::size_t zone_count = manifest.zones.size();

    if (group_count > std::numeric_limits<std::uint32_t>::max() ||
        zone_count > std::numeric_limits<std::uint32_t>::max()) {
        return make_bounded_build_error(
            ZoneSelectorErrorCode::MemoryLimitExceeded,
            "group or zone count exceeds uint32_t index capacity");
    }

    // Allocation-free pre-validation of scalar fields and exact string/bucket byte sizes.
    std::size_t string_bytes = 0U;
    for (const GroupDefinition& group : manifest.groups) {
        if (!articulation_index(group.articulation).has_value()) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::InvalidArticulation,
                "invalid articulation in group: " + group.id);
        }
        if (!checked_add(string_bytes, group.id.size(), string_bytes)) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::MemoryLimitExceeded,
                "selector string byte count overflows size_t");
        }
    }

    std::size_t total_indices = 0U;
    for (const ZoneDefinition& zone : manifest.zones) {
        if (zone.key_low > 127U || zone.key_high > 127U || zone.key_low > zone.key_high) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::InvalidKeyRange,
                "invalid key range in zone: " + zone.id);
        }
        if (zone.root_key > 127U) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::InvalidRootKey,
                "root_key out of MIDI range 0..127 in zone: " + zone.id);
        }
        if (zone.velocity_low > 127U || zone.velocity_high > 127U || zone.velocity_low > zone.velocity_high) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::InvalidVelocityRange,
                "invalid velocity range in zone: " + zone.id);
        }
        if (!std::isfinite(zone.tuning_cents) ||
            zone.tuning_cents < kMinTuningCents ||
            zone.tuning_cents > kMaxTuningCents) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::InvalidTuning,
                "tuning_cents must be finite and in [-1200, 1200] in zone: " + zone.id);
        }
        const std::size_t key_span =
            static_cast<std::size_t>(zone.key_high) - static_cast<std::size_t>(zone.key_low) + 1U;
        if (!checked_add(total_indices, key_span, total_indices)) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::MemoryLimitExceeded,
                "selector bucket index count overflows size_t");
        }
        if (!checked_add(string_bytes, zone.id.size(), string_bytes)) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::MemoryLimitExceeded,
                "selector string byte count overflows size_t");
        }
    }

    // Exact aligned byte layout inside selector.arena_:
    //   BoundedGroup[] + BoundedZone[] + std::uint32_t bucket_indices[] + char string_bytes[]
    std::size_t required_bytes = 0U;
    if (!checked_align_add(required_bytes, alignof(BoundedGroup), group_count, sizeof(BoundedGroup)) ||
        !checked_align_add(required_bytes, alignof(BoundedZone), zone_count, sizeof(BoundedZone)) ||
        !checked_align_add(required_bytes, alignof(std::uint32_t), total_indices, sizeof(std::uint32_t)) ||
        !checked_align_add(required_bytes, alignof(char), string_bytes, sizeof(char))) {
        return make_bounded_build_error(
            ZoneSelectorErrorCode::MemoryLimitExceeded,
            "selector arena size calculation overflows size_t");
    }

    const std::size_t max_count = std::max(group_count, zone_count);
    std::size_t scratch_bytes = 0U;
    if (!checked_mul(max_count, sizeof(std::uint32_t), scratch_bytes)) {
        return make_bounded_build_error(
            ZoneSelectorErrorCode::MemoryLimitExceeded,
            "selector sort scratch calculation overflows size_t");
    }

    if (required_bytes > limits.max_selector_bytes || scratch_bytes > limits.max_selector_bytes) {
        return make_bounded_build_error(
            ZoneSelectorErrorCode::MemoryLimitExceeded,
            "selector required bytes exceed configured max_selector_bytes");
    }

    BoundedZoneSelector selector;
    if (required_bytes == 0U) {
        return BoundedZoneSelectorBuildResult{
            std::move(selector),
            ZoneSelectorError{ZoneSelectorErrorCode::None, ""}
        };
    }

    auto arena_opt = BoundedArena::create(required_bytes);
    if (!arena_opt.has_value()) {
        return make_bounded_build_error(
            ZoneSelectorErrorCode::MemoryLimitExceeded,
            "failed to allocate bounded selector arena");
    }
    selector.arena_ = std::move(*arena_opt);

    if (group_count > 0U) {
        selector.groups_ = selector.arena_.allocate_array<BoundedGroup>(group_count);
        if (selector.groups_.size() != group_count) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::MemoryLimitExceeded,
                "failed to allocate BoundedGroup array");
        }
    }
    if (zone_count > 0U) {
        selector.zones_ = selector.arena_.allocate_array<BoundedZone>(zone_count);
        if (selector.zones_.size() != zone_count) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::MemoryLimitExceeded,
                "failed to allocate BoundedZone array");
        }
    }
    if (total_indices > 0U) {
        selector.bucket_indices_ = selector.arena_.allocate_array<std::uint32_t>(total_indices);
        if (selector.bucket_indices_.size() != total_indices) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::MemoryLimitExceeded,
                "failed to allocate bucket index array");
        }
    }

    std::span<char> str_buf;
    if (string_bytes > 0U) {
        str_buf = selector.arena_.allocate_array<char>(string_bytes);
        if (str_buf.size() != string_bytes) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::MemoryLimitExceeded,
                "failed to allocate selector string storage");
        }
    }

    std::size_t str_cursor = 0U;
    auto copy_string = [&](const std::string_view sv) -> StringRef {
        if (sv.empty()) {
            return StringRef{nullptr, 0U};
        }
        char* dst = str_buf.data() + str_cursor;
        std::memcpy(dst, sv.data(), sv.size());
        str_cursor += sv.size();
        return StringRef{dst, sv.size()};
    };

    for (std::size_t i = 0U; i < group_count; ++i) {
        const GroupDefinition& g = manifest.groups[i];
        selector.groups_[i] = BoundedGroup{
            copy_string(g.id),
            g.articulation,
            g.gain_db,
            g.pan
        };
    }

    // Scoped bounded sort scratch for O(N log N) duplicate checking and binary-search group lookup.
    BoundedArena scratch_arena;
    std::span<std::uint32_t> sort_scratch;
    if (scratch_bytes > 0U) {
        auto scratch_opt = BoundedArena::create(scratch_bytes);
        if (!scratch_opt.has_value()) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::MemoryLimitExceeded,
                "failed to allocate selector sort scratch arena");
        }
        scratch_arena = std::move(*scratch_opt);
        sort_scratch = scratch_arena.allocate_array<std::uint32_t>(max_count);
        if (sort_scratch.size() != max_count) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::MemoryLimitExceeded,
                "failed to allocate sort scratch array");
        }
    }

    // Check duplicate group IDs and keep sorted group indices for binary-search resolution.
    if (group_count > 0U) {
        std::span<std::uint32_t> group_order = sort_scratch.subspan(0U, group_count);
        for (std::size_t i = 0U; i < group_count; ++i) {
            group_order[i] = static_cast<std::uint32_t>(i);
        }
        std::sort(
            group_order.begin(),
            group_order.end(),
            [&](const std::uint32_t a, const std::uint32_t b) noexcept {
                const std::string_view sa = as_string_view(selector.groups_[a].id);
                const std::string_view sb = as_string_view(selector.groups_[b].id);
                if (sa != sb) {
                    return sa < sb;
                }
                return a < b;
            });
        for (std::size_t i = 1U; i < group_count; ++i) {
            if (as_string_view(selector.groups_[group_order[i]].id) ==
                as_string_view(selector.groups_[group_order[i - 1U]].id)) {
                return make_bounded_build_error(
                    ZoneSelectorErrorCode::DuplicateIdentifier,
                    "duplicate group id: " + std::string(as_string_view(selector.groups_[group_order[i]].id)));
            }
        }

        // Resolve every zone's group reference via binary search and copy zone fields into arena.
        for (std::size_t i = 0U; i < zone_count; ++i) {
            const ZoneDefinition& z = manifest.zones[i];
            const std::string_view target = z.group_id;
            const auto it = std::lower_bound(
                group_order.begin(),
                group_order.end(),
                target,
                [&](const std::uint32_t g_idx, const std::string_view key) noexcept {
                    return as_string_view(selector.groups_[g_idx].id) < key;
                });
            if (it == group_order.end() || as_string_view(selector.groups_[*it].id) != target) {
                return make_bounded_build_error(
                    ZoneSelectorErrorCode::UnknownGroupReference,
                    "zone references unknown group_id: " + z.group_id);
            }

            selector.zones_[i] = BoundedZone{
                copy_string(z.id),
                static_cast<std::size_t>(*it),
                z.key_low,
                z.key_high,
                z.root_key,
                z.velocity_low,
                z.velocity_high,
                z.gain_db,
                z.tuning_cents,
                z.pan,
                z.sample_rate.has_value(),
                z.sample_rate.value_or(0U),
                z.channel_count.has_value(),
                z.channel_count.value_or(0U),
                z.frame_count.has_value(),
                z.frame_count.value_or(0U),
                z.sample_start,
                z.sample_end.has_value(),
                z.sample_end.value_or(0U),
                z.loop.enabled,
                z.loop.start_frame,
                z.loop.end_frame
            };
        }
    } else if (zone_count > 0U) {
        return make_bounded_build_error(
            ZoneSelectorErrorCode::UnknownGroupReference,
            "zone references unknown group_id: " + manifest.zones[0].group_id);
    }

    // Check duplicate zone IDs by reusing sort_scratch.
    if (zone_count > 1U) {
        std::span<std::uint32_t> zone_order = sort_scratch.subspan(0U, zone_count);
        for (std::size_t i = 0U; i < zone_count; ++i) {
            zone_order[i] = static_cast<std::uint32_t>(i);
        }
        std::sort(
            zone_order.begin(),
            zone_order.end(),
            [&](const std::uint32_t a, const std::uint32_t b) noexcept {
                const std::string_view sa = as_string_view(selector.zones_[a].id);
                const std::string_view sb = as_string_view(selector.zones_[b].id);
                if (sa != sb) {
                    return sa < sb;
                }
                return a < b;
            });
        for (std::size_t i = 1U; i < zone_count; ++i) {
            if (as_string_view(selector.zones_[zone_order[i]].id) ==
                as_string_view(selector.zones_[zone_order[i - 1U]].id)) {
                return make_bounded_build_error(
                    ZoneSelectorErrorCode::DuplicateIdentifier,
                    "duplicate zone id: " + std::string(as_string_view(selector.zones_[zone_order[i]].id)));
            }
        }
    }

    // Two-pass prefix-sum bucket population directly into selector.bucket_indices_.
    for (std::size_t i = 0U; i < zone_count; ++i) {
        const BoundedZone& z = selector.zones_[i];
        const std::optional<std::size_t> art_idx =
            articulation_index(selector.groups_[z.group_index].articulation);
        if (!art_idx.has_value()) {
            return make_bounded_build_error(
                ZoneSelectorErrorCode::InvalidArticulation,
                "invalid group articulation for zone");
        }
        for (std::size_t k = z.key_low; k <= static_cast<std::size_t>(z.key_high); ++k) {
            ++selector.buckets_[*art_idx][k].count;
        }
    }

    std::array<std::array<std::size_t, kMidiKeyCount>, kArticulationCount> write_pos{};
    std::size_t running_offset = 0U;
    for (std::size_t a = 0U; a < kArticulationCount; ++a) {
        for (std::size_t k = 0U; k < kMidiKeyCount; ++k) {
            selector.buckets_[a][k].offset = running_offset;
            write_pos[a][k] = running_offset;
            running_offset += selector.buckets_[a][k].count;
        }
    }

    for (std::size_t i = 0U; i < zone_count; ++i) {
        const BoundedZone& z = selector.zones_[i];
        const std::size_t art_idx = *articulation_index(selector.groups_[z.group_index].articulation);
        for (std::size_t k = z.key_low; k <= static_cast<std::size_t>(z.key_high); ++k) {
            selector.bucket_indices_[write_pos[art_idx][k]++] = static_cast<std::uint32_t>(i);
        }
    }

    return BoundedZoneSelectorBuildResult{
        std::move(selector),
        ZoneSelectorError{ZoneSelectorErrorCode::None, ""}
    };
}

BoundedZoneSelectionResult BoundedZoneSelector::select(
    const std::uint8_t midi_key,
    const std::uint8_t midi_velocity,
    const ArticulationType articulation) const noexcept {
    if (midi_key > 127U || midi_velocity == 0U || midi_velocity > 127U) {
        return BoundedZoneSelectionResult{ZoneSelectionStatus::InvalidInput, 0U, std::nullopt};
    }

    const std::optional<std::size_t> art_idx = articulation_index(articulation);
    if (!art_idx.has_value()) {
        return BoundedZoneSelectionResult{ZoneSelectionStatus::InvalidInput, 0U, std::nullopt};
    }
    const BucketRange range = buckets_[*art_idx][midi_key];

    std::size_t match_count = 0U;
    std::size_t matched_zone_idx = 0U;

    for (std::size_t i = 0U; i < range.count; ++i) {
        const std::size_t zone_idx = static_cast<std::size_t>(bucket_indices_[range.offset + i]);
        const BoundedZone& zone = zones_[zone_idx];
        if (zone.velocity_low <= midi_velocity && midi_velocity <= zone.velocity_high) {
            ++match_count;
            matched_zone_idx = zone_idx;
        }
    }

    if (match_count == 0U) {
        return BoundedZoneSelectionResult{ZoneSelectionStatus::NoMatch, 0U, std::nullopt};
    }
    if (match_count > 1U) {
        return BoundedZoneSelectionResult{ZoneSelectionStatus::Ambiguous, match_count, std::nullopt};
    }

    const BoundedZone& zone = zones_[matched_zone_idx];
    const std::int16_t semitone_offset =
        static_cast<std::int16_t>(midi_key) - static_cast<std::int16_t>(zone.root_key);

    return BoundedZoneSelectionResult{
        ZoneSelectionStatus::Matched,
        1U,
        BoundedSelectedZone{
            matched_zone_idx,
            zone.group_index,
            &zone,
            &groups_[zone.group_index],
            semitone_offset
        }
    };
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

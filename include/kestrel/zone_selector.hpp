#pragma once

#include "kestrel/bounded_arena.hpp"
#include "kestrel/instrument_manifest.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace kestrel {

inline constexpr std::size_t kDefaultMaxSelectorBytes = 24ULL * 1024ULL * 1024ULL;

enum class ZoneSelectionStatus : std::uint8_t {
    Matched = 0,
    NoMatch,
    Ambiguous,
    InvalidInput,
};

enum class ZoneSelectorErrorCode : std::uint8_t {
    None = 0,
    DuplicateIdentifier,
    UnknownGroupReference,
    InvalidKeyRange,
    InvalidVelocityRange,
    InvalidRootKey,
    InvalidTuning,
    InvalidArticulation,
    MemoryLimitExceeded,
};

struct ZoneSelectorError final {
    ZoneSelectorErrorCode code{ZoneSelectorErrorCode::None};
    std::string message;
};

struct SelectedZone final {
    std::size_t zone_index{0U};
    std::size_t group_index{0U};
    const ZoneDefinition* zone{nullptr};
    const GroupDefinition* group{nullptr};
    std::int16_t semitone_offset{0};
};

struct ZoneSelectionResult final {
    ZoneSelectionStatus status{ZoneSelectionStatus::NoMatch};
    std::size_t match_count{0U};
    std::optional<SelectedZone> selected;
};

struct ZoneSelectorLimits final {
    std::size_t max_selector_bytes{kDefaultMaxSelectorBytes};
};

struct BoundedGroup final {
    StringRef id; // points into BoundedZoneSelector::arena_; use as_string_view(id)
    ArticulationType articulation;
    float gain_db;
    float pan;
};

struct BoundedZone final {
    StringRef id; // points into BoundedZoneSelector::arena_; use as_string_view(id)
    std::size_t group_index;
    std::uint8_t key_low;
    std::uint8_t key_high;
    std::uint8_t root_key;
    std::uint8_t velocity_low;
    std::uint8_t velocity_high;
    float gain_db;
    float tuning_cents;
    float pan;
    bool has_sample_rate;
    std::uint32_t sample_rate;
    bool has_channel_count;
    std::uint16_t channel_count;
    bool has_frame_count;
    std::uint64_t frame_count;
    std::uint64_t sample_start;
    bool has_sample_end;
    std::uint64_t sample_end;
    bool loop_enabled;
    std::uint64_t loop_start_frame;
    std::uint64_t loop_end_frame;
};

static_assert(std::is_trivially_default_constructible_v<BoundedGroup>);
static_assert(std::is_trivially_copyable_v<BoundedGroup>);
static_assert(std::is_trivially_destructible_v<BoundedGroup>);
static_assert(std::is_aggregate_v<BoundedGroup>);
static_assert(alignof(BoundedGroup) <= BoundedArena::kMaxAlignment);

static_assert(std::is_trivially_default_constructible_v<BoundedZone>);
static_assert(std::is_trivially_copyable_v<BoundedZone>);
static_assert(std::is_trivially_destructible_v<BoundedZone>);
static_assert(std::is_aggregate_v<BoundedZone>);
static_assert(alignof(BoundedZone) <= BoundedArena::kMaxAlignment);

// Bucket index and sort scratch element type validation
static_assert(std::is_trivially_default_constructible_v<std::uint32_t>);
static_assert(std::is_trivially_copyable_v<std::uint32_t>);
static_assert(std::is_trivially_destructible_v<std::uint32_t>);
static_assert(alignof(std::uint32_t) <= BoundedArena::kMaxAlignment);

struct BoundedSelectedZone final {
    std::size_t zone_index{0U};
    std::size_t group_index{0U};
    const BoundedZone* zone{nullptr};
    const BoundedGroup* group{nullptr};
    std::int16_t semitone_offset{0};
};

struct BoundedZoneSelectionResult final {
    ZoneSelectionStatus status{ZoneSelectionStatus::NoMatch};
    std::size_t match_count{0U};
    std::optional<BoundedSelectedZone> selected;
};

struct ZoneSelectorBuildResult;
struct BoundedZoneSelectorBuildResult;

/// Self-contained, arena-backed immutable zone selector.
/// Owns its BoundedArena; independent of caller's InstrumentManifest lifetime.
/// select() is allocation-free, lock-free, and noexcept.
class BoundedZoneSelector final {
public:
    [[nodiscard]] BoundedZoneSelectionResult select(
        std::uint8_t midi_key,
        std::uint8_t midi_velocity,
        ArticulationType articulation) const noexcept;

    [[nodiscard]] std::size_t group_count() const noexcept { return groups_.size(); }
    [[nodiscard]] std::size_t zone_count() const noexcept { return zones_.size(); }
    [[nodiscard]] std::size_t allocated_bytes() const noexcept { return arena_.capacity_bytes(); }
    [[nodiscard]] std::size_t high_water_bytes() const noexcept { return arena_.high_water_bytes(); }

private:
    friend class ZoneSelector;
    struct BucketRange final {
        std::size_t offset{0U};
        std::size_t count{0U};
    };

    BoundedArena arena_;
    std::span<BoundedGroup> groups_;
    std::span<BoundedZone> zones_;
    std::span<std::uint32_t> bucket_indices_;
    std::array<std::array<BucketRange, 128U>, 4U> buckets_{};
};

struct BoundedZoneSelectorBuildResult final {
    std::optional<BoundedZoneSelector> selector;
    ZoneSelectorError error;

    [[nodiscard]] bool ok() const noexcept { return selector.has_value(); }
};

/// Immutable, deterministic multisample zone selector.
/// Construct via create() or create_bounded() off the real-time audio thread;
/// select() is allocation-free, lock-free, and noexcept.
class ZoneSelector final {
public:
    [[nodiscard]] static ZoneSelectorBuildResult create(const InstrumentManifest& manifest);

    [[nodiscard]] static BoundedZoneSelectorBuildResult create_bounded(
        const InstrumentManifest& manifest,
        const ZoneSelectorLimits& limits = {});

    [[nodiscard]] ZoneSelectionResult select(
        std::uint8_t midi_key,
        std::uint8_t midi_velocity,
        ArticulationType articulation) const noexcept;

    [[nodiscard]] std::size_t group_count() const noexcept { return groups_.size(); }
    [[nodiscard]] std::size_t zone_count() const noexcept { return zones_.size(); }

private:
    struct BucketRange final {
        std::size_t offset{0U};
        std::size_t count{0U};
    };

    struct ZoneEntry final {
        ZoneDefinition zone;
        std::size_t group_index{0U};
    };

    static constexpr std::size_t kArticulationCount = 4U;
    static constexpr std::size_t kMidiKeyCount = 128U;

    std::vector<GroupDefinition> groups_;
    std::vector<ZoneEntry> zones_;
    std::vector<std::size_t> bucket_indices_;
    std::array<std::array<BucketRange, kMidiKeyCount>, kArticulationCount> buckets_{};
};

struct ZoneSelectorBuildResult final {
    std::optional<ZoneSelector> selector;
    ZoneSelectorError error;

    [[nodiscard]] bool ok() const noexcept { return selector.has_value(); }
};

} // namespace kestrel

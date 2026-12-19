#pragma once

#include "kestrel/instrument_manifest.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace kestrel {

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

struct ZoneSelectorBuildResult;

/// Immutable, deterministic multisample zone selector.
/// Construct via create() off the real-time audio thread; select() is
/// allocation-free, lock-free, and noexcept.
class ZoneSelector final {
public:
    [[nodiscard]] static ZoneSelectorBuildResult create(const InstrumentManifest& manifest);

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

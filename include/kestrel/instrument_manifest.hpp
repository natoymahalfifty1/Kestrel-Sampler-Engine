#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "kestrel/dsp_compressor.hpp"
#include "kestrel/dsp_eq.hpp"
#include "kestrel/filter_svf.hpp"

namespace kestrel {

inline constexpr std::uint32_t kCurrentManifestSchemaVersion = 1U;
inline constexpr float kMinTuningCents = -1200.0F;
inline constexpr float kMaxTuningCents = 1200.0F;

enum class ArticulationType : std::uint8_t {
    Normal = 0,
    Damper,
    Release,
    RoundRobin,
};

enum class ManifestErrorCode : std::uint8_t {
    None = 0,
    IoError,
    InvalidJson,
    UnsupportedSchemaVersion,
    MissingRequiredField,
    InvalidFieldType,
    InvalidFieldValue,
    DuplicateIdentifier,
    UnknownGroupReference,
    UnsafeAssetPath,
};

struct ManifestError final {
    ManifestErrorCode code{ManifestErrorCode::None};
    std::string message;
};

struct InstrumentInfo final {
    std::string id;
    std::string name;
    std::string author;
    std::string version;
};

struct AssetPolicy final {
    bool require_relative_paths{true};
    std::string provenance;
};

struct LoopDefinition final {
    bool enabled{false};
    std::uint64_t start_frame{0U};
    std::uint64_t end_frame{0U};
};

struct GroupDefinition final {
    std::string id;
    std::string name;
    ArticulationType articulation{ArticulationType::Normal};
    float gain_db{0.0F};
    float pan{0.0F};
    std::string output_bus{"bus_1"};
};

struct ZoneDefinition final {
    std::string id;
    std::string group_id;
    std::string sample_path;
    std::uint8_t key_low{0U};
    std::uint8_t key_high{127U};
    std::uint8_t root_key{60U};
    std::uint8_t velocity_low{1U};
    std::uint8_t velocity_high{127U};
    float gain_db{0.0F};
    float tuning_cents{0.0F};
    float pan{0.0F};
    std::optional<std::uint32_t> sample_rate;
    std::optional<std::uint16_t> channel_count;
    std::optional<std::uint64_t> frame_count;
    std::uint64_t sample_start{0U};
    std::optional<std::uint64_t> sample_end;
    LoopDefinition loop;
    std::string sha256;
};

/// Immutable instrument manifest published from loader threads to the engine.
inline constexpr float kMinBusGainDb = -96.0F;
inline constexpr float kMaxBusGainDb = 24.0F;
inline constexpr float kMinBusLinearGain = 1.58489311e-5F; // 0x3784F352: static_cast<float>(pow(10.0, -96.0 / 20.0))
inline constexpr float kMaxBusLinearGain = 15.8489323F;    // 0x417D953A: static_cast<float>(pow(10.0, +24.0 / 20.0))

struct BusDefinition final {
    std::string id;                // non-empty unique identifier (e.g. "bus_1")
    float gain_db{0.0F};           // finite, [-96.0F, +24.0F]
    float pan{0.0F};               // finite, [-1.0F, +1.0F]
    bool muted{false};             // session-static mute
    StaticFilterConfig filter{};   // validated unconditionally
    ParametricEqConfig eq{};       // validated unconditionally (API-only)
    CompressorConfig compressor{}; // validated unconditionally (API-only)
};

struct InstrumentManifest final {
    std::uint32_t schema_version{kCurrentManifestSchemaVersion};
    InstrumentInfo instrument;
    AssetPolicy asset_policy;
    std::vector<GroupDefinition> groups;
    std::vector<ZoneDefinition> zones;
    std::vector<BusDefinition> buses;
};

struct ManifestLoadResult final {
    std::optional<InstrumentManifest> manifest;
    ManifestError error;

    [[nodiscard]] bool ok() const noexcept { return manifest.has_value(); }
};

/// Validates that a sample asset path is a safe relative path without traversal.
[[nodiscard]] bool is_safe_relative_asset_path(std::string_view path) noexcept;

/// Non-real-time JSON manifest parser and validator.
[[nodiscard]] ManifestLoadResult parse_instrument_manifest_json(std::string_view json_text);

/// Non-real-time file-based manifest loader.
[[nodiscard]] ManifestLoadResult load_instrument_manifest_file(
    const std::filesystem::path& path,
    std::size_t max_file_bytes = 16ULL * 1024ULL * 1024ULL);

} // namespace kestrel

#pragma once

#include "kestrel/bounded_arena.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/instrument_manifest.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace kestrel {

inline constexpr std::size_t kMaxSampleBankGroups = 256U;
inline constexpr std::size_t kMaxSampleBankZones = 16384U;
inline constexpr std::size_t kMaxSampleBankAssets = 16384U;

inline constexpr std::size_t kMaxInstrumentIdBytes = 256U;
inline constexpr std::size_t kMaxGroupIdBytes = 256U;
inline constexpr std::size_t kMaxGroupNameBytes = 256U;
inline constexpr std::size_t kMaxOutputBusBytes = 128U;
inline constexpr std::size_t kMaxZoneIdBytes = 256U;
inline constexpr std::size_t kMaxSamplePathBytes = 512U;
inline constexpr std::size_t kMaxZoneSha256Bytes = 64U;

inline constexpr std::size_t kMaxAllowedWavFileBytes =
    256ULL * 1024ULL * 1024ULL;

inline constexpr std::size_t kMaxAllowedDecodedBytes =
    kSingleInstrumentPreloadMaxBytes;

inline constexpr std::size_t kMaxSampleBankMetadataBytes =
    16ULL * 1024ULL * 1024ULL;

inline constexpr std::size_t kSampleBankDecoderScratchBytes =
    1024ULL * 1024ULL;

static_assert(
    kSampleBankDecoderScratchBytes <= kDecoderScratchCapBytes,
    "SampleBank decoder scratch must not exceed 4 MiB DecoderScratch cap");
static_assert(
    kMaxSampleBankMetadataBytes <= kMetadataAndSelectorCapBytes,
    "SampleBank metadata cap must not exceed 24 MiB MetadataAndSelector cap");

enum class SampleBankErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    InvalidAssetRoot,
    UnsafeAssetPath,
    WavLoadFailed,
    UnsupportedChannelCount,
    MemoryBudgetExceeded,
    MetadataLimitExceeded,
    MetadataMismatch,
    InvalidSampleBounds,
};

struct SampleBankError final {
    SampleBankErrorCode code{SampleBankErrorCode::None};
    std::string message;
};

struct SampleBankConfig final {
    std::size_t max_groups{kMaxSampleBankGroups};
    std::size_t max_zones{kMaxSampleBankZones};
    std::size_t max_assets{kMaxSampleBankAssets};
    std::size_t max_wav_file_bytes{kMaxAllowedWavFileBytes};
    std::size_t max_decoded_bytes{kMaxAllowedDecodedBytes};
    std::size_t max_metadata_bytes{kMaxSampleBankMetadataBytes};
};

struct BoundedSampleAsset final {
    std::uint32_t sample_rate;
    std::uint16_t channel_count;
    std::uint64_t frame_count;
    std::size_t sample_count;
    float* planar_samples;
};

struct ZoneAssetBinding final {
    std::size_t asset_index;
    std::uint64_t sample_start;
    std::uint64_t effective_end;
    bool loop_enabled;
    std::uint64_t loop_start_frame;
    std::uint64_t loop_end_frame;
};

static_assert(std::is_trivially_default_constructible_v<BoundedSampleAsset>);
static_assert(std::is_trivially_copyable_v<BoundedSampleAsset>);
static_assert(std::is_trivially_destructible_v<BoundedSampleAsset>);
static_assert(std::is_aggregate_v<BoundedSampleAsset>);
static_assert(alignof(BoundedSampleAsset) <= BoundedArena::kMaxAlignment);

static_assert(std::is_trivially_default_constructible_v<ZoneAssetBinding>);
static_assert(std::is_trivially_copyable_v<ZoneAssetBinding>);
static_assert(std::is_trivially_destructible_v<ZoneAssetBinding>);
static_assert(std::is_aggregate_v<ZoneAssetBinding>);
static_assert(alignof(ZoneAssetBinding) <= BoundedArena::kMaxAlignment);

struct SampleBankLoadResult;

/// Immutable offline decoded sample store owned by caller for the render duration.
/// Retains all metadata, raw BoundedArena handle slots, and decoded samples inside
/// BoundedArena storage (zero retained std::vector or per-string heap allocations).
/// Move-only; custom move operations and destructor enforce exact handle lifetime.
class SampleBank final {
public:
    SampleBank(SampleBank&& other) noexcept;
    SampleBank& operator=(SampleBank&& other) noexcept;

    SampleBank(const SampleBank&) = delete;
    SampleBank& operator=(const SampleBank&) = delete;

    ~SampleBank();

    [[nodiscard]] std::string_view instrument_id() const noexcept;
    [[nodiscard]] std::size_t asset_count() const noexcept;
    [[nodiscard]] std::size_t zone_count() const noexcept;
    [[nodiscard]] std::size_t total_decoded_bytes() const noexcept;

    /// Returns the exact retained metadata arena capacity in bytes.
    [[nodiscard]] std::size_t total_metadata_bytes() const noexcept;

    /// Returns the retained metadata arena high-water mark in bytes.
    [[nodiscard]] std::size_t metadata_high_water_bytes() const noexcept;

    [[nodiscard]] const BoundedSampleAsset* asset(
        std::size_t asset_index) const noexcept;

    [[nodiscard]] const float* asset_channel_data(
        std::size_t asset_index,
        std::size_t channel) const noexcept;

    /// Returns the representative original relative path (preserving the first
    /// referencing zone's user-visible spelling) for `asset_index`.
    [[nodiscard]] std::string_view asset_path(
        std::size_t asset_index) const noexcept;

    [[nodiscard]] const ZoneAssetBinding* zone_binding(
        std::size_t zone_index) const noexcept;

    [[nodiscard]] std::string_view zone_id(
        std::size_t zone_index) const noexcept;

    /// Returns the original manifest sample_path alias preserved for `zone_index`.
    [[nodiscard]] std::string_view zone_sample_path(
        std::size_t zone_index) const noexcept;

    [[nodiscard]] bool matches_manifest(
        const InstrumentManifest& manifest) const noexcept;

private:
    friend SampleBankLoadResult load_sample_bank(
        const InstrumentManifest& manifest,
        const std::filesystem::path& asset_root,
        GlobalAudioMemoryBudget& budget,
        const SampleBankConfig& config);

    struct StringSlice final {
        std::uint32_t offset;
        std::uint32_t length;
    };

    static_assert(std::is_trivially_default_constructible_v<StringSlice>);
    static_assert(std::is_trivially_copyable_v<StringSlice>);
    static_assert(std::is_trivially_destructible_v<StringSlice>);
    static_assert(std::is_aggregate_v<StringSlice>);
    static_assert(alignof(StringSlice) <= BoundedArena::kMaxAlignment);

    SampleBank() = default;

    [[nodiscard]] void* raw_handle_slot(std::size_t index) noexcept;
    [[nodiscard]] BoundedArena* live_handle_slot(
        std::size_t index) noexcept;

    void release_live_handles() noexcept;
    void clear_owning_view() noexcept;

    // Declared FIRST so it is destroyed LAST (after release_live_handles() and metadata_arena_).
    std::optional<BudgetReservationGuard> budget_guard_;

    BoundedArena metadata_arena_;

    StringSlice instrument_id_{0U, 0U};

    std::span<StringSlice> zone_id_slices_;
    std::span<StringSlice> zone_sample_path_slices_;
    std::span<StringSlice> asset_path_slices_;

    std::span<BoundedSampleAsset> assets_;
    std::span<ZoneAssetBinding> zone_bindings_;

    std::byte* sample_arena_storage_{nullptr};
    std::size_t sample_arena_capacity_{0U};
    std::size_t constructed_sample_arena_count_{0U};

    std::size_t total_decoded_bytes_{0U};
};

struct SampleBankLoadResult final {
    std::optional<SampleBank> bank;
    SampleBankError error;

    [[nodiscard]] bool ok() const noexcept {
        return bank.has_value();
    }
};

/// Non-real-time offline WAV preflight loader.
/// Must only be called on loader/worker threads, never on the audio callback.
/// All retained and temporary allocations are accounted against `budget`, which
/// must outlive the returned SampleBank.
[[nodiscard]] SampleBankLoadResult load_sample_bank(
    const InstrumentManifest& manifest,
    const std::filesystem::path& asset_root,
    GlobalAudioMemoryBudget& budget,
    const SampleBankConfig& config = {});

} // namespace kestrel

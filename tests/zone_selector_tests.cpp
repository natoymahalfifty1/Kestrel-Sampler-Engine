#include "kestrel/zone_selector.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <new>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

std::atomic<bool> g_track_allocations{false};
std::atomic<std::size_t> g_allocation_count{0U};

struct ScopedNoAllocations final {
    ScopedNoAllocations() noexcept {
        g_allocation_count.store(0U, std::memory_order_relaxed);
        g_track_allocations.store(true, std::memory_order_relaxed);
    }
    ~ScopedNoAllocations() noexcept {
        g_track_allocations.store(false, std::memory_order_relaxed);
    }
};

} // namespace

#if defined(__GNUC__) || defined(__clang__)
#define KESTREL_NOINLINE __attribute__((noinline))
#else
#define KESTREL_NOINLINE
#endif

KESTREL_NOINLINE void* operator new(const std::size_t size) {
    if (g_track_allocations.load(std::memory_order_relaxed)) {
        g_allocation_count.fetch_add(1U, std::memory_order_relaxed);
    }
    void* ptr = std::malloc(size == 0U ? 1U : size);
    if (ptr == nullptr) {
        throw std::bad_alloc();
    }
    return ptr;
}

KESTREL_NOINLINE void* operator new[](const std::size_t size) {
    return ::operator new(size);
}

KESTREL_NOINLINE void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

KESTREL_NOINLINE void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

KESTREL_NOINLINE void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

KESTREL_NOINLINE void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

namespace {

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct VelocityLayer final {
    std::uint8_t low;
    std::uint8_t high;
};

constexpr std::array<VelocityLayer, 9> kNineLayers = {{
    {1U, 24U},
    {25U, 48U},
    {49U, 61U},
    {62U, 72U},
    {73U, 83U},
    {84U, 94U},
    {95U, 105U},
    {106U, 116U},
    {117U, 127U},
}};

kestrel::InstrumentManifest make_88_key_manifest() {
    kestrel::InstrumentManifest manifest;
    manifest.instrument.id = "synthetic_88_key";
    manifest.instrument.name = "Synthetic 88-Key Piano";

    kestrel::GroupDefinition normal;
    normal.id = "normal";
    normal.name = "Normal";
    normal.articulation = kestrel::ArticulationType::Normal;
    manifest.groups.push_back(normal);

    kestrel::GroupDefinition damper;
    damper.id = "damper";
    damper.name = "Damper";
    damper.articulation = kestrel::ArticulationType::Damper;
    manifest.groups.push_back(damper);

    for (std::uint8_t key = 21U; key <= 108U; ++key) {
        for (std::size_t layer = 0U; layer < kNineLayers.size(); ++layer) {
            const VelocityLayer vl = kNineLayers[layer];

            kestrel::ZoneDefinition z_norm;
            z_norm.id = "norm_k" + std::to_string(key) + "_l" + std::to_string(layer);
            z_norm.group_id = "normal";
            z_norm.sample_path = "samples/" + z_norm.id + ".wav";
            z_norm.key_low = key;
            z_norm.key_high = key;
            z_norm.root_key = key;
            z_norm.velocity_low = vl.low;
            z_norm.velocity_high = vl.high;
            manifest.zones.push_back(std::move(z_norm));

            kestrel::ZoneDefinition z_damp;
            z_damp.id = "damp_k" + std::to_string(key) + "_l" + std::to_string(layer);
            z_damp.group_id = "damper";
            z_damp.sample_path = "samples/" + z_damp.id + ".wav";
            z_damp.key_low = key;
            z_damp.key_high = key;
            z_damp.root_key = key;
            z_damp.velocity_low = vl.low;
            z_damp.velocity_high = vl.high;
            manifest.zones.push_back(std::move(z_damp));
        }
    }
    return manifest;
}

void test_88_key_9_layer_exhaustive_boundaries() {
    const kestrel::InstrumentManifest manifest = make_88_key_manifest();
    const auto build = kestrel::ZoneSelector::create(manifest);
    require(build.ok(), "88-key 9-layer selector build must succeed");
    require(build.selector->group_count() == 2U, "group count mismatch");
    require(build.selector->zone_count() == 1584U, "zone count must be 792 * 2 = 1584");

    const kestrel::ZoneSelector& selector = *build.selector;

    for (std::uint8_t key = 21U; key <= 108U; ++key) {
        for (std::size_t layer = 0U; layer < kNineLayers.size(); ++layer) {
            const VelocityLayer vl = kNineLayers[layer];
            const std::uint8_t velocities[2] = {vl.low, vl.high};

            for (const std::uint8_t vel : velocities) {
                const auto norm_res = selector.select(key, vel, kestrel::ArticulationType::Normal);
                require(norm_res.status == kestrel::ZoneSelectionStatus::Matched,
                        "Normal selection must match");
                require(norm_res.match_count == 1U && norm_res.selected.has_value(),
                        "Normal selection must have exactly 1 match");
                require(norm_res.selected->group->articulation == kestrel::ArticulationType::Normal,
                        "Normal articulation mismatch");
                require(norm_res.selected->zone->id ==
                            "norm_k" + std::to_string(key) + "_l" + std::to_string(layer),
                        "Normal zone ID mismatch");
                require(norm_res.selected->semitone_offset == 0, "semitone_offset must be 0");

                const auto damp_res = selector.select(key, vel, kestrel::ArticulationType::Damper);
                require(damp_res.status == kestrel::ZoneSelectionStatus::Matched,
                        "Damper selection must match");
                require(damp_res.match_count == 1U && damp_res.selected.has_value(),
                        "Damper selection must have exactly 1 match");
                require(damp_res.selected->group->articulation == kestrel::ArticulationType::Damper,
                        "Damper articulation mismatch");
                require(damp_res.selected->zone->id ==
                            "damp_k" + std::to_string(key) + "_l" + std::to_string(layer),
                        "Damper zone ID mismatch");
            }
        }
    }

    // Out-of-range keys return NoMatch
    require(selector.select(20U, 64U, kestrel::ArticulationType::Normal).status ==
                kestrel::ZoneSelectionStatus::NoMatch,
            "key 20 must return NoMatch");
    require(selector.select(109U, 64U, kestrel::ArticulationType::Normal).status ==
                kestrel::ZoneSelectionStatus::NoMatch,
            "key 109 must return NoMatch");

    // Unmapped articulation returns NoMatch
    require(selector.select(60U, 64U, kestrel::ArticulationType::Release).status ==
                kestrel::ZoneSelectionStatus::NoMatch,
            "unmapped Release articulation must return NoMatch");
}

void test_key_range_endpoints_and_semitone_offset() {
    kestrel::InstrumentManifest manifest;
    manifest.groups.push_back(kestrel::GroupDefinition{
        "g1", "Normal", kestrel::ArticulationType::Normal, 0.0F, 0.0F, "bus_1"
    });

    kestrel::ZoneDefinition z;
    z.id = "c4_span";
    z.group_id = "g1";
    z.sample_path = "samples/c4.wav";
    z.key_low = 58U;
    z.key_high = 62U;
    z.root_key = 60U;
    z.velocity_low = 1U;
    z.velocity_high = 127U;
    manifest.zones.push_back(z);

    const auto build = kestrel::ZoneSelector::create(manifest);
    require(build.ok(), "span selector build must succeed");

    const auto low_res = build.selector->select(58U, 100U, kestrel::ArticulationType::Normal);
    require(low_res.status == kestrel::ZoneSelectionStatus::Matched, "key_low must match");
    require(low_res.selected->semitone_offset == -2, "key_low semitone_offset must be -2");

    const auto high_res = build.selector->select(62U, 100U, kestrel::ArticulationType::Normal);
    require(high_res.status == kestrel::ZoneSelectionStatus::Matched, "key_high must match");
    require(high_res.selected->semitone_offset == 2, "key_high semitone_offset must be +2");

    require(build.selector->select(57U, 100U, kestrel::ArticulationType::Normal).status ==
                kestrel::ZoneSelectionStatus::NoMatch,
            "below key_low must return NoMatch");
    require(build.selector->select(63U, 100U, kestrel::ArticulationType::Normal).status ==
                kestrel::ZoneSelectionStatus::NoMatch,
            "above key_high must return NoMatch");
}

void test_ambiguous_overlap_and_invalid_inputs() {
    kestrel::InstrumentManifest manifest;
    manifest.groups.push_back(kestrel::GroupDefinition{
        "g1", "Normal", kestrel::ArticulationType::Normal, 0.0F, 0.0F, "bus_1"
    });

    kestrel::ZoneDefinition z1;
    z1.id = "z1";
    z1.group_id = "g1";
    z1.sample_path = "samples/z1.wav";
    z1.key_low = 60U;
    z1.key_high = 60U;
    z1.root_key = 60U;
    z1.velocity_low = 1U;
    z1.velocity_high = 80U;
    manifest.zones.push_back(z1);

    kestrel::ZoneDefinition z2;
    z2.id = "z2";
    z2.group_id = "g1";
    z2.sample_path = "samples/z2.wav";
    z2.key_low = 60U;
    z2.key_high = 60U;
    z2.root_key = 60U;
    z2.velocity_low = 60U;
    z2.velocity_high = 127U;
    manifest.zones.push_back(z2);

    const auto build = kestrel::ZoneSelector::create(manifest);
    require(build.ok(), "overlapping manifest build must succeed");

    // Overlapping velocity [60..80] must return Ambiguous
    const auto amb = build.selector->select(60U, 60U, kestrel::ArticulationType::Normal);
    require(amb.status == kestrel::ZoneSelectionStatus::Ambiguous, "overlap must return Ambiguous");
    require(amb.match_count == 2U && !amb.selected.has_value(),
            "Ambiguous must report match_count=2 and no selected zone");

    // Non-overlapping velocities still match uniquely
    const auto z1_only = build.selector->select(60U, 59U, kestrel::ArticulationType::Normal);
    require(z1_only.status == kestrel::ZoneSelectionStatus::Matched && z1_only.selected->zone->id == "z1",
            "velocity 59 must match z1 uniquely");

    // Invalid inputs
    require(build.selector->select(60U, 0U, kestrel::ArticulationType::Normal).status ==
                kestrel::ZoneSelectionStatus::InvalidInput,
            "velocity 0 must return InvalidInput");
    require(build.selector->select(60U, 128U, kestrel::ArticulationType::Normal).status ==
                kestrel::ZoneSelectionStatus::InvalidInput,
            "velocity 128 must return InvalidInput");
    require(build.selector->select(128U, 64U, kestrel::ArticulationType::Normal).status ==
                kestrel::ZoneSelectionStatus::InvalidInput,
            "key 128 must return InvalidInput");
}

void test_root_key_and_tuning_validation() {
    auto make_single_zone = [](const std::uint8_t root_key, const float tuning_cents) {
        kestrel::InstrumentManifest m;
        m.groups.push_back(kestrel::GroupDefinition{
            "g1", "Normal", kestrel::ArticulationType::Normal, 0.0F, 0.0F, "bus_1"
        });
        kestrel::ZoneDefinition z;
        z.id = "z1";
        z.group_id = "g1";
        z.sample_path = "samples/z1.wav";
        z.key_low = 60U;
        z.key_high = 60U;
        z.root_key = root_key;
        z.velocity_low = 1U;
        z.velocity_high = 127U;
        z.tuning_cents = tuning_cents;
        m.zones.push_back(z);
        return m;
    };

    // Valid boundaries
    require(kestrel::ZoneSelector::create(make_single_zone(0U, -1200.0F)).ok(),
            "root_key=0 and tuning=-1200 must succeed");
    require(kestrel::ZoneSelector::create(make_single_zone(127U, 1200.0F)).ok(),
            "root_key=127 and tuning=+1200 must succeed");

    // Invalid root_key
    const auto bad_root = kestrel::ZoneSelector::create(make_single_zone(128U, 0.0F));
    require(!bad_root.ok() && bad_root.error.code == kestrel::ZoneSelectorErrorCode::InvalidRootKey,
            "root_key=128 must fail with InvalidRootKey");

    // Invalid tuning
    const auto bad_tune_low = kestrel::ZoneSelector::create(make_single_zone(60U, -1200.1F));
    require(!bad_tune_low.ok() && bad_tune_low.error.code == kestrel::ZoneSelectorErrorCode::InvalidTuning,
            "tuning=-1200.1 must fail with InvalidTuning");

    const auto bad_tune_high = kestrel::ZoneSelector::create(make_single_zone(60U, 1200.1F));
    require(!bad_tune_high.ok() && bad_tune_high.error.code == kestrel::ZoneSelectorErrorCode::InvalidTuning,
            "tuning=+1200.1 must fail with InvalidTuning");

    const auto bad_tune_nan = kestrel::ZoneSelector::create(
        make_single_zone(60U, std::numeric_limits<float>::quiet_NaN()));
    require(!bad_tune_nan.ok() && bad_tune_nan.error.code == kestrel::ZoneSelectorErrorCode::InvalidTuning,
            "NaN tuning must fail with InvalidTuning");
}

void test_full_midi_range_and_invalid_articulation() {
    // Full MIDI range 0..127 and key_high = 127
    {
        kestrel::InstrumentManifest manifest;
        manifest.groups.push_back(kestrel::GroupDefinition{
            "g1", "Normal", kestrel::ArticulationType::Normal, 0.0F, 0.0F, "bus_1"
        });

        kestrel::ZoneDefinition full_range;
        full_range.id = "full_0_127";
        full_range.group_id = "g1";
        full_range.sample_path = "samples/full.wav";
        full_range.key_low = 0U;
        full_range.key_high = 127U;
        full_range.root_key = 60U;
        full_range.velocity_low = 1U;
        full_range.velocity_high = 64U;
        manifest.zones.push_back(full_range);

        kestrel::ZoneDefinition high_only;
        high_only.id = "high_127";
        high_only.group_id = "g1";
        high_only.sample_path = "samples/high127.wav";
        high_only.key_low = 120U;
        high_only.key_high = 127U;
        high_only.root_key = 127U;
        high_only.velocity_low = 65U;
        high_only.velocity_high = 127U;
        manifest.zones.push_back(high_only);

        const auto build = kestrel::ZoneSelector::create(manifest);
        require(build.ok(), "full MIDI range 0..127 selector build must succeed");

        const auto res_0 = build.selector->select(0U, 64U, kestrel::ArticulationType::Normal);
        require(res_0.status == kestrel::ZoneSelectionStatus::Matched &&
                    res_0.selected->zone->id == "full_0_127",
                "key 0 must match full_0_127");

        const auto res_127_low = build.selector->select(127U, 64U, kestrel::ArticulationType::Normal);
        require(res_127_low.status == kestrel::ZoneSelectionStatus::Matched &&
                    res_127_low.selected->zone->id == "full_0_127",
                "key 127 vel 64 must match full_0_127");

        const auto res_127_high = build.selector->select(127U, 127U, kestrel::ArticulationType::Normal);
        require(res_127_high.status == kestrel::ZoneSelectionStatus::Matched &&
                    res_127_high.selected->zone->id == "high_127" &&
                    res_127_high.selected->semitone_offset == 0,
                "key 127 vel 127 must match high_127");

        // Invalid articulation passed to select() must return InvalidInput, never Normal
        const auto invalid_art = static_cast<kestrel::ArticulationType>(99U);
        const auto bad_sel = build.selector->select(60U, 64U, invalid_art);
        require(bad_sel.status == kestrel::ZoneSelectionStatus::InvalidInput &&
                    !bad_sel.selected.has_value(),
                "invalid articulation in select() must return InvalidInput");
    }

    // Invalid group articulation rejected during create()
    {
        kestrel::InstrumentManifest manifest;
        manifest.groups.push_back(kestrel::GroupDefinition{
            "g_bad", "Bad", static_cast<kestrel::ArticulationType>(99U), 0.0F, 0.0F, "bus_1"
        });
        const auto build = kestrel::ZoneSelector::create(manifest);
        require(!build.ok() && build.error.code == kestrel::ZoneSelectorErrorCode::InvalidArticulation,
                "invalid group articulation must fail with InvalidArticulation");
    }
}

void test_bounded_zone_selector() {
    // Empty manifest
    {
        kestrel::InstrumentManifest empty;
        const auto res = kestrel::ZoneSelector::create_bounded(empty);
        require(res.ok() && res.selector->group_count() == 0U && res.selector->zone_count() == 0U &&
                    res.selector->allocated_bytes() == 0U && res.selector->high_water_bytes() == 0U,
                "empty manifest create_bounded must succeed with zero allocation");
        require(res.selector->select(60U, 100U, kestrel::ArticulationType::Normal).status ==
                    kestrel::ZoneSelectionStatus::NoMatch,
                "empty bounded selector must return NoMatch");
        require(res.selector->select(128U, 100U, kestrel::ArticulationType::Normal).status ==
                    kestrel::ZoneSelectionStatus::InvalidInput,
                "invalid key on empty bounded selector must return InvalidInput");
    }

    // Build equivalent manifest with multiple articulations, full 0..127 key range, and ambiguous overlap
    kestrel::InstrumentManifest manifest;
    manifest.groups.push_back(kestrel::GroupDefinition{"g_norm", "Normal", kestrel::ArticulationType::Normal, -3.0F, -0.25F, "bus_1"});
    manifest.groups.push_back(kestrel::GroupDefinition{"g_rel", "Release", kestrel::ArticulationType::Release, -6.0F, 0.5F, "bus_2"});

    kestrel::ZoneDefinition z0;
    z0.id = "low"; z0.group_id = "g_norm"; z0.key_low = 0U; z0.key_high = 60U; z0.root_key = 48U; z0.velocity_low = 1U; z0.velocity_high = 64U; z0.tuning_cents = 12.5F;
    kestrel::ZoneDefinition z1;
    z1.id = "high"; z1.group_id = "g_norm"; z1.key_low = 60U; z1.key_high = 127U; z1.root_key = 72U; z1.velocity_low = 65U; z1.velocity_high = 127U; z1.tuning_cents = -7.0F;
    kestrel::ZoneDefinition z2;
    z2.id = "overlap"; z2.group_id = "g_norm"; z2.key_low = 60U; z2.key_high = 60U; z2.root_key = 60U; z2.velocity_low = 60U; z2.velocity_high = 70U;
    kestrel::ZoneDefinition z3;
    z3.id = "rel_full"; z3.group_id = "g_rel"; z3.key_low = 0U; z3.key_high = 127U; z3.root_key = 60U; z3.velocity_low = 1U; z3.velocity_high = 127U;
    manifest.zones = {z0, z1, z2, z3};

    const auto heap_build = kestrel::ZoneSelector::create(manifest);
    const auto bnd_build = kestrel::ZoneSelector::create_bounded(manifest);
    require(heap_build.ok() && bnd_build.ok(), "both selectors must build");
    require(bnd_build.selector->group_count() == 2U && bnd_build.selector->zone_count() == 4U,
            "bounded counts mismatch");
    require(bnd_build.selector->allocated_bytes() > 0U &&
                bnd_build.selector->high_water_bytes() <= bnd_build.selector->allocated_bytes(),
            "bounded arena accounting invalid");

    // Exhaustive equivalence vs heap-backed ZoneSelector across keys, representative velocities, and articulations
    const std::uint8_t velocities[] = {0U, 1U, 59U, 60U, 64U, 65U, 70U, 71U, 127U, 128U};
    const kestrel::ArticulationType arts[] = {
        kestrel::ArticulationType::Normal,
        kestrel::ArticulationType::Damper,
        kestrel::ArticulationType::Release,
        kestrel::ArticulationType::RoundRobin,
        static_cast<kestrel::ArticulationType>(99U),
    };
    for (const auto art : arts) {
        for (std::uint16_t k = 0U; k <= 128U; ++k) {
            for (const std::uint8_t v : velocities) {
                const auto hr = heap_build.selector->select(static_cast<std::uint8_t>(k), v, art);
                const auto br = bnd_build.selector->select(static_cast<std::uint8_t>(k), v, art);
                require(hr.status == br.status && hr.match_count == br.match_count,
                        "bounded vs heap status/match_count mismatch");
                if (hr.status == kestrel::ZoneSelectionStatus::Matched) {
                    require(hr.selected->zone_index == br.selected->zone_index &&
                                hr.selected->group_index == br.selected->group_index &&
                                hr.selected->semitone_offset == br.selected->semitone_offset &&
                                kestrel::as_string_view(br.selected->zone->id) == hr.selected->zone->id &&
                                kestrel::as_string_view(br.selected->group->id) == hr.selected->group->id,
                            "bounded vs heap matched zone mismatch");
                }
            }
        }
    }

    // Exact memory-budget boundary succeeds; 1 byte under fails with MemoryLimitExceeded
    const std::size_t exact = bnd_build.selector->allocated_bytes();
    require(kestrel::ZoneSelector::create_bounded(manifest, {exact}).ok(),
            "exact memory budget must succeed");
    const auto under = kestrel::ZoneSelector::create_bounded(manifest, {exact - 1U});
    require(!under.ok() && under.error.code == kestrel::ZoneSelectorErrorCode::MemoryLimitExceeded,
            "1-byte-under memory budget must fail with MemoryLimitExceeded");

    // Lifetime independence after source manifest destroyed and selector moved
    kestrel::BoundedZoneSelector moved;
    {
        kestrel::InstrumentManifest temp = manifest;
        auto built = kestrel::ZoneSelector::create_bounded(temp);
        require(built.ok(), "temp bounded build");
        moved = std::move(*built.selector);
    }
    const auto after_move = moved.select(127U, 100U, kestrel::ArticulationType::Normal);
    require(after_move.status == kestrel::ZoneSelectionStatus::Matched &&
                kestrel::as_string_view(after_move.selected->zone->id) == "high" &&
                kestrel::as_string_view(after_move.selected->group->id) == "g_norm",
            "bounded selector must stay valid after manifest destruction and move");

    // Validation errors match ZoneSelector::create()
    {
        auto bad = manifest;
        bad.groups[0].articulation = static_cast<kestrel::ArticulationType>(42U);
        require(kestrel::ZoneSelector::create_bounded(bad).error.code ==
                    kestrel::ZoneSelectorErrorCode::InvalidArticulation, "invalid articulation");
    }
    {
        auto bad = manifest;
        bad.groups.push_back(bad.groups[0]);
        require(kestrel::ZoneSelector::create_bounded(bad).error.code ==
                    kestrel::ZoneSelectorErrorCode::DuplicateIdentifier, "duplicate group id");
    }
    {
        auto bad = manifest;
        bad.zones.push_back(bad.zones[0]);
        require(kestrel::ZoneSelector::create_bounded(bad).error.code ==
                    kestrel::ZoneSelectorErrorCode::DuplicateIdentifier, "duplicate zone id");
    }
    {
        auto bad = manifest;
        bad.zones[0].group_id = "missing";
        require(kestrel::ZoneSelector::create_bounded(bad).error.code ==
                    kestrel::ZoneSelectorErrorCode::UnknownGroupReference, "unknown group");
    }
    {
        auto bad = manifest;
        bad.zones[0].key_low = 80U; bad.zones[0].key_high = 60U;
        require(kestrel::ZoneSelector::create_bounded(bad).error.code ==
                    kestrel::ZoneSelectorErrorCode::InvalidKeyRange, "invalid key range");
    }
    {
        auto bad = manifest;
        bad.zones[0].root_key = 128U;
        require(kestrel::ZoneSelector::create_bounded(bad).error.code ==
                    kestrel::ZoneSelectorErrorCode::InvalidRootKey, "invalid root key");
    }
    {
        auto bad = manifest;
        bad.zones[0].velocity_low = 90U; bad.zones[0].velocity_high = 50U;
        require(kestrel::ZoneSelector::create_bounded(bad).error.code ==
                    kestrel::ZoneSelectorErrorCode::InvalidVelocityRange, "invalid vel range");
    }
    {
        auto bad = manifest;
        bad.zones[0].tuning_cents = 1500.0F;
        require(kestrel::ZoneSelector::create_bounded(bad).error.code ==
                    kestrel::ZoneSelectorErrorCode::InvalidTuning, "invalid tuning");
    }
}

void test_bounded_zone_selector_max_scale() {
    constexpr std::size_t kMaxGroups = 256U;
    constexpr std::size_t kMaxZones = 16384U;
    constexpr std::size_t kMaxGroupIdBytes = 256U;
    constexpr std::size_t kMaxZoneIdBytes = 256U;
    constexpr std::size_t kExpectedBucketIndices = kMaxZones * 128U; // 2,097,152
    constexpr std::size_t kZonesPerArt = kMaxZones / 4U;           // 4,096
    constexpr std::size_t kExpectedScratchBytes = kMaxZones * sizeof(std::uint32_t); // 65,536 B

    auto make_padded_id = [](const char prefix, const std::size_t idx, const std::size_t len) -> std::string {
        std::ostringstream oss;
        oss << prefix << '_' << std::setw(5) << std::setfill('0') << idx << '_';
        std::string s = oss.str();
        s.resize(len, 'x');
        return s;
    };

    const kestrel::ArticulationType arts[4] = {
        kestrel::ArticulationType::Normal,
        kestrel::ArticulationType::Damper,
        kestrel::ArticulationType::Release,
        kestrel::ArticulationType::RoundRobin,
    };

    kestrel::InstrumentManifest manifest;
    manifest.groups.reserve(kMaxGroups);
    for (std::size_t g = 0U; g < kMaxGroups; ++g) {
        manifest.groups.push_back(kestrel::GroupDefinition{
            make_padded_id('g', g, kMaxGroupIdBytes),
            "Group",
            arts[g % 4U],
            0.0F,
            0.0F,
            "bus_1"
        });
    }

    manifest.zones.reserve(kMaxZones);
    for (std::size_t z = 0U; z < kMaxZones; ++z) {
        const std::size_t group_idx = z % kMaxGroups;
        const bool is_unique_vel1 = (z < 4U); // 1 unique vel=1 zone per articulation
        kestrel::ZoneDefinition zone;
        zone.id = make_padded_id('z', z, kMaxZoneIdBytes);
        zone.group_id = manifest.groups[group_idx].id;
        zone.sample_path = "samples/dummy.wav";
        zone.key_low = 0U;
        zone.key_high = 127U;
        zone.root_key = 60U;
        zone.velocity_low = is_unique_vel1 ? 1U : 2U;
        zone.velocity_high = is_unique_vel1 ? 1U : 127U;
        manifest.zones.push_back(std::move(zone));
    }

    const auto built = kestrel::ZoneSelector::create_bounded(manifest);
    require(built.ok(), "max-scale create_bounded() must succeed with default 24 MiB limit");
    const kestrel::BoundedZoneSelector& sel = *built.selector;

    require(sel.group_count() == kMaxGroups, "max-scale group_count must be 256");
    require(sel.zone_count() == kMaxZones, "max-scale zone_count must be 16384");
    require(sel.high_water_bytes() <= sel.allocated_bytes(),
            "high_water_bytes() must be <= allocated_bytes()");

    // Compute exact expected retained + scratch bytes per KSE-005 v14 Sections 4.2 & 5.1
    auto align_up = [](const std::size_t offset, const std::size_t align) -> std::size_t {
        const std::size_t rem = offset % align;
        return (rem == 0U) ? offset : (offset + (align - rem));
    };
    std::size_t expected_retained = 0U;
    expected_retained = align_up(expected_retained, alignof(kestrel::BoundedGroup)) +
                        (kMaxGroups * sizeof(kestrel::BoundedGroup));
    expected_retained = align_up(expected_retained, alignof(kestrel::BoundedZone)) +
                        (kMaxZones * sizeof(kestrel::BoundedZone));
    expected_retained = align_up(expected_retained, alignof(std::uint32_t)) +
                        (kExpectedBucketIndices * sizeof(std::uint32_t));
    expected_retained += (kMaxGroups * kMaxGroupIdBytes) + (kMaxZones * kMaxZoneIdBytes);
    const std::size_t expected_peak = expected_retained + kExpectedScratchBytes;

    require(sel.allocated_bytes() == expected_retained,
            "retained selector allocated_bytes must match exact aligned v14 layout");
    require(expected_peak <= kestrel::kDefaultMaxSelectorBytes,
            "max-scale peak (retained + sort_scratch) must fit within kDefaultMaxSelectorBytes");

    std::cout << "  [IMP-006-R1] max-scale: groups=" << sel.group_count()
              << " zones=" << sel.zone_count()
              << " bucket_indices=" << kExpectedBucketIndices
              << " retained=" << sel.allocated_bytes() << " B"
              << " high_water=" << sel.high_water_bytes() << " B"
              << " scratch=" << kExpectedScratchBytes << " B"
              << " peak=" << expected_peak << " B"
              << " cap=" << kestrel::kDefaultMaxSelectorBytes << " B\n";

    // Insufficient memory limit (1 byte under retained) must fail deterministically
    const auto fail_res = kestrel::ZoneSelector::create_bounded(manifest, {expected_retained - 1U});
    require(!fail_res.ok() && fail_res.error.code == kestrel::ZoneSelectorErrorCode::MemoryLimitExceeded,
            "1-byte-under retained limit must fail with MemoryLimitExceeded");

    // Exhaustive key (0..127) and articulation verification with zero allocations
    {
        const ScopedNoAllocations guard;
        for (std::size_t a = 0U; a < 4U; ++a) {
            for (std::uint16_t k = 0U; k <= 127U; ++k) {
                const auto m1 = sel.select(static_cast<std::uint8_t>(k), 1U, arts[a]);
                require(m1.status == kestrel::ZoneSelectionStatus::Matched &&
                            m1.match_count == 1U &&
                            m1.selected->zone_index == a &&
                            kestrel::as_string_view(m1.selected->zone->id) == manifest.zones[a].id &&
                            kestrel::as_string_view(m1.selected->group->id) == manifest.groups[a].id,
                        "unique vel=1 zone must match for every key and articulation");

                const auto m64 = sel.select(static_cast<std::uint8_t>(k), 64U, arts[a]);
                require(m64.status == kestrel::ZoneSelectionStatus::Ambiguous &&
                            m64.match_count == (kZonesPerArt - 1U),
                        "every key bucket must hold all 4095 remaining zones at vel=64");

                const auto m127 = sel.select(static_cast<std::uint8_t>(k), 127U, arts[a]);
                require(m127.status == kestrel::ZoneSelectionStatus::Ambiguous &&
                            m127.match_count == (kZonesPerArt - 1U),
                        "every key bucket must hold all 4095 remaining zones at vel=127");
            }
        }
        require(sel.select(60U, 0U, kestrel::ArticulationType::Normal).status ==
                    kestrel::ZoneSelectionStatus::InvalidInput, "vel 0 invalid");
        require(sel.select(128U, 64U, kestrel::ArticulationType::Normal).status ==
                    kestrel::ZoneSelectionStatus::InvalidInput, "key 128 invalid");
        require(sel.select(60U, 64U, static_cast<kestrel::ArticulationType>(99U)).status ==
                    kestrel::ZoneSelectionStatus::InvalidInput, "invalid articulation");
        require(g_allocation_count.load() == 0U,
                "max-scale select() calls must perform zero allocations");
    }
}

} // namespace

int main() {
    try {
        test_88_key_9_layer_exhaustive_boundaries();
        test_key_range_endpoints_and_semitone_offset();
        test_ambiguous_overlap_and_invalid_inputs();
        test_root_key_and_tuning_validation();
        test_full_midi_range_and_invalid_articulation();
        test_bounded_zone_selector();
        test_bounded_zone_selector_max_scale();
        std::cout << "All ZoneSelector tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TEST FAILURE: " << error.what() << '\n';
        return 1;
    }
}

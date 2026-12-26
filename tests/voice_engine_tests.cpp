#include "kestrel/voice_engine.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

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

namespace kestrel::test {

struct VoiceEngineTestAccess final {
    static void set_next_voice_id(VoiceEngine& engine, const VoiceId next_id) noexcept {
        engine.next_voice_id_ = next_id;
        engine.voice_id_exhausted_ = false;
    }
};

} // namespace kestrel::test

namespace {

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

kestrel::ZoneSelector make_test_selector(
    const bool include_damper = true,
    const bool include_release = true) {
    kestrel::InstrumentManifest m;
    m.instrument.id = "synth_voice_test";
    m.instrument.name = "Synthetic Voice Test";

    m.groups.push_back(kestrel::GroupDefinition{
        "normal", "Normal", kestrel::ArticulationType::Normal, -3.0F, 0.0F, "bus_1"
    });
    if (include_damper) {
        m.groups.push_back(kestrel::GroupDefinition{
            "damper", "Damper", kestrel::ArticulationType::Damper, -4.0F, 0.0F, "bus_1"
        });
    }
    if (include_release) {
        m.groups.push_back(kestrel::GroupDefinition{
            "release", "Release", kestrel::ArticulationType::Release, -6.0F, 0.0F, "bus_1"
        });
    }

    for (std::uint8_t k = 58U; k <= 67U; ++k) {
        kestrel::ZoneDefinition zn;
        zn.id = "n_" + std::to_string(k);
        zn.group_id = "normal";
        zn.sample_path = "samples/" + zn.id + ".wav";
        zn.key_low = k;
        zn.key_high = k;
        zn.root_key = k;
        zn.velocity_low = 1U;
        zn.velocity_high = 127U;
        zn.gain_db = 1.5F;
        zn.tuning_cents = 5.0F;
        zn.pan = 0.25F;
        m.zones.push_back(zn);

        if (include_damper) {
            kestrel::ZoneDefinition zd = zn;
            zd.id = "d_" + std::to_string(k);
            zd.group_id = "damper";
            zd.sample_path = "samples/" + zd.id + ".wav";
            m.zones.push_back(zd);
        }
        if (include_release && k != 67U) {
            // Key 67 intentionally lacks a Release zone to test missing-release suppression.
            kestrel::ZoneDefinition zr = zn;
            zr.id = "r_" + std::to_string(k);
            zr.group_id = "release";
            zr.sample_path = "samples/" + zr.id + ".wav";
            m.zones.push_back(zr);
        }
    }

    auto built = kestrel::ZoneSelector::create(m);
    require(built.ok(), "test selector build must succeed");
    return std::move(*built.selector);
}

void test_config_validation() {
    kestrel::VoiceEngineConfig bad_sr;
    bad_sr.sample_rate = 0.0;
    require(!kestrel::VoiceEngine::create(bad_sr).ok(), "sample_rate=0 must fail");

    kestrel::VoiceEngineConfig bad_voices;
    bad_voices.max_voices = 0U;
    require(!kestrel::VoiceEngine::create(bad_voices).ok(), "max_voices=0 must fail");

    kestrel::VoiceEngineConfig bad_sus;
    bad_sus.default_envelope.sustain_level = 1.1F;
    require(!kestrel::VoiceEngine::create(bad_sus).ok(), "sustain_level>1 must fail");

    kestrel::VoiceEngineConfig bad_atk;
    bad_atk.default_envelope.attack_ms = -1.0F;
    require(!kestrel::VoiceEngine::create(bad_atk).ok(), "negative attack_ms must fail");
}

void test_note_on_fifo_note_off_and_snapshot_lifetime() {
    kestrel::VoiceEngineConfig cfg;
    cfg.sample_rate = 1000.0;
    cfg.max_voices = 8U;
    cfg.default_envelope = {10.0F, 10.0F, 0.5F, 10.0F};

    auto created = kestrel::VoiceEngine::create(cfg);
    require(created.ok(), "engine create must succeed");
    auto& engine = *created.engine;

    kestrel::VoiceId id1 = 0U;
    kestrel::VoiceId id2 = 0U;
    {
        auto sel = make_test_selector();
        const ScopedNoAllocations guard;

        const auto r1 = engine.note_on(sel, 0U, 60U, 64U);
        const auto r2 = engine.note_on(sel, 0U, 60U, 100U);
        require(r1.status == kestrel::VoiceEventStatus::Ok && r1.voice_id == 1U, "first note_on");
        require(r2.status == kestrel::VoiceEventStatus::Ok && r2.voice_id == 2U, "second note_on");
        id1 = r1.voice_id;
        id2 = r2.voice_id;
        require(g_allocation_count.load() == 0U, "note_on must not allocate");
    }

    // Selector is now destroyed; snapshots must remain completely valid (no dangling pointers).
    {
        const ScopedNoAllocations guard;
        const auto s1 = engine.voice_snapshot_by_id(id1);
        require(s1.has_value() && s1->note_on_velocity == 64U && s1->zone.zone_gain_db == 1.5F,
                "snapshot must preserve copied metadata after selector destruction");

        const auto off1 = engine.note_off(0U, 60U);
        require(off1.status == kestrel::VoiceEventStatus::Ok && off1.released_voice_id == id1,
                "FIFO note_off must release oldest held voice (id1)");

        const auto off2 = engine.note_off(0U, 60U);
        require(off2.status == kestrel::VoiceEventStatus::Ok && off2.released_voice_id == id2,
                "second note_off must release id2");

        const auto off3 = engine.note_off(0U, 60U);
        require(off3.status == kestrel::VoiceEventStatus::Ok && off3.released_voice_id == 0U,
                "unmatched note_off must be Ok with released_voice_id=0");

        require(g_allocation_count.load() == 0U, "note_off/snapshot must not allocate");
    }
}

void test_channel_isolation_and_cc64_sustain() {
    kestrel::VoiceEngineConfig cfg;
    cfg.sample_rate = 1000.0;
    cfg.max_voices = 8U;
    cfg.default_envelope = {0.0F, 0.0F, 1.0F, 10.0F};

    auto engine = *kestrel::VoiceEngine::create(cfg).engine;
    const auto sel = make_test_selector();
    const ScopedNoAllocations guard;

    const auto v_ch0 = engine.note_on(sel, 0U, 60U, 80U);
    const auto v_ch1 = engine.note_on(sel, 1U, 60U, 80U);
    require(v_ch0.status == kestrel::VoiceEventStatus::Ok &&
                v_ch1.status == kestrel::VoiceEventStatus::Ok,
            "both channels must trigger");

    // Pedal down on ch 0 only (threshold >= 64)
    require(engine.set_sustain(0U, 63U).status == kestrel::VoiceEventStatus::Ok &&
                !engine.is_sustain_down(0U),
            "CC64=63 must keep pedal up");
    require(engine.set_sustain(0U, 64U).status == kestrel::VoiceEventStatus::Ok &&
                engine.is_sustain_down(0U) && !engine.is_sustain_down(1U),
            "CC64=64 must set pedal down on ch 0 only");

    // Note-off on ch 0 defers; note-off on ch 1 releases immediately
    const auto off0 = engine.note_off(0U, 60U);
    const auto off1 = engine.note_off(1U, 60U);
    require(off0.deferred_by_sustain && engine.sustain_pending_count() == 1U,
            "ch 0 note_off must defer");
    require(!off1.deferred_by_sustain &&
                engine.voice_snapshot_by_id(v_ch1.voice_id)->stage == kestrel::EnvelopeStage::Release,
            "ch 1 note_off must release immediately");

    // Repeated pedal-down is idempotent
    require(engine.set_sustain(0U, 127U).released_count == 0U, "repeated pedal-down is no-op");

    // Pedal-up releases ch 0 deferred voice
    const auto up = engine.set_sustain(0U, 63U);
    require(up.status == kestrel::VoiceEventStatus::Ok && up.released_count == 1U &&
                engine.sustain_pending_count() == 0U,
            "pedal-up must release deferred voice");
    require(engine.voice_snapshot_by_id(v_ch0.voice_id)->stage == kestrel::EnvelopeStage::Release,
            "ch 0 voice must now be in Release");

    // Repeated pedal-up is idempotent
    require(engine.set_sustain(0U, 0U).released_count == 0U, "repeated pedal-up is no-op");

    // Invalid inputs
    require(engine.set_sustain(16U, 64U).status == kestrel::VoiceEventStatus::InvalidInput,
            "channel 16 set_sustain must be InvalidInput");
    require(engine.set_sustain(0U, 128U).status == kestrel::VoiceEventStatus::InvalidInput,
            "cc64=128 must be InvalidInput");
    require(!engine.is_sustain_down(16U), "is_sustain_down(16) must return false");
    require(engine.note_on(sel, 0U, 60U, 0U).status == kestrel::VoiceEventStatus::InvalidInput,
            "velocity 0 must be InvalidInput");
    require(engine.note_on(sel, 0U, 128U, 64U).status == kestrel::VoiceEventStatus::InvalidInput,
            "key 128 must be InvalidInput");

    require(g_allocation_count.load() == 0U, "sustain/validation must not allocate");
}

void test_adsr_boundaries_zero_rounding_and_block_determinism() {
    // Exact sample boundaries: 1000 Hz => 1 ms = 1 sample
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.max_voices = 4U;
        cfg.default_envelope = {4.0F, 4.0F, 0.5F, 4.0F};

        auto engine = *kestrel::VoiceEngine::create(cfg).engine;
        const auto sel = make_test_selector();
        const ScopedNoAllocations guard;

        const auto v = engine.note_on(sel, 0U, 60U, 100U);
        require(engine.voice_snapshot_by_id(v.voice_id)->stage == kestrel::EnvelopeStage::Attack &&
                    engine.voice_snapshot_by_id(v.voice_id)->envelope_level == 0.0F,
                "Attack must start at 0.0");

        engine.advance(2U);
        require(std::abs(engine.voice_snapshot_by_id(v.voice_id)->envelope_level - 0.5F) < 1.0e-6F,
                "Attack midpoint must be 0.5");

        engine.advance(2U);
        require(engine.voice_snapshot_by_id(v.voice_id)->stage == kestrel::EnvelopeStage::Decay &&
                    std::abs(engine.voice_snapshot_by_id(v.voice_id)->envelope_level - 1.0F) < 1.0e-6F,
                "Attack completion must enter Decay at 1.0");

        engine.advance(2U);
        require(std::abs(engine.voice_snapshot_by_id(v.voice_id)->envelope_level - 0.75F) < 1.0e-6F,
                "Decay midpoint must be 0.75");

        engine.advance(2U);
        require(engine.voice_snapshot_by_id(v.voice_id)->stage == kestrel::EnvelopeStage::Sustain &&
                    std::abs(engine.voice_snapshot_by_id(v.voice_id)->envelope_level - 0.5F) < 1.0e-6F,
                "Decay completion must enter Sustain at 0.5");

        (void)engine.note_off(0U, 60U);
        engine.advance(2U);
        require(std::abs(engine.voice_snapshot_by_id(v.voice_id)->envelope_level - 0.25F) < 1.0e-6F,
                "Release midpoint must be 0.25");

        engine.advance(2U);
        require(!engine.voice_snapshot_by_id(v.voice_id).has_value() &&
                    engine.active_voice_count() == 0U,
                "Release completion must transition to Idle");
        require(g_allocation_count.load() == 0U, "ADSR test must not allocate");
    }

    // Zero-after-rounding: 0.1 ms at 1.0 Hz rounds to 0 samples -> skipped immediately
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1.0;
        cfg.max_voices = 4U;
        cfg.default_envelope = {0.1F, 0.1F, 0.6F, 0.1F};

        auto engine = *kestrel::VoiceEngine::create(cfg).engine;
        const auto sel = make_test_selector();
        const ScopedNoAllocations guard;

        const auto v = engine.note_on(sel, 0U, 60U, 100U);
        const auto snap = engine.voice_snapshot_by_id(v.voice_id);
        require(snap->stage == kestrel::EnvelopeStage::Sustain &&
                    std::abs(snap->envelope_level - 0.6F) < 1.0e-6F,
                "zero-after-rounding attack+decay must jump straight to Sustain");

        (void)engine.note_off(0U, 60U);
        require(engine.active_voice_count() == 0U,
                "zero-after-rounding release must immediately free slot");
    }

    // Block-partition determinism: advance(1)*9 == advance(3)+advance(6) == advance(9)
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.max_voices = 4U;
        cfg.default_envelope = {5.0F, 6.0F, 0.4F, 4.0F};

        auto e1 = *kestrel::VoiceEngine::create(cfg).engine;
        auto e2 = *kestrel::VoiceEngine::create(cfg).engine;
        const auto sel = make_test_selector();
        const ScopedNoAllocations guard;

        const auto v1 = e1.note_on(sel, 0U, 60U, 100U).voice_id;
        const auto v2 = e2.note_on(sel, 0U, 60U, 100U).voice_id;

        for (int i = 0; i < 9; ++i) {
            e1.advance(1U);
        }
        e2.advance(3U);
        e2.advance(6U);

        const auto s1 = e1.voice_snapshot_by_id(v1);
        const auto s2 = e2.voice_snapshot_by_id(v2);
        require(s1->stage == s2->stage && s1->envelope_level == s2->envelope_level,
                "block-partition determinism failed");
    }
}

void test_one_shot_release_envelope_and_lifecycle() {
    // Attack -> Release -> Idle with start, interior, completion, and block determinism
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.max_voices = 8U;
        cfg.default_envelope = {0.0F, 0.0F, 1.0F, 4.0F};
        cfg.trigger_release_articulation = true;
        cfg.release_articulation_envelope = {4.0F, 4.0F};

        auto engine = *kestrel::VoiceEngine::create(cfg).engine;
        auto e_single = *kestrel::VoiceEngine::create(cfg).engine;
        const auto sel = make_test_selector();
        const ScopedNoAllocations guard;

        (void)engine.note_on(sel, 0U, 60U, 90U);
        (void)e_single.note_on(sel, 0U, 60U, 90U);

        const auto off = engine.note_off(0U, 60U);
        const auto off_s = e_single.note_off(0U, 60U);
        require(off.release_trigger_voice_id.has_value(), "Release voice must spawn");
        const kestrel::VoiceId rid = *off.release_trigger_voice_id;
        const kestrel::VoiceId rid_s = *off_s.release_trigger_voice_id;

        // Excluded from note_off matching
        require(engine.note_off(0U, 60U).released_voice_id == 0U,
                "one-shot Release voice must be excluded from note_off");

        const auto r_start = engine.voice_snapshot_by_id(rid);
        require(r_start->is_one_shot && !r_start->has_release_zone &&
                    r_start->stage == kestrel::EnvelopeStage::Attack &&
                    r_start->envelope_level == 0.0F,
                "one-shot Attack must start at 0.0");

        engine.advance(1U);
        require(std::abs(engine.voice_snapshot_by_id(rid)->envelope_level - 0.25F) < 1.0e-6F,
                "one-shot Attack interior sample 1/4 must be 0.25");

        engine.advance(3U);
        const auto r_peak = engine.voice_snapshot_by_id(rid);
        require(r_peak->stage == kestrel::EnvelopeStage::Release &&
                    std::abs(r_peak->envelope_level - 1.0F) < 1.0e-6F,
                "one-shot Attack completion must reach 1.0 and enter Release");

        engine.advance(2U);
        require(std::abs(engine.voice_snapshot_by_id(rid)->envelope_level - 0.5F) < 1.0e-6F,
                "one-shot Release midpoint must be 0.5");

        e_single.advance(6U);
        require(engine.voice_snapshot_by_id(rid)->stage == e_single.voice_snapshot_by_id(rid_s)->stage &&
                    engine.voice_snapshot_by_id(rid)->envelope_level ==
                        e_single.voice_snapshot_by_id(rid_s)->envelope_level,
                "one-shot block-partition determinism failed");

        engine.advance(std::numeric_limits<std::uint64_t>::max());
        require(!engine.voice_snapshot_by_id(rid).has_value() &&
                    engine.active_voice_count() == 0U,
                "large advance(UINT64_MAX) must reach Idle without overflow");
        require(g_allocation_count.load() == 0U, "one-shot test must not allocate");
    }

    // Zero-duration Attack -> skips directly to Release at 1.0
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.trigger_release_articulation = true;
        cfg.release_articulation_envelope = {0.0F, 4.0F};
        auto engine = *kestrel::VoiceEngine::create(cfg).engine;
        const auto sel = make_test_selector();
        (void)engine.note_on(sel, 0U, 60U, 80U);
        const auto off = engine.note_off(0U, 60U);
        const auto snap = engine.voice_snapshot_by_id(*off.release_trigger_voice_id);
        require(snap->stage == kestrel::EnvelopeStage::Release &&
                    snap->envelope_level == 1.0F,
                "zero-duration Attack must start Release at 1.0");
    }

    // Release == 0 after Attack -> transitions directly to Idle
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.default_envelope = {0.0F, 0.0F, 1.0F, 0.0F};
        cfg.trigger_release_articulation = true;
        cfg.release_articulation_envelope = {4.0F, 0.0F};
        auto engine = *kestrel::VoiceEngine::create(cfg).engine;
        const auto sel = make_test_selector();
        (void)engine.note_on(sel, 0U, 60U, 80U);
        const auto off = engine.note_off(0U, 60U);
        const kestrel::VoiceId rid = *off.release_trigger_voice_id;
        engine.advance(4U);
        require(!engine.voice_snapshot_by_id(rid).has_value(),
                "zero Release after Attack must transition directly to Idle");
    }

    // Both 0 -> immediate no-op (no slot/ID consumed) and missing Release zone suppressed
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.default_envelope = {0.0F, 0.0F, 1.0F, 0.0F};
        cfg.trigger_release_articulation = true;
        cfg.release_articulation_envelope = {0.0F, 0.0F};
        auto engine = *kestrel::VoiceEngine::create(cfg).engine;
        const auto sel = make_test_selector();
        const auto n1 = engine.note_on(sel, 0U, 60U, 80U);
        require(n1.release_zone_status == kestrel::ZoneSelectionStatus::Matched,
                "key 60 must preselect Release zone");
        const auto off1 = engine.note_off(0U, 60U);
        require(!off1.release_trigger_voice_id.has_value() && engine.active_voice_count() == 0U,
                "zero-duration one-shot must not consume a slot or ID");

        const auto n67 = engine.note_on(sel, 0U, 67U, 80U);
        require(n67.status == kestrel::VoiceEventStatus::Ok &&
                    n67.release_zone_status == kestrel::ZoneSelectionStatus::NoMatch,
                "missing Release zone on key 67 must suppress only Release voice");
    }
}

void test_articulation_policy_and_pedal_up_multi_release() {
    kestrel::VoiceEngineConfig cfg;
    cfg.sample_rate = 1000.0;
    cfg.max_voices = 3U;
    cfg.default_envelope = {0.0F, 0.0F, 1.0F, 10.0F};
    cfg.use_damper_when_sustain_down = true;
    cfg.trigger_release_articulation = true;
    cfg.release_articulation_envelope = {2.0F, 10.0F};

    auto engine = *kestrel::VoiceEngine::create(cfg).engine;
    const auto sel = make_test_selector();
    const ScopedNoAllocations guard;

    // Rejected articulation overrides
    require(engine.note_on(sel, 0U, 60U, 80U, kestrel::ArticulationType::Release).status ==
                kestrel::VoiceEventStatus::InvalidInput,
            "Release override must be rejected");
    require(engine.note_on(sel, 0U, 60U, 80U, kestrel::ArticulationType::RoundRobin).status ==
                kestrel::VoiceEventStatus::InvalidInput,
            "RoundRobin override must be rejected");
    require(engine.note_on(sel, 0U, 60U, 80U, static_cast<kestrel::ArticulationType>(99U)).status ==
                kestrel::VoiceEventStatus::InvalidInput,
            "invalid enum override must be rejected");
    require(engine.active_voice_count() == 0U, "rejected overrides must not mutate state");

    // Note 1 before pedal down -> Normal; Notes 2 & 3 while pedal down -> Damper
    const auto v1 = engine.note_on(sel, 0U, 60U, 50U);
    (void)engine.set_sustain(0U, 127U);
    const auto v2 = engine.note_on(sel, 0U, 61U, 70U);
    const auto v3 = engine.note_on(sel, 1U, 62U, 90U); // ch 1 pedal is UP -> Normal
    require(engine.voice_snapshot_by_id(v1.voice_id)->zone.articulation ==
                kestrel::ArticulationType::Normal,
            "pre-pedal note must remain Normal");
    require(engine.voice_snapshot_by_id(v2.voice_id)->zone.articulation ==
                kestrel::ArticulationType::Damper,
            "new note while pedal down on ch 0 must select Damper");
    require(engine.voice_snapshot_by_id(v3.voice_id)->zone.articulation ==
                kestrel::ArticulationType::Normal,
            "ch 1 note must stay Normal");

    // Defer both ch 0 notes, then pedal-up on a full 3-voice pool:
    // Pass 1 copies both PendingReleases before Pass 2 spawns/steals.
    (void)engine.note_off(0U, 60U);
    (void)engine.note_off(0U, 61U);
    const auto up = engine.set_sustain(0U, 0U);
    require(up.released_count == 2U && up.release_trigger_spawned_count == 2U &&
                engine.active_voice_count() == 3U,
            "full-pool two-pass pedal-up must release both deferred voices and spawn 2 Release voices");
}

void test_pedal_up_multi_release_without_steal() {
    kestrel::VoiceEngineConfig cfg;
    cfg.sample_rate = 1000.0;
    cfg.max_voices = 8U;
    cfg.default_envelope = {0.0F, 0.0F, 1.0F, 10.0F};
    cfg.trigger_release_articulation = true;
    cfg.release_articulation_envelope = {2.0F, 10.0F};

    auto engine = *kestrel::VoiceEngine::create(cfg).engine;
    const auto sel = make_test_selector();
    const ScopedNoAllocations guard;

    (void)engine.set_sustain(0U, 127U);
    (void)engine.note_on(sel, 0U, 60U, 41U);
    (void)engine.note_on(sel, 0U, 61U, 82U);
    const auto ch1 = engine.note_on(sel, 1U, 62U, 100U);

    (void)engine.note_off(0U, 60U);
    (void)engine.note_off(0U, 61U);
    const auto up = engine.set_sustain(0U, 0U);
    require(up.released_count == 2U && up.release_trigger_spawned_count == 2U,
            "must spawn 2 Release voices on pedal-up");
    require(engine.voice_snapshot_by_id(ch1.voice_id)->stage == kestrel::EnvelopeStage::Sustain,
            "ch 1 voice must remain untouched in Sustain");

    std::array<kestrel::VoiceSnapshot, 8> snaps{};
    const std::size_t copied = engine.copy_active_snapshots(snaps);
    require(copied == 5U, "expected 2 releasing + 1 ch1 sustain + 2 one-shot Release = 5 active");

    bool saw_60_rel = false;
    bool saw_61_rel = false;
    for (std::size_t i = 0U; i < copied; ++i) {
        if (snaps[i].is_one_shot) {
            if (snaps[i].midi_key == 60U && snaps[i].note_on_velocity == 41U &&
                snaps[i].channel == 0U) {
                saw_60_rel = true;
            }
            if (snaps[i].midi_key == 61U && snaps[i].note_on_velocity == 82U &&
                snaps[i].channel == 0U) {
                saw_61_rel = true;
            }
        }
    }
    require(saw_60_rel && saw_61_rel, "spawned Release voices must preserve source metadata");
}

void test_steal_priority_all_notes_off_panic_and_snapshot_truncation() {
    kestrel::VoiceEngineConfig cfg;
    cfg.sample_rate = 1000.0;
    cfg.max_voices = 3U;
    cfg.default_envelope = {0.0F, 0.0F, 1.0F, 10.0F};

    auto engine = *kestrel::VoiceEngine::create(cfg).engine;
    const auto sel = make_test_selector();
    const ScopedNoAllocations guard;

    const auto v1 = engine.note_on(sel, 0U, 60U, 80U).voice_id; // Tier 2 (held)
    (void)engine.set_sustain(0U, 127U);
    const auto v2 = engine.note_on(sel, 0U, 61U, 80U).voice_id;
    (void)engine.note_off(0U, 61U); // Tier 1 (sustain_deferred)
    const auto v3 = engine.note_on(sel, 1U, 62U, 80U).voice_id;
    (void)engine.note_off(1U, 62U); // Tier 0 (Release)

    // Pool full: must steal Tier 0 (v3) first
    const auto v4 = engine.note_on(sel, 1U, 63U, 80U);
    require(v4.stolen.has_value() && v4.stolen->stolen_voice_id == v3,
            "Tier 0 (Release) must be stolen first");

    // Pool full: next must steal Tier 1 (v2, sustain_deferred) over Tier 2 (v1, held)
    const auto v5 = engine.note_on(sel, 1U, 64U, 80U);
    require(v5.stolen.has_value() && v5.stolen->stolen_voice_id == v2,
            "Tier 1 (sustain_deferred) must be stolen before Tier 2 (held)");
    require(engine.voice_snapshot_by_id(v1).has_value(), "Tier 2 held voice v1 must survive");

    // Failed note_on (NoZoneMatch) must not steal
    const auto miss = engine.note_on(sel, 0U, 20U, 80U);
    require(miss.status == kestrel::VoiceEventStatus::NoZoneMatch && !miss.stolen.has_value(),
            "failed note_on must not steal");

    // copy_active_snapshots truncation
    std::array<kestrel::VoiceSnapshot, 2> small{};
    const std::size_t copied = engine.copy_active_snapshots(small);
    require(copied == 2U && small[0].slot_index < small[1].slot_index,
            "copy_active_snapshots must respect span size and ascending order");

    // channel_all_notes_off on ch 0 affects v1 only
    const auto ch0_off = engine.channel_all_notes_off(0U);
    require(ch0_off.status == kestrel::VoiceEventStatus::Ok && ch0_off.affected_count == 1U,
            "channel_all_notes_off(0) must affect 1 voice");
    require(!engine.is_sustain_down(0U), "channel_all_notes_off(0) must clear ch 0 sustain");

    // all_notes_off affects remaining 2 held ch 1 voices
    require(engine.all_notes_off() == 2U, "all_notes_off must transition remaining 2 voices");

    // panic immediately clears all slots
    require(engine.panic() == 3U && engine.active_voice_count() == 0U &&
                engine.sustain_pending_count() == 0U,
            "panic must immediately clear all active and sustain-pending voices");
    require(g_allocation_count.load() == 0U, "steal/all_notes_off/panic must not allocate");
}

void test_uint64_max_identity_exhaustion() {
    kestrel::VoiceEngineConfig cfg;
    cfg.sample_rate = 1000.0;
    cfg.max_voices = 4U;
    cfg.default_envelope = {0.0F, 0.0F, 1.0F, 10.0F};
    cfg.trigger_release_articulation = true;
    cfg.release_articulation_envelope = {2.0F, 10.0F};

    auto engine = *kestrel::VoiceEngine::create(cfg).engine;
    const auto sel = make_test_selector();
    kestrel::test::VoiceEngineTestAccess::set_next_voice_id(
        engine, std::numeric_limits<std::uint64_t>::max() - 1U);

    const ScopedNoAllocations guard;

    const auto r1 = engine.note_on(sel, 0U, 60U, 80U);
    require(r1.status == kestrel::VoiceEventStatus::Ok &&
                r1.voice_id == std::numeric_limits<std::uint64_t>::max() - 1U,
            "must issue UINT64_MAX - 1");

    const auto r2 = engine.note_on(sel, 0U, 61U, 80U);
    require(r2.status == kestrel::VoiceEventStatus::Ok &&
                r2.voice_id == std::numeric_limits<std::uint64_t>::max(),
            "must issue UINT64_MAX");

    // Next note_on must fail with VoiceIdExhausted without stealing
    const auto r3 = engine.note_on(sel, 0U, 62U, 80U);
    require(r3.status == kestrel::VoiceEventStatus::VoiceIdExhausted && !r3.stolen.has_value(),
            "subsequent note_on must fail with VoiceIdExhausted");

    // Auxiliary Release trigger must flag exhaustion while main voice still releases
    const auto off = engine.note_off(0U, 60U);
    require(off.status == kestrel::VoiceEventStatus::Ok &&
                off.released_voice_id == r1.voice_id &&
                off.release_trigger_id_exhausted &&
                !off.release_trigger_voice_id.has_value(),
            "exhausted auxiliary Release must set release_trigger_id_exhausted");

    // panic() must not reset exhaustion
    (void)engine.panic();
    const auto r4 = engine.note_on(sel, 0U, 60U, 80U);
    require(r4.status == kestrel::VoiceEventStatus::VoiceIdExhausted,
            "panic must not reset VoiceId exhaustion");
    require(g_allocation_count.load() == 0U, "exhaustion test must not allocate");
}

void test_slot_voice_id_and_advance_slot_envelope() {
    const auto sel = make_test_selector();

    // 1, 6, 7. slot_voice_id(), empty span, invalid/inactive zero-fill, zero allocations
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.max_voices = 2U;
        cfg.default_envelope = {4.0F, 4.0F, 0.5F, 4.0F};
        auto engine = *kestrel::VoiceEngine::create(cfg).engine;

        const ScopedNoAllocations guard;
        require(engine.slot_voice_id(0U) == 0U && engine.slot_voice_id(1U) == 0U,
                "inactive slots must return VoiceId 0");
        require(engine.slot_voice_id(2U) == 0U && engine.slot_voice_id(999U) == 0U,
                "out-of-range slots must return VoiceId 0");

        std::array<float, 4> buf{1.0F, 2.0F, 3.0F, 4.0F};
        require(!engine.advance_slot_envelope(0U, buf),
                "inactive slot must return false");
        for (const float v : buf) {
            require(v == 0.0F, "inactive slot must zero-fill output span");
        }
        buf = {1.0F, 2.0F, 3.0F, 4.0F};
        require(!engine.advance_slot_envelope(5U, buf),
                "out-of-range slot must return false");
        for (const float v : buf) {
            require(v == 0.0F, "out-of-range slot must zero-fill output span");
        }
        std::span<float> empty_span{};
        require(!engine.advance_slot_envelope(0U, empty_span),
                "inactive slot with empty span must return false");

        const auto on0 = engine.note_on(sel, 0U, 60U, 100U);
        require(on0.status == kestrel::VoiceEventStatus::Ok, "note_on slot 0");
        require(engine.slot_voice_id(on0.slot_index) == on0.voice_id,
                "active slot must return its VoiceId");
        require(engine.advance_slot_envelope(on0.slot_index, empty_span),
                "active slot with empty span must return true");
        require(engine.voice_snapshot_at_slot(on0.slot_index)->envelope_level == 0.0F,
                "empty span must not advance slot");
        require(g_allocation_count.load() == 0U, "slot_voice_id/empty advance must not allocate");
    }

    // 2 & 5. ADSR bit-exact sample-by-sample equivalence (Attack, Decay, Sustain, Release, Idle)
    //        and arbitrary partition equivalence vs. repeated advance(1)
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.max_voices = 2U;
        cfg.default_envelope = {5.0F, 4.0F, 0.5F, 6.0F};
        auto ref = *kestrel::VoiceEngine::create(cfg).engine;
        auto blk = *kestrel::VoiceEngine::create(cfg).engine;
        auto part = *kestrel::VoiceEngine::create(cfg).engine;

        const auto r0 = ref.note_on(sel, 0U, 60U, 100U);
        const auto b0 = blk.note_on(sel, 0U, 60U, 100U);
        const auto p0 = part.note_on(sel, 0U, 60U, 100U);

        std::array<float, 12> expected_hold{};
        std::array<float, 12> actual_hold{};
        std::array<float, 12> part_hold{};
        for (std::size_t i = 0U; i < expected_hold.size(); ++i) {
            ref.advance(1U);
            const auto snap = ref.voice_snapshot_at_slot(r0.slot_index);
            expected_hold[i] = snap.has_value() ? snap->envelope_level : 0.0F;
        }
        {
            const ScopedNoAllocations guard;
            require(blk.advance_slot_envelope(b0.slot_index, actual_hold), "ADSR hold advance");
            // Partitioned: 3 + 1 + 5 + 3 = 12
            require(part.advance_slot_envelope(p0.slot_index, std::span<float>(part_hold).subspan(0U, 3U)), "p1");
            require(part.advance_slot_envelope(p0.slot_index, std::span<float>(part_hold).subspan(3U, 1U)), "p2");
            require(part.advance_slot_envelope(p0.slot_index, std::span<float>(part_hold).subspan(4U, 5U)), "p3");
            require(part.advance_slot_envelope(p0.slot_index, std::span<float>(part_hold).subspan(9U, 3U)), "p4");
            require(g_allocation_count.load() == 0U, "ADSR advance_slot_envelope must not allocate");
        }
        for (std::size_t i = 0U; i < expected_hold.size(); ++i) {
            require(actual_hold[i] == expected_hold[i], "ADSR hold exact mismatch");
            require(part_hold[i] == expected_hold[i], "ADSR partitioned hold exact mismatch");
        }

        // Release through Idle (10 samples > 6-sample release to verify trailing 0.0F fill)
        (void)ref.note_off(0U, 60U);
        (void)blk.note_off(0U, 60U);
        (void)part.note_off(0U, 60U);
        std::array<float, 10> expected_rel{};
        std::array<float, 10> actual_rel{};
        std::array<float, 10> part_rel{};
        for (std::size_t i = 0U; i < expected_rel.size(); ++i) {
            ref.advance(1U);
            const auto snap = ref.voice_snapshot_at_slot(r0.slot_index);
            expected_rel[i] = snap.has_value() ? snap->envelope_level : 0.0F;
        }
        {
            const ScopedNoAllocations guard;
            require(blk.advance_slot_envelope(b0.slot_index, actual_rel), "ADSR release advance");
            require(part.advance_slot_envelope(p0.slot_index, std::span<float>(part_rel).subspan(0U, 4U)), "pr1");
            require(part.advance_slot_envelope(p0.slot_index, std::span<float>(part_rel).subspan(4U, 2U)), "pr2");
            require(part.slot_voice_id(p0.slot_index) == 0U, "slot must be inactive after release finishes");
            require(!part.advance_slot_envelope(p0.slot_index, std::span<float>(part_rel).subspan(6U, 4U)),
                    "subsequent advance after Idle must return false and zero-fill");
            require(g_allocation_count.load() == 0U, "ADSR release advance must not allocate");
        }
        for (std::size_t i = 0U; i < expected_rel.size(); ++i) {
            require(actual_rel[i] == expected_rel[i], "ADSR release exact mismatch");
            require(part_rel[i] == expected_rel[i], "ADSR partitioned release exact mismatch");
        }
        require(actual_rel[9] == 0.0F && blk.slot_voice_id(b0.slot_index) == 0U,
                "trailing elements after Idle must be 0.0F and slot inactive");
    }

    // 3. One-shot Attack -> Release -> Idle bit-exact sample-by-sample equivalence
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.max_voices = 4U;
        cfg.default_envelope = {0.0F, 0.0F, 1.0F, 5.0F};
        cfg.trigger_release_articulation = true;
        cfg.release_articulation_envelope = {3.0F, 5.0F};
        auto ref = *kestrel::VoiceEngine::create(cfg).engine;
        auto blk = *kestrel::VoiceEngine::create(cfg).engine;

        (void)ref.note_on(sel, 0U, 60U, 90U);
        (void)blk.note_on(sel, 0U, 60U, 90U);
        const auto roff = ref.note_off(0U, 60U);
        const auto boff = blk.note_off(0U, 60U);
        require(roff.release_trigger_voice_id.has_value() && boff.release_trigger_voice_id.has_value(),
                "expected auxiliary release voice");
        const auto rsnap = ref.voice_snapshot_by_id(*roff.release_trigger_voice_id);
        const auto bsnap = blk.voice_snapshot_by_id(*boff.release_trigger_voice_id);
        require(rsnap.has_value() && bsnap.has_value() && rsnap->is_one_shot && bsnap->is_one_shot,
                "expected one-shot release voice");

        std::array<float, 12> expected{};
        std::array<float, 12> actual{};
        for (std::size_t i = 0U; i < expected.size(); ++i) {
            ref.advance(1U);
            const auto s = ref.voice_snapshot_at_slot(rsnap->slot_index);
            expected[i] = s.has_value() ? s->envelope_level : 0.0F;
        }
        {
            const ScopedNoAllocations guard;
            require(blk.advance_slot_envelope(bsnap->slot_index, actual), "one-shot advance");
            require(g_allocation_count.load() == 0U, "one-shot advance must not allocate");
        }
        for (std::size_t i = 0U; i < expected.size(); ++i) {
            require(actual[i] == expected[i], "one-shot exact mismatch");
        }
        require(actual[11] == 0.0F && blk.slot_voice_id(bsnap->slot_index) == 0U,
                "one-shot must reach Idle and zero-fill");
    }

    // 4. Zero-duration Attack, Decay, and Release behavior
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.max_voices = 2U;
        cfg.default_envelope = {0.0F, 0.0F, 0.7F, 0.0F};
        auto engine = *kestrel::VoiceEngine::create(cfg).engine;
        const auto on = engine.note_on(sel, 0U, 60U, 100U);
        std::array<float, 3> sustain{};
        require(engine.advance_slot_envelope(on.slot_index, sustain), "zero A/D advance");
        for (const float v : sustain) {
            require(v == 0.7F, "zero A/D must sit at sustain level");
        }
        (void)engine.note_off(0U, 60U);
        // Zero-duration release transitions to Idle immediately on note_off
        std::array<float, 2> after_off{1.0F, 1.0F};
        require(!engine.advance_slot_envelope(on.slot_index, after_off),
                "zero-duration release slot must be Idle after note_off");
        require(after_off[0] == 0.0F && after_off[1] == 0.0F,
                "zero-duration release must zero-fill");
    }

    // 8 & 9. Advancing one slot does not advance others; identity updates on voice steal/reuse
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.sample_rate = 1000.0;
        cfg.max_voices = 2U;
        cfg.default_envelope = {10.0F, 0.0F, 1.0F, 10.0F};
        auto engine = *kestrel::VoiceEngine::create(cfg).engine;

        const auto v0 = engine.note_on(sel, 0U, 60U, 100U);
        const auto v1 = engine.note_on(sel, 0U, 62U, 100U);
        std::array<float, 5> step{};
        require(engine.advance_slot_envelope(v0.slot_index, step), "advance slot 0");
        require(engine.voice_snapshot_at_slot(v0.slot_index)->envelope_level > 0.0F,
                "slot 0 must have advanced");
        require(engine.voice_snapshot_at_slot(v1.slot_index)->envelope_level == 0.0F,
                "slot 1 must NOT have advanced when advancing slot 0");

        // Trigger voice stealing (max_voices == 2)
        const auto v2 = engine.note_on(sel, 0U, 64U, 100U);
        require(v2.stolen.has_value(), "expected voice steal");
        const std::size_t reused_slot = v2.slot_index;
        require(engine.slot_voice_id(reused_slot) == v2.voice_id &&
                    engine.slot_voice_id(reused_slot) != v2.stolen->stolen_voice_id,
                "slot_voice_id must reflect new VoiceId after steal/reuse");
    }
}

void test_bounded_zone_selector_note_on_integration() {
    kestrel::InstrumentManifest manifest;
    manifest.groups.push_back(kestrel::GroupDefinition{"g_norm", "Normal", kestrel::ArticulationType::Normal, -2.0F, 0.1F, "bus_1"});
    manifest.groups.push_back(kestrel::GroupDefinition{"g_rel", "Release", kestrel::ArticulationType::Release, -4.0F, -0.1F, "bus_1"});

    kestrel::ZoneDefinition z0;
    z0.id = "z0"; z0.group_id = "g_norm"; z0.key_low = 48U; z0.key_high = 72U; z0.root_key = 60U;
    z0.velocity_low = 1U; z0.velocity_high = 127U; z0.gain_db = -1.5F; z0.tuning_cents = 5.0F;
    kestrel::ZoneDefinition z_rel;
    z_rel.id = "z_rel"; z_rel.group_id = "g_rel"; z_rel.key_low = 48U; z_rel.key_high = 72U; z_rel.root_key = 60U;
    z_rel.velocity_low = 1U; z_rel.velocity_high = 127U;
    manifest.zones = {z0, z_rel};

    const auto heap_sel = *kestrel::ZoneSelector::create(manifest).selector;
    const auto bnd_sel = *kestrel::ZoneSelector::create_bounded(manifest).selector;

    kestrel::VoiceEngineConfig cfg;
    cfg.sample_rate = 1000.0;
    cfg.max_voices = 2U;
    cfg.default_envelope = {5.0F, 0.0F, 1.0F, 5.0F};
    cfg.trigger_release_articulation = true;
    cfg.release_articulation_envelope = {2.0F, 4.0F};

    auto heap_engine = *kestrel::VoiceEngine::create(cfg).engine;
    auto bnd_engine = *kestrel::VoiceEngine::create(cfg).engine;

    const ScopedNoAllocations guard;

    const auto hr = heap_engine.note_on(heap_sel, 0U, 64U, 100U);
    const auto br = bnd_engine.note_on(bnd_sel, 0U, 64U, 100U);
    require(hr.status == kestrel::VoiceEventStatus::Ok && br.status == kestrel::VoiceEventStatus::Ok,
            "both note_on overloads must succeed");
    const auto hsnap = heap_engine.voice_snapshot_by_id(hr.voice_id);
    const auto bsnap = bnd_engine.voice_snapshot_by_id(br.voice_id);
    require(hsnap.has_value() && bsnap.has_value(), "snapshots must exist");
    require(hsnap->zone.zone_index == bsnap->zone.zone_index &&
                hsnap->zone.group_index == bsnap->zone.group_index &&
                hsnap->zone.semitone_offset == bsnap->zone.semitone_offset &&
                hsnap->zone.zone_gain_db == bsnap->zone.zone_gain_db &&
                hsnap->zone.group_gain_db == bsnap->zone.group_gain_db &&
                hsnap->zone.tuning_cents == bsnap->zone.tuning_cents &&
                hsnap->has_release_zone == bsnap->has_release_zone,
            "bounded and heap note_on zone snapshots must match identically");

    // NoMatch
    const auto no_match = bnd_engine.note_on(bnd_sel, 0U, 20U, 100U);
    require(no_match.status == kestrel::VoiceEventStatus::NoZoneMatch,
            "bounded note_on outside key range must return NoZoneMatch");

    // Voice steal
    (void)bnd_engine.note_on(bnd_sel, 0U, 65U, 100U);
    const auto steal = bnd_engine.note_on(bnd_sel, 0U, 66U, 100U);
    require(steal.status == kestrel::VoiceEventStatus::Ok && steal.stolen.has_value() &&
                steal.stolen->stolen_voice_id == br.voice_id,
            "bounded note_on must steal oldest active voice cleanly");

    // Direct BoundedZoneSelector::select() also allocates zero bytes
    const auto direct = bnd_sel.select(60U, 100U, kestrel::ArticulationType::Normal);
    require(direct.status == kestrel::ZoneSelectionStatus::Matched, "direct bounded select");
    require(g_allocation_count.load() == 0U,
            "bounded select() and note_on(BoundedZoneSelector) must perform zero allocations");
}

void test_pitch_bend_and_cc120_cc123() {
    const auto sel = make_test_selector(true, true);
    kestrel::VoiceEngineConfig cfg;
    cfg.max_voices = 8U;
    cfg.default_envelope = {1.0F, 10.0F, 1.0F, 20.0F};
    cfg.trigger_release_articulation = true;
    cfg.release_articulation_envelope = {0.0F, 15.0F};
    auto eng_res = kestrel::VoiceEngine::create(cfg);
    require(eng_res.ok(), "VoiceEngine::create must succeed");
    auto& engine = *eng_res.engine;

    ScopedNoAllocations guard;

    // 1. Default pitch_ratio is 1.0 on all channels; invalid channel/ratio rejected.
    for (std::uint8_t ch = 0U; ch < 16U; ++ch) {
        require(engine.channel_pitch_ratio(ch) == 1.0, "Default channel pitch ratio must be 1.0");
    }
    require(engine.set_pitch_bend(16U, 1.0) == kestrel::VoiceEventStatus::InvalidInput,
            "Channel >= 16 must be rejected");
    require(engine.set_pitch_bend(0U, 0.0) == kestrel::VoiceEventStatus::InvalidInput,
            "Non-positive pitch ratio must be rejected");
    require(engine.set_pitch_bend(0U, -1.0) == kestrel::VoiceEventStatus::InvalidInput,
            "Negative pitch ratio must be rejected");
    require(engine.set_pitch_bend(0U, std::numeric_limits<double>::quiet_NaN()) ==
                kestrel::VoiceEventStatus::InvalidInput,
            "NaN pitch ratio must be rejected");

    // 2. Per-channel pitch bend isolation & VoiceSnapshot::pitch_ratio inheritance.
    require(engine.set_pitch_bend(0U, 1.125) == kestrel::VoiceEventStatus::Ok,
            "Valid set_pitch_bend on ch 0 must succeed");
    require(engine.channel_pitch_ratio(0U) == 1.125, "Ch 0 pitch ratio mismatch");
    require(engine.channel_pitch_ratio(1U) == 1.0, "Ch 1 pitch ratio must remain 1.0");

    const auto n0 = engine.note_on(sel, 0U, 60U, 100U);
    const auto n1 = engine.note_on(sel, 1U, 62U, 100U);
    require(n0.status == kestrel::VoiceEventStatus::Ok && n1.status == kestrel::VoiceEventStatus::Ok,
            "NoteOn on ch 0 and ch 1 must succeed");
    const auto snap0 = engine.voice_snapshot_by_id(n0.voice_id);
    const auto snap1 = engine.voice_snapshot_by_id(n1.voice_id);
    require(snap0.has_value() && snap0->pitch_ratio == 1.125,
            "VoiceSnapshot on ch 0 must inherit 1.125");
    require(snap1.has_value() && snap1->pitch_ratio == 1.0,
            "VoiceSnapshot on ch 1 must remain 1.0");

    // 3. CC120 All Sound Off on ch 0: immediate stop, clears sustain/deferred,
    //    NO release articulation, leaves ch 1 and pitch bend untouched.
    (void)engine.set_sustain(0U, 127U);
    (void)engine.note_off(0U, 60U); // Deferred by sustain
    const auto cc120 = engine.channel_all_sound_off(0U);
    require(cc120.status == kestrel::VoiceEventStatus::Ok && cc120.affected_count == 1U,
            "CC120 must terminate ch 0 voice");
    require(!engine.is_sustain_down(0U), "CC120 must clear ch 0 sustain");
    require(!engine.voice_snapshot_by_id(n0.voice_id).has_value(),
            "CC120 must immediately deactivate ch 0 voice");
    require(engine.active_voice_count() == 1U,
            "CC120 must NOT spawn release articulation and must NOT stop ch 1");
    require(engine.voice_snapshot_by_id(n1.voice_id).has_value(),
            "Ch 1 voice must remain active after CC120 on ch 0");
    require(engine.channel_pitch_ratio(0U) == 1.125 && engine.channel_pitch_ratio(1U) == 1.0,
            "CC120 must not reset pitch bend state");

    // 4. CC123 All Notes Off on ch 1 with sustain down: defers release until pedal-up,
    //    then spawns release articulation on pedal-up.
    (void)engine.set_sustain(1U, 127U);
    const auto cc123_sus = engine.channel_cc123_all_notes_off(1U);
    require(cc123_sus.status == kestrel::VoiceEventStatus::Ok && cc123_sus.affected_count == 1U,
            "CC123 must mark ch 1 voice");
    const auto snap1_def = engine.voice_snapshot_by_id(n1.voice_id);
    require(snap1_def.has_value() && snap1_def->sustain_deferred &&
                snap1_def->stage != kestrel::EnvelopeStage::Release,
            "CC123 under CC64 sustain must defer release");
    require(cc123_sus.release_trigger_spawned_count == 0U,
            "CC123 under sustain must not spawn release articulation yet");

    const auto ped_up = engine.set_sustain(1U, 0U);
    require(ped_up.released_count == 1U && ped_up.release_trigger_spawned_count == 1U,
            "Pedal-up after CC123 must release deferred voice and spawn release articulation");
    const auto snap1_rel = engine.voice_snapshot_by_id(n1.voice_id);
    require(snap1_rel.has_value() && snap1_rel->stage == kestrel::EnvelopeStage::Release,
            "Deferred ch 1 voice must enter Release on pedal-up");

    // 5. CC123 without sustain: immediate normal release + release articulation on ch 0,
    //    leaving ch 1 untouched.
    const auto n0b = engine.note_on(sel, 0U, 64U, 100U);
    require(n0b.status == kestrel::VoiceEventStatus::Ok, "NoteOn ch 0");
    const auto cc123_nosus = engine.channel_cc123_all_notes_off(0U);
    require(cc123_nosus.status == kestrel::VoiceEventStatus::Ok &&
                cc123_nosus.affected_count == 1U &&
                cc123_nosus.release_trigger_spawned_count == 1U,
            "CC123 without sustain must enter Release and spawn release articulation");

    require(g_allocation_count.load() == 0U,
            "Pitch Bend, CC120, and CC123 in VoiceEngine must perform zero allocations");
}

void test_cc123_idempotency_and_constrained_pool() {
    const auto sel = make_test_selector(true, true);

    // Part A: Repeated CC123 with CC64 sustain down, pedal-up once, repeated CC123 in Release.
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.max_voices = 8U;
        cfg.default_envelope = {1.0F, 10.0F, 1.0F, 20.0F};
        cfg.trigger_release_articulation = true;
        cfg.release_articulation_envelope = {0.0F, 15.0F};
        auto eng_res = kestrel::VoiceEngine::create(cfg);
        require(eng_res.ok(), "VoiceEngine::create must succeed");
        auto& engine = *eng_res.engine;

        ScopedNoAllocations guard;

        const auto n0 = engine.note_on(sel, 0U, 60U, 100U);
        const auto n1 = engine.note_on(sel, 0U, 62U, 100U);
        const auto n_other = engine.note_on(sel, 1U, 64U, 100U);
        require(n0.status == kestrel::VoiceEventStatus::Ok &&
                    n1.status == kestrel::VoiceEventStatus::Ok &&
                    n_other.status == kestrel::VoiceEventStatus::Ok,
                "Initial NoteOns must succeed");

        (void)engine.set_sustain(0U, 127U);

        // 1. CC64 down followed by CC123.
        const auto r1 = engine.channel_cc123_all_notes_off(0U);
        require(r1.status == kestrel::VoiceEventStatus::Ok && r1.affected_count == 2U &&
                    r1.release_trigger_spawned_count == 0U,
                "First CC123 under sustain must defer 2 ch0 voices with 0 release spawns");

        // 2. Repeated CC123 while CC64 remains down.
        const auto r2 = engine.channel_cc123_all_notes_off(0U);
        require(r2.status == kestrel::VoiceEventStatus::Ok &&
                    r2.release_trigger_spawned_count == 0U,
                "Repeated CC123 under sustain must spawn 0 release articulations");
        require(engine.active_voice_count() == 3U,
                "Repeated CC123 under sustain must not allocate duplicate voices");

        // 3. CC64 pedal-up releases deferred voices exactly once (2 release articulations).
        const auto ped = engine.set_sustain(0U, 0U);
        require(ped.released_count == 2U && ped.release_trigger_spawned_count == 2U,
                "Pedal-up must release the 2 deferred voices once and spawn 2 release voices");
        require(engine.active_voice_count() == 5U,
                "2 releasing ch0 + 2 one-shot release + 1 ch1 = 5 active voices");

        // 4. Repeated CC123 after voices already entered Release must do nothing.
        const auto r3 = engine.channel_cc123_all_notes_off(0U);
        require(r3.status == kestrel::VoiceEventStatus::Ok &&
                    r3.affected_count == 0U &&
                    r3.release_trigger_spawned_count == 0U,
                "Repeated CC123 on already-releasing voices must not re-release or re-spawn");
        require(engine.voice_snapshot_by_id(n_other.voice_id).has_value() &&
                    !engine.voice_snapshot_by_id(n_other.voice_id)->sustain_deferred &&
                    engine.voice_snapshot_by_id(n_other.voice_id)->stage !=
                        kestrel::EnvelopeStage::Release,
                "Channel 1 voice must remain completely unaffected");
        require(g_allocation_count.load() == 0U, "Part A must perform zero allocations");
    }

    // Part B: Constrained voice pool (max_voices = 2) where release spawning steals slots.
    {
        kestrel::VoiceEngineConfig cfg;
        cfg.max_voices = 2U;
        cfg.default_envelope = {1.0F, 10.0F, 1.0F, 20.0F};
        cfg.trigger_release_articulation = true;
        cfg.release_articulation_envelope = {0.0F, 15.0F};
        auto eng_res = kestrel::VoiceEngine::create(cfg);
        require(eng_res.ok(), "Constrained VoiceEngine::create must succeed");
        auto& engine = *eng_res.engine;

        ScopedNoAllocations guard;
        const auto v0 = engine.note_on(sel, 0U, 60U, 100U);
        const auto v1 = engine.note_on(sel, 0U, 62U, 100U);
        require(v0.status == kestrel::VoiceEventStatus::Ok &&
                    v1.status == kestrel::VoiceEventStatus::Ok,
                "Fill 2-voice pool");

        const auto cc123 = engine.channel_cc123_all_notes_off(0U);
        require(cc123.status == kestrel::VoiceEventStatus::Ok &&
                    cc123.affected_count == 2U &&
                    cc123.release_trigger_spawned_count == 2U &&
                    cc123.release_trigger_stolen_count == 2U,
                "CC123 in 2-voice pool must release 2 voices and steal 2 slots for release voices");
        require(engine.active_voice_count() == 2U,
                "Pool must remain bounded at max_voices=2");
        require(g_allocation_count.load() == 0U, "Part B must perform zero allocations");
    }
}

} // namespace

int main() {
    try {
        test_config_validation();
        test_note_on_fifo_note_off_and_snapshot_lifetime();
        test_channel_isolation_and_cc64_sustain();
        test_adsr_boundaries_zero_rounding_and_block_determinism();
        test_one_shot_release_envelope_and_lifecycle();
        test_articulation_policy_and_pedal_up_multi_release();
        test_pedal_up_multi_release_without_steal();
        test_steal_priority_all_notes_off_panic_and_snapshot_truncation();
        test_uint64_max_identity_exhaustion();
        test_slot_voice_id_and_advance_slot_envelope();
        test_bounded_zone_selector_note_on_integration();
        test_pitch_bend_and_cc120_cc123();
        test_cc123_idempotency_and_constrained_pool();
        std::cout << "All VoiceEngine tests passed (0 real-time allocations).\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TEST FAILURE: " << error.what() << '\n';
        return 1;
    }
}

#include "kestrel/sample_cursor.hpp"

#include "kestrel/instrument_manifest.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/sample_bank.hpp"
static kestrel::GlobalAudioMemoryBudget& kse_test_budget() { static kestrel::GlobalAudioMemoryBudget b; return b; }
#include "kestrel/voice_engine.hpp"
#include "kestrel/zone_selector.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <new>
#include <numbers>
#include <span>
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

namespace {

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require_near(const double actual, const double expected, const double tol, const char* message) {
    if (!(std::fabs(actual - expected) <= tol)) {
        throw std::runtime_error(
            std::string(message) + " (actual=" + std::to_string(actual) +
            ", expected=" + std::to_string(expected) + ")");
    }
}

struct TempDir final {
    std::filesystem::path path;

    explicit TempDir(const char* name) {
        path = std::filesystem::temp_directory_path() / name;
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void append_u16_le(std::vector<std::uint8_t>& out, const std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void append_u32_le(std::vector<std::uint8_t>& out, const std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

void append_f32_le(std::vector<std::uint8_t>& out, const float v) {
    append_u32_le(out, std::bit_cast<std::uint32_t>(v));
}

void write_float32_wav(
    const std::filesystem::path& file_path,
    const std::uint32_t sample_rate,
    const std::uint16_t channels,
    const std::vector<float>& interleaved_samples) {
    const std::uint32_t frame_count =
        static_cast<std::uint32_t>(interleaved_samples.size() / channels);
    const std::uint32_t data_bytes =
        static_cast<std::uint32_t>(interleaved_samples.size() * 4U);
    const std::uint32_t block_align = static_cast<std::uint32_t>(channels) * 4U;
    const std::uint32_t byte_rate = sample_rate * block_align;
    const std::uint32_t riff_size = 48U + data_bytes;

    std::vector<std::uint8_t> bytes;
    bytes.reserve(56U + data_bytes);
    bytes.insert(bytes.end(), {'R', 'I', 'F', 'F'});
    append_u32_le(bytes, riff_size);
    bytes.insert(bytes.end(), {'W', 'A', 'V', 'E'});
    bytes.insert(bytes.end(), {'f', 'm', 't', ' '});
    append_u32_le(bytes, 16U);
    append_u16_le(bytes, 0x0003U);
    append_u16_le(bytes, channels);
    append_u32_le(bytes, sample_rate);
    append_u32_le(bytes, byte_rate);
    append_u16_le(bytes, static_cast<std::uint16_t>(block_align));
    append_u16_le(bytes, 32U);
    bytes.insert(bytes.end(), {'f', 'a', 'c', 't'});
    append_u32_le(bytes, 4U);
    append_u32_le(bytes, frame_count);
    bytes.insert(bytes.end(), {'d', 'a', 't', 'a'});
    append_u32_le(bytes, data_bytes);
    for (const float s : interleaved_samples) {
        append_f32_le(bytes, s);
    }

    std::ofstream ofs(file_path, std::ios::binary | std::ios::trunc);
    require(ofs.good(), "failed to open temp WAV file for writing");
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(ofs.good(), "failed to write temp WAV file");
}

kestrel::InstrumentManifest make_manifest(
    const std::string& id,
    std::vector<kestrel::GroupDefinition> groups,
    std::vector<kestrel::ZoneDefinition> zones) {
    kestrel::InstrumentManifest manifest;
    manifest.schema_version = 1U;
    manifest.instrument.id = id;
    manifest.groups = std::move(groups);
    manifest.zones = std::move(zones);
    return manifest;
}

kestrel::GroupDefinition make_group(
    const std::string& id,
    const float gain_db = 0.0F,
    const float pan = 0.0F) {
    kestrel::GroupDefinition group;
    group.id = id;
    group.name = id;
    group.articulation = kestrel::ArticulationType::Normal;
    group.gain_db = gain_db;
    group.pan = pan;
    return group;
}

kestrel::ZoneDefinition make_zone(
    const std::string& id,
    const std::string& group_id,
    const std::string& sample_path,
    const std::uint8_t key_low,
    const std::uint8_t key_high,
    const std::uint8_t root_key) {
    kestrel::ZoneDefinition zone;
    zone.id = id;
    zone.group_id = group_id;
    zone.sample_path = sample_path;
    zone.key_low = key_low;
    zone.key_high = key_high;
    zone.root_key = root_key;
    zone.velocity_low = 1U;
    zone.velocity_high = 127U;
    return zone;
}

void test_layout_and_size() {
    if constexpr (sizeof(std::size_t) == 8U) {
        static_assert(sizeof(kestrel::SampleCursor) == 48U);
        require(sizeof(kestrel::SampleCursor) == 48U, "SampleCursor must be 48 bytes on 64-bit");
    }
    const kestrel::SampleCursor cursor{};
    require(cursor.voice_id == 0U, "default voice_id must be 0");
    require(cursor.zone_index == 0U, "default zone_index must be 0");
    require(cursor.asset_index == 0U, "default asset_index must be 0");
    require(cursor.position_frames == 0.0, "default position_frames must be 0");
    require(cursor.phase_increment == 0.0, "default phase_increment must be 0");
    require(cursor.linear_gain == 1.0F, "default linear_gain must be 1");
    require(cursor.pan == 0.0F, "default pan must be 0");
}

void test_init_and_pitch_ratios(const std::filesystem::path& root) {
    write_float32_wav(root / "sr96k.wav", 96000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F});
    write_float32_wav(root / "sr48k.wav", 48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F});

    auto z0 = make_zone("z0", "g0", "sr96k.wav", 60U, 72U, 60U);
    z0.sample_start = 1U;
    z0.tuning_cents = 50.0F;
    z0.gain_db = -6.0F;
    z0.pan = 0.8F;

    auto z1 = make_zone("z1", "g1", "sr48k.wav", 48U, 59U, 48U);

    const auto manifest = make_manifest(
        "inst-init",
        {make_group("g0", 6.0F, 0.5F), make_group("g1", 0.0F, -2.0F)},
        {z0, z1});

    const auto bank_res = kestrel::load_sample_bank(manifest, root, kse_test_budget());
    require(bank_res.ok(), "load_sample_bank failed in test_init_and_pitch_ratios");
    const auto sel_res = kestrel::ZoneSelector::create_bounded(manifest);
    require(sel_res.ok(), "create_bounded failed in test_init_and_pitch_ratios");
    auto eng_res = kestrel::VoiceEngine::create({.sample_rate = 48000.0, .max_voices = 4U});
    require(eng_res.ok(), "VoiceEngine::create failed");

    // Root key on 48kHz asset -> phase_increment = 1.0
    const auto on_root = eng_res.engine->note_on(*sel_res.selector, 0U, 48U, 100U);
    require(on_root.status == kestrel::VoiceEventStatus::Ok, "note_on root failed");
    const auto snap_root = eng_res.engine->voice_snapshot_at_slot(on_root.slot_index);
    require(snap_root.has_value(), "missing root snapshot");
    kestrel::SampleCursor c_root{};
    require(
        kestrel::initialize_sample_cursor(c_root, *snap_root, *bank_res.bank) ==
            kestrel::PlaybackErrorCode::None,
        "init root cursor failed");
    require_near(c_root.phase_increment, 1.0, 1e-12, "root phase_increment must be 1.0");
    require_near(c_root.pan, -1.0, 1e-6, "pan must clamp to -1.0");

    // +12 semitones on 48kHz asset (key 59? No, z0 is 96kHz, key 72 is +12 semitones)
    const auto on_high = eng_res.engine->note_on(*sel_res.selector, 0U, 72U, 100U);
    require(on_high.status == kestrel::VoiceEventStatus::Ok, "note_on +12 failed");
    const auto snap_high = eng_res.engine->voice_snapshot_at_slot(on_high.slot_index);
    require(snap_high.has_value(), "missing +12 snapshot");
    kestrel::SampleCursor c_high{};
    require(
        kestrel::initialize_sample_cursor(c_high, *snap_high, *bank_res.bank) ==
            kestrel::PlaybackErrorCode::None,
        "init +12 cursor failed");
    // (96000/48000) * 2^((12 + 0.5)/12) = 2 * 2 * 2^(0.5/12)
    const double expected_inc = 2.0 * std::exp2(12.5 / 12.0);
    require_near(c_high.phase_increment, expected_inc, 1e-12, "+12 +50c 96kHz phase_increment mismatch");
    require_near(c_high.position_frames, 1.0, 1e-12, "sample_start must initialize position_frames");
    require_near(c_high.linear_gain, 1.0, 1e-6, "-6dB + 6dB must equal unity linear gain");
    require_near(c_high.pan, 1.0, 1e-6, "0.8 + 0.5 pan must clamp to +1.0");

    // +12 semitones on 48kHz asset = exact 2x phase_increment
    auto z2 = make_zone("z2", "g1", "sr48k.wav", 60U, 72U, 60U);
    const auto m2 = make_manifest("inst-oct", {make_group("g1")}, {z2});
    const auto b2 = kestrel::load_sample_bank(m2, root, kse_test_budget());
    const auto s2 = kestrel::ZoneSelector::create_bounded(m2);
    auto e2 = kestrel::VoiceEngine::create({.sample_rate = 48000.0, .max_voices = 4U});
    require(b2.ok() && s2.ok() && e2.ok(), "octave fixture failed");
    const auto n_base = e2.engine->note_on(*s2.selector, 0U, 60U, 100U);
    const auto n_oct = e2.engine->note_on(*s2.selector, 0U, 72U, 100U);
    kestrel::SampleCursor c_base{}, c_oct{};
    require(
        kestrel::initialize_sample_cursor(c_base, *e2.engine->voice_snapshot_at_slot(n_base.slot_index), *b2.bank) ==
            kestrel::PlaybackErrorCode::None,
        "init octave base failed");
    require(
        kestrel::initialize_sample_cursor(c_oct, *e2.engine->voice_snapshot_at_slot(n_oct.slot_index), *b2.bank) ==
            kestrel::PlaybackErrorCode::None,
        "init octave +12 failed");
    require_near(c_oct.phase_increment, c_base.phase_increment * 2.0, 1e-12, "+12 semitones must double phase_increment");
}

void test_linear_interp_and_sample_end(const std::filesystem::path& root) {
    // Write a 24kHz WAV so phase_increment = 0.5 exactly at root key!
    write_float32_wav(root / "ramp24.wav", 24000U, 1U, {0.0F, 1.0F, 2.0F, 3.0F});
    auto z24 = make_zone("z", "g", "ramp24.wav", 60U, 60U, 60U);
    const auto m24 = make_manifest("inst-ramp24", {make_group("g")}, {z24});
    const auto bank_res = kestrel::load_sample_bank(m24, root, kse_test_budget());
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m24);
    kestrel::VoiceEngineConfig cfg{};
    cfg.sample_rate = 48000.0;
    cfg.max_voices = 2U;
    cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 10.0F};
    auto eng_res = kestrel::VoiceEngine::create(cfg);
    require(bank_res.ok() && sel_res.ok() && eng_res.ok(), "ramp fixture failed");

    const auto on = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 100U);
    require(on.status == kestrel::VoiceEventStatus::Ok, "note_on failed");

    std::vector<kestrel::SampleCursor> cursors(cfg.max_voices);
    std::vector<float> env(10U, 0.0F);
    std::vector<float> out_l(10U, 0.0F);
    std::vector<float> out_r(10U, 0.0F);

    const auto err = kestrel::render_active_voices_block(
        *eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r);
    require(err == kestrel::PlaybackErrorCode::None, "render failed");

    // Mono center pan = cos(pi/4) = sqrt(0.5)
    const double pan_c = std::sqrt(0.5);
    // Positions: 0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0 (end -> 0), 4.0 (end -> 0)
    const double expected_raw[10] = {0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.0, 0.0, 0.0};
    for (std::size_t i = 0U; i < 10U; ++i) {
        require_near(out_l[i], expected_raw[i] * pan_c, 1e-6, "fractional linear interp L mismatch");
        require_near(out_r[i], expected_raw[i] * pan_c, 1e-6, "fractional linear interp R mismatch");
    }
}

void test_loop_boundary_and_release_continuation(const std::filesystem::path& root) {
    // 4-frame mono WAV, loop [1, 3) => samples 1.0 and 2.0
    write_float32_wav(root / "loop.wav", 48000U, 1U, {0.0F, 1.0F, 2.0F, 9.0F});
    auto z = make_zone("z", "g", "loop.wav", 60U, 60U, 60U);
    z.sample_start = 1U;
    z.loop.enabled = true;
    z.loop.start_frame = 1U;
    z.loop.end_frame = 3U;
    const auto m = make_manifest("inst-loop", {make_group("g")}, {z});
    const auto bank_res = kestrel::load_sample_bank(m, root, kse_test_budget());
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    kestrel::VoiceEngineConfig cfg{};
    cfg.sample_rate = 48000.0;
    cfg.max_voices = 2U;
    cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 1.0F};
    auto eng_res = kestrel::VoiceEngine::create(cfg);
    require(bank_res.ok() && sel_res.ok() && eng_res.ok(), "loop fixture failed");

    const auto on = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 100U);
    require(on.status == kestrel::VoiceEventStatus::Ok, "note_on failed");

    std::vector<kestrel::SampleCursor> cursors(cfg.max_voices);
    std::vector<float> env(6U, 0.0F);
    std::vector<float> out_l(6U, 0.0F);
    std::vector<float> out_r(6U, 0.0F);
    const double pan_c = std::sqrt(0.5);

    // Block 1: Sustain -> [1, 2, 1, 2, 1, 2]
    require(
        kestrel::render_active_voices_block(*eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r) ==
            kestrel::PlaybackErrorCode::None,
        "loop sustain block failed");
    const double expected_sustain[6] = {1.0, 2.0, 1.0, 2.0, 1.0, 2.0};
    for (std::size_t i = 0U; i < 6U; ++i) {
        require_near(out_l[i], expected_sustain[i] * pan_c, 1e-6, "loop sustain mismatch");
    }

    // Trigger release; loop must continue wrapping during Release
    const auto off = eng_res.engine->note_off(0U, 60U);
    require(off.status == kestrel::VoiceEventStatus::Ok, "note_off failed");
    require(
        kestrel::render_active_voices_block(*eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r) ==
            kestrel::PlaybackErrorCode::None,
        "loop release block failed");
    for (std::size_t i = 0U; i < 6U; ++i) {
        require(env[i] > 0.0F, "expected non-zero release envelope");
        require_near(out_l[i], expected_sustain[i] * pan_c * env[i], 1e-6, "loop must continue during release");
    }
}

void test_short_loop_high_transposition(const std::filesystem::path& root) {
    // 2-frame loop at +48 semitones (phase_increment = 16.0)
    write_float32_wav(root / "short_loop.wav", 48000U, 1U, {0.25F, 0.75F});
    auto z = make_zone("z", "g", "short_loop.wav", 0U, 127U, 12U);
    z.loop.enabled = true;
    z.loop.start_frame = 0U;
    z.loop.end_frame = 2U;
    const auto m = make_manifest("inst-short", {make_group("g")}, {z});
    const auto bank_res = kestrel::load_sample_bank(m, root, kse_test_budget());
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    kestrel::VoiceEngineConfig cfg{};
    cfg.sample_rate = 48000.0;
    cfg.max_voices = 2U;
    cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 10.0F};
    auto eng_res = kestrel::VoiceEngine::create(cfg);
    require(bank_res.ok() && sel_res.ok() && eng_res.ok(), "short loop fixture failed");

    const auto on = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 100U); // +48 semitones
    require(on.status == kestrel::VoiceEventStatus::Ok, "note_on failed");

    std::vector<kestrel::SampleCursor> cursors(cfg.max_voices);
    std::vector<float> env(64U, 0.0F);
    std::vector<float> out_l(64U, 0.0F);
    std::vector<float> out_r(64U, 0.0F);

    require(
        kestrel::render_active_voices_block(*eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r) ==
            kestrel::PlaybackErrorCode::None,
        "short loop render failed");
    const double expected = 0.25 * std::sqrt(0.5);
    for (std::size_t i = 0U; i < 64U; ++i) {
        require(std::isfinite(out_l[i]) && std::isfinite(out_r[i]), "short loop produced non-finite output");
        require_near(out_l[i], expected, 1e-5, "short loop wrap value mismatch");
    }
}

void test_mono_and_stereo_pan_laws(const std::filesystem::path& root) {
    write_float32_wav(root / "mono1.wav", 48000U, 1U, {1.0F, 1.0F});
    write_float32_wav(root / "stereo1.wav", 48000U, 2U, {0.5F, -0.25F, 0.5F, -0.25F});

    auto zm_l = make_zone("zm_l", "gl", "mono1.wav", 60U, 60U, 60U);
    auto zm_c = make_zone("zm_c", "gc", "mono1.wav", 61U, 61U, 61U);
    auto zm_r = make_zone("zm_r", "gr", "mono1.wav", 62U, 62U, 62U);
    auto zs_l = make_zone("zs_l", "gl", "stereo1.wav", 63U, 63U, 63U);
    auto zs_c = make_zone("zs_c", "gc", "stereo1.wav", 64U, 64U, 64U);
    auto zs_r = make_zone("zs_r", "gr", "stereo1.wav", 65U, 65U, 65U);

    const auto m = make_manifest(
        "inst-pan",
        {make_group("gl", 0.0F, -1.0F), make_group("gc", 0.0F, 0.0F), make_group("gr", 0.0F, 1.0F)},
        {zm_l, zm_c, zm_r, zs_l, zs_c, zs_r});
    const auto bank_res = kestrel::load_sample_bank(m, root, kse_test_budget());
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    kestrel::VoiceEngineConfig cfg{};
    cfg.sample_rate = 48000.0;
    cfg.max_voices = 2U;
    cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 10.0F};
    require(bank_res.ok() && sel_res.ok(), "pan fixture failed");

    auto check_pan = [&](const std::uint8_t key, const double exp_l, const double exp_r, const char* label) {
        auto eng_res = kestrel::VoiceEngine::create(cfg);
        require(eng_res.ok(), "VoiceEngine::create failed");
        const auto on = eng_res.engine->note_on(*sel_res.selector, 0U, key, 100U);
        require(on.status == kestrel::VoiceEventStatus::Ok, "note_on failed");
        std::vector<kestrel::SampleCursor> cursors(cfg.max_voices);
        std::vector<float> env(1U, 0.0F);
        std::vector<float> out_l(1U, 0.0F);
        std::vector<float> out_r(1U, 0.0F);
        require(
            kestrel::render_active_voices_block(*eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r) ==
                kestrel::PlaybackErrorCode::None,
            "pan render failed");
        require_near(out_l[0], exp_l, 1e-6, label);
        require_near(out_r[0], exp_r, 1e-6, label);
    };

    const double c = std::sqrt(0.5);
    check_pan(60U, 1.0, 0.0, "mono hard left");
    check_pan(61U, c, c, "mono center constant power");
    check_pan(62U, 0.0, 1.0, "mono hard right");
    check_pan(63U, 0.5, 0.0, "stereo hard left");
    check_pan(64U, 0.5, -0.25, "stereo center unity");
    check_pan(65U, 0.0, -0.25, "stereo hard right");
}

void test_voice_steal_accumulation_and_zero_alloc(const std::filesystem::path& root) {
    write_float32_wav(root / "v1.wav", 48000U, 1U, {0.8F, 0.8F, 0.8F, 0.8F});
    write_float32_wav(root / "v2.wav", 48000U, 1U, {-0.5F, -0.5F, -0.5F, -0.5F});

    auto z1 = make_zone("z1", "g", "v1.wav", 60U, 60U, 60U);
    auto z2 = make_zone("z2", "g", "v2.wav", 62U, 62U, 62U);
    z1.gain_db = 6.0206F; // ~2.0x linear -> |out| > 1.0F preserved (no limiter)

    const auto m = make_manifest("inst-steal", {make_group("g")}, {z1, z2});
    const auto bank_res = kestrel::load_sample_bank(m, root, kse_test_budget());
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    kestrel::VoiceEngineConfig cfg{};
    cfg.sample_rate = 48000.0;
    cfg.max_voices = 2U;
    cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 10.0F};
    auto eng_res = kestrel::VoiceEngine::create(cfg);
    require(bank_res.ok() && sel_res.ok() && eng_res.ok(), "steal fixture failed");

    std::vector<kestrel::SampleCursor> cursors(cfg.max_voices);
    std::vector<float> env(2U, 0.0F);
    std::vector<float> out_l(2U, 0.0F);
    std::vector<float> out_r(2U, 0.0F);
    const double pan_c = std::sqrt(0.5);

    {
        ScopedNoAllocations guard;
        const auto on1 = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 100U);
        const auto on2 = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 100U);
        require(on1.status == kestrel::VoiceEventStatus::Ok && on2.status == kestrel::VoiceEventStatus::Ok, "note_on failed");

        // Multi-voice sum: 2 * (0.8 * 2.0 * sqrt(0.5)) > 1.0 (no implicit limiter)
        require(
            kestrel::render_active_voices_block(*eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r) ==
                kestrel::PlaybackErrorCode::None,
            "multi-voice render failed");
        const double expected_loud = 2.0 * (0.8 * std::pow(10.0, 6.0206 / 20.0) * pan_c);
        require(out_l[0] > 1.0F, "expected output > 1.0 with no implicit limiter");
        require_near(out_l[0], expected_loud, 1e-4, "multi-voice sum mismatch");

        // Steal oldest slot (slot 0) with z2 (-0.5F): hard cut replaces cursor immediately
        const auto on3 = eng_res.engine->note_on(*sel_res.selector, 0U, 62U, 100U);
        require(on3.stolen.has_value(), "expected voice steal");
        require(
            kestrel::render_active_voices_block(*eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r) ==
                kestrel::PlaybackErrorCode::None,
            "steal render failed");
        const double expected_after_steal =
            (0.8 * std::pow(10.0, 6.0206 / 20.0) + (-0.5)) * pan_c;
        require_near(out_l[0], expected_after_steal, 1e-4, "hard-cut steal must leave zero residual tail");
        require(cursors[on3.slot_index].voice_id == on3.voice_id, "cursor must track stolen slot's new VoiceId");
        require(g_allocation_count.load(std::memory_order_relaxed) == 0U, "playback path must not allocate");
    }
}

void test_errors_and_non_finite_output(const std::filesystem::path& root) {
    write_float32_wav(root / "one.wav", 48000U, 1U, {1.0F, 1.0F});
    // Six center-panned voices at +760 dB (1e38 * sqrt(0.5) each) sum past FLT_MAX -> NonFiniteOutput
    auto z = make_zone("z", "g", "one.wav", 60U, 60U, 60U);
    z.gain_db = 760.0F;
    const auto m = make_manifest("inst-ovf", {make_group("g")}, {z});
    const auto bank_res = kestrel::load_sample_bank(m, root, kse_test_budget());
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    kestrel::VoiceEngineConfig cfg{};
    cfg.sample_rate = 48000.0;
    cfg.max_voices = 6U;
    cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 10.0F};
    auto eng_res = kestrel::VoiceEngine::create(cfg);
    require(bank_res.ok() && sel_res.ok() && eng_res.ok(), "overflow fixture failed");

    // Buffer mismatch
    std::vector<kestrel::SampleCursor> cursors(cfg.max_voices);
    std::vector<float> env(2U, 0.0F);
    std::vector<float> out_l(2U, 0.0F);
    std::vector<float> out_r(1U, 0.0F);
    require(
        kestrel::render_active_voices_block(*eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r) ==
            kestrel::PlaybackErrorCode::InvalidBufferSize,
        "expected InvalidBufferSize for mismatched out_r");

    // Trigger 6 voices and verify NonFiniteOutput on overflow
    for (int i = 0; i < 6; ++i) {
        const auto on = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 100U);
        require(on.status == kestrel::VoiceEventStatus::Ok, "note_on overflow failed");
    }
    std::vector<float> out_r2(2U, 0.0F);
    require(
        kestrel::render_active_voices_block(*eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r2) ==
            kestrel::PlaybackErrorCode::NonFiniteOutput,
        "expected NonFiniteOutput on float32 sum overflow");

    // Inactive snapshot rejected by initialize_sample_cursor
    kestrel::VoiceSnapshot inactive{};
    kestrel::SampleCursor c{};
    require(
        kestrel::initialize_sample_cursor(c, inactive, *bank_res.bank) ==
            kestrel::PlaybackErrorCode::InvalidCursorState,
        "expected InvalidCursorState for inactive snapshot");
}

void test_engine_sample_rate_contract(const std::filesystem::path& root) {
    write_float32_wav(root / "sr_contract.wav", 48000U, 1U, {0.25F, 0.5F, 0.75F, 1.0F});
    const auto z = make_zone("z", "g", "sr_contract.wav", 60U, 60U, 60U);
    const auto m = make_manifest("inst-sr", {make_group("g")}, {z});
    const auto bank_res = kestrel::load_sample_bank(m, root, kse_test_budget());
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    require(bank_res.ok() && sel_res.ok(), "sample-rate contract fixture failed");

    // 48000 Hz engine is accepted.
    kestrel::VoiceEngineConfig cfg48{};
    cfg48.sample_rate = 48000.0;
    cfg48.max_voices = 2U;
    cfg48.default_envelope = {.attack_ms = 10.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 10.0F};
    auto eng48 = kestrel::VoiceEngine::create(cfg48);
    require(eng48.ok(), "48 kHz VoiceEngine::create failed");
    require(eng48.engine->sample_rate() == 48000.0, "VoiceEngine::sample_rate() must return 48000.0");
    require(eng48.engine->note_on(*sel_res.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
            "48 kHz note_on failed");
    std::vector<kestrel::SampleCursor> cursors48(cfg48.max_voices);
    std::vector<float> env48(4U, 0.0F);
    std::vector<float> out_l48(4U, 0.0F);
    std::vector<float> out_r48(4U, 0.0F);
    require(
        kestrel::render_active_voices_block(*eng48.engine, *bank_res.bank, cursors48, env48, out_l48, out_r48) ==
            kestrel::PlaybackErrorCode::None,
        "48 kHz VoiceEngine must be accepted");

    // 44100 Hz engine is rejected without advancing envelope or modifying cursor state.
    kestrel::VoiceEngineConfig cfg44{};
    cfg44.sample_rate = 44100.0;
    cfg44.max_voices = 2U;
    cfg44.default_envelope = {.attack_ms = 10.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 10.0F};
    auto eng44 = kestrel::VoiceEngine::create(cfg44);
    require(eng44.ok(), "44.1 kHz VoiceEngine::create must remain supported for KSE-004");
    require(eng44.engine->sample_rate() == 44100.0, "VoiceEngine::sample_rate() must return 44100.0");

    const auto on44 = eng44.engine->note_on(*sel_res.selector, 0U, 60U, 100U);
    require(on44.status == kestrel::VoiceEventStatus::Ok, "44.1 kHz note_on failed");
    const auto before_snap = eng44.engine->voice_snapshot_at_slot(on44.slot_index);
    require(before_snap.has_value(), "expected active 44.1 kHz snapshot");

    std::vector<kestrel::SampleCursor> cursors44(cfg44.max_voices);
    cursors44[on44.slot_index].voice_id = on44.voice_id;
    cursors44[on44.slot_index].position_frames = 1.25;
    std::vector<float> env44(4U, 0.0F);
    std::vector<float> out_l44(4U, 0.0F);
    std::vector<float> out_r44(4U, 0.0F);

    require(
        kestrel::render_active_voices_block(*eng44.engine, *bank_res.bank, cursors44, env44, out_l44, out_r44) ==
            kestrel::PlaybackErrorCode::UnsupportedSampleRate,
        "44.1 kHz VoiceEngine must be rejected with UnsupportedSampleRate");

    const auto after_snap = eng44.engine->voice_snapshot_at_slot(on44.slot_index);
    require(after_snap.has_value(), "44.1 kHz voice must remain active after rejection");
    require(after_snap->stage == before_snap->stage, "envelope stage must not advance on rejection");
    require(after_snap->envelope_level == before_snap->envelope_level,
            "envelope level must not advance on rejection");
    require(cursors44[on44.slot_index].voice_id == on44.voice_id,
            "cursor voice_id must not change on rejection");
    require(cursors44[on44.slot_index].position_frames == 1.25,
            "cursor position_frames must not change on rejection");
}

void test_cubic_hermite_dc_ramp_impulse_and_errors(const std::filesystem::path& root) {
    const double sqrt_half = std::sqrt(0.5);

    // 1. Constant DC exactness
    write_float32_wav(root / "h_dc.wav", 48000U, 1U, {0.35F, 0.35F, 0.35F, 0.35F, 0.35F, 0.35F});
    // 2. Linear ramp exactness: y[n] = 0.1 * n
    write_float32_wav(root / "h_ramp.wav", 48000U, 1U, {0.0F, 0.1F, 0.2F, 0.3F, 0.4F, 0.5F, 0.6F, 0.7F});
    // 3. Unit impulse at index 3
    write_float32_wav(root / "h_imp.wav", 48000U, 1U, {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F});

    const auto make_single_zone = [](const std::string& id, const std::string& file) {
        return make_manifest(id, {make_group("g")}, {make_zone("z", "g", file, 60U, 60U, 60U)});
    };

    auto run_at = [&](const std::string& file, const double pos0, const double inc, const std::size_t n) {
        const auto m = make_single_zone("h_" + file, file);
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        require(bank.ok(), "hermite bank failed");
        const auto sel = kestrel::ZoneSelector::create_bounded(m);
        require(sel.ok(), "hermite selector failed");
        kestrel::VoiceEngineConfig cfg{};
        cfg.sample_rate = 48000.0;
        cfg.max_voices = 1U;
        cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(cfg);
        require(eng.ok(), "hermite engine failed");
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 100U);
        require(on.status == kestrel::VoiceEventStatus::Ok, "hermite note_on failed");
        std::vector<kestrel::SampleCursor> cursors(1U);
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        require(kestrel::initialize_sample_cursor(cursors[0U], *snap, *bank.bank) == kestrel::PlaybackErrorCode::None,
                "hermite init cursor failed");
        cursors[0U].position_frames = pos0;
        cursors[0U].phase_increment = inc;
        std::vector<float> env(n), out_l(n), out_r(n);
        const auto err = kestrel::render_active_voices_block(
            *eng.engine, *bank.bank, cursors, env, out_l, out_r, kestrel::InterpolationMode::CubicHermite4);
        require(err == kestrel::PlaybackErrorCode::None, "hermite render failed");
        return out_l;
    };

    const auto dc = run_at("h_dc.wav", 0.0, 0.25, 16U);
    for (std::size_t f = 0U; f < dc.size(); ++f) {
        require_near(dc[f], 0.35 * sqrt_half, 1e-5, "CubicHermite4 DC exactness");
    }

    // Interior linear ramp: pos = 2.0, 2.25, 2.5, 2.75, 3.0, 3.25
    const auto ramp = run_at("h_ramp.wav", 2.0, 0.25, 6U);
    for (std::size_t f = 0U; f < ramp.size(); ++f) {
        const double expected = 0.1 * (2.0 + 0.25 * static_cast<double>(f)) * sqrt_half;
        require_near(ramp[f], expected, 1e-5, "CubicHermite4 linear ramp exactness");
    }

    // Impulse centered between i1=2 and i2=3 (y0=0, y1=0, y2=1, y3=0):
    // Catmull-Rom: -0.5*t^3 + t^2 + 0.5*t? Wait: c0=0, c1=0.5, c2=2.0, c3=-1.5 => (-1.5*t + 2.0)*t*t + 0.5*t
    const auto imp = run_at("h_imp.wav", 2.0, 0.25, 4U);
    const double t_vals[4] = {0.0, 0.25, 0.5, 0.75};
    for (std::size_t k = 0U; k < 4U; ++k) {
        const double t = t_vals[k];
        const double expected = ((-1.5 * t + 2.0) * t + 0.5) * t * sqrt_half;
        require_near(imp[k], expected, 1e-5, "CubicHermite4 impulse kernel");
    }
    // Verify slight overshoot at i1=1, t=0.5 (y0=0, y1=0, y2=0, y3=1 => -0.0625)
    const auto imp_pre = run_at("h_imp.wav", 1.5, 1.0, 1U);
    require_near(imp_pre[0U], -0.0625 * sqrt_half, 1e-5, "CubicHermite4 expected transient overshoot");

    // Invalid InterpolationMode returns PlaybackErrorCode::InvalidInterpolationMode
    {
        const auto m = make_single_zone("h_inv", "h_dc.wav");
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        require(bank.ok(), "inv bank failed");
        kestrel::VoiceEngineConfig cfg{};
        cfg.sample_rate = 48000.0;
        cfg.max_voices = 1U;
        auto eng = kestrel::VoiceEngine::create(cfg);
        require(eng.ok(), "inv engine failed");
        std::vector<kestrel::SampleCursor> cursors(1U);
        std::vector<float> env(4U), out_l(4U), out_r(4U);
        const auto err = kestrel::render_active_voices_block(
            *eng.engine, *bank.bank, cursors, env, out_l, out_r,
            static_cast<kestrel::InterpolationMode>(255U));
        require(err == kestrel::PlaybackErrorCode::InvalidInterpolationMode,
                "invalid InterpolationMode must return InvalidInterpolationMode");
    }
}

void test_cubic_hermite_sine_reconstruction_protocol(const std::filesystem::path& root) {
    // Exact approved 6-case protocol (Section 4.1 item 4):
    // N_src = 960, looped [0, 960), N_out = 480, f in {1000, 6000} Hz
    constexpr std::size_t kNSrc = 960U;
    constexpr std::size_t kNOut = 480U;
    const double sqrt_half = std::sqrt(0.5);

    struct SineCase final {
        double freq_hz;
        double inc;
        double pos0;
        const char* label;
    };
    const SineCase cases[6] = {
        {1000.0, 0.5, 0.0, "1000Hz inc=0.5 pos0=0.0"},
        {1000.0, 1.0 / 3.0, 0.0, "1000Hz inc=1/3 pos0=0.0"},
        {1000.0, 1.0, 0.5, "1000Hz inc=1.0 pos0=0.5"},
        {6000.0, 0.5, 0.0, "6000Hz inc=0.5 pos0=0.0"},
        {6000.0, 1.0 / 3.0, 0.0, "6000Hz inc=1/3 pos0=0.0"},
        {6000.0, 1.0, 0.5, "6000Hz inc=1.0 pos0=0.5"},
    };

    for (std::size_t ci = 0U; ci < 6U; ++ci) {
        const SineCase& sc = cases[ci];
        std::vector<float> src(kNSrc);
        for (std::size_t n = 0U; n < kNSrc; ++n) {
            src[n] = static_cast<float>(
                std::sin(2.0 * std::numbers::pi * sc.freq_hz * static_cast<double>(n) / 48000.0));
        }
        const std::string fname = "sine_proto_" + std::to_string(ci) + ".wav";
        write_float32_wav(root / fname, 48000U, 1U, src);
        auto z = make_zone("z", "g", fname, 60U, 60U, 60U);
        z.loop.enabled = true;
        z.loop.start_frame = 0U;
        z.loop.end_frame = kNSrc;
        const auto m = make_manifest("sp_" + std::to_string(ci), {make_group("g")}, {z});
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        require(bank.ok(), "sine proto bank failed");
        const auto sel = kestrel::ZoneSelector::create_bounded(m);
        require(sel.ok(), "sine proto selector failed");

        auto eval_mode = [&](const kestrel::InterpolationMode mode, double& rms_err, double& max_err) {
            kestrel::VoiceEngineConfig cfg{};
            cfg.sample_rate = 48000.0;
            cfg.max_voices = 1U;
            cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
            auto eng = kestrel::VoiceEngine::create(cfg);
            require(eng.ok(), "sine proto engine failed");
            const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 100U);
            require(on.status == kestrel::VoiceEventStatus::Ok, "sine proto note_on failed");
            std::vector<kestrel::SampleCursor> cursors(1U);
            const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
            require(kestrel::initialize_sample_cursor(cursors[0U], *snap, *bank.bank) == kestrel::PlaybackErrorCode::None,
                    "sine proto init failed");
            cursors[0U].position_frames = sc.pos0;
            cursors[0U].phase_increment = sc.inc;
            std::vector<float> env(kNOut), out_l(kNOut), out_r(kNOut);
            const auto err = kestrel::render_active_voices_block(
                *eng.engine, *bank.bank, cursors, env, out_l, out_r, mode);
            require(err == kestrel::PlaybackErrorCode::None, "sine proto render failed");

            double sum_sq = 0.0;
            double mx = 0.0;
            for (std::size_t k = 0U; k < kNOut; ++k) {
                const double pos_k = sc.pos0 + static_cast<double>(k) * sc.inc;
                const double ref = sqrt_half * std::sin(2.0 * std::numbers::pi * sc.freq_hz * pos_k / 48000.0);
                const double e = static_cast<double>(out_l[k]) - ref;
                sum_sq += e * e;
                mx = std::max(mx, std::fabs(e));
            }
            rms_err = std::sqrt(sum_sq / static_cast<double>(kNOut));
            max_err = mx;
        };

        double lin_rms = 0.0, lin_max = 0.0;
        double her_rms = 0.0, her_max = 0.0;
        eval_mode(kestrel::InterpolationMode::Linear, lin_rms, lin_max);
        eval_mode(kestrel::InterpolationMode::CubicHermite4, her_rms, her_max);
        std::cout << "  [sine] " << sc.label
                  << " | Linear rms=" << lin_rms << " max=" << lin_max
                  << " | Hermite4 rms=" << her_rms << " max=" << her_max << "\n";
        require(her_rms < lin_rms && her_max < lin_max,
                "CubicHermite4 must have strictly lower reconstruction error than Linear on protocol case");
    }
}

void test_cubic_hermite_boundaries_and_zero_alloc(const std::filesystem::path& root) {
    const double sqrt_half = std::sqrt(0.5);

    // Short loops len = 1, 2, 3, and 128
    std::vector<float> loop128(128U);
    for (std::size_t n = 0U; n < 128U; ++n) {
        loop128[n] = static_cast<float>(std::sin(2.0 * std::numbers::pi * static_cast<double>(n) / 128.0));
    }
    const std::vector<std::vector<float>> short_samples = {
        {0.42F},
        {0.25F, 0.75F},
        {0.10F, 0.60F, -0.30F},
        loop128,
    };
    for (std::size_t idx = 0U; idx < short_samples.size(); ++idx) {
        const std::size_t llen = short_samples[idx].size();
        const std::string fname = "h_loop_" + std::to_string(llen) + ".wav";
        write_float32_wav(root / fname, 48000U, 1U, short_samples[idx]);
        auto z = make_zone("z", "g", fname, 60U, 60U, 60U);
        z.loop.enabled = true;
        z.loop.start_frame = 0U;
        z.loop.end_frame = llen;
        const auto m = make_manifest("hl_" + std::to_string(llen), {make_group("g")}, {z});
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        require(bank.ok(), "short loop bank failed");
        const auto sel = kestrel::ZoneSelector::create_bounded(m);
        require(sel.ok(), "short loop sel failed");
        kestrel::VoiceEngineConfig cfg{};
        cfg.sample_rate = 48000.0;
        cfg.max_voices = 1U;
        cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(cfg);
        require(eng.ok(), "short loop eng failed");
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 100U);
        std::vector<kestrel::SampleCursor> cursors(1U);
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        require(kestrel::initialize_sample_cursor(cursors[0U], *snap, *bank.bank) == kestrel::PlaybackErrorCode::None,
                "short loop cursor init failed");
        cursors[0U].phase_increment = 1.37;
        std::vector<float> env(64U), out_l(64U), out_r(64U);
        const auto err = kestrel::render_active_voices_block(
            *eng.engine, *bank.bank, cursors, env, out_l, out_r, kestrel::InterpolationMode::CubicHermite4);
        require(err == kestrel::PlaybackErrorCode::None, "short loop hermite render failed");
        for (std::size_t f = 0U; f < 64U; ++f) {
            require(std::isfinite(out_l[f]) && std::isfinite(out_r[f]), "short loop output must be finite");
            if (llen == 1U) {
                require_near(out_l[f], 0.42 * sqrt_half, 1e-5, "llen=1 must stay constant");
            }
        }
        if (llen == 128U) {
            // Exercise actual wrap across the 128-frame loop boundary (127.5 -> 0.0 -> 0.5 -> ...).
            cursors[0U].position_frames = 127.5;
            cursors[0U].phase_increment = 0.5;
            std::vector<float> wrap_env(16U), wrap_l(16U), wrap_r(16U);
            const auto werr = kestrel::render_active_voices_block(
                *eng.engine, *bank.bank, cursors, wrap_env, wrap_l, wrap_r,
                kestrel::InterpolationMode::CubicHermite4);
            require(werr == kestrel::PlaybackErrorCode::None, "llen=128 wrap render failed");
            for (std::size_t f = 0U; f < 16U; ++f) {
                const double pos_k = std::fmod(127.5 + 0.5 * static_cast<double>(f), 128.0);
                const double expected =
                    sqrt_half * std::sin(2.0 * std::numbers::pi * pos_k / 128.0);
                require(std::isfinite(wrap_l[f]) && std::isfinite(wrap_r[f]),
                        "llen=128 wrap output must be finite");
                require_near(wrap_l[f], expected, 1e-4, "llen=128 wrapped periodic interpolation");
            }
        }
    }

    // Case A: sample_start < loop_start_frame (must NOT read before sample_start or underflow)
    {
        // Frames 0..1 are sentinel poison values (10.0F) before sample_start=2; frames 2..3 are 0.2F; loop 4..7 are 0.8F.
        write_float32_wav(root / "h_case_a.wav", 48000U, 1U,
                          {10.0F, 10.0F, 0.2F, 0.2F, 0.8F, 0.8F, 0.8F, 0.8F});
        auto z = make_zone("z", "g", "h_case_a.wav", 60U, 60U, 60U);
        z.sample_start = 2U;
        z.loop.enabled = true;
        z.loop.start_frame = 4U;
        z.loop.end_frame = 8U;
        const auto m = make_manifest("h_ca", {make_group("g")}, {z});
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        const auto sel = kestrel::ZoneSelector::create_bounded(m);
        kestrel::VoiceEngineConfig cfg{};
        cfg.sample_rate = 48000.0;
        cfg.max_voices = 1U;
        cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(cfg);
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 100U);
        std::vector<kestrel::SampleCursor> cursors(1U);
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        require(kestrel::initialize_sample_cursor(cursors[0U], *snap, *bank.bank) == kestrel::PlaybackErrorCode::None,
                "case A init failed");
        std::vector<float> env(8U), out_l(8U), out_r(8U);
        const auto err = kestrel::render_active_voices_block(
            *eng.engine, *bank.bank, cursors, env, out_l, out_r, kestrel::InterpolationMode::CubicHermite4);
        require(err == kestrel::PlaybackErrorCode::None, "case A render failed");
        // First sample (pos=2.0) must never see sentinel 10.0F.
        require_near(out_l[0U], 0.2 * sqrt_half, 1e-5, "case A frame 0 must not read before sample_start");
        for (std::size_t f = 0U; f < 8U; ++f) {
            require(out_l[f] < 1.0F, "case A must never read sentinel 10.0F");
        }
    }

    // Case B: SampleBank enforces loop_start_frame >= sample_start (src/sample_bank.cpp:369).
    // Verify rejection when sample_start > loop_start_frame, then verify mid-loop wrap with
    // sample_start == loop_start_frame and cursor starting mid-loop at pos = 3.5.
    {
        write_float32_wav(root / "h_case_b.wav", 48000U, 1U,
                          {10.0F, 10.0F, 0.0F, 1.0F, 0.0F, -1.0F, 10.0F, 10.0F});
        auto z_bad = make_zone("z", "g", "h_case_b.wav", 60U, 60U, 60U);
        z_bad.sample_start = 3U;
        z_bad.loop.enabled = true;
        z_bad.loop.start_frame = 2U;
        z_bad.loop.end_frame = 6U;
        const auto m_bad = make_manifest("h_cb_bad", {make_group("g")}, {z_bad});
        const auto bank_bad = kestrel::load_sample_bank(m_bad, root, kse_test_budget());
        require(!bank_bad.ok(), "SampleBank must reject sample_start > loop_start_frame");

        auto z = make_zone("z", "g", "h_case_b.wav", 60U, 60U, 60U);
        z.sample_start = 2U;
        z.loop.enabled = true;
        z.loop.start_frame = 2U;
        z.loop.end_frame = 6U;
        const auto m = make_manifest("h_cb", {make_group("g")}, {z});
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        require(bank.ok(), "case B valid bank failed");
        const auto sel = kestrel::ZoneSelector::create_bounded(m);
        require(sel.ok(), "case B selector failed");
        kestrel::VoiceEngineConfig cfg{};
        cfg.sample_rate = 48000.0;
        cfg.max_voices = 1U;
        cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(cfg);
        require(eng.ok(), "case B engine failed");
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 100U);
        std::vector<kestrel::SampleCursor> cursors(1U);
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        require(kestrel::initialize_sample_cursor(cursors[0U], *snap, *bank.bank) == kestrel::PlaybackErrorCode::None,
                "case B init failed");
        cursors[0U].position_frames = 3.5; // mid-loop inside [2, 6)
        cursors[0U].phase_increment = 0.5;
        std::vector<float> env(12U), out_l(12U), out_r(12U);
        const auto err = kestrel::render_active_voices_block(
            *eng.engine, *bank.bank, cursors, env, out_l, out_r, kestrel::InterpolationMode::CubicHermite4);
        require(err == kestrel::PlaybackErrorCode::None, "case B render failed");
        // Verify zero reads of sentinel 10.0F outside [lstart, lend).
        for (std::size_t f = 0U; f < 12U; ++f) {
            require(std::fabs(out_l[f]) < 2.0F, "case B must stay strictly inside [lstart, lend)");
        }
        // At frame 0 (pos = 3.5 -> i1=3, t=0.5): taps in [2,6) are h0=2(0.0), i1=3(1.0), h2=4(0.0), h3=5(-1.0)
        // c0=1.0, c1=0.0, c2=-2.0, c3=1.0 => (1*0.5-2)*0.25 + 1 = 0.625
        require_near(out_l[0U], 0.625 * sqrt_half, 1e-5, "case B exact mid-loop wrapped hermite sample");
    }

    // Non-looping short-frame tests: frame_count = 1, 2, 3
    for (std::size_t fc = 1U; fc <= 3U; ++fc) {
        std::vector<float> data(fc);
        for (std::size_t n = 0U; n < fc; ++n) {
            data[n] = 0.25F + 0.20F * static_cast<float>(n);
        }
        const std::string fname = "h_nl_fc_" + std::to_string(fc) + ".wav";
        write_float32_wav(root / fname, 48000U, 1U, data);
        const auto m = make_manifest("h_nl_fc_" + std::to_string(fc), {make_group("g")},
                                     {make_zone("z", "g", fname, 60U, 60U, 60U)});
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        require(bank.ok(), "nonloop short-frame bank failed");
        const auto sel = kestrel::ZoneSelector::create_bounded(m);
        require(sel.ok(), "nonloop short-frame selector failed");
        kestrel::VoiceEngineConfig cfg{};
        cfg.sample_rate = 48000.0;
        cfg.max_voices = 1U;
        cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(cfg);
        require(eng.ok(), "nonloop short-frame engine failed");
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 100U);
        std::vector<kestrel::SampleCursor> cursors(1U);
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        require(kestrel::initialize_sample_cursor(cursors[0U], *snap, *bank.bank) == kestrel::PlaybackErrorCode::None,
                "nonloop short-frame cursor init failed");
        cursors[0U].phase_increment = 0.5;
        std::vector<float> env(16U), out_l(16U), out_r(16U);
        const auto err = kestrel::render_active_voices_block(
            *eng.engine, *bank.bank, cursors, env, out_l, out_r, kestrel::InterpolationMode::CubicHermite4);
        require(err == kestrel::PlaybackErrorCode::None, "nonloop short-frame hermite render failed");
        for (std::size_t f = 0U; f < 16U; ++f) {
            require(std::isfinite(out_l[f]) && std::isfinite(out_r[f]),
                    "nonloop short-frame output must be finite");
        }
        if (fc == 1U) {
            require_near(out_l[0U], 0.25 * sqrt_half, 1e-5, "nonloop fc=1 frame 0");
            require_near(out_l[1U], 0.25 * sqrt_half, 1e-5, "nonloop fc=1 frame 1");
            require(out_l[2U] == 0.0F, "nonloop fc=1 past end must be silent");
        } else {
            // Deterministic Catmull-Rom reference using clamped taps strictly inside [0, fc).
            auto ref_hermite = [&](const double pos) {
                const std::size_t i1 = static_cast<std::size_t>(pos);
                const double t = pos - static_cast<double>(i1);
                const std::size_t i0 = (i1 > 0U) ? (i1 - 1U) : 0U;
                const std::size_t i2 = (i1 + 1U < fc) ? (i1 + 1U) : (fc - 1U);
                const std::size_t i3 = (i1 + 2U < fc) ? (i1 + 2U) : (fc - 1U);
                const double y0 = static_cast<double>(data[i0]);
                const double y1 = static_cast<double>(data[i1]);
                const double y2 = static_cast<double>(data[i2]);
                const double y3 = static_cast<double>(data[i3]);
                const double c0 = y1;
                const double c1 = 0.5 * (y2 - y0);
                const double c2 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
                const double c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2);
                return (((c3 * t + c2) * t + c1) * t + c0) * sqrt_half;
            };
            // First valid sample (pos=0.0), fractional near final sample, final valid sample (pos=fc-1).
            for (std::size_t f = 0U; f < fc * 2U; ++f) {
                const double pos = 0.5 * static_cast<double>(f);
                require_near(out_l[f], ref_hermite(pos), 1e-5, "nonloop short-frame exact sample");
            }
            // Silence strictly after effective_end (pos >= fc).
            for (std::size_t f = fc * 2U; f < 16U; ++f) {
                require(out_l[f] == 0.0F && out_r[f] == 0.0F,
                        "nonloop short-frame past effective_end must be silent");
            }
        }
    }

    // Non-looping edge clamp (sample_start > 0) + zero-allocation check for both modes
    {
        write_float32_wav(root / "h_nonloop.wav", 48000U, 1U, {9.0F, 0.5F, 0.5F, 0.5F});
        auto z = make_zone("z", "g", "h_nonloop.wav", 60U, 60U, 60U);
        z.sample_start = 1U;
        const auto m = make_manifest("h_nl", {make_group("g")}, {z});
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        const auto sel = kestrel::ZoneSelector::create_bounded(m);
        kestrel::VoiceEngineConfig cfg{};
        cfg.sample_rate = 48000.0;
        cfg.max_voices = 1U;
        cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(cfg);
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 100U);
        std::vector<kestrel::SampleCursor> cursors(1U);
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        require(kestrel::initialize_sample_cursor(cursors[0U], *snap, *bank.bank) == kestrel::PlaybackErrorCode::None,
                "nonloop init failed");
        cursors[0U].phase_increment = 0.5;
        std::vector<float> env(8U), out_l(8U), out_r(8U);

        for (const kestrel::InterpolationMode mode :
             {kestrel::InterpolationMode::Linear, kestrel::InterpolationMode::CubicHermite4}) {
            cursors[0U].position_frames = 1.0;
            std::size_t allocs = 0U;
            kestrel::PlaybackErrorCode err = kestrel::PlaybackErrorCode::None;
            {
                ScopedNoAllocations guard;
                err = kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r, mode);
                allocs = g_allocation_count.load(std::memory_order_relaxed);
            }
            require(err == kestrel::PlaybackErrorCode::None, "nonloop render failed");
            require(allocs == 0U, "render_active_voices_block must allocate zero bytes");
            for (std::size_t f = 0U; f < 6U; ++f) {
                require_near(out_l[f], 0.5 * sqrt_half, 1e-5, "nonloop must clamp inside [sample_start, end)");
            }
        }
    }
}

void test_cubic_hermite_non_finite_and_pitch_ratios(const std::filesystem::path& root) {
    // 1. Dedicated non-finite Hermite tap test (NaN in 4th tap h3=3; pos=1.5 => h0=0, i1=1, h2=2, h3=3).
    //    Linear reads only [1, 2] and succeeds; CubicHermite4 reads [0, 1, 2, 3] and must return NonFiniteSample.
    {
        write_float32_wav(root / "h_nf.wav", 48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F, 0.5F});
        const auto m = make_manifest("h_nf", {make_group("g")},
                                     {make_zone("z", "g", "h_nf.wav", 60U, 60U, 60U)});
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        require(bank.ok(), "non-finite hermite bank failed");
        float* raw = const_cast<float*>(bank.bank->asset_channel_data(0U, 0U));
        require(raw != nullptr, "non-finite hermite channel_data null");
        raw[3U] = std::numeric_limits<float>::quiet_NaN();

        const auto sel = kestrel::ZoneSelector::create_bounded(m);
        require(sel.ok(), "non-finite hermite selector failed");
        kestrel::VoiceEngineConfig cfg{};
        cfg.sample_rate = 48000.0;
        cfg.max_voices = 1U;
        cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(cfg);
        require(eng.ok(), "non-finite hermite engine failed");
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 100U);
        std::vector<kestrel::SampleCursor> cursors(1U);
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        require(kestrel::initialize_sample_cursor(cursors[0U], *snap, *bank.bank) == kestrel::PlaybackErrorCode::None,
                "non-finite hermite init failed");

        std::vector<float> env(1U), out_l(1U), out_r(1U);
        cursors[0U].position_frames = 1.5;
        cursors[0U].phase_increment = 1.0;
        require(kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r, kestrel::InterpolationMode::Linear) ==
                    kestrel::PlaybackErrorCode::None,
                "Linear should not touch tap h3=3");

        cursors[0U].position_frames = 1.5;
        require(kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r, kestrel::InterpolationMode::CubicHermite4) ==
                    kestrel::PlaybackErrorCode::NonFiniteSample,
                "CubicHermite4 must return NonFiniteSample when h3 is NaN");
    }

    // 2. Deterministic fractional phase / sample-rate / pitch-ratio tests via real initialize_sample_cursor():
    //    44100/48000 SRC ratio, 1.25 phase_increment, +7 semitones, +12 semitones.
    std::vector<float> sine96(96U);
    for (std::size_t n = 0U; n < 96U; ++n) {
        sine96[n] = static_cast<float>(std::sin(2.0 * std::numbers::pi * static_cast<double>(n) / 96.0));
    }
    write_float32_wav(root / "h_ratio_48k.wav", 48000U, 1U, sine96);
    write_float32_wav(root / "h_ratio_44k.wav", 44100U, 1U, sine96);

    auto run_ratio_case = [&](const std::string& id,
                              const std::string& wav,
                              const std::uint8_t note_key,
                              const double expected_inc,
                              const bool override_inc) {
        auto z = make_zone("z", "g", wav, 60U, 72U, 60U);
        z.loop.enabled = true;
        z.loop.start_frame = 0U;
        z.loop.end_frame = 96U;
        const auto m = make_manifest(id, {make_group("g")}, {z});
        const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
        require(bank.ok(), "ratio case bank failed");
        const auto sel = kestrel::ZoneSelector::create_bounded(m);
        require(sel.ok(), "ratio case selector failed");
        kestrel::VoiceEngineConfig cfg{};
        cfg.sample_rate = 48000.0;
        cfg.max_voices = 1U;
        cfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(cfg);
        require(eng.ok(), "ratio case engine failed");
        const auto on = eng.engine->note_on(*sel.selector, 0U, note_key, 100U);
        require(on.status == kestrel::VoiceEventStatus::Ok, "ratio case note_on failed");
        std::vector<kestrel::SampleCursor> cursors(1U);
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        require(kestrel::initialize_sample_cursor(cursors[0U], *snap, *bank.bank) == kestrel::PlaybackErrorCode::None,
                "ratio case init failed");
        if (override_inc) {
            cursors[0U].phase_increment = expected_inc;
        } else {
            require_near(cursors[0U].phase_increment, expected_inc, 1e-12, "ratio case phase_increment");
        }
        std::vector<float> env(128U), out_l(128U), out_r(128U);
        const auto err = kestrel::render_active_voices_block(
            *eng.engine, *bank.bank, cursors, env, out_l, out_r, kestrel::InterpolationMode::CubicHermite4);
        require(err == kestrel::PlaybackErrorCode::None, "ratio case render failed");
        for (std::size_t f = 0U; f < 128U; ++f) {
            require(std::isfinite(out_l[f]) && std::isfinite(out_r[f]),
                    "ratio case output must be finite");
        }
        require(cursors[0U].position_frames >= 0.0 && std::isfinite(cursors[0U].position_frames),
                "ratio case final cursor position must be valid");
    };

    run_ratio_case("hr_44k", "h_ratio_44k.wav", 60U, 44100.0 / 48000.0, false);
    run_ratio_case("hr_125", "h_ratio_48k.wav", 60U, 1.25, true);
    run_ratio_case("hr_p7", "h_ratio_48k.wav", 67U, std::exp2(7.0 / 12.0), false);
    run_ratio_case("hr_p12", "h_ratio_48k.wav", 72U, 2.0, false);
}

void test_windowed_sinc_missing_table_error(const std::filesystem::path& dir) {
    const std::vector<float> src(64U, 0.25F);
    write_float32_wav(dir / "ws_null_table.wav", 48000U, 1U, src);
    const auto manifest = make_manifest(
        "ws_null",
        {make_group("g0", 0.0F, 0.0F)},
        {make_zone("z0", "g0", "ws_null_table.wav", 0U, 127U, 60U)});

    const auto bank_res = kestrel::load_sample_bank(manifest, dir, kse_test_budget());
    require(bank_res.ok(), "ws_null load_sample_bank failed");
    const auto sel_res = kestrel::ZoneSelector::create_bounded(manifest);
    require(sel_res.ok(), "ws_null create_bounded failed");
    auto eng_res = kestrel::VoiceEngine::create({.sample_rate = 48000.0, .max_voices = 1U});
    require(eng_res.ok(), "ws_null VoiceEngine::create failed");

    std::vector<kestrel::SampleCursor> cursors(1U);
    std::vector<float> env(16U), out_l(16U), out_r(16U);
    const auto err = kestrel::render_active_voices_block(
        *eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r,
        kestrel::InterpolationMode::WindowedSinc32, nullptr);
    require(err == kestrel::PlaybackErrorCode::MissingResamplerTable,
            "WindowedSinc32 with nullptr table must return MissingResamplerTable");

    // DSP-002 invalid velocity config check on default render path
    const auto bad_vel = kestrel::render_active_voices_block(
        *eng_res.engine, *bank_res.bank, cursors, env, out_l, out_r,
        kestrel::InterpolationMode::Linear, nullptr,
        {kestrel::VelocityCurve::Bypass, 0.0F});
    require(bad_vel == kestrel::PlaybackErrorCode::InvalidVelocityCurve,
            "invalid velocity gamma under Bypass must return InvalidVelocityCurve");
}

} // namespace

int main() {
    try {
        TempDir tmp("kestrel-sample-cursor-tests");
        test_layout_and_size();
        test_init_and_pitch_ratios(tmp.path);
        test_linear_interp_and_sample_end(tmp.path);
        test_loop_boundary_and_release_continuation(tmp.path);
        test_short_loop_high_transposition(tmp.path);
        test_mono_and_stereo_pan_laws(tmp.path);
        test_voice_steal_accumulation_and_zero_alloc(tmp.path);
        test_errors_and_non_finite_output(tmp.path);
        test_engine_sample_rate_contract(tmp.path);
        test_cubic_hermite_dc_ramp_impulse_and_errors(tmp.path);
        test_cubic_hermite_sine_reconstruction_protocol(tmp.path);
        test_cubic_hermite_boundaries_and_zero_alloc(tmp.path);
        test_cubic_hermite_non_finite_and_pitch_ratios(tmp.path);
        test_windowed_sinc_missing_table_error(tmp.path);
        std::cout << "kestrel_sample_cursor_tests: all tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_sample_cursor_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}

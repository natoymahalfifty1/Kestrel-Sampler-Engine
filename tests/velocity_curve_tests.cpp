#include "kestrel/offline_renderer.hpp"
#include "kestrel/sample_cursor.hpp"

#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/resampler_table.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/sample_bank.hpp"
static kestrel::GlobalAudioMemoryBudget& kse_test_budget() { static kestrel::GlobalAudioMemoryBudget b; return b; }
#include "kestrel/voice_engine.hpp"
#include "kestrel/zone_selector.hpp"

#include <algorithm>
#include <array>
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
#include <optional>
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

void require_near(
    const double actual,
    const double expected,
    const double tol,
    const char* message) {
    if (!(std::fabs(actual - expected) <= tol)) {
        throw std::runtime_error(
            std::string(message) + " (actual=" + std::to_string(actual) +
            ", expected=" + std::to_string(expected) +
            ", tol=" + std::to_string(tol) + ")");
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
    require(ofs.good(), "failed to open temp WAV file");
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(ofs.good(), "failed to write temp WAV file");
}

kestrel::InstrumentManifest make_manifest(
    const std::string& id,
    std::vector<kestrel::GroupDefinition> groups,
    std::vector<kestrel::ZoneDefinition> zones) {
    kestrel::InstrumentManifest m;
    m.schema_version = 1U;
    m.instrument.id = id;
    m.groups = std::move(groups);
    m.zones = std::move(zones);
    return m;
}

kestrel::GroupDefinition make_group(
    const std::string& id,
    const float gain_db = 0.0F,
    const float pan = 0.0F,
    const kestrel::ArticulationType articulation = kestrel::ArticulationType::Normal) {
    kestrel::GroupDefinition g;
    g.id = id;
    g.name = id;
    g.articulation = articulation;
    g.gain_db = gain_db;
    g.pan = pan;
    return g;
}

kestrel::ZoneDefinition make_zone(
    const std::string& id,
    const std::string& group_id,
    const std::string& path,
    const std::uint8_t vel_low = 1U,
    const std::uint8_t vel_high = 127U,
    const float gain_db = 0.0F) {
    kestrel::ZoneDefinition z;
    z.id = id;
    z.group_id = group_id;
    z.sample_path = path;
    z.root_key = 60U;
    z.key_low = 0U;
    z.key_high = 127U;
    z.velocity_low = vel_low;
    z.velocity_high = vel_high;
    z.gain_db = gain_db;
    return z;
}

bool cursor_bit_equal(const kestrel::SampleCursor& a, const kestrel::SampleCursor& b) noexcept {
    return a.voice_id == b.voice_id &&
           a.zone_index == b.zone_index &&
           a.asset_index == b.asset_index &&
           std::bit_cast<std::uint64_t>(a.position_frames) == std::bit_cast<std::uint64_t>(b.position_frames) &&
           std::bit_cast<std::uint64_t>(a.phase_increment) == std::bit_cast<std::uint64_t>(b.phase_increment) &&
           std::bit_cast<std::uint32_t>(a.linear_gain) == std::bit_cast<std::uint32_t>(b.linear_gain) &&
           std::bit_cast<std::uint32_t>(a.pan) == std::bit_cast<std::uint32_t>(b.pan);
}

void test_vc01_vc02_vc04_analytic_monotonicity_and_equiv() {
    const std::array<std::uint8_t, 3> pts = {1U, 64U, 127U};
    const std::array<float, 5> gammas = {0.1F, 0.5F, 1.0F, 2.0F, 4.0F};

    // VC-01: Bypass exact 1.0F
    for (const std::uint8_t v : pts) {
        float g = 0.0F;
        require(kestrel::evaluate_velocity_gain(v, {kestrel::VelocityCurve::Bypass, 1.0F}, g) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-01 bypass failed");
        require(g == 1.0F, "VC-01 bypass gain must be exact 1.0F");
    }

    // VC-01: Linear at 1, 64, 127
    for (const std::uint8_t v : pts) {
        float g = 0.0F;
        require(kestrel::evaluate_velocity_gain(v, {kestrel::VelocityCurve::Linear, 1.0F}, g) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-01 linear failed");
        require_near(g, static_cast<double>(v) / 127.0, 1e-5, "VC-01 linear boundary");
    }

    // VC-01: Power at gammas {0.1, 0.5, 1.0, 2.0, 4.0}
    for (const float gamma : gammas) {
        for (const std::uint8_t v : pts) {
            float g = 0.0F;
            require(kestrel::evaluate_velocity_gain(v, {kestrel::VelocityCurve::Power, gamma}, g) ==
                        kestrel::PlaybackErrorCode::None,
                    "VC-01 power failed");
            const double expected = std::pow(static_cast<double>(v) / 127.0, static_cast<double>(gamma));
            require_near(g, expected, 1e-5, "VC-01 power boundary");
        }
    }

    // VC-02: Full monotonicity sweep 1..127
    for (std::uint8_t v = 1U; v <= 127U; ++v) {
        float gb = 0.0F;
        require(kestrel::evaluate_velocity_gain(v, {kestrel::VelocityCurve::Bypass, 1.0F}, gb) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-02 bypass sweep failed");
        require(gb == 1.0F, "VC-02 bypass must stay constant 1.0F");
    }
    float prev_lin = 0.0F;
    for (std::uint8_t v = 1U; v <= 127U; ++v) {
        float g = 0.0F;
        require(kestrel::evaluate_velocity_gain(v, {kestrel::VelocityCurve::Linear, 1.0F}, g) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-02 linear sweep failed");
        if (v > 1U) {
            require(g > prev_lin, "VC-02 linear must be strictly increasing");
        }
        prev_lin = g;
    }
    for (const float gamma : gammas) {
        float prev = 0.0F;
        for (std::uint8_t v = 1U; v <= 127U; ++v) {
            float g = 0.0F;
            require(kestrel::evaluate_velocity_gain(v, {kestrel::VelocityCurve::Power, gamma}, g) ==
                        kestrel::PlaybackErrorCode::None,
                    "VC-02 power sweep failed");
            if (v > 1U) {
                require(g > prev, "VC-02 power must be strictly increasing");
            }
            prev = g;
        }
    }

    // VC-04: Power(gamma = 1.0) equivalence to Linear across 1..127
    for (std::uint8_t v = 1U; v <= 127U; ++v) {
        float gl = 0.0F;
        float gp = 0.0F;
        require(kestrel::evaluate_velocity_gain(v, {kestrel::VelocityCurve::Linear, 1.0F}, gl) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-04 linear failed");
        require(kestrel::evaluate_velocity_gain(v, {kestrel::VelocityCurve::Power, 1.0F}, gp) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-04 power(1.0) failed");
        require_near(gp, gl, 1e-6, "VC-04 Power(1.0) must match Linear within 1e-6");
    }

    std::cout << "[PASS] VC-01, VC-02, VC-04\n";
}

void test_vc05_vc16_g05_layers_and_boundaries(const std::filesystem::path& dir) {
    // 3 discrete velocity layers matching G05 ranges: 1..42, 43..84, 85..127
    write_float32_wav(dir / "c02.wav", 48000U, 1U, std::vector<float>(16U, 0.2F));
    write_float32_wav(dir / "c05.wav", 48000U, 1U, std::vector<float>(16U, 0.5F));
    write_float32_wav(dir / "c09.wav", 48000U, 1U, std::vector<float>(16U, 0.9F));

    auto z0 = make_zone("z0", "g", "c02.wav", 1U, 42U);
    auto z1 = make_zone("z1", "g", "c05.wav", 43U, 84U);
    auto z2 = make_zone("z2", "g", "c09.wav", 85U, 127U);
    z0.loop.enabled = z1.loop.enabled = z2.loop.enabled = true;
    z0.loop.end_frame = z1.loop.end_frame = z2.loop.end_frame = 16U;

    const auto m = make_manifest("vc_g05", {make_group("g")}, {z0, z1, z2});
    const auto bank = kestrel::load_sample_bank(m, dir, kse_test_budget());
    require(bank.ok(), "VC-05/VC-16 bank failed");
    const auto sel = kestrel::ZoneSelector::create_bounded(m);
    require(sel.ok(), "VC-05/VC-16 selector failed");

    const std::array<std::uint8_t, 6> vels = {1U, 42U, 43U, 84U, 85U, 127U};
    const std::array<std::size_t, 6> expected_zone = {0U, 0U, 1U, 1U, 2U, 2U};

    auto measure_peak = [&](const std::uint8_t vel, const kestrel::VelocityCurveConfig& cfg, std::size_t& out_zone) {
        kestrel::VoiceEngineConfig ecfg;
        ecfg.sample_rate = 48000.0;
        ecfg.max_voices = 1U;
        ecfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(ecfg);
        require(eng.ok(), "VC-05 engine failed");
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, vel);
        require(on.status == kestrel::VoiceEventStatus::Ok, "VC-05 note_on failed");
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        require(snap.has_value(), "VC-05 snapshot missing");
        out_zone = snap->zone.zone_index;
        std::vector<kestrel::SampleCursor> cursors(1U);
        std::vector<float> env(16U), out_l(16U), out_r(16U);
        const auto err = kestrel::render_active_voices_block(
            *eng.engine, *bank.bank, cursors, env, out_l, out_r,
            kestrel::InterpolationMode::Linear, nullptr, cfg);
        require(err == kestrel::PlaybackErrorCode::None, "VC-05 render failed");
        float peak = 0.0F;
        for (const float s : out_l) {
            peak = std::max(peak, std::fabs(s));
        }
        return static_cast<double>(peak);
    };

    const std::array<kestrel::VelocityCurveConfig, 2> configs = {{
        {kestrel::VelocityCurve::Linear, 1.0F},
        {kestrel::VelocityCurve::Power, 2.0F},
    }};

    for (const auto& cfg : configs) {
        std::array<double, 6> bypass_peaks{};
        std::array<double, 6> scaled_peaks{};
        std::array<float, 6> gvals{};
        for (std::size_t i = 0U; i < vels.size(); ++i) {
            std::size_t zb = 99U;
            std::size_t zs = 99U;
            bypass_peaks[i] = measure_peak(vels[i], {kestrel::VelocityCurve::Bypass, 1.0F}, zb);
            scaled_peaks[i] = measure_peak(vels[i], cfg, zs);
            require(zb == expected_zone[i] && zs == expected_zone[i],
                    "VC-05 discrete layer selection must remain unchanged");
            require(kestrel::evaluate_velocity_gain(vels[i], cfg, gvals[i]) ==
                        kestrel::PlaybackErrorCode::None,
                    "VC-05 evaluate_velocity_gain failed");
            require_near(scaled_peaks[i], bypass_peaks[i] * static_cast<double>(gvals[i]), 1e-5,
                         "VC-05 output peak must match layer_peak_bypass * g_vel");
        }

        // VC-16: intra-layer velocity gain ratios (1->42, 43->84, 85->127)
        require_near(scaled_peaks[1] / scaled_peaks[0],
                     static_cast<double>(gvals[1]) / static_cast<double>(gvals[0]),
                     1e-5, "VC-16 intra-layer ratio 1->42");
        require_near(scaled_peaks[3] / scaled_peaks[2],
                     static_cast<double>(gvals[3]) / static_cast<double>(gvals[2]),
                     1e-5, "VC-16 intra-layer ratio 43->84");
        require_near(scaled_peaks[5] / scaled_peaks[4],
                     static_cast<double>(gvals[5]) / static_cast<double>(gvals[4]),
                     1e-5, "VC-16 intra-layer ratio 85->127");

        // VC-16: cross-layer peak amplitude steps (42->43, 84->85) — amplitude only
        const double exp_step_42_43 =
            (bypass_peaks[2] / bypass_peaks[1]) * (static_cast<double>(gvals[2]) / static_cast<double>(gvals[1]));
        const double exp_step_84_85 =
            (bypass_peaks[4] / bypass_peaks[3]) * (static_cast<double>(gvals[4]) / static_cast<double>(gvals[3]));
        require_near(scaled_peaks[2] / scaled_peaks[1], exp_step_42_43, 1e-5,
                     "VC-16 cross-layer amplitude step 42->43");
        require_near(scaled_peaks[4] / scaled_peaks[3], exp_step_84_85, 1e-5,
                     "VC-16 cross-layer amplitude step 84->85");
    }

    std::cout << "[PASS] VC-05, VC-16 (amplitude-only layer boundaries)\n";
}

void test_vc06_vc07_vc08_vc15_gain_lifetime_and_bypass_bits(const std::filesystem::path& dir) {
    write_float32_wav(dir / "tone.wav", 48000U, 1U, std::vector<float>(64U, 0.5F));
    auto z = make_zone("z0", "g0", "tone.wav", 1U, 127U, -6.0F);
    z.loop.enabled = true;
    z.loop.end_frame = 64U;
    auto zr = make_zone("zr", "gr", "tone.wav", 1U, 127U, 0.0F);

    const auto m = make_manifest(
        "vc_gain",
        {make_group("g0", 3.0F, 0.0F, kestrel::ArticulationType::Normal),
         make_group("gr", 0.0F, 0.0F, kestrel::ArticulationType::Release)},
        {z, zr});
    const auto bank = kestrel::load_sample_bank(m, dir, kse_test_budget());
    require(bank.ok(), "VC-06 bank failed");
    const auto sel = kestrel::ZoneSelector::create_bounded(m);
    require(sel.ok(), "VC-06 selector failed");

    // VC-06: Exact F-07 double-precision combined zone + group + velocity gain
    {
        kestrel::VoiceEngineConfig ecfg;
        ecfg.sample_rate = 48000.0;
        ecfg.max_voices = 1U;
        ecfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(ecfg);
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 64U);
        require(on.status == kestrel::VoiceEventStatus::Ok, "VC-06 note_on failed");
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        const kestrel::VelocityCurveConfig vcfg{kestrel::VelocityCurve::Power, 2.0F};
        kestrel::SampleCursor c{};
        require(kestrel::initialize_sample_cursor(c, *snap, *bank.bank, vcfg) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-06 init failed");
        float vel_gain = 0.0F;
        require(kestrel::evaluate_velocity_gain(64U, vcfg, vel_gain) == kestrel::PlaybackErrorCode::None,
                "VC-06 eval failed");
        const float expected = static_cast<float>(
            std::pow(10.0, (-6.0 + 3.0) / 20.0) * static_cast<double>(vel_gain));
        require_near(c.linear_gain, expected, 1e-5, "VC-06 combined F-07 gain");
    }

    // VC-07: Mid-voice immutability & hard-cut steal replacement
    {
        kestrel::VoiceEngineConfig ecfg;
        ecfg.sample_rate = 48000.0;
        ecfg.max_voices = 1U;
        ecfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
        auto eng = kestrel::VoiceEngine::create(ecfg);
        const auto on1 = eng.engine->note_on(*sel.selector, 0U, 60U, 32U);
        require(on1.status == kestrel::VoiceEventStatus::Ok, "VC-07 on1 failed");
        std::vector<kestrel::SampleCursor> cursors(1U);
        std::vector<float> env(16U), out_l(16U), out_r(16U);
        const kestrel::VelocityCurveConfig vcfg{kestrel::VelocityCurve::Linear, 1.0F};
        require(kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr, vcfg) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-07 block 1 failed");
        const std::uint32_t gain_bits_1 = std::bit_cast<std::uint32_t>(cursors[0].linear_gain);
        require(kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr, vcfg) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-07 block 2 failed");
        require(std::bit_cast<std::uint32_t>(cursors[0].linear_gain) == gain_bits_1,
                "VC-07 active voice gain must remain immutable across blocks");

        // Steal with velocity 127
        const auto on2 = eng.engine->note_on(*sel.selector, 0U, 62U, 127U);
        require(on2.status == kestrel::VoiceEventStatus::Ok && on2.stolen.has_value(),
                "VC-07 steal note_on failed");
        require(kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr, vcfg) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-07 block 3 failed");
        const double exp_127 = std::pow(10.0, (-6.0 + 3.0) / 20.0);
        require_near(cursors[0].linear_gain, exp_127, 1e-5,
                     "VC-07 stolen voice must immediately adopt new velocity gain");
    }

    // VC-08: CC64-deferred Release-articulation preserves originating note-on velocity
    {
        kestrel::VoiceEngineConfig ecfg;
        ecfg.sample_rate = 48000.0;
        ecfg.max_voices = 2U;
        ecfg.use_damper_when_sustain_down = true;
        ecfg.trigger_release_articulation = true;
        ecfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 10.0F};
        ecfg.release_articulation_envelope = {.attack_ms = 0.0F, .release_ms = 10.0F};
        auto eng = kestrel::VoiceEngine::create(ecfg);
        require(eng.ok(), "VC-08 engine failed");
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 64U);
        require(on.status == kestrel::VoiceEventStatus::Ok, "VC-08 note_on failed");
        (void)eng.engine->set_sustain(0U, 127U);
        (void)eng.engine->note_off(0U, 60U);
        const auto rel = eng.engine->set_sustain(0U, 0U);
        require(rel.release_trigger_spawned_count == 1U, "VC-08 expected 1 deferred release voice");

        bool found_release_voice = false;
        const kestrel::VelocityCurveConfig vcfg{kestrel::VelocityCurve::Power, 2.0F};
        for (std::size_t s = 0U; s < 2U; ++s) {
            const auto snap = eng.engine->voice_snapshot_at_slot(s);
            if (snap.has_value() && snap->is_one_shot) {
                found_release_voice = true;
                require(snap->note_on_velocity == 64U, "VC-08 release voice must keep vel 64");
                kestrel::SampleCursor c{};
                require(kestrel::initialize_sample_cursor(c, *snap, *bank.bank, vcfg) ==
                            kestrel::PlaybackErrorCode::None,
                        "VC-08 release cursor init failed");
                const double expected = std::pow(64.0 / 127.0, 2.0);
                require_near(c.linear_gain, expected, 1e-5,
                             "VC-08 release voice must receive originating velocity gain");
            }
        }
        require(found_release_voice, "VC-08 missing release voice snapshot");
    }

    // VC-15: Exact Bypass bit-pattern preservation (0-ULP) — cursor-level AND rendered-frame level
    {
        // Supplementary cursor-level checks (retained)
        for (const std::uint8_t vel : {std::uint8_t{1U}, std::uint8_t{64U}, std::uint8_t{127U}}) {
            kestrel::VoiceEngineConfig ecfg;
            ecfg.sample_rate = 48000.0;
            ecfg.max_voices = 1U;
            ecfg.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
            auto eng = kestrel::VoiceEngine::create(ecfg);
            const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, vel);
            const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
            const float legacy_gain = std::pow(
                10.0F, (snap->zone.zone_gain_db + snap->zone.group_gain_db) / 20.0F);
            kestrel::SampleCursor c{};
            require(kestrel::initialize_sample_cursor(
                        c, *snap, *bank.bank, {kestrel::VelocityCurve::Bypass, 1.0F}) ==
                        kestrel::PlaybackErrorCode::None,
                    "VC-15 bypass init failed");
            require(std::bit_cast<std::uint32_t>(c.linear_gain) ==
                        std::bit_cast<std::uint32_t>(legacy_gain),
                    "VC-15 Bypass cursor.linear_gain must be bit-exact to legacy float expression");
        }

        // Rendered-frame 0-ULP comparison against independent pre-DSP-002 baseline formula
        // (1df373823b42add434cb32e7df5637e5d0d886ce:src/sample_cursor.cpp)
        constexpr std::size_t kCmpFrames = 64U;
        std::vector<float> wave(kCmpFrames);
        for (std::size_t i = 0U; i < kCmpFrames; ++i) {
            wave[i] = static_cast<float>(
                0.70 * std::sin(2.0 * std::numbers::pi * 3.0 * static_cast<double>(i) /
                                static_cast<double>(kCmpFrames)));
        }
        write_float32_wav(dir / "vc15_wave.wav", 48000U, 1U, wave);

        struct GainPair { float zone_db; float group_db; };
        const std::array<GainPair, 6> gain_pairs = {{
            {0.0F, 0.0F},
            {-6.0F, 0.0F},
            {0.0F, 3.0F},
            {-6.0F, 3.0F},
            {6.0F, -9.5F},
            {-12.0F, 18.0F},
        }};
        const std::array<std::uint8_t, 4> cmp_vels = {1U, 42U, 64U, 127U};
        const std::array<float, 2> cmp_pans = {0.0F, -0.35F};

        std::size_t configs_checked = 0U;
        std::size_t frames_compared = 0U;
        for (const auto& gp : gain_pairs) {
            for (const float pan : cmp_pans) {
                auto vz = make_zone("zv", "gv", "vc15_wave.wav", 1U, 127U, gp.zone_db);
                vz.pan = pan;
                vz.loop.enabled = true;
                vz.loop.start_frame = 0U;
                vz.loop.end_frame = kCmpFrames;
                const auto vm = make_manifest("vc15", {make_group("gv", gp.group_db, 0.0F)}, {vz});
                const auto vbank = kestrel::load_sample_bank(vm, dir, kse_test_budget());
                require(vbank.ok(), "VC-15 bank load failed");
                const auto vsel = kestrel::ZoneSelector::create_bounded(vm);
                require(vsel.ok(), "VC-15 selector build failed");

                // Independent pre-DSP-002 gain & pan calculation (no VelocityCurve calls)
                const float legacy_base_gain = std::pow(10.0F, (gp.zone_db + gp.group_db) / 20.0F);
                const float legacy_pan = std::clamp(pan + 0.0F, -1.0F, 1.0F);
                const double legacy_angle =
                    (static_cast<double>(legacy_pan) + 1.0) * (std::numbers::pi / 4.0);
                const float legacy_mono_l = static_cast<float>(std::cos(legacy_angle));
                const float legacy_mono_r = static_cast<float>(std::sin(legacy_angle));

                for (const std::uint8_t vel : cmp_vels) {
                    kestrel::VoiceEngineConfig ecfg;
                    ecfg.sample_rate = 48000.0;
                    ecfg.max_voices = 1U;
                    ecfg.default_envelope = {
                        .attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
                    auto eng = kestrel::VoiceEngine::create(ecfg);
                    require(eng.ok(), "VC-15 engine failed");
                    const auto on = eng.engine->note_on(*vsel.selector, 0U, 60U, vel);
                    require(on.status == kestrel::VoiceEventStatus::Ok, "VC-15 note_on failed");

                    std::vector<kestrel::SampleCursor> cursors(1U);
                    std::vector<float> env(kCmpFrames), out_l(kCmpFrames), out_r(kCmpFrames);
                    require(kestrel::render_active_voices_block(
                                *eng.engine, *vbank.bank, cursors, env, out_l, out_r,
                                kestrel::InterpolationMode::Linear, nullptr,
                                {kestrel::VelocityCurve::Bypass, 1.0F}) ==
                                kestrel::PlaybackErrorCode::None,
                            "VC-15 rendered-frame bypass render failed");

                    for (std::size_t f = 0U; f < kCmpFrames; ++f) {
                        const float legacy_scaled = wave[f] * legacy_base_gain * 1.0F;
                        const float legacy_l = 0.0F + (legacy_scaled * legacy_mono_l);
                        const float legacy_r = 0.0F + (legacy_scaled * legacy_mono_r);
                        require(std::bit_cast<std::uint32_t>(out_l[f]) ==
                                    std::bit_cast<std::uint32_t>(legacy_l),
                                "VC-15 left frame must be 0-ULP bit-exact to pre-DSP-002 reference");
                        require(std::bit_cast<std::uint32_t>(out_r[f]) ==
                                    std::bit_cast<std::uint32_t>(legacy_r),
                                "VC-15 right frame must be 0-ULP bit-exact to pre-DSP-002 reference");
                        ++frames_compared;
                    }
                    ++configs_checked;
                }
            }
        }
        std::cout << "[PASS] VC-15 rendered-frame bit-exact: " << configs_checked
                  << " configs, " << frames_compared << " stereo frames ("
                  << (frames_compared * 2U) << " float32 samples), 0 ULP mismatches\n";
    }

    std::cout << "[PASS] VC-06, VC-07, VC-08, VC-15\n";
}

void test_vc09_vc10_vc12_vc13_vc14_validation_rt_and_compat(const std::filesystem::path& dir) {
    write_float32_wav(dir / "val.wav", 48000U, 1U, std::vector<float>(64U, 0.25F));
    const auto m = make_manifest("vc_val", {make_group("g")}, {make_zone("z", "g", "val.wav")});
    const auto bank = kestrel::load_sample_bank(m, dir, kse_test_budget());
    require(bank.ok(), "VC-09 bank failed");
    const auto sel = kestrel::ZoneSelector::create_bounded(m);
    require(sel.ok(), "VC-09 selector failed");

    const std::array<kestrel::VelocityCurveConfig, 8> bad_cfgs = {{
        {static_cast<kestrel::VelocityCurve>(99U), 1.0F},
        {kestrel::VelocityCurve::Bypass, std::numeric_limits<float>::quiet_NaN()},
        {kestrel::VelocityCurve::Linear, std::numeric_limits<float>::infinity()},
        {kestrel::VelocityCurve::Power, -std::numeric_limits<float>::infinity()},
        {kestrel::VelocityCurve::Power, 0.0F},
        {kestrel::VelocityCurve::Power, -1.0F},
        {kestrel::VelocityCurve::Power, 0.0999F},
        {kestrel::VelocityCurve::Power, 4.0001F},
    }};

    // VC-09: evaluate_velocity_gain() rejects invalid configs and velocities, leaves out_gain untouched
    for (const auto& bcfg : bad_cfgs) {
        float sentinel = -123.0F;
        require(kestrel::evaluate_velocity_gain(64U, bcfg, sentinel) ==
                    kestrel::PlaybackErrorCode::InvalidVelocityCurve,
                "VC-09 expected InvalidVelocityCurve");
        require(sentinel == -123.0F, "VC-09 out_gain must remain unchanged on error");
    }
    for (const std::uint8_t bad_v : {std::uint8_t{0U}, std::uint8_t{128U}, std::uint8_t{255U}}) {
        float sentinel = -123.0F;
        require(kestrel::evaluate_velocity_gain(bad_v, {kestrel::VelocityCurve::Bypass, 1.0F}, sentinel) ==
                    kestrel::PlaybackErrorCode::InvalidVelocity,
                "VC-09 expected InvalidVelocity on bad midi_velocity");
        require(sentinel == -123.0F, "VC-09 out_gain must remain unchanged on InvalidVelocity");
    }

    // VC-09: valid boundary gammas 0.1F and 4.0F accepted
    {
        float g = 0.0F;
        require(kestrel::evaluate_velocity_gain(64U, {kestrel::VelocityCurve::Power, 0.1F}, g) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-09 gamma=0.1F must be accepted");
        require(kestrel::evaluate_velocity_gain(64U, {kestrel::VelocityCurve::Power, 4.0F}, g) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-09 gamma=4.0F must be accepted");
    }

    // VC-09: unconditional velocity check in initialize_sample_cursor() even for Bypass
    {
        kestrel::VoiceSnapshot bad_snap{};
        bad_snap.active = true;
        bad_snap.voice_id = 1U;
        bad_snap.note_on_velocity = 0U;
        kestrel::SampleCursor c{};
        require(kestrel::initialize_sample_cursor(c, bad_snap, *bank.bank) ==
                    kestrel::PlaybackErrorCode::InvalidVelocity,
                "VC-09 active snapshot velocity=0 must fail even in Bypass");
    }

    // VC-12 Scenario A: Zero active voices, non-empty sentinel output buffers
    {
        kestrel::VoiceEngineConfig ecfg;
        ecfg.sample_rate = 48000.0;
        ecfg.max_voices = 1U;
        auto eng = kestrel::VoiceEngine::create(ecfg);
        require(eng.engine->active_voice_count() == 0U, "VC-12A expected 0 active voices");
        kestrel::SampleCursor sentinel_cursor{};
        sentinel_cursor.voice_id = 42U;
        sentinel_cursor.linear_gain = 0.77F;
        std::vector<kestrel::SampleCursor> cursors = {sentinel_cursor};
        std::vector<float> env(8U, 0.0F);
        std::vector<float> out_l(8U, -9.5F);
        std::vector<float> out_r(8U, 8.25F);
        for (const auto& bcfg : bad_cfgs) {
            require(kestrel::render_active_voices_block(
                        *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                        kestrel::InterpolationMode::Linear, nullptr, bcfg) ==
                        kestrel::PlaybackErrorCode::InvalidVelocityCurve,
                    "VC-12A expected InvalidVelocityCurve with zero active voices");
            require(cursor_bit_equal(cursors[0], sentinel_cursor),
                    "VC-12A cursor must remain unchanged on error");
            for (std::size_t i = 0U; i < 8U; ++i) {
                require(out_l[i] == -9.5F && out_r[i] == 8.25F,
                        "VC-12A sentinel output buffers must remain unchanged");
            }
        }
    }

    // VC-12 Scenario B: Zero output frames, empty output spans
    {
        kestrel::VoiceEngineConfig ecfg;
        ecfg.sample_rate = 48000.0;
        ecfg.max_voices = 1U;
        auto eng = kestrel::VoiceEngine::create(ecfg);
        kestrel::SampleCursor sentinel_cursor{};
        sentinel_cursor.voice_id = 77U;
        sentinel_cursor.linear_gain = 0.33F;
        std::vector<kestrel::SampleCursor> cursors = {sentinel_cursor};
        std::vector<float> env;
        std::span<float> empty_l;
        std::span<float> empty_r;
        for (const auto& bcfg : bad_cfgs) {
            require(kestrel::render_active_voices_block(
                        *eng.engine, *bank.bank, cursors, env, empty_l, empty_r,
                        kestrel::InterpolationMode::Linear, nullptr, bcfg) ==
                        kestrel::PlaybackErrorCode::InvalidVelocityCurve,
                    "VC-12B expected InvalidVelocityCurve with zero output frames");
            require(cursor_bit_equal(cursors[0], sentinel_cursor),
                    "VC-12B cursor must remain unchanged on error");
        }
    }

    // VC-13: Invalid gamma with ALREADY initialized active cursor
    {
        kestrel::VoiceEngineConfig ecfg;
        ecfg.sample_rate = 48000.0;
        ecfg.max_voices = 1U;
        auto eng = kestrel::VoiceEngine::create(ecfg);
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 100U);
        require(on.status == kestrel::VoiceEventStatus::Ok, "VC-13 note_on failed");
        std::vector<kestrel::SampleCursor> cursors(1U);
        std::vector<float> env(8U), out_l(8U), out_r(8U);
        require(kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr,
                    {kestrel::VelocityCurve::Linear, 1.0F}) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-13 initial valid block failed");
        const kestrel::SampleCursor saved = cursors[0];
        for (const float bad_gamma : {std::numeric_limits<float>::quiet_NaN(),
                                      std::numeric_limits<float>::infinity(),
                                      0.05F, 5.0F}) {
            std::fill(out_l.begin(), out_l.end(), 1.25F);
            std::fill(out_r.begin(), out_r.end(), -1.25F);
            require(kestrel::render_active_voices_block(
                        *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                        kestrel::InterpolationMode::Linear, nullptr,
                        {kestrel::VelocityCurve::Power, bad_gamma}) ==
                        kestrel::PlaybackErrorCode::InvalidVelocityCurve,
                    "VC-13 must reject invalid gamma even on initialized cursor");
            require(cursor_bit_equal(cursors[0], saved),
                    "VC-13 cursor must remain unchanged on error");
            require(out_l[0] == 1.25F && out_r[0] == -1.25F,
                    "VC-13 output buffers must remain unchanged on error");
        }
    }

    // VC-10 & VC-14: Zero RT allocations, 48-byte SampleCursor, and legacy 3/6/7/8-arg call compatibility
    {
        if constexpr (sizeof(std::size_t) == 8U) {
            static_assert(sizeof(kestrel::SampleCursor) == 48U);
        }
        kestrel::VoiceEngineConfig ecfg;
        ecfg.sample_rate = 48000.0;
        ecfg.max_voices = 1U;
        auto eng = kestrel::VoiceEngine::create(ecfg);
        const auto on = eng.engine->note_on(*sel.selector, 0U, 60U, 96U);
        const auto snap = eng.engine->voice_snapshot_at_slot(on.slot_index);
        std::vector<kestrel::SampleCursor> cursors(1U);
        std::vector<float> env(64U), out_l(64U), out_r(64U);

        // VC-14: legacy call sites
        require(kestrel::initialize_sample_cursor(cursors[0], *snap, *bank.bank) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-14 3-arg initialize_sample_cursor failed");
        require(kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-14 6-arg render_active_voices_block failed");
        require(kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-14 7-arg render_active_voices_block failed");
        require(kestrel::render_active_voices_block(
                    *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr) ==
                    kestrel::PlaybackErrorCode::None,
                "VC-14 8-arg render_active_voices_block failed");

        // VC-10: zero RT allocations under Linear and Power(gamma = 2.0)
        {
            ScopedNoAllocations guard;
            require(kestrel::render_active_voices_block(
                        *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                        kestrel::InterpolationMode::Linear, nullptr,
                        {kestrel::VelocityCurve::Linear, 1.0F}) ==
                        kestrel::PlaybackErrorCode::None,
                    "VC-10 linear render failed");
            require(kestrel::render_active_voices_block(
                        *eng.engine, *bank.bank, cursors, env, out_l, out_r,
                        kestrel::InterpolationMode::Linear, nullptr,
                        {kestrel::VelocityCurve::Power, 2.0F}) ==
                        kestrel::PlaybackErrorCode::None,
                    "VC-10 power render failed");
        }
        require(g_allocation_count.load(std::memory_order_relaxed) == 0U,
                "VC-10 render must perform zero allocations");
    }

    std::cout << "[PASS] VC-09, VC-10, VC-12 (A & B), VC-13, VC-14\n";
}

} // namespace

int main() {
    try {
        TempDir tmp("kestrel-velocity-curve-tests");
        test_vc01_vc02_vc04_analytic_monotonicity_and_equiv();
        test_vc05_vc16_g05_layers_and_boundaries(tmp.path);
        test_vc06_vc07_vc08_vc15_gain_lifetime_and_bypass_bits(tmp.path);
        test_vc09_vc10_vc12_vc13_vc14_validation_rt_and_compat(tmp.path);
        std::cout << "kestrel_velocity_curve_tests: all tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_velocity_curve_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}

#include "kestrel/offline_renderer.hpp"

#include "kestrel/audio_buffer.hpp"
#include "kestrel/convolution_ir.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/sample_bank.hpp"
static kestrel::GlobalAudioMemoryBudget& kse_test_budget() { static kestrel::GlobalAudioMemoryBudget b; return b; }
#include "kestrel/wav_reader.hpp"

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
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::atomic<bool> g_track_bytes{false};
std::atomic<std::size_t> g_largest_alloc{0U};

struct ScopedLargestAllocTracker final {
    ScopedLargestAllocTracker() noexcept {
        g_largest_alloc.store(0U, std::memory_order_relaxed);
        g_track_bytes.store(true, std::memory_order_relaxed);
    }
    ~ScopedLargestAllocTracker() noexcept {
        g_track_bytes.store(false, std::memory_order_relaxed);
    }
    [[nodiscard]] std::size_t largest_alloc() const noexcept {
        return g_largest_alloc.load(std::memory_order_relaxed);
    }
};

} // namespace

#if defined(__GNUC__) || defined(__clang__)
#define KESTREL_NOINLINE __attribute__((noinline))
#else
#define KESTREL_NOINLINE
#endif

KESTREL_NOINLINE void* operator new(const std::size_t size) {
    if (g_track_bytes.load(std::memory_order_relaxed)) {
        std::size_t prev = g_largest_alloc.load(std::memory_order_relaxed);
        while (size > prev && !g_largest_alloc.compare_exchange_weak(
                                  prev, size, std::memory_order_relaxed)) {
        }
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
        append_u32_le(bytes, std::bit_cast<std::uint32_t>(s));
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
    kestrel::InstrumentManifest manifest;
    manifest.schema_version = 1U;
    manifest.instrument.id = id;
    manifest.groups = std::move(groups);
    manifest.zones = std::move(zones);
    return manifest;
}

kestrel::GroupDefinition make_group(
    const std::string& id,
    const kestrel::ArticulationType art = kestrel::ArticulationType::Normal,
    const float gain_db = 0.0F,
    const float pan = 0.0F) {
    kestrel::GroupDefinition group;
    group.id = id;
    group.name = id;
    group.articulation = art;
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
    const std::uint8_t root_key,
    const std::uint8_t vel_low = 1U,
    const std::uint8_t vel_high = 127U) {
    kestrel::ZoneDefinition zone;
    zone.id = id;
    zone.group_id = group_id;
    zone.sample_path = sample_path;
    zone.key_low = key_low;
    zone.key_high = key_high;
    zone.root_key = root_key;
    zone.velocity_low = vel_low;
    zone.velocity_high = vel_high;
    return zone;
}

kestrel::MidiSequence make_midi(
    const std::uint16_t ppqn,
    const std::uint64_t end_tick,
    std::vector<kestrel::MidiEvent> events,
    const std::uint32_t tempo_us = 500000U) {
    kestrel::MidiSequence seq;
    seq.ppqn = ppqn;
    seq.end_tick = end_tick;
    seq.tempo_events = {kestrel::MidiTempoEvent{0U, tempo_us}};
    seq.events = std::move(events);
    return seq;
}

kestrel::MidiEvent note_on(
    const std::uint64_t tick,
    const std::uint8_t ch,
    const std::uint8_t key,
    const std::uint8_t vel,
    const std::uint64_t seq = 0U) {
    return kestrel::MidiEvent{tick, 0U, seq, kestrel::MidiEventType::NoteOn, ch, key, vel};
}

kestrel::MidiEvent note_off(
    const std::uint64_t tick,
    const std::uint8_t ch,
    const std::uint8_t key,
    const std::uint64_t seq = 0U) {
    return kestrel::MidiEvent{tick, 0U, seq, kestrel::MidiEventType::NoteOff, ch, key, 0U};
}

kestrel::MidiEvent cc64(
    const std::uint64_t tick,
    const std::uint8_t ch,
    const std::uint8_t val,
    const std::uint64_t seq = 0U) {
    return kestrel::MidiEvent{tick, 0U, seq, kestrel::MidiEventType::SustainPedal, ch, 64U, val};
}

void test_config_and_mismatch(const std::filesystem::path& root) {
    write_float32_wav(root / "c.wav", 48000U, 1U, {0.5F, 0.5F});
    const auto m = make_manifest("inst-cfg", {make_group("g")}, {make_zone("z", "g", "c.wav", 60U, 60U, 60U)});
    const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
    require(bank.ok(), "load_sample_bank failed");
    const auto midi = make_midi(480U, 10U, {});

    auto bad_cfg = kestrel::OfflineRenderConfig{};
    bad_cfg.voice_config.sample_rate = 44100.0;
    require(
        kestrel::render_midi_to_buffer(m, *bank.bank, midi, bad_cfg).error.code ==
            kestrel::RenderErrorCode::InvalidConfig,
        "44.1 kHz config must fail");

    bad_cfg = {};
    bad_cfg.block_size = 0U;
    require(
        kestrel::render_midi_to_buffer(m, *bank.bank, midi, bad_cfg).error.code ==
            kestrel::RenderErrorCode::InvalidConfig,
        "block_size=0 must fail");

    bad_cfg = {};
    bad_cfg.block_size = kestrel::kMaxRenderBlockSize + 1U;
    require(
        kestrel::render_midi_to_buffer(m, *bank.bank, midi, bad_cfg).error.code ==
            kestrel::RenderErrorCode::InvalidConfig,
        "block_size>max must fail");

    bad_cfg = {};
    bad_cfg.max_render_frames = kestrel::kMaxRenderFrames + 1U;
    require(
        kestrel::render_midi_to_buffer(m, *bank.bank, midi, bad_cfg).error.code ==
            kestrel::RenderErrorCode::InvalidConfig,
        "max_render_frames>max must fail");

    bad_cfg = {};
    bad_cfg.max_buffer_render_frames = kestrel::kMaxBufferRenderFrames + 1U;
    require(
        kestrel::render_midi_to_buffer(m, *bank.bank, midi, bad_cfg).error.code ==
            kestrel::RenderErrorCode::InvalidConfig,
        "max_buffer_render_frames>max must fail");

    bad_cfg = {};
    bad_cfg.max_tail_frames = kestrel::kMaxTailFrames + 1U;
    require(
        kestrel::render_midi_to_buffer(m, *bank.bank, midi, bad_cfg).error.code ==
            kestrel::RenderErrorCode::InvalidConfig,
        "max_tail_frames>max must fail");

    // SampleBank / manifest mismatch
    const auto other_m = make_manifest("other-id", {make_group("g")}, {make_zone("z", "g", "c.wav", 60U, 60U, 60U)});
    require(
        kestrel::render_midi_to_buffer(other_m, *bank.bank, midi).error.code ==
            kestrel::RenderErrorCode::SampleBankMismatch,
        "mismatched manifest must fail with SampleBankMismatch");
}

void test_scheduling_velocity_pan_pitch_and_loop(const std::filesystem::path& root) {
    // Soft layer = 0.25F, loud layer = 0.75F, stereo unity = (0.5F, -0.25F), 24 kHz ramp = [0,1,2,3]
    write_float32_wav(root / "soft.wav", 48000U, 1U, {0.25F, 0.25F, 0.25F, 0.25F});
    write_float32_wav(root / "loud.wav", 48000U, 1U, {0.75F, 0.75F, 0.75F, 0.75F});
    write_float32_wav(root / "stereo.wav", 48000U, 2U, {0.5F, -0.25F, 0.5F, -0.25F});
    write_float32_wav(root / "ramp24.wav", 24000U, 1U, {0.0F, 1.0F, 2.0F, 3.0F});

    auto z_soft = make_zone("zs", "gn", "soft.wav", 60U, 60U, 60U, 1U, 64U);
    auto z_loud = make_zone("zl", "gn", "loud.wav", 60U, 60U, 60U, 65U, 127U);
    auto z_st = make_zone("zst", "gn", "stereo.wav", 62U, 62U, 62U);
    auto z_ramp = make_zone("zr", "gn", "ramp24.wav", 64U, 64U, 64U);
    z_ramp.loop.enabled = true;
    z_ramp.loop.start_frame = 0U;
    z_ramp.loop.end_frame = 4U;

    const auto m = make_manifest(
        "inst-core", {make_group("gn")}, {z_soft, z_loud, z_st, z_ramp});
    const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
    require(bank.ok(), "core fixture bank failed");

    // PPQN=480, tempo=480,000 us => 1 tick = 48 frames exactly!
    const auto midi = make_midi(
        480U,
        4U, // 4 ticks = 192 frames
        {
            note_on(0U, 0U, 60U, 50U, 0U),  // soft layer at frame 0
            note_off(1U, 0U, 60U, 1U),       // off at frame 48
            note_on(1U, 0U, 60U, 100U, 2U),  // loud layer at frame 48 (same-tick NoteOff->NoteOn)
            note_off(2U, 0U, 60U, 3U),       // off at frame 96
            note_on(2U, 0U, 62U, 100U, 4U),  // stereo unity at frame 96
            note_off(3U, 0U, 62U, 5U),       // off at frame 144
            note_on(3U, 0U, 64U, 100U, 6U),  // looping 24 kHz ramp at frame 144
        },
        480000U);

    kestrel::OfflineRenderConfig cfg{};
    cfg.block_size = 16U;
    cfg.max_tail_frames = 10U;
    cfg.voice_config.sample_rate = 48000.0;
    cfg.voice_config.max_voices = 8U;
    cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};

    const auto buf_res = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(buf_res.ok(), "render_midi_to_buffer failed");
    require(buf_res.report->eot_frame == 192U, "eot_frame must be 192");

    const double pan_c = std::sqrt(0.5);
    require_near(buf_res.buffer->sample(0U, 0U), 0.25 * pan_c, 1e-6, "soft velocity zone mismatch");
    require_near(buf_res.buffer->sample(0U, 48U), 0.75 * pan_c, 1e-6, "loud velocity zone mismatch");
    require_near(buf_res.buffer->sample(0U, 96U), 0.5, 1e-6, "stereo L unity mismatch");
    require_near(buf_res.buffer->sample(1U, 96U), -0.25, 1e-6, "stereo R unity mismatch");
    // 24 kHz ramp at root key (phase_increment = 0.5): 144->0.0, 145->0.5, 146->1.0
    require_near(buf_res.buffer->sample(0U, 144U), 0.0, 1e-6, "ramp frame 144 mismatch");
    require_near(buf_res.buffer->sample(0U, 145U), 0.5 * pan_c, 1e-6, "ramp frame 145 mismatch");
    require_near(buf_res.buffer->sample(0U, 146U), 1.0 * pan_c, 1e-6, "ramp frame 146 mismatch");

    // Bit-exact repeat-render determinism
    const auto buf_res2 = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(buf_res2.ok(), "repeat render failed");
    require(buf_res.buffer->frame_count() == buf_res2.buffer->frame_count(), "repeat frame count mismatch");
    for (std::size_t f = 0U; f < buf_res.buffer->frame_count(); ++f) {
        require(
            std::bit_cast<std::uint32_t>(buf_res.buffer->sample(0U, f)) ==
                std::bit_cast<std::uint32_t>(buf_res2.buffer->sample(0U, f)),
            "repeat render L must be bit-exact");
        require(
            std::bit_cast<std::uint32_t>(buf_res.buffer->sample(1U, f)) ==
                std::bit_cast<std::uint32_t>(buf_res2.buffer->sample(1U, f)),
            "repeat render R must be bit-exact");
    }

    // Streaming WAV file matches in-memory buffer bit-for-bit after KSE-002 decode round-trip!
    const std::filesystem::path wav_out = root / "core.wav";
    const auto file_res = kestrel::render_midi_to_wav_file(m, *bank.bank, midi, wav_out, cfg);
    require(file_res.ok(), "render_midi_to_wav_file failed");
    require(file_res.report->rendered_frames == buf_res.report->rendered_frames,
            "file rendered_frames must match buffer");

    const auto decoded = kestrel::decode_wav_file(wav_out);
    require(decoded.ok(), "decode_wav_file round-trip failed");
    require(decoded.metadata->frame_count == buf_res.buffer->frame_count(), "WAV frame_count mismatch");
    for (std::size_t f = 0U; f < buf_res.buffer->frame_count(); ++f) {
        require(
            std::bit_cast<std::uint32_t>(decoded.buffer->sample(0U, f)) ==
                std::bit_cast<std::uint32_t>(buf_res.buffer->sample(0U, f)),
            "WAV L must be bit-identical to buffer render");
        require(
            std::bit_cast<std::uint32_t>(decoded.buffer->sample(1U, f)) ==
                std::bit_cast<std::uint32_t>(buf_res.buffer->sample(1U, f)),
            "WAV R must be bit-identical to buffer render");
    }
}

void test_sustain_eot_release_articulation_and_stealing(const std::filesystem::path& root) {
    write_float32_wav(root / "main.wav", 48000U, 1U, {0.4F, 0.4F, 0.4F, 0.4F});
    write_float32_wav(root / "rel.wav", 48000U, 1U, {-0.6F, -0.6F, -0.6F, -0.6F});

    auto zm = make_zone("zm", "gm", "main.wav", 60U, 60U, 60U);
    zm.loop.enabled = true;
    zm.loop.start_frame = 0U;
    zm.loop.end_frame = 4U;
    auto zr = make_zone("zr", "gr", "rel.wav", 60U, 60U, 60U);
    zr.loop.enabled = true;
    zr.loop.start_frame = 0U;
    zr.loop.end_frame = 4U;

    const auto m = make_manifest(
        "inst-eot",
        {make_group("gm", kestrel::ArticulationType::Normal),
         make_group("gr", kestrel::ArticulationType::Release)},
        {zm, zr});
    const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
    require(bank.ok(), "EOT fixture bank failed");

    // Hold CC64 down at tick 0, note_on at tick 0, note_off at tick 1 (deferred by sustain!).
    // EOT at tick 2 (96 frames) releases sustain and spawns one-shot Release-articulation voice!
    const auto midi = make_midi(
        480U,
        2U,
        {
            cc64(0U, 0U, 127U, 0U),
            note_on(0U, 0U, 60U, 100U, 1U),
            note_off(1U, 0U, 60U, 2U),
        },
        480000U);

    kestrel::OfflineRenderConfig cfg{};
    cfg.block_size = 32U;
    cfg.max_tail_frames = 200U;
    cfg.voice_config.sample_rate = 48000.0;
    cfg.voice_config.max_voices = 4U;
    cfg.voice_config.trigger_release_articulation = true;
    cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
    cfg.voice_config.release_articulation_envelope = {.attack_ms = 0.0F, .release_ms = 1.0F}; // 48 frames

    const auto res = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(res.ok(), "EOT release-articulation render failed");
    require(res.report->eot_frame == 96U, "EOT frame mismatch");
    require(res.report->tail_frames >= 48U && res.report->tail_frames <= 64U,
            "expected 48-frame one-shot release tail rounded up to block boundary (32)");
    // Before EOT, main voice is positive. After EOT, negative release-articulation voice plays for 48 frames.
    require(res.buffer->sample(0U, 50U) > 0.0F, "sustain-deferred main voice must stay active before EOT");
    require(res.buffer->sample(0U, 96U) < 0.0F, "release-articulation voice must trigger at EOT");
    require(res.buffer->sample(0U, 96U + 46U) < 0.0F, "release-articulation voice must still be audible before end");
    require(res.buffer->sample(0U, 96U + 47U) == 0.0F, "release-articulation voice must reach zero at frame 48");
    require(res.buffer->sample(0U, 96U + 48U) == 0.0F, "tail after Idle must be silent");

    // Overlapping polyphony & hard-cut voice stealing
    const auto steal_midi = make_midi(
        480U,
        1U,
        {
            note_on(0U, 0U, 60U, 100U, 0U),
            note_on(0U, 0U, 60U, 100U, 1U),
            note_on(0U, 0U, 60U, 100U, 2U),
        },
        480000U);
    cfg.voice_config.max_voices = 2U;
    cfg.voice_config.trigger_release_articulation = false;
    const auto steal_res = kestrel::render_midi_to_buffer(m, *bank.bank, steal_midi, cfg);
    require(steal_res.ok(), "voice steal render failed");
    require(steal_res.report->peak_active_voices == 2U, "peak_active_voices must cap at 2");
    require(steal_res.report->stolen_voice_count == 1U, "expected 1 stolen voice");
}

void test_limits_nonfinite_and_cleanup(const std::filesystem::path& root) {
    write_float32_wav(root / "one.wav", 48000U, 1U, {1.0F, 1.0F});
    auto z = make_zone("z", "g", "one.wav", 60U, 60U, 60U);
    z.gain_db = 760.0F; // 6 voices overflow float32 -> NonFiniteOutput
    const auto m = make_manifest("inst-lim", {make_group("g")}, {z});
    const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
    require(bank.ok(), "limits fixture bank failed");

    // DurationLimitExceeded
    kestrel::OfflineRenderConfig cfg{};
    cfg.max_render_frames = 10U;
    cfg.voice_config.sample_rate = 48000.0;
    const auto long_midi = make_midi(480U, 10U, {}, 480000U); // 480 frames > 10
    require(
        kestrel::render_midi_to_buffer(m, *bank.bank, long_midi, cfg).error.code ==
            kestrel::RenderErrorCode::DurationLimitExceeded,
        "expected DurationLimitExceeded");

    // MemoryBudgetExceeded for in-memory buffer render
    cfg = {};
    cfg.max_buffer_render_frames = 10U;
    cfg.voice_config.sample_rate = 48000.0;
    const auto buf_lim_midi = make_midi(480U, 1U, {}, 480000U); // 48 frames > 10
    require(
        kestrel::render_midi_to_buffer(m, *bank.bank, buf_lim_midi, cfg).error.code ==
            kestrel::RenderErrorCode::MemoryBudgetExceeded,
        "expected MemoryBudgetExceeded");

    // NonFiniteOutput removes partial WAV file
    cfg = {};
    cfg.block_size = 4U;
    cfg.max_tail_frames = 0U;
    cfg.voice_config.sample_rate = 48000.0;
    cfg.voice_config.max_voices = 6U;
    cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
    std::vector<kestrel::MidiEvent> six;
    for (std::uint64_t i = 0U; i < 6U; ++i) {
        six.push_back(note_on(0U, 0U, 60U, 100U, i));
    }
    const auto ovf_midi = make_midi(480U, 1U, std::move(six), 480000U);
    const std::filesystem::path ovf_path = root / "overflow.wav";
    const auto ovf_res = kestrel::render_midi_to_wav_file(m, *bank.bank, ovf_midi, ovf_path, cfg);
    require(ovf_res.error.code == kestrel::RenderErrorCode::NonFiniteOutput,
            "expected NonFiniteOutput on 6-voice float32 sum overflow");
    require(!std::filesystem::exists(ovf_path), "partial WAV file must be removed on NonFiniteOutput");

    // Missing output directory -> OutputWriteFailed
    const std::filesystem::path bad_path = root / "no_such_dir" / "out.wav";
    const auto bad_res = kestrel::render_midi_to_wav_file(m, *bank.bank, make_midi(480U, 1U, {}, 480000U), bad_path, cfg);
    require(bad_res.error.code == kestrel::RenderErrorCode::OutputWriteFailed,
            "expected OutputWriteFailed for missing directory");
}

void test_zero_frame_and_single_allocation_output(const std::filesystem::path& root) {
    write_float32_wav(root / "tone.wav", 48000U, 1U, {0.25F, 0.25F, 0.25F, 0.25F});
    auto z = make_zone("z", "g", "tone.wav", 60U, 60U, 60U);
    z.loop.enabled = true;
    z.loop.start_frame = 0U;
    z.loop.end_frame = 4U;
    const auto m = make_manifest("inst-r1", {make_group("g")}, {z});
    const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
    require(bank.ok(), "R1 fixture bank failed");

    // R1-02: Zero-duration MIDI sequence must not throw on either API.
    const auto zero_midi = make_midi(480U, 0U, {}, 500000U);
    const auto zero_buf = kestrel::render_midi_to_buffer(m, *bank.bank, zero_midi);
    require(zero_buf.ok(), "zero-frame render_midi_to_buffer must succeed without throwing");
    require(zero_buf.buffer->frame_count() == 0U && zero_buf.buffer->channel_count() == 0U,
            "zero-frame AudioBuffer must be default-constructed (0x0)");
    require(zero_buf.report->rendered_frames == 0U && zero_buf.report->eot_frame == 0U &&
            zero_buf.report->tail_frames == 0U,
            "zero-frame report counts must all be zero");

    const std::filesystem::path zero_wav = root / "zero.wav";
    const auto zero_file = kestrel::render_midi_to_wav_file(m, *bank.bank, zero_midi, zero_wav);
    require(zero_file.ok(), "zero-frame render_midi_to_wav_file must succeed");
    require(zero_file.report->rendered_frames == 0U && zero_file.report->eot_frame == 0U &&
            zero_file.report->tail_frames == 0U,
            "zero-frame file report counts must all be zero");
    require(std::filesystem::file_size(zero_wav) == 56U,
            "zero-frame WAV output must be exactly a 56-byte header");

    // R1-01: Single exact-sized AudioBuffer allocation (zero duplicate full-song vectors).
    // PPQN=480, tempo=480,000 us => 1 tick = 48 frames. 500 ticks = 24,000 frames => 192,000 B output.
    const auto big_midi = make_midi(
        480U,
        500U,
        {note_on(0U, 0U, 60U, 100U, 0U), note_off(500U, 0U, 60U, 1U)},
        480000U);
    kestrel::OfflineRenderConfig cfg{};
    cfg.block_size = 128U;
    cfg.max_tail_frames = 0U;
    cfg.voice_config.sample_rate = 48000.0;
    cfg.voice_config.max_voices = 4U;
    cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};

    std::size_t largest = 0U;
    kestrel::OfflineRenderResult big_res;
    {
        ScopedLargestAllocTracker tracker;
        big_res = kestrel::render_midi_to_buffer(m, *bank.bank, big_midi, cfg);
        largest = tracker.largest_alloc();
    }
    require(big_res.ok(), "R1-01 render failed");
    require(big_res.report->rendered_frames == 24000U, "expected 24,000 rendered frames");
    require(big_res.buffer->frame_count() == 24000U, "buffer frame count must match rendered_frames");
    // Exact output = 24,000 * 2 * 4 = 192,000 B. Allow <= 64 B for STL big-alloc padding.
    constexpr std::size_t kExpectedOutputBytes = 24000U * 2U * 4U;
    require(largest >= kExpectedOutputBytes && largest <= kExpectedOutputBytes + 64U,
            "largest allocation must be the single exact-sized AudioBuffer");
}

void test_interpolation_mode_config_forwarding_and_validation(const std::filesystem::path& root) {
    write_float32_wav(root / "im_sine.wav", 48000U, 1U, {0.0F, 0.5F, 1.0F, 0.5F, 0.0F, -0.5F, -1.0F, -0.5F});
    auto z = make_zone("z", "g", "im_sine.wav", 60U, 60U, 60U);
    z.loop.enabled = true;
    z.loop.start_frame = 0U;
    z.loop.end_frame = 8U;
    const auto m = make_manifest("im_test", {make_group("g")}, {z});
    const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
    require(bank.ok(), "im_test bank failed");
    const auto midi = make_midi(480U, 16U, {note_on(0U, 0U, 60U, 100U, 0U)}, 320000U); // 32 fpt

    kestrel::OfflineRenderConfig cfg{};
    require(cfg.interpolation_mode == kestrel::InterpolationMode::Linear,
            "OfflineRenderConfig default interpolation_mode must be Linear");
    cfg.block_size = 16U;
    cfg.max_tail_frames = 0U;
    cfg.voice_config.sample_rate = 48000.0;
    cfg.voice_config.max_voices = 1U;
    cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};

    const auto lin = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(lin.ok(), "Linear config render failed");

    cfg.interpolation_mode = kestrel::InterpolationMode::CubicHermite4;
    const auto her = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(her.ok(), "CubicHermite4 config render failed");
    require(her.report->rendered_frames == lin.report->rendered_frames, "frame counts must match");

    cfg.interpolation_mode = static_cast<kestrel::InterpolationMode>(255U);
    const auto bad = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(!bad.ok() && bad.error.code == kestrel::RenderErrorCode::InvalidConfig,
            "invalid interpolation_mode must return InvalidConfig");
}

void test_velocity_curve_config_forwarding_and_validation(const std::filesystem::path& root) {
    write_float32_wav(root / "vc_sine.wav", 48000U, 1U, std::vector<float>(16U, 0.5F));
    auto z = make_zone("z", "g", "vc_sine.wav", 60U, 60U, 60U);
    z.loop.enabled = true;
    z.loop.start_frame = 0U;
    z.loop.end_frame = 16U;
    const auto m = make_manifest("vc_test", {make_group("g")}, {z});
    const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
    require(bank.ok(), "vc_test bank failed");
    const auto midi = make_midi(480U, 16U, {note_on(0U, 0U, 60U, 64U, 0U)}, 320000U);

    kestrel::OfflineRenderConfig cfg{};
    require(cfg.velocity_config.curve == kestrel::VelocityCurve::Bypass,
            "OfflineRenderConfig default velocity_config.curve must be Bypass");
    require(cfg.velocity_config.gamma == kestrel::kDefaultVelocityGamma,
            "OfflineRenderConfig default velocity_config.gamma must be 1.0F");
    cfg.block_size = 16U;
    cfg.max_tail_frames = 0U;
    cfg.voice_config.sample_rate = 48000.0;
    cfg.voice_config.max_voices = 1U;
    cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};

    const auto bypass_res = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(bypass_res.ok(), "Bypass render failed");

    cfg.velocity_config = {kestrel::VelocityCurve::Power, 2.0F};
    const auto power_res = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(power_res.ok(), "Power(2.0) render failed");
    const double ratio =
        static_cast<double>(power_res.buffer->channel_data(0U)[0U]) /
        static_cast<double>(bypass_res.buffer->channel_data(0U)[0U]);
    const double expected_ratio = std::pow(64.0 / 127.0, 2.0);
    require(std::fabs(ratio - expected_ratio) <= 1e-5,
            "OfflineRenderConfig velocity_config must forward Power(2.0) scaling");

    // Invalid curve enum and invalid gamma (even under Bypass)
    cfg.velocity_config = {static_cast<kestrel::VelocityCurve>(99U), 1.0F};
    const auto bad_curve = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(!bad_curve.ok() && bad_curve.error.code == kestrel::RenderErrorCode::InvalidConfig,
            "invalid velocity curve must return InvalidConfig");

    cfg.velocity_config = {kestrel::VelocityCurve::Bypass, std::numeric_limits<float>::quiet_NaN()};
    const auto bad_gamma = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(!bad_gamma.ok() && bad_gamma.error.code == kestrel::RenderErrorCode::InvalidConfig,
            "invalid gamma under Bypass must return InvalidConfig");
}

void test_dsp007d_offline_renderer_convolution_tail_and_budget(const std::filesystem::path& root) {
    // 1-frame impulse sample so last nonzero voice output is at frame 0, then voice stops.
    const std::filesystem::path wav_path = root / "impulse1.wav";
    write_float32_wav(wav_path, 48000U, 1U, {1.0F});
    kestrel::ZoneDefinition z{};
    z.id = "z_imp";
    z.group_id = "g";
    z.sample_path = "impulse1.wav";
    z.key_low = 0U;
    z.key_high = 127U;
    z.root_key = 60U;
    z.loop.enabled = false;
    kestrel::InstrumentManifest m = make_manifest("dsp007d_render", {make_group("g")}, {z});
    m.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}});
    const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
    require(bank.ok(), "DSP-007d render bank failed");

    // Note on at tick 0, EOT at tick 1 (480 tpqn, 120 bpm -> ~500 frames before EOT, so voice finishes at frame 1)
    const auto midi = make_midi(
        480U,
        1U,
        {note_on(0U, 0U, 60U, 127U, 0U), note_off(1U, 0U, 60U, 0U)},
        500000U);

    kestrel::ConvolutionIrRegistry reg;
    kestrel::ConvolutionIrSource ir_src{};
    ir_src.interleaved_samples = {1.0F};
    ir_src.sample_rate = 48000U;
    ir_src.channel_count = 1U;
    ir_src.layout = kestrel::IrChannelLayout::Mono;
    const auto ir_res = kestrel::prepare_impulse_response(ir_src, reg);
    require(ir_res.ok(), "DSP-007d render IR prep failed");

    kestrel::OfflineRenderConfig cfg{};
    cfg.block_size = 128U;
    cfg.voice_config.sample_rate = 48000.0;
    cfg.voice_config.max_voices = 1U;
    cfg.voice_config.default_envelope = {0.0F, 0.0F, 1.0F, 0.0F};
    cfg.bus_config.enabled = true;
    kestrel::AuxBusDefinition aux{};
    aux.processing.id = "aux0";
    aux.convolution.enabled = true;
    aux.convolution.ir = ir_res.ir;
    cfg.bus_config.aux_buses.push_back(aux);
    kestrel::AuxSendDefinition send{};
    send.id = "s0";
    send.source_bus_id = "bus_1";
    send.destination_aux_id = "aux0";
    send.tap_point = kestrel::SendTapPoint::PreFader;
    send.enabled = true;
    cfg.bus_config.aux_sends.push_back(send);

    // Case A: Exact tail completion (last nonzero input at frame 0 -> last nonzero output at frame 512, total = 513 frames)
    cfg.max_tail_frames = 2000U;
    const auto exact_res = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(exact_res.ok(), "DSP-007d exact render failed");
    require(!exact_res.report->tail_budget_exhausted, "exact render must not set tail_budget_exhausted");
    require(exact_res.report->rendered_frames == 513U,
            "DSP-007d B=512 L_IR=1 block_size=128 must clamp to exact frame 513 with 0 trailing silence");
    require(std::fabs(exact_res.buffer->channel_data(0U)[512U]) > 0.5F,
            "DSP-007d frame 512 must contain the convolved impulse");

    // Case B: Exact budget match (tail_done == max_tail_frames with 0 remaining tail -> tail_budget_exhausted == false)
    cfg.max_tail_frames = exact_res.report->tail_frames;
    const auto boundary_res = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(boundary_res.ok(), "DSP-007d boundary render failed");
    require(!boundary_res.report->tail_budget_exhausted,
            "exact tail_done == max_tail_frames completion must keep tail_budget_exhausted == false");

    // Case C: Truncated by tail budget -> tail_budget_exhausted == true
    cfg.max_tail_frames = 10U;
    const auto trunc_res = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
    require(trunc_res.ok(), "DSP-007d truncated render failed");
    require(trunc_res.report->tail_budget_exhausted,
            "truncated convolution tail must set tail_budget_exhausted == true");

    // Case D: Multiple enabled convolution returns with different tail lengths + muted longer return + MIDI splits before EOT
    {
        kestrel::ConvolutionIrSource long_ir_src{};
        long_ir_src.interleaved_samples.assign(700U, 0.0F);
        long_ir_src.interleaved_samples[0U] = 0.5F;
        long_ir_src.interleaved_samples[699U] = 0.25F;
        long_ir_src.sample_rate = 48000U;
        long_ir_src.channel_count = 1U;
        long_ir_src.layout = kestrel::IrChannelLayout::Mono;
        const auto long_ir = kestrel::prepare_impulse_response(long_ir_src, reg);
        require(long_ir.ok(), "DSP-007d long IR prep failed");

        kestrel::ConvolutionIrSource muted_ir_src{};
        muted_ir_src.interleaved_samples.assign(2000U, 0.0F);
        muted_ir_src.interleaved_samples[1999U] = 0.5F;
        muted_ir_src.sample_rate = 48000U;
        muted_ir_src.channel_count = 1U;
        muted_ir_src.layout = kestrel::IrChannelLayout::Mono;
        const auto muted_ir = kestrel::prepare_impulse_response(muted_ir_src, reg);
        require(muted_ir.ok(), "DSP-007d muted IR prep failed");

        // Arbitrary MIDI split: note 1 at tick 0 (frame 0), note 2 at tick 1 (frame 4), EOT at tick 2 (frame 8)
        // With 480 tpqn and tempo 40000 us/beat -> 1 tick = 4 frames (48000 * 0.04 / 480 = 4 frames/tick)
        const auto split_midi = make_midi(
            480U,
            2U,
            {note_on(0U, 0U, 60U, 127U, 0U),
             note_off(1U, 0U, 60U, 0U),
             note_on(1U, 0U, 62U, 100U, 0U),
             note_off(2U, 0U, 62U, 0U)},
            40000U);

        kestrel::OfflineRenderConfig mcfg{};
        mcfg.block_size = 128U;
        mcfg.max_tail_frames = 5000U;
        mcfg.voice_config.sample_rate = 48000.0;
        mcfg.voice_config.max_voices = 2U;
        mcfg.voice_config.default_envelope = {0.0F, 0.0F, 1.0F, 0.0F};
        mcfg.bus_config.enabled = true;

        kestrel::AuxBusDefinition a0{};
        a0.processing.id = "aux_short";
        a0.convolution.enabled = true;
        a0.convolution.ir = ir_res.ir; // L_IR = 1
        kestrel::AuxBusDefinition a1{};
        a1.processing.id = "aux_long";
        a1.convolution.enabled = true;
        a1.convolution.ir = long_ir.ir; // L_IR = 700
        kestrel::AuxBusDefinition a2{};
        a2.processing.id = "aux_muted";
        a2.processing.muted = true;
        a2.convolution.enabled = true;
        a2.convolution.ir = muted_ir.ir; // L_IR = 2000 (muted -> ignored!)
        mcfg.bus_config.aux_buses = {a0, a1, a2};

        kestrel::AuxSendDefinition s0{"s0", "bus_1", "aux_short", 0.0F, kestrel::SendTapPoint::PreFader, true};
        kestrel::AuxSendDefinition s1{"s1", "bus_1", "aux_long", 0.0F, kestrel::SendTapPoint::PreFader, true};
        kestrel::AuxSendDefinition s2{"s2", "bus_1", "aux_muted", 0.0F, kestrel::SendTapPoint::PreFader, true};
        mcfg.bus_config.aux_sends = {s0, s1, s2};

        const auto multi_res = kestrel::render_midi_to_buffer(m, *bank.bank, split_midi, mcfg);
        require(multi_res.ok(), "DSP-007d multi-return render failed");
        require(!multi_res.report->tail_budget_exhausted, "multi-return exact render must not exhaust budget");
        // Last nonzero input at frame 4 (note 2 impulse) -> last nonzero output at 4 + 512 + 700 - 1 = 1215 -> 1216 frames
        require(multi_res.report->rendered_frames == 1216U,
                "multi-return render must clamp to exact longer non-muted return tail (frame 1216) with 0 trailing silence");
        require(std::fabs(multi_res.buffer->channel_data(0U)[1215U]) > 0.05F,
                "exact final frame 1215 of longer return must be non-zero");

        // Isolate aux_short only -> final nonzero frame 4 + 512 + 1 - 1 = 516 -> 517 frames
        kestrel::OfflineRenderConfig short_cfg = mcfg;
        short_cfg.bus_config.aux_buses = {a0};
        short_cfg.bus_config.aux_sends = {s0};
        const auto short_res = kestrel::render_midi_to_buffer(m, *bank.bank, split_midi, short_cfg);
        require(short_res.ok() && short_res.report->rendered_frames == 517U &&
                    std::fabs(short_res.buffer->channel_data(0U)[516U]) > 0.05F,
                "isolated short return must end at exact frame 516 (517 frames)");

        // Isolate aux_long only -> final nonzero frame 1215 -> 1216 frames
        kestrel::OfflineRenderConfig long_cfg = mcfg;
        long_cfg.bus_config.aux_buses = {a1};
        long_cfg.bus_config.aux_sends = {s1};
        const auto long_res = kestrel::render_midi_to_buffer(m, *bank.bank, split_midi, long_cfg);
        require(long_res.ok() && long_res.report->rendered_frames == 1216U &&
                    std::fabs(long_res.buffer->channel_data(0U)[1215U]) > 0.05F,
                "isolated long return must end at exact frame 1215 (1216 frames)");

        // Case E: Longest enabled return is muted -> shorter enabled return determines rendered length (517 frames)
        kestrel::OfflineRenderConfig muted_long_cfg = mcfg;
        muted_long_cfg.bus_config.aux_buses[1].processing.muted = true; // mute aux_long
        const auto muted_long_res = kestrel::render_midi_to_buffer(m, *bank.bank, split_midi, muted_long_cfg);
        require(muted_long_res.ok() && !muted_long_res.report->tail_budget_exhausted &&
                    muted_long_res.report->rendered_frames == 517U,
                "when longest return is muted, shorter active return must determine rendered length (517 frames)");
    }
}

void test_dsp007d_tail_budget_boundaries(const std::filesystem::path& root) {
    const std::filesystem::path wav_path = root / "budget_imp.wav";
    write_float32_wav(wav_path, 48000U, 1U, {1.0F});
    kestrel::ZoneDefinition z{};
    z.id = "z_b";
    z.group_id = "g";
    z.sample_path = "budget_imp.wav";
    z.key_low = 0U;
    z.key_high = 127U;
    z.root_key = 60U;
    z.loop.enabled = false;
    kestrel::InstrumentManifest m = make_manifest("dsp007d_budget", {make_group("g")}, {z});
    m.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}});
    const auto bank = kestrel::load_sample_bank(m, root, kse_test_budget());
    require(bank.ok(), "budget test bank failed");

    const auto midi = make_midi(
        480U, 1U, {note_on(0U, 0U, 60U, 127U, 0U), note_off(1U, 0U, 60U, 0U)}, 500000U);

    kestrel::ConvolutionIrRegistry reg;
    kestrel::ConvolutionIrSource ir_src{};
    ir_src.interleaved_samples = {1.0F};
    ir_src.sample_rate = 48000U;
    ir_src.channel_count = 1U;
    ir_src.layout = kestrel::IrChannelLayout::Mono;
    const auto ir_res = kestrel::prepare_impulse_response(ir_src, reg);
    require(ir_res.ok(), "budget IR prep failed");

    // 1. No active voices and no mixer tail at budget boundary (max_tail_frames = 0) -> tail_budget_exhausted == false
    {
        kestrel::OfflineRenderConfig cfg{};
        cfg.block_size = 128U;
        cfg.max_tail_frames = 0U;
        cfg.voice_config.sample_rate = 48000.0;
        cfg.voice_config.max_voices = 1U;
        cfg.voice_config.default_envelope = {0.0F, 0.0F, 1.0F, 0.0F};
        const auto res = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
        require(res.ok() && !res.report->tail_budget_exhausted,
                "budget=0 with no active voices and no mixer tail must keep tail_budget_exhausted == false");
    }

    // 2. Active voices remain when budget is exhausted (long-release looped voice, no mixer tail) -> true
    {
        const std::filesystem::path loop_wav = root / "budget_loop.wav";
        write_float32_wav(loop_wav, 48000U, 1U, std::vector<float>(64U, 0.5F));
        kestrel::ZoneDefinition zl = z;
        zl.sample_path = "budget_loop.wav";
        zl.loop.enabled = true;
        zl.loop.start_frame = 0U;
        zl.loop.end_frame = 64U;
        kestrel::InstrumentManifest ml = make_manifest("dsp007d_budget_v", {make_group("g")}, {zl});
        const auto bank_l = kestrel::load_sample_bank(ml, root, kse_test_budget());
        require(bank_l.ok(), "loop bank failed");

        kestrel::OfflineRenderConfig cfg{};
        cfg.block_size = 128U;
        cfg.max_tail_frames = 10U;
        cfg.voice_config.sample_rate = 48000.0;
        cfg.voice_config.max_voices = 1U;
        cfg.voice_config.default_envelope = {0.0F, 0.0F, 1.0F, 500.0F};
        const auto res = kestrel::render_midi_to_buffer(ml, *bank_l.bank, midi, cfg);
        require(res.ok() && res.report->tail_budget_exhausted,
                "active voices remaining at budget exhaustion must set tail_budget_exhausted == true");

        // 4. Both active voices and mixer tail remain when budget is exhausted -> true
        ml.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}});
        cfg.bus_config.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux0";
        aux.convolution.enabled = true;
        aux.convolution.ir = ir_res.ir;
        cfg.bus_config.aux_buses = {aux};
        cfg.bus_config.aux_sends = {{"s0", "bus_1", "aux0", 0.0F, kestrel::SendTapPoint::PreFader, true}};
        const auto res_both = kestrel::render_midi_to_buffer(ml, *bank_l.bank, midi, cfg);
        require(res_both.ok() && res_both.report->tail_budget_exhausted,
                "active voices + convolution tail remaining at budget exhaustion must set tail_budget_exhausted == true");
    }

    // 3 & 5. Convolution tail remains when budget is exhausted -> true; exact completion on budget -> false
    {
        kestrel::OfflineRenderConfig cfg{};
        cfg.block_size = 128U;
        cfg.max_tail_frames = 10U;
        cfg.voice_config.sample_rate = 48000.0;
        cfg.voice_config.max_voices = 1U;
        cfg.voice_config.default_envelope = {0.0F, 0.0F, 1.0F, 0.0F};
        cfg.bus_config.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux0";
        aux.convolution.enabled = true;
        aux.convolution.ir = ir_res.ir;
        cfg.bus_config.aux_buses = {aux};
        cfg.bus_config.aux_sends = {{"s0", "bus_1", "aux0", 0.0F, kestrel::SendTapPoint::PreFader, true}};

        const auto res_trunc = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
        require(res_trunc.ok() && res_trunc.report->tail_budget_exhausted,
                "convolution tail remaining at budget exhaustion must set tail_budget_exhausted == true");

        cfg.max_tail_frames = 5000U;
        const auto res_full = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
        require(res_full.ok(), "full conv render failed");
        cfg.max_tail_frames = res_full.report->tail_frames;
        const auto res_exact = kestrel::render_midi_to_buffer(m, *bank.bank, midi, cfg);
        require(res_exact.ok() && !res_exact.report->tail_budget_exhausted,
                "exact completion on budget boundary must keep tail_budget_exhausted == false");
    }
}

} // namespace

int main() {
    try {
        TempDir tmp("kestrel-offline-renderer-tests");
        test_config_and_mismatch(tmp.path);
        test_scheduling_velocity_pan_pitch_and_loop(tmp.path);
        test_sustain_eot_release_articulation_and_stealing(tmp.path);
        test_limits_nonfinite_and_cleanup(tmp.path);
        test_zero_frame_and_single_allocation_output(tmp.path);
        test_interpolation_mode_config_forwarding_and_validation(tmp.path);
        test_velocity_curve_config_forwarding_and_validation(tmp.path);
        test_dsp007d_offline_renderer_convolution_tail_and_budget(tmp.path);
        test_dsp007d_tail_budget_boundaries(tmp.path);
        std::cout << "kestrel_offline_renderer_tests: all tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_offline_renderer_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}

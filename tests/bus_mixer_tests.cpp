#include "kestrel/bus_mixer.hpp"
#include "kestrel/convolution_ir.hpp"
#include "kestrel/filter_svf.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/offline_renderer.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sample_cursor.hpp"
#include "kestrel/voice_engine.hpp"
#include "kestrel/wav_writer.hpp"
#include "kestrel/zone_selector.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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
#include <utility>
#include <vector>

namespace {

std::atomic<bool> g_track_allocations{false};
std::atomic<std::size_t> g_allocation_count{0U};
std::atomic<int> g_fail_next_allocation{0};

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
    const int failure = g_fail_next_allocation.exchange(0, std::memory_order_relaxed);
    if (failure == 1) throw std::bad_alloc();
    if (failure == 2) throw std::length_error("injected length error");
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

constexpr double kFs = kestrel::kFilterSampleRateHz;
constexpr double kButterworthQ = 0.7071067811865475244;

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

template <typename T>
[[nodiscard]] std::vector<std::uint8_t> snapshot_bytes(const std::span<const T> items) {
    std::vector<std::uint8_t> bytes(items.size() * sizeof(T), 0U);
    if (!items.empty()) {
        std::memcpy(bytes.data(), items.data(), bytes.size());
    }
    return bytes;
}

template <typename T>
[[nodiscard]] bool bytes_equal(const std::span<const T> items, const std::vector<std::uint8_t>& ref) {
    if (items.size() * sizeof(T) != ref.size()) {
        return false;
    }
    if (ref.empty()) {
        return true;
    }
    return std::memcmp(items.data(), ref.data(), ref.size()) == 0;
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

void write_test_wav(
    const std::filesystem::path& file_path,
    const std::vector<float>& left,
    const std::vector<float>& right) {
    const std::size_t ch_count = right.empty() ? 1U : 2U;
    kestrel::AudioBuffer buf(ch_count, left.size());
    for (std::size_t f = 0U; f < left.size(); ++f) {
        buf.set_sample(0U, f, left[f]);
        if (!right.empty()) {
            buf.set_sample(1U, f, right[f]);
        }
    }
    const kestrel::WavWriteResult res = kestrel::write_wav_float32_file(file_path, buf, 48000U);
    require(res.ok(), "write_wav_float32_file failed");
}

[[nodiscard]] std::vector<float> make_sine(
    const std::size_t frames,
    const double freq_hz,
    const float amp = 0.5F) {
    std::vector<float> out(frames, 0.0F);
    for (std::size_t i = 0U; i < frames; ++i) {
        out[i] = amp * static_cast<float>(
            std::sin(2.0 * std::numbers::pi * freq_hz * static_cast<double>(i) / kFs));
    }
    return out;
}

[[nodiscard]] std::vector<float> make_constant(const std::size_t frames, const float val) {
    return std::vector<float>(frames, val);
}

[[nodiscard]] kestrel::ZoneDefinition make_zone(
    const std::string& id,
    const std::string& group_id,
    const std::string& asset_path,
    const std::uint8_t key_low,
    const std::uint8_t key_high,
    const std::uint8_t root_key,
    const std::uint32_t frame_count) {
    kestrel::ZoneDefinition z{};
    z.id = id;
    z.group_id = group_id;
    z.sample_path = asset_path;
    z.sample_rate = 48000U;
    z.channel_count = std::uint16_t{1U};
    z.frame_count = frame_count;
    z.sample_end = frame_count;
    z.key_low = key_low;
    z.key_high = key_high;
    z.root_key = root_key;
    z.velocity_low = 1U;
    z.velocity_high = 127U;
    return z;
}

[[nodiscard]] kestrel::InstrumentManifest make_two_group_manifest(
    const std::string& bus_a = "bus_1",
    const std::string& bus_b = "bus_1",
    const std::uint32_t frame_count = 4096U) {
    kestrel::InstrumentManifest m{};
    m.instrument.id = "inst_bus_test";
    m.instrument.name = "Bus Test";
    m.asset_policy.require_relative_paths = true;

    kestrel::GroupDefinition ga{};
    ga.id = "grp_a";
    ga.name = "Group A";
    ga.output_bus = bus_a;
    m.groups.push_back(ga);

    kestrel::GroupDefinition gb{};
    gb.id = "grp_b";
    gb.name = "Group B";
    gb.output_bus = bus_b;
    m.groups.push_back(gb);

    m.zones.push_back(make_zone("z_a", "grp_a", "a.wav", 60U, 60U, 60U, frame_count));
    m.zones.push_back(make_zone("z_b", "grp_b", "b.wav", 64U, 64U, 64U, frame_count));
    return m;
}

[[nodiscard]] kestrel::MidiSequence make_note_seq(
    const std::uint8_t note,
    const std::uint64_t on_frame,
    const std::uint64_t off_frame,
    const std::uint8_t velocity = 127U) {
    kestrel::MidiSequence seq{};
    seq.ppqn = 24000U; // 500000 us/beat => 24000 frames/beat => 1 tick == 1 frame
    seq.end_tick = off_frame;
    seq.tempo_events.push_back(kestrel::MidiTempoEvent{0U, 500000U});
    seq.events.push_back(kestrel::MidiEvent{
        on_frame, 0U, 0U, kestrel::MidiEventType::NoteOn, 0U, note, velocity});
    seq.events.push_back(kestrel::MidiEvent{
        off_frame, 0U, 1U, kestrel::MidiEventType::NoteOff, 0U, note, 0U});
    return seq;
}

[[nodiscard]] kestrel::MidiSequence make_two_note_seq(
    const std::uint8_t note_a,
    const std::uint8_t note_b,
    const std::uint64_t off_frame) {
    kestrel::MidiSequence seq{};
    seq.ppqn = 24000U;
    seq.end_tick = off_frame;
    seq.tempo_events.push_back(kestrel::MidiTempoEvent{0U, 500000U});
    seq.events.push_back(kestrel::MidiEvent{0U, 0U, 0U, kestrel::MidiEventType::NoteOn, 0U, note_a, 127U});
    seq.events.push_back(kestrel::MidiEvent{0U, 0U, 1U, kestrel::MidiEventType::NoteOn, 0U, note_b, 127U});
    seq.events.push_back(kestrel::MidiEvent{off_frame, 0U, 2U, kestrel::MidiEventType::NoteOff, 0U, note_a, 0U});
    seq.events.push_back(kestrel::MidiEvent{off_frame, 0U, 3U, kestrel::MidiEventType::NoteOff, 0U, note_b, 0U});
    return seq;
}

[[nodiscard]] kestrel::SampleBank load_bank(
    const kestrel::InstrumentManifest& manifest,
    const std::filesystem::path& dir) {
    kestrel::SampleBankLoadResult res = kestrel::load_sample_bank(manifest, dir);
    require(res.ok(), res.error.message.c_str());
    return std::move(*res.bank);
}

[[nodiscard]] double compute_rms(const float* data, const std::size_t start, const std::size_t count) {
    double sum = 0.0;
    for (std::size_t i = 0U; i < count; ++i) {
        const double v = static_cast<double>(data[start + i]);
        sum += v * v;
    }
    return std::sqrt(sum / static_cast<double>(count));
}

[[nodiscard]] kestrel::RenderError render_offline(
    const kestrel::InstrumentManifest& manifest,
    const kestrel::SampleBank& bank,
    const kestrel::MidiSequence& midi,
    const kestrel::OfflineRenderConfig& config,
    kestrel::AudioBuffer& out_buf,
    kestrel::RenderReport& out_rep) {
    kestrel::OfflineRenderResult res = kestrel::render_midi_to_buffer(manifest, bank, midi, config);
    if (!res.ok()) {
        return res.error;
    }
    out_buf = std::move(*res.buffer);
    out_rep = *res.report;
    return kestrel::RenderError{};
}

void test_bus01_default_single_bus_zero_ulp() {
    TempDir dir("kestrel_bus01");
    write_test_wav(dir.path / "a.wav", make_sine(4096U, 1000.0, 0.4F), {});
    write_test_wav(dir.path / "b.wav", make_sine(4096U, 1500.0, 0.3F), {});

    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_1");
    const kestrel::SampleBank bank = load_bank(m, dir.path);
    const kestrel::MidiSequence seq = make_two_note_seq(60U, 64U, 2048U);

    kestrel::OfflineRenderConfig cfg_a{};
    cfg_a.bus_config.enabled = false;
    kestrel::AudioBuffer out_a;
    kestrel::RenderReport rep_a;
    const kestrel::RenderError err_a = render_offline(m, bank, seq, cfg_a, out_a, rep_a);
    require(err_a.code == kestrel::RenderErrorCode::None, err_a.message.c_str());

    kestrel::OfflineRenderConfig cfg_b{};
    cfg_b.bus_config.enabled = true;
    kestrel::AudioBuffer out_b;
    kestrel::RenderReport rep_b;
    const kestrel::RenderError err_b = render_offline(m, bank, seq, cfg_b, out_b, rep_b);
    require(err_b.code == kestrel::RenderErrorCode::None, err_b.message.c_str());

    require(out_a.frame_count() == out_b.frame_count(), "BUS-01 frame count mismatch");
    for (std::size_t f = 0U; f < out_a.frame_count(); ++f) {
        require(
            std::bit_cast<std::uint32_t>(out_a.sample(0U, f)) ==
                std::bit_cast<std::uint32_t>(out_b.sample(0U, f)) &&
            std::bit_cast<std::uint32_t>(out_a.sample(1U, f)) ==
                std::bit_cast<std::uint32_t>(out_b.sample(1U, f)),
            "BUS-01 expected 0-ULP identity between Case A and Case B");
    }
}

void test_bus02_bus03_multi_group_and_multi_bus() {
    TempDir dir("kestrel_bus02_03");
    write_test_wav(dir.path / "a.wav", make_constant(4096U, 0.25F), {});
    write_test_wav(dir.path / "b.wav", make_constant(4096U, 0.15F), {});

    {
        const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_1");
        const kestrel::SampleBank bank = load_bank(m, dir.path);
        const kestrel::MidiSequence seq = make_two_note_seq(60U, 64U, 1024U);

        kestrel::OfflineRenderConfig cfg{};
        cfg.voice_config.default_envelope.release_ms = 0.0F;
        cfg.bus_config.enabled = true;
        cfg.bus_config.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, -1.0F, false, {}});
        kestrel::AudioBuffer out;
        kestrel::RenderReport rep;
        require(render_offline(m, bank, seq, cfg, out, rep).code == kestrel::RenderErrorCode::None,
                "BUS-02 render failed");
        const double expected_l = (0.25 + 0.15) * std::cos(std::numbers::pi / 4.0);
        require_near(out.sample(0U, 100U), expected_l, 1e-6, "BUS-02 sum L mismatch");
        require_near(out.sample(1U, 100U), 0.0, 1e-7, "BUS-02 R mute mismatch");
    }

    {
        const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2");
        const kestrel::SampleBank bank = load_bank(m, dir.path);
        const kestrel::MidiSequence seq = make_two_note_seq(60U, 64U, 1024U);

        kestrel::OfflineRenderConfig cfg{};
        cfg.voice_config.default_envelope.release_ms = 0.0F;
        cfg.bus_config.enabled = true;
        cfg.bus_config.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, -1.0F, false, {}});
        cfg.bus_config.buses.push_back(kestrel::BusDefinition{"bus_2", 0.0F, 1.0F, false, {}});
        kestrel::AudioBuffer out;
        kestrel::RenderReport rep;
        require(render_offline(m, bank, seq, cfg, out, rep).code == kestrel::RenderErrorCode::None,
                "BUS-03 render failed");
        const double g_a = 0.25 * std::cos(std::numbers::pi / 4.0);
        const double g_b = 0.15 * std::sin(std::numbers::pi / 4.0);
        require_near(out.sample(0U, 100U), g_a, 1e-6, "BUS-03 bus_1 L mismatch");
        require_near(out.sample(1U, 100U), g_b, 1e-6, "BUS-03 bus_2 R mismatch");
    }
}

void test_bus04_bus05_bus06_plan_validation_and_limits() {
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_missing", "bus_1");
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    const auto res_unknown = kestrel::build_bus_routing_plan(m, cfg);
    require(!res_unknown.ok() && res_unknown.error.code == kestrel::BusMixerErrorCode::UnknownBusReference,
            "BUS-04 failed");

    const kestrel::InstrumentManifest m_ok = make_two_group_manifest("bus_1", "bus_1");
    cfg.buses = {
        kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}},
        kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}},
    };
    const auto res_dup = kestrel::build_bus_routing_plan(m_ok, cfg);
    require(!res_dup.ok() && res_dup.error.code == kestrel::BusMixerErrorCode::DuplicateIdentifier,
            "BUS-05 failed");

    kestrel::InstrumentManifest m256{};
    m256.instrument.id = "i";
    m256.instrument.name = "i";
    for (std::size_t g = 0U; g < 256U; ++g) {
        kestrel::GroupDefinition gd{};
        gd.id = "g_" + std::to_string(g);
        gd.output_bus = "bus_" + std::to_string((g % 8U) + 1U);
        m256.groups.push_back(gd);
    }
    cfg.buses.clear();
    for (std::size_t b = 1U; b <= 8U; ++b) {
        cfg.buses.push_back(kestrel::BusDefinition{"bus_" + std::to_string(b), 0.0F, 0.0F, false, {}});
    }
    require(kestrel::build_bus_routing_plan(m256, cfg).ok(), "BUS-06 8 buses / 256 groups should pass");

    cfg.buses.push_back(kestrel::BusDefinition{"bus_9", 0.0F, 0.0F, false, {}});
    require(kestrel::build_bus_routing_plan(m256, cfg).error.code == kestrel::BusMixerErrorCode::BusLimitExceeded,
            "BUS-06 9 buses should fail");
    cfg.buses.pop_back();

    kestrel::GroupDefinition g257{};
    g257.id = "g_256";
    g257.output_bus = "bus_1";
    m256.groups.push_back(g257);
    require(kestrel::build_bus_routing_plan(m256, cfg).error.code == kestrel::BusMixerErrorCode::GroupLimitExceeded,
            "BUS-06 257 groups should fail");
}

void test_dsp006_imp001_auxiliary_plan_validation() {
    kestrel::InstrumentManifest manifest = make_two_group_manifest("bus_1", "bus_1");
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.aux_buses.push_back(kestrel::AuxBusDefinition{kestrel::BusDefinition{"aux_a"}});

    const auto neutral = kestrel::build_bus_routing_plan(manifest, cfg);
    require(neutral.ok(), "IMP-001 neutral aux plan failed");
    require(neutral.plan->source_bus_count == 1U && neutral.plan->aux_bus_count == 1U &&
            neutral.plan->source_buses.size() == 1U && neutral.plan->aux_buses.size() == 1U,
            "IMP-001 source/aux domains mismatch");
    require(neutral.plan->use_legacy_fast_path && !neutral.plan->requires_aux_processing,
            "IMP-001 neutral aux definition must preserve legacy path");
    require(kestrel::AuxSendDefinition{}.gain_db == 0.0F &&
            kestrel::AuxSendDefinition{}.tap_point == kestrel::SendTapPoint::PreFader &&
            kestrel::AuxSendDefinition{}.enabled,
            "IMP-001 send API defaults mismatch");
    auto inactive = cfg;
    inactive.aux_sends = {{"off", "bus_1", "aux_a", 0.0F, kestrel::SendTapPoint::PreFader, false}};
    const auto inactive_plan = kestrel::build_bus_routing_plan(manifest, inactive);
    require(inactive_plan.ok() && inactive_plan.plan->use_legacy_fast_path &&
            !inactive_plan.plan->requires_aux_processing,
            "IMP-001 disabled send must not invalidate neutral legacy path");

    cfg.aux_sends = {
        kestrel::AuxSendDefinition{"pre", "bus_1", "aux_a", 0.0F, kestrel::SendTapPoint::PreFader, true},
        kestrel::AuxSendDefinition{"post", "bus_1", "aux_a", -6.0F, kestrel::SendTapPoint::PostFader, false},
    };
    const auto paired = kestrel::build_bus_routing_plan(manifest, cfg);
    require(paired.ok(), "IMP-001 paired pre/post routes should pass");
    require(paired.plan->source_bus_count == 1U && paired.plan->aux_bus_count == 1U &&
            paired.plan->sends.size() == 2U && paired.plan->sends[0].source_bus_index == 0U &&
            paired.plan->sends[0].aux_bus_index == 0U && paired.plan->requires_aux_processing &&
            !paired.plan->use_legacy_fast_path,
            "IMP-001 resolved send domains/eligibility mismatch");
    kestrel::BusMixerState untouched{};
    untouched.block_size = 77U;
    require(kestrel::allocate_bus_mixer_state(*paired.plan, 2U, 64U, untouched).code ==
                kestrel::BusMixerErrorCode::None && untouched.block_size == 64U &&
                untouched.aux_left.size() == 64U && untouched.aux_right.size() == 64U,
            "IMP-002 active aux plan must allocate stereo return scratch while remaining fail-closed for processing");

    auto bad = cfg;
    bad.aux_sends.push_back({"extra", "bus_1", "aux_a", 0.0F, kestrel::SendTapPoint::PreFader, false});
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::InvalidConfig,
            "IMP-001 per-table send capacity must reject third tuple");
    bad = cfg;
    bad.aux_sends[1].tap_point = kestrel::SendTapPoint::PreFader;
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::DuplicateIdentifier,
            "IMP-001 duplicate source/destination/tap must reject");
    bad = cfg;
    bad.aux_sends[1].source_bus_id = "aux_a";
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::UnknownBusReference,
            "IMP-001 aux send source role misuse must reject");
    bad = cfg;
    bad.aux_sends[1].destination_aux_id = "bus_1";
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::UnknownBusReference,
            "IMP-001 source send destination role misuse must reject");
    bad = cfg;
    bad.aux_sends[1].gain_db = std::numeric_limits<float>::infinity();
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::InvalidConfig,
            "IMP-001 disabled sends must validate gain");
    bad = cfg;
    bad.aux_sends[1].tap_point = static_cast<kestrel::SendTapPoint>(99U);
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::InvalidConfig,
            "IMP-001 disabled sends must validate tap enum");
    bad = cfg;
    bad.aux_sends[0].id = bad.aux_sends[1].id;
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::DuplicateIdentifier,
            "IMP-001 duplicate send ID must reject");
    bad = cfg;
    bad.aux_buses[0].processing.eq.bands[0].frequency_hz = std::numeric_limits<float>::quiet_NaN();
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::InvalidConfig,
            "IMP-001 disabled aux EQ must validate unconditionally");
    bad = cfg;
    bad.enabled = false;
    bad.aux_sends[0].enabled = false;
    bad.aux_sends[1].enabled = false;
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::InvalidConfig,
            "IMP-001 disabled mixer must reject aux configuration");

    bad = {};
    bad.enabled = true;
    bad.aux_buses.push_back(kestrel::AuxBusDefinition{kestrel::BusDefinition{"bus_1"}});
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::DuplicateIdentifier,
            "IMP-001 cross-role bus ID collision must reject");
    bad.aux_buses[0].processing.id = "aux_a";
    manifest = make_two_group_manifest("aux_a", "aux_a");
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::UnknownBusReference,
            "IMP-001 group-to-aux routing must reject");

    kestrel::InstrumentManifest override_manifest = make_two_group_manifest("old_bus", "old_bus");
    bad = {};
    bad.enabled = true;
    bad.buses.push_back(kestrel::BusDefinition{"new_bus"});
    bad.aux_buses.push_back(kestrel::AuxBusDefinition{kestrel::BusDefinition{"aux_a"}});
    bad.aux_sends.push_back({"stale", "old_bus", "aux_a", 0.0F, kestrel::SendTapPoint::PreFader, false});
    override_manifest.groups[0].output_bus = "new_bus";
    override_manifest.groups[1].output_bus = "new_bus";
    require(kestrel::build_bus_routing_plan(override_manifest, bad).error.code ==
                kestrel::BusMixerErrorCode::UnknownBusReference,
            "IMP-001 stale manifest source ID must reject under API override");

    bad = {};
    bad.enabled = true;
    bad.aux_buses.push_back(kestrel::AuxBusDefinition{kestrel::BusDefinition{"aux_non_neutral", 3.0F}});
    const auto non_neutral = kestrel::build_bus_routing_plan(make_two_group_manifest("bus_1", "bus_1"), bad);
    require(non_neutral.ok() && !non_neutral.plan->use_legacy_fast_path && non_neutral.plan->requires_aux_processing,
            "IMP-001 non-neutral aux must require routed processing");
    kestrel::BusMixerState non_neutral_state{};
    std::array<float, 64U> non_neutral_left{}, non_neutral_right{};
    require(kestrel::allocate_bus_mixer_state(*non_neutral.plan, 2U, 64U, non_neutral_state).code ==
                kestrel::BusMixerErrorCode::None &&
            kestrel::mix_and_process_buses(*non_neutral.plan, non_neutral_state,
                                           non_neutral_left, non_neutral_right) ==
                kestrel::BusMixerErrorCode::None,
            "IMP-003 non-neutral aux should process a silent return successfully");

    bad = {};
    bad.enabled = true;
    bad.buses = {kestrel::BusDefinition{"s0"}, kestrel::BusDefinition{"s1"}, kestrel::BusDefinition{"s2"},
                 kestrel::BusDefinition{"s3"}, kestrel::BusDefinition{"s4"}, kestrel::BusDefinition{"s5"},
                 kestrel::BusDefinition{"s6"}};
    manifest = make_two_group_manifest("s0", "s0");
    bad.aux_buses.push_back(kestrel::AuxBusDefinition{kestrel::BusDefinition{"a0"}});
    require(kestrel::build_bus_routing_plan(manifest, bad).ok(), "IMP-001 8 total buses must pass");
    bad.aux_buses.push_back(kestrel::AuxBusDefinition{kestrel::BusDefinition{"a1"}});
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::BusLimitExceeded,
            "IMP-001 9 total buses must reject");

    bad = {};
    bad.enabled = true;
    manifest = make_two_group_manifest("s0", "s0");
    for (int i = 0; i < 4; ++i) {
        bad.buses.push_back(kestrel::BusDefinition{"s" + std::to_string(i)});
        bad.aux_buses.push_back(kestrel::AuxBusDefinition{kestrel::BusDefinition{"a" + std::to_string(i)}});
    }
    for (int i = 0; i < 16; ++i) {
        const auto si = static_cast<std::size_t>(i / 4);
        const auto ai = static_cast<std::size_t>((i / 2) % 2);
        const auto tap = (i % 2 == 0) ? kestrel::SendTapPoint::PreFader : kestrel::SendTapPoint::PostFader;
        bad.aux_sends.push_back({"send" + std::to_string(i), "s" + std::to_string(si),
                                 "a" + std::to_string(ai), 0.0F, tap, false});
    }
    // Use four source buses and two aux returns: the per-table maximum is 16.
    bad.aux_buses.resize(2U);
    require(kestrel::build_bus_routing_plan(manifest, bad).ok(), "IMP-001 16 configured sends at capacity must pass");
    bad.aux_sends.push_back({"send16", "s0", "a0", 0.0F, kestrel::SendTapPoint::PreFader, false});
    require(kestrel::build_bus_routing_plan(manifest, bad).error.code == kestrel::BusMixerErrorCode::InvalidConfig,
            "IMP-001 17 configured sends must reject");
}

void test_bus07_bus08_bus33_isolation_and_leakage_proof() {
    TempDir dir("kestrel_bus07_08_33");
    write_test_wav(dir.path / "a.wav", make_sine(4096U, 4000.0, 0.4F), {});
    write_test_wav(dir.path / "b.wav", make_sine(4096U, 500.0, 0.4F), {});

    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2");
    const kestrel::SampleBank bank = load_bank(m, dir.path);

    kestrel::OfflineRenderConfig cfg{};
    cfg.max_tail_frames = 1024U;
    cfg.bus_config.enabled = true;
    cfg.bus_config.buses = {
        kestrel::BusDefinition{"bus_1", -3.0F, -0.5F, false, kestrel::StaticFilterConfig{true, kestrel::FilterMode::HighPass, 1200.0F, 1.0F}},
        kestrel::BusDefinition{"bus_2", 2.0F, 0.5F, false, kestrel::StaticFilterConfig{true, kestrel::FilterMode::LowPass, 2000.0F, 0.70710677F}},
    };
    cfg.bus_config.group_filters = {
        kestrel::GroupFilterSetting{"grp_a", kestrel::StaticFilterConfig{true, kestrel::FilterMode::LowPass, 800.0F, 1.2F}},
        kestrel::GroupFilterSetting{"grp_b", kestrel::StaticFilterConfig{false, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
    };

    kestrel::AudioBuffer out_ab, out_a, out_b;
    kestrel::RenderReport rep;
    require(render_offline(m, bank, make_two_note_seq(60U, 64U, 2048U), cfg, out_ab, rep).code == kestrel::RenderErrorCode::None,
            "BUS-33 combined failed");
    require(render_offline(m, bank, make_note_seq(60U, 0U, 2048U), cfg, out_a, rep).code == kestrel::RenderErrorCode::None,
            "BUS-33 solo A failed");
    require(render_offline(m, bank, make_note_seq(64U, 0U, 2048U), cfg, out_b, rep).code == kestrel::RenderErrorCode::None,
            "BUS-33 solo B failed");

    const auto sample_or_zero = [](const kestrel::AudioBuffer& buf, const std::size_t ch, const std::size_t f) {
        return f < buf.frame_count() ? buf.sample(ch, f) : 0.0F;
    };
    const std::size_t max_frames = std::max({out_ab.frame_count(), out_a.frame_count(), out_b.frame_count()});
    require(max_frames >= 2048U, "BUS-33 expected >= 2048 frames");
    for (std::size_t f = 0U; f < max_frames; ++f) {
        require_near(sample_or_zero(out_ab, 0U, f), sample_or_zero(out_a, 0U, f) + sample_or_zero(out_b, 0U, f), 1e-6, "BUS-33 L leakage");
        require_near(sample_or_zero(out_ab, 1U, f), sample_or_zero(out_a, 1U, f) + sample_or_zero(out_b, 1U, f), 1e-6, "BUS-33 R leakage");
    }

    const kestrel::InstrumentManifest m_same = make_two_group_manifest("bus_1", "bus_1");
    kestrel::OfflineRenderConfig cfg_same{};
    cfg_same.bus_config.enabled = true;
    cfg_same.bus_config.group_filters = {
        kestrel::GroupFilterSetting{"grp_a", kestrel::StaticFilterConfig{true, kestrel::FilterMode::LowPass, 400.0F, 2.0F}},
    };
    kestrel::OfflineRenderConfig cfg_clean{};
    cfg_clean.bus_config.enabled = false;
    kestrel::AudioBuffer out_b_filtered, out_b_clean;
    require(render_offline(m_same, bank, make_note_seq(64U, 0U, 2048U), cfg_same, out_b_filtered, rep).code == kestrel::RenderErrorCode::None,
            "BUS-07 filtered failed");
    require(render_offline(m_same, bank, make_note_seq(64U, 0U, 2048U), cfg_clean, out_b_clean, rep).code == kestrel::RenderErrorCode::None,
            "BUS-07 clean failed");
    for (std::size_t f = 0U; f < out_b_clean.frame_count(); ++f) {
        require(out_b_filtered.sample(0U, f) == out_b_clean.sample(0U, f) &&
                out_b_filtered.sample(1U, f) == out_b_clean.sample(1U, f),
                "BUS-07 group isolation failed");
    }

    kestrel::OfflineRenderConfig cfg_bus{};
    cfg_bus.bus_config.enabled = true;
    cfg_bus.bus_config.buses = {
        kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, kestrel::StaticFilterConfig{true, kestrel::FilterMode::HighPass, 5000.0F, 2.0F}},
        kestrel::BusDefinition{"bus_2", 0.0F, 0.0F, false, kestrel::StaticFilterConfig{}},
    };
    kestrel::AudioBuffer out_bus2;
    require(render_offline(m, bank, make_note_seq(64U, 0U, 2048U), cfg_bus, out_bus2, rep).code == kestrel::RenderErrorCode::None,
            "BUS-08 failed");
    for (std::size_t f = 0U; f < out_b_clean.frame_count(); ++f) {
        require(out_bus2.sample(0U, f) == out_b_clean.sample(0U, f) &&
                out_bus2.sample(1U, f) == out_b_clean.sample(1U, f),
                "BUS-08 bus isolation failed");
    }
}

void test_bus09_bus10_bus11_svf_response_and_stereo_isolation() {
    auto verify_svf_response = [](const bool test_bus_stage) {
        for (const kestrel::FilterMode mode :
             {kestrel::FilterMode::LowPass, kestrel::FilterMode::HighPass, kestrel::FilterMode::BandPass}) {
            const double fc = 1000.0;
            const double q = (mode == kestrel::FilterMode::BandPass) ? 2.5 : kButterworthQ;
            kestrel::InstrumentManifest m{};
            m.instrument.id = "svf";
            m.instrument.name = "svf";
            kestrel::GroupDefinition g{};
            g.id = "g1";
            g.output_bus = "bus_1";
            m.groups.push_back(g);

            kestrel::BusMixerConfig cfg{};
            cfg.enabled = true;
            const kestrel::StaticFilterConfig sf{true, mode, static_cast<float>(fc), static_cast<float>(q)};
            if (test_bus_stage) {
                cfg.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, sf});
            } else {
                cfg.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}});
                cfg.group_filters.push_back(kestrel::GroupFilterSetting{"g1", sf});
            }
            cfg.buses.push_back(kestrel::BusDefinition{"bus_2", 0.0F, 0.0F, true, {}});

            const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
            require(plan_res.ok() && !plan_res.plan->use_legacy_fast_path, "SVF plan failed");
            kestrel::BusMixerState state;
            require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 4096U, state).code == kestrel::BusMixerErrorCode::None,
                    "SVF alloc failed");

            const std::vector<float> sine_1k = make_sine(4096U, 1000.0, 0.5F);
            const std::vector<float> sine_5k = make_sine(4096U, 5000.0, 0.5F);
            const auto& src = (mode == kestrel::FilterMode::BandPass) ? sine_1k :
                              (mode == kestrel::FilterMode::LowPass ? sine_1k : sine_5k);
            if (test_bus_stage) {
                std::copy(src.begin(), src.end(), state.bus_left.begin());
                std::copy(src.begin(), src.end(), state.bus_right.begin());
            } else {
                std::copy(src.begin(), src.end(), state.group_left.begin());
                std::copy(src.begin(), src.end(), state.group_right.begin());
            }

            std::vector<float> out_l(4096U, 0.0F);
            std::vector<float> out_r(4096U, 0.0F);
            require(kestrel::mix_and_process_buses(*plan_res.plan, state, out_l, out_r) == kestrel::BusMixerErrorCode::None,
                    "SVF mix failed");

            const double in_rms = compute_rms(src.data(), 2048U, 2048U);
            const double out_rms = compute_rms(out_l.data(), 2048U, 2048U);
            const double gain_db = 20.0 * std::log10(out_rms / in_rms);
            if (mode == kestrel::FilterMode::BandPass) {
                require_near(gain_db, 0.0, 0.1, "BUS-09/10 BP peak gain out of 0.0 +/- 0.1 dB");
            } else if (mode == kestrel::FilterMode::LowPass) {
                require_near(gain_db, -3.0103, 0.25, "BUS-09/10 LP -3 dB corner mismatch");
            } else {
                require_near(gain_db, 0.0, 0.25, "BUS-09/10 HP passband mismatch");
            }

            kestrel::BusMixerState iso_state;
            require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 64U, iso_state).code == kestrel::BusMixerErrorCode::None,
                    "BUS-11 alloc failed");
            if (test_bus_stage) {
                iso_state.bus_left[0] = 1.0F;
            } else {
                iso_state.group_left[0] = 1.0F;
            }
            std::vector<float> il(64U, 0.0F), ir(64U, 0.0F);
            require(kestrel::mix_and_process_buses(*plan_res.plan, iso_state, il, ir) == kestrel::BusMixerErrorCode::None,
                    "BUS-11 mix failed");
            for (std::size_t f = 0U; f < 64U; ++f) {
                require(ir[f] == 0.0F, "BUS-11 stereo filter state leaked L into R");
            }
        }
    };

    verify_svf_response(false);
    verify_svf_response(true);
}

void test_bus12_bus15_bus32_gain_pan_mute() {
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2");

    struct PanCase { float pan; float gl; float gr; };
    const std::array<PanCase, 5> cases{{
        {-1.0F, 1.0F, 0.0F},
        {-0.5F, 1.0F, 0.5F},
        {0.0F, 1.0F, 1.0F},
        {0.5F, 0.5F, 1.0F},
        {1.0F, 0.0F, 1.0F},
    }};
    for (const PanCase& pc : cases) {
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        cfg.buses = {
            kestrel::BusDefinition{"bus_1", 6.0F, pc.pan, false, {}},
            kestrel::BusDefinition{"bus_2", -6.0F, 0.0F, true, {}},
        };
        const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
        require(plan_res.ok(), "BUS-32 plan failed");
        kestrel::BusMixerState state;
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 4U, state).code == kestrel::BusMixerErrorCode::None,
                "BUS-32 alloc failed");
        state.bus_left[0] = 0.5F;
        state.bus_right[0] = 0.0F;
        state.bus_left[4] = 1.0F;
        state.bus_right[4] = 1.0F;

        std::vector<float> ol(4U, 0.0F), or_(4U, 0.0F);
        require(kestrel::mix_and_process_buses(*plan_res.plan, state, ol, or_) == kestrel::BusMixerErrorCode::None,
                "BUS-32 mix failed");
        const float expected_g = static_cast<float>(std::pow(10.0, 6.0 / 20.0));
        require_near(ol[0], 0.5 * expected_g * pc.gl, 1e-5, "BUS-12/32 L gain/pan mismatch");
        require(or_[0] == 0.0F, "BUS-32 silent R isolation violated");
    }

    for (const float bad_gain : {-96.1F, 24.1F, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        cfg.buses = {kestrel::BusDefinition{"bus_1", bad_gain, 0.0F, true, {}}};
        require(kestrel::build_bus_routing_plan(m, cfg).error.code == kestrel::BusMixerErrorCode::InvalidConfig,
                "BUS-32 bad gain_db while muted must fail");
    }
    for (const float bad_pan : {-1.1F, 1.1F, std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::infinity()}) {
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        cfg.buses = {kestrel::BusDefinition{"bus_1", 0.0F, bad_pan, true, {}}};
        require(kestrel::build_bus_routing_plan(m, cfg).error.code == kestrel::BusMixerErrorCode::InvalidConfig,
                "BUS-32 bad pan while muted must fail");
    }
}

void test_bus14_no_rt_allocations() {
    TempDir dir("kestrel_bus14");
    write_test_wav(dir.path / "a.wav", make_sine(2048U, 440.0, 0.3F), {});
    write_test_wav(dir.path / "b.wav", make_sine(2048U, 660.0, 0.3F), {});
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2", 2048U);
    const kestrel::SampleBank bank = load_bank(m, dir.path);

    kestrel::VoiceEngineCreateResult eng_res = kestrel::VoiceEngine::create({48000.0, 16U});
    require(eng_res.ok(), "BUS-14 engine failed");
    kestrel::VoiceEngine& engine = *eng_res.engine;
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    require(sel_res.ok(), "BUS-14 selector failed");

    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {
        kestrel::BusDefinition{"bus_1", 0.0F, -0.5F, false, {true, kestrel::FilterMode::LowPass, 1200.0F, 1.0F}},
        kestrel::BusDefinition{"bus_2", -2.0F, 0.5F, false, {true, kestrel::FilterMode::HighPass, 400.0F, 1.0F}},
    };
    cfg.group_filters = {
        kestrel::GroupFilterSetting{"grp_a", {true, kestrel::FilterMode::BandPass, 800.0F, 1.5F}},
    };
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "BUS-14 plan failed");
    kestrel::BusMixerState mixer_state;
    require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 16U, 128U, mixer_state).code == kestrel::BusMixerErrorCode::None,
            "BUS-14 alloc failed");

    std::vector<kestrel::SampleCursor> cursors(16U);
    std::vector<kestrel::VoiceFilterState> vfs(16U);
    std::vector<float> env(128U, 0.0F), ol(128U, 0.0F), or_(128U, 0.0F);
    const kestrel::VoiceFilterConfig vfc{true, kestrel::FilterMode::LowPass, 2000.0F, 0.70710677F, 0.0F, 0.0F, 0.0F};
    require(engine.note_on(*sel_res.selector, 0U, 60U, 127U).status == kestrel::VoiceEventStatus::Ok, "BUS-14 note_on failed");

    {
        ScopedNoAllocations guard;
        const auto pb = kestrel::render_active_voices_routed(
            engine, bank, cursors, env, *plan_res.plan, mixer_state, 128U,
            kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc);
        require(pb == kestrel::PlaybackErrorCode::None, "BUS-14 render failed");
        const auto mix = kestrel::mix_and_process_buses(*plan_res.plan, mixer_state, ol, or_);
        require(mix == kestrel::BusMixerErrorCode::None, "BUS-14 mix failed");
        const bool tail = kestrel::has_pending_mixer_tail(*plan_res.plan, mixer_state);
        (void)tail;
    }
    require(g_allocation_count.load(std::memory_order_relaxed) == 0U, "BUS-14 RT allocations detected");
}

void test_bus16_bus17_non_finite_and_denormal() {
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2");
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {
        kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
        kestrel::BusDefinition{"bus_2", 0.0F, 0.0F, false, {}},
    };
    cfg.group_filters = {
        kestrel::GroupFilterSetting{"grp_a", {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
    };
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "BUS-16/17 plan failed");

    {
        kestrel::BusMixerState st;
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 2U, 16U, st).code == kestrel::BusMixerErrorCode::None,
                "BUS-16 alloc failed");
        st.group_left[0] = std::numeric_limits<float>::quiet_NaN();
        std::vector<float> ol(16U, 0.0F), or_(16U, 0.0F);
        require(kestrel::mix_and_process_buses(*plan_res.plan, st, ol, or_) == kestrel::BusMixerErrorCode::NonFiniteOutput,
                "BUS-16 NaN group buffer should fail");
    }

    {
        kestrel::BusMixerState st;
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 2U, 16U, st).code == kestrel::BusMixerErrorCode::None,
                "BUS-17 alloc failed");
        st.group_states[0].ch[0].ic1eq = 1e-35;
        st.group_states[0].ch[0].ic2eq = 1e-35;
        st.bus_states[0].ch[0].ic1eq = 1e-35;
        st.bus_states[0].ch[0].ic2eq = 1e-35;
        std::vector<float> ol(16U, 0.0F), or_(16U, 0.0F);
        require(kestrel::mix_and_process_buses(*plan_res.plan, st, ol, or_) == kestrel::BusMixerErrorCode::None,
                "BUS-17 mix failed");
        require(st.group_states[0].ch[0].ic1eq == 0.0 && st.group_states[0].ch[0].ic2eq == 0.0,
                "BUS-17 group denormal did not flush to 0.0");
        require(st.bus_states[0].ch[0].ic1eq == 0.0 && st.bus_states[0].ch[0].ic2eq == 0.0,
                "BUS-17 bus denormal did not flush to 0.0");
    }
}

void test_bus18_block_partition_invariance() {
    TempDir dir("kestrel_bus18");
    write_test_wav(dir.path / "a.wav", make_sine(4096U, 660.0, 0.4F), {});
    write_test_wav(dir.path / "b.wav", make_sine(4096U, 880.0, 0.4F), {});
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2");
    const kestrel::SampleBank bank = load_bank(m, dir.path);
    const kestrel::MidiSequence seq = make_two_note_seq(60U, 64U, 2048U);

    auto render_bs = [&](const std::size_t bs) {
        kestrel::OfflineRenderConfig cfg{};
        cfg.block_size = bs;
        cfg.max_tail_frames = 512U;
        cfg.bus_config.enabled = true;
        cfg.bus_config.buses = {
            kestrel::BusDefinition{"bus_1", -2.0F, -0.25F, false, {true, kestrel::FilterMode::LowPass, 1400.0F, 1.5F}},
            kestrel::BusDefinition{"bus_2", 1.5F, 0.5F, false, {true, kestrel::FilterMode::HighPass, 500.0F, 1.0F}},
        };
        cfg.bus_config.group_filters = {
            kestrel::GroupFilterSetting{"grp_a", {true, kestrel::FilterMode::BandPass, 1000.0F, 2.0F}},
        };
        kestrel::AudioBuffer out;
        kestrel::RenderReport rep;
        require(render_offline(m, bank, seq, cfg, out, rep).code == kestrel::RenderErrorCode::None,
                "BUS-18 render failed");
        return out;
    };

    const auto r64 = render_bs(64U);
    const auto r128 = render_bs(128U);
    const auto r512 = render_bs(512U);
    require(r64.frame_count() == r128.frame_count() && r128.frame_count() == r512.frame_count(),
            "BUS-18 frame counts differ");
    for (std::size_t f = 0U; f < r128.frame_count(); ++f) {
        require(std::bit_cast<std::uint32_t>(r64.sample(0U, f)) == std::bit_cast<std::uint32_t>(r128.sample(0U, f)) &&
                std::bit_cast<std::uint32_t>(r64.sample(1U, f)) == std::bit_cast<std::uint32_t>(r128.sample(1U, f)) &&
                std::bit_cast<std::uint32_t>(r512.sample(0U, f)) == std::bit_cast<std::uint32_t>(r128.sample(0U, f)) &&
                std::bit_cast<std::uint32_t>(r512.sample(1U, f)) == std::bit_cast<std::uint32_t>(r128.sample(1U, f)),
                "BUS-18 expected 0-ULP invariance across block_size 64/128/512");
    }
}

void test_bus19_memory_budget_and_overflow() {
    kestrel::BusRoutingPlan plan{};
    plan.use_legacy_fast_path = false;
    plan.any_group_filter_enabled = false;
    plan.any_bus_filter_enabled = false;
    plan.group_count = 1U;
    plan.source_bus_count = 8U;
    plan.group_to_bus.assign(1U, 0U);
    plan.group_filters.assign(1U, kestrel::StaticFilterConfig{});
    plan.source_buses.assign(8U, kestrel::ResolvedBusConfig{});

    kestrel::BusMixerState st;
    require(kestrel::allocate_bus_mixer_state(plan, 512U, 128U, st).code == kestrel::BusMixerErrorCode::None,
            "BUS-19 128 alloc failed");
    require(st.group_left.empty() && st.group_right.empty() && st.group_states.empty() && st.bus_states.empty(),
            "BUS-19 expected 0 B group scratch and filter states when disabled");

    const auto ov = kestrel::allocate_bus_mixer_state(plan, std::numeric_limits<std::size_t>::max(), 128U, st);
    require(ov.code == kestrel::BusMixerErrorCode::MemoryBudgetExceeded, "BUS-19 overflow must reject");

    plan.any_group_filter_enabled = true;
    plan.any_bus_filter_enabled = true;
    plan.group_count = 256U;
    plan.group_to_bus.assign(256U, 0U);
    plan.group_filters.assign(256U, kestrel::StaticFilterConfig{true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F});
    plan.source_buses.assign(8U, kestrel::ResolvedBusConfig{1.0F, 1.0F, 1.0F, false, {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}});
    require(kestrel::allocate_bus_mixer_state(plan, 512U, 4096U, st).code == kestrel::BusMixerErrorCode::None,
            "BUS-19 worst case 8.67 MB <= 16 MiB should pass");
}

void test_dsp006_imp002_auxiliary_state_preflight_and_failure_atomicity() {
    kestrel::InstrumentManifest manifest = make_two_group_manifest("bus_1", "bus_1");
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    auto aux = kestrel::BusDefinition{"aux_a"};
    aux.filter.enabled = true;
    aux.eq.enabled = true;
    aux.compressor.enabled = true;
    cfg.aux_buses.push_back(kestrel::AuxBusDefinition{aux});
    cfg.aux_sends.push_back({"send", "bus_1", "aux_a", 0.0F, kestrel::SendTapPoint::PreFader, true});
    const auto built = kestrel::build_bus_routing_plan(manifest, cfg);
    require(built.ok(), "IMP-002 aux DSP test plan failed");
    kestrel::BusMixerState state{};
    const auto allocated = kestrel::allocate_bus_mixer_state(*built.plan, 4U, 17U, state);
    require(allocated.code == kestrel::BusMixerErrorCode::None, "IMP-002 aux state allocation failed");
    require(state.aux_left.size() == 17U && state.aux_right.size() == 17U,
            "IMP-002 stereo aux scratch size mismatch");
    require(state.aux_states.size() == 1U && state.aux_eq_states.size() == 1U && state.aux_comp_states.size() == 1U,
            "IMP-002 aux DSP state vector sizes mismatch");
    require(std::all_of(state.aux_left.begin(), state.aux_left.end(), [](float v) { return v == 0.0F; }) &&
            std::all_of(state.aux_right.begin(), state.aux_right.end(), [](float v) { return v == 0.0F; }) &&
            state.aux_states[0].ch[0].ic1eq == 0.0 && state.aux_states[0].ch[1].ic2eq == 0.0 &&
            state.aux_eq_states[0].bands[0].ch[0].s1 == 0.0 && state.aux_comp_states[0].env_db == 0.0,
            "IMP-002 aux buffers and DSP states must start at zero");

    state.block_size = 33U;
    state.bus_left.assign(1U, 9.0F);
    state.aux_left.assign(1U, 8.0F);
    const auto old_bus_size = state.bus_left.size();
    const auto old_aux_size = state.aux_left.size();
    for (const int mode : {1, 2}) {
        g_fail_next_allocation.store(mode, std::memory_order_relaxed);
        kestrel::BusMixerError failed{};
        {
            ScopedNoAllocations no_alloc;
            failed = kestrel::allocate_bus_mixer_state(*built.plan, 4U, 17U, state);
        }
        if (mode == 1) {
            require(g_allocation_count.load(std::memory_order_relaxed) == 0U,
                    "IMP-002 bad_alloc exception path must not allocate diagnostic text");
        }
        require(failed.code == (mode == 1 ? kestrel::BusMixerErrorCode::AllocationFailed :
                                             kestrel::BusMixerErrorCode::MemoryBudgetExceeded),
                "IMP-002 injected allocation exception mapped to wrong error code");
        require(failed.message.empty() && state.block_size == 33U && state.bus_left.size() == old_bus_size &&
                state.aux_left.size() == old_aux_size && state.bus_left[0] == 9.0F && state.aux_left[0] == 8.0F,
                "IMP-002 allocation failure changed prior state or allocated diagnostic text");
    }

    kestrel::BusRoutingPlan boundary{};
    boundary.use_legacy_fast_path = false;
    boundary.source_bus_count = 1U;
    boundary.source_buses.resize(1U);
    kestrel::BusMixerState boundary_state{};
    require(kestrel::allocate_bus_mixer_state(boundary, 0U, 2U * 1024U * 1024U, boundary_state).code ==
                kestrel::BusMixerErrorCode::None,
            "IMP-002 exact 16 MiB scratch boundary should pass");
    const auto before_over = boundary_state.block_size;
    require(kestrel::allocate_bus_mixer_state(boundary, 0U, 2U * 1024U * 1024U + 1U, boundary_state).code ==
                kestrel::BusMixerErrorCode::MemoryBudgetExceeded && boundary_state.block_size == before_over,
            "IMP-002 over-budget failure must preserve previous state");
    require(kestrel::allocate_bus_mixer_state(boundary, 0U, std::numeric_limits<std::size_t>::max(), boundary_state).code ==
                kestrel::BusMixerErrorCode::MemoryBudgetExceeded && boundary_state.block_size == before_over,
            "IMP-002 multiplication overflow must preserve previous state");

    boundary.aux_bus_count = 1U;
    boundary.aux_buses.resize(1U);
    require(kestrel::allocate_bus_mixer_state(boundary, 0U, 1024U * 1024U, boundary_state).code ==
                kestrel::BusMixerErrorCode::None && boundary_state.aux_left.size() == 1024U * 1024U &&
                boundary_state.aux_right.size() == 1024U * 1024U,
            "IMP-002 source plus aux accumulator payload must account to exact 16 MiB boundary");
    require(kestrel::allocate_bus_mixer_state(boundary, 0U, 1024U * 1024U + 1U, boundary_state).code ==
                kestrel::BusMixerErrorCode::MemoryBudgetExceeded && boundary_state.block_size == 1024U * 1024U,
            "IMP-002 source plus aux payload over budget must preserve prior state");

    kestrel::BusMixerState valid_state{};
    require(kestrel::allocate_bus_mixer_state(*built.plan, 4U, 17U, valid_state).code ==
                kestrel::BusMixerErrorCode::None,
            "IMP-002 valid state recreation failed");
    kestrel::BusMixerState malformed = valid_state;
    malformed.aux_comp_states[0].env_db = std::numeric_limits<double>::quiet_NaN();
    require(kestrel::validate_enabled_mixer_filter_states(*built.plan, malformed) ==
                kestrel::BusMixerErrorCode::NonFiniteOutput,
            "IMP-002 malformed aux DSP state should reject");
    auto corrupt_plan = *built.plan;
    corrupt_plan.requires_aux_processing = false;
    require(kestrel::validate_enabled_mixer_filter_states(corrupt_plan, state) ==
                kestrel::BusMixerErrorCode::InvalidBufferSize,
            "IMP-002 corrupted requires_aux_processing flag should reject");

    std::vector<float> left(17U, 11.0F), right(17U, 12.0F);
    auto bad_later_send = *built.plan;
    bad_later_send.sends.push_back(bad_later_send.sends[0]);
    bad_later_send.sends.back().tap_point = kestrel::SendTapPoint::PostFader;
    bad_later_send.sends.back().aux_bus_index = 9U;
    const auto preflight = kestrel::mix_and_process_buses(bad_later_send, valid_state, left, right);
    require(preflight == kestrel::BusMixerErrorCode::InvalidBufferSize && left[0] == 11.0F && right[0] == 12.0F &&
            valid_state.aux_left[0] == 0.0F,
            "IMP-002 later-send corruption must fail before any output or state mutation");

    {
        ScopedNoAllocations no_alloc;
        require(kestrel::validate_enabled_mixer_filter_states(*built.plan, valid_state) == kestrel::BusMixerErrorCode::None,
                "IMP-002 allocation-free preflight rejected valid plan/state");
    }
    require(g_allocation_count.load(std::memory_order_relaxed) == 0U,
            "IMP-002 preflight must perform zero heap allocations");

    auto muted_config = cfg;
    muted_config.aux_buses[0].processing.muted = true;
    muted_config.aux_sends[0].enabled = false;
    const auto muted_plan = kestrel::build_bus_routing_plan(manifest, muted_config);
    require(muted_plan.ok(), "IMP-002 muted aux plan failed");
    kestrel::BusMixerState muted_state{};
    require(kestrel::allocate_bus_mixer_state(*muted_plan.plan, 4U, 17U, muted_state).code ==
                kestrel::BusMixerErrorCode::None,
            "IMP-002 muted aux state allocation failed");
    muted_state.aux_states[0].ch[0].ic1eq = 0.25;
    const auto muted_before = muted_state.aux_states[0];
    std::vector<float> muted_left(17U, 3.0F), muted_right(17U, -3.0F);
    require(kestrel::mix_and_process_buses(*muted_plan.plan, muted_state, muted_left, muted_right) ==
                kestrel::BusMixerErrorCode::None &&
            muted_state.aux_states[0].ch[0].ic1eq == muted_before.ch[0].ic1eq && muted_left[0] == 0.0F &&
            muted_right[0] == 0.0F,
            "IMP-003 muted aux must produce exact silence and freeze return state");
}

void test_dsp006_imp003_send_and_aux_processing() {
    using kestrel::BusMixerConfig;
    using kestrel::BusMixerErrorCode;
    using kestrel::BusRoutingPlan;
    using kestrel::BusDefinition;
    using kestrel::AuxBusDefinition;
    using kestrel::AuxSendDefinition;
    using kestrel::SendTapPoint;
    using kestrel::BusMixerState;

    // Pre-fader is after inserts but independent of the source fader. Post-fader
    // follows source gain/pan. Both sends are copies; direct contributes once.
    auto manifest = make_two_group_manifest("src", "src");
    BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {BusDefinition{"src", 6.0206F, 1.0F}};
    cfg.aux_buses = {AuxBusDefinition{BusDefinition{"aux"}}};
    cfg.aux_sends = {
        AuxSendDefinition{"pre", "src", "aux", 0.0F, SendTapPoint::PreFader, true},
        AuxSendDefinition{"post", "src", "aux", 0.0F, SendTapPoint::PostFader, true},
    };
    auto plan_result = kestrel::build_bus_routing_plan(manifest, cfg);
    require(plan_result.ok(), "IMP-003 pre/post plan failed");
    const BusRoutingPlan& tap_plan = *plan_result.plan;
    BusMixerState tap_state{};
    require(kestrel::allocate_bus_mixer_state(tap_plan, 0U, 1U, tap_state).code == BusMixerErrorCode::None,
            "IMP-003 pre/post state allocation failed");
    tap_state.bus_left[0] = 0.25F;
    tap_state.bus_right[0] = 0.5F;
    std::array<float, 1U> tap_l{}, tap_r{};
    require(kestrel::mix_and_process_buses(tap_plan, tap_state, tap_l, tap_r) == BusMixerErrorCode::None,
            "IMP-003 pre/post mix failed");
    const auto& source = tap_plan.source_buses[0];
    const float direct_l = 0.25F * source.linear_gain * source.pan_gain_l;
    const float direct_r = 0.5F * source.linear_gain * source.pan_gain_r;
    const float expected_aux_l = 0.25F * tap_plan.sends[0].linear_gain + direct_l * tap_plan.sends[1].linear_gain;
    const float expected_aux_r = 0.5F * tap_plan.sends[0].linear_gain + direct_r * tap_plan.sends[1].linear_gain;
    require(std::abs(tap_state.aux_left[0] - expected_aux_l) < 1e-7F &&
            std::abs(tap_state.aux_right[0] - expected_aux_r) < 1e-7F &&
            std::abs(tap_l[0] - (direct_l + expected_aux_l)) < 1e-6F &&
            std::abs(tap_r[0] - (direct_r + expected_aux_r)) < 1e-6F,
            "IMP-003 tap placement or once-only direct contribution mismatch");

    auto pre_only_cfg = cfg;
    pre_only_cfg.buses[0].gain_db = -12.0F;
    pre_only_cfg.buses[0].pan = 1.0F;
    pre_only_cfg.aux_sends.resize(1U);
    const auto pre_only_plan = kestrel::build_bus_routing_plan(manifest, pre_only_cfg);
    require(pre_only_plan.ok(), "IMP-003 pre-only plan failed");
    BusMixerState pre_only_state{};
    require(kestrel::allocate_bus_mixer_state(*pre_only_plan.plan, 0U, 1U, pre_only_state).code == BusMixerErrorCode::None,
            "IMP-003 pre-only allocation failed");
    pre_only_state.bus_left[0] = 0.25F;
    pre_only_state.bus_right[0] = 0.5F;
    std::array<float, 1U> pre_l{}, pre_r{};
    require(kestrel::mix_and_process_buses(*pre_only_plan.plan, pre_only_state, pre_l, pre_r) == BusMixerErrorCode::None &&
            pre_only_state.aux_left[0] == 0.25F && pre_only_state.aux_right[0] == 0.5F,
            "IMP-003 pre-fader send changed with source gain/pan");
    auto post_only_cfg = pre_only_cfg;
    post_only_cfg.aux_sends[0].tap_point = SendTapPoint::PostFader;
    const auto post_only_plan = kestrel::build_bus_routing_plan(manifest, post_only_cfg);
    BusMixerState post_only_state{};
    require(post_only_plan.ok() && kestrel::allocate_bus_mixer_state(*post_only_plan.plan, 0U, 1U, post_only_state).code ==
                BusMixerErrorCode::None,
            "IMP-003 post-only allocation failed");
    post_only_state.bus_left[0] = 0.25F;
    post_only_state.bus_right[0] = 0.5F;
    std::array<float, 1U> post_l{}, post_r{};
    require(kestrel::mix_and_process_buses(*post_only_plan.plan, post_only_state, post_l, post_r) == BusMixerErrorCode::None &&
            post_only_state.aux_left[0] == 0.0F && post_only_state.aux_right[0] > 0.12F && post_only_state.aux_right[0] < 0.13F,
            "IMP-003 post-fader send did not follow source gain/pan");

    auto mono_cfg = pre_only_cfg;
    mono_cfg.buses[0].gain_db = 0.0F;
    mono_cfg.buses[0].pan = 0.0F;
    const auto mono_plan = kestrel::build_bus_routing_plan(manifest, mono_cfg);
    BusMixerState mono_state{};
    require(mono_plan.ok() && kestrel::allocate_bus_mixer_state(*mono_plan.plan, 0U, 1U, mono_state).code ==
                BusMixerErrorCode::None,
            "IMP-003 mono isolation setup failed");
    mono_state.bus_left[0] = 0.75F;
    std::array<float, 1U> mono_l{}, mono_r{};
    require(kestrel::mix_and_process_buses(*mono_plan.plan, mono_state, mono_l, mono_r) == BusMixerErrorCode::None &&
            mono_l[0] == 1.5F && mono_r[0] == 0.0F,
            "IMP-003 left-only signal must not create right-channel energy");

    // Source SVF, EQ, and compressor all precede either tap.
    auto inserted_cfg = cfg;
    inserted_cfg.buses[0] = BusDefinition{"src", 0.0F, 0.0F, false,
        kestrel::StaticFilterConfig{true, kestrel::FilterMode::LowPass, 900.0F, 0.8F}};
    inserted_cfg.buses[0].eq.enabled = true;
    inserted_cfg.buses[0].eq.bands[0] = kestrel::EqBandConfig{true, kestrel::EqBandType::Peaking, 1200.0F, 4.0F, 1.2F, 1.0F};
    inserted_cfg.buses[0].compressor.enabled = true;
    inserted_cfg.buses[0].compressor.threshold_db = -30.0F;
    inserted_cfg.aux_sends.resize(1U);
    const auto inserted_plan = kestrel::build_bus_routing_plan(manifest, inserted_cfg);
    require(inserted_plan.ok(), "IMP-003 source insert plan failed");
    BusMixerState inserted_state{};
    require(kestrel::allocate_bus_mixer_state(*inserted_plan.plan, 0U, 1U, inserted_state).code == BusMixerErrorCode::None,
            "IMP-003 source insert allocation failed");
    inserted_state.bus_left[0] = 0.7F;
    inserted_state.bus_right[0] = -0.2F;
    float ref_l = 0.7F, ref_r = -0.2F;
    kestrel::StereoFilterState ref_source_filter{};
    require(kestrel::process_svf_sample(ref_l, ref_source_filter.ch[0], kestrel::FilterMode::LowPass,
                                        900.0, 0.8, ref_l) == kestrel::FilterErrorCode::None &&
            kestrel::process_svf_sample(ref_r, ref_source_filter.ch[1], kestrel::FilterMode::LowPass,
                                        900.0, 0.8, ref_r) == kestrel::FilterErrorCode::None,
            "IMP-003 source insert reference SVF failed");
    kestrel::StereoEqState ref_source_eq{};
    kestrel::CompressorState ref_source_comp{};
    require(kestrel::process_stereo_eq_frame(ref_l, ref_r, ref_source_eq, inserted_plan.plan->source_buses[0].eq) ==
                kestrel::EqErrorCode::None &&
            kestrel::process_stereo_compressor_frame(ref_l, ref_r, ref_source_comp,
                                                     inserted_plan.plan->source_buses[0].compressor) ==
                kestrel::CompressorErrorCode::None,
            "IMP-003 source insert reference EQ/compressor failed");
    std::array<float, 1U> inserted_l{}, inserted_r{};
    require(kestrel::mix_and_process_buses(*inserted_plan.plan, inserted_state, inserted_l, inserted_r) == BusMixerErrorCode::None &&
            std::abs(inserted_l[0] - 2.0F * ref_l) < 1e-6F && std::abs(inserted_r[0] - 2.0F * ref_r) < 1e-6F,
            "IMP-003 sends must tap after source SVF/EQ/compressor");

    // Multiple sources into one return, one source to multiple returns, stereo
    // preservation, deterministic source/send/return order, and no path loss.
    auto multi_manifest = make_two_group_manifest("s0", "s1");
    BusMixerConfig multi_cfg{};
    multi_cfg.enabled = true;
    multi_cfg.buses = {BusDefinition{"s0"}, BusDefinition{"s1"}};
    multi_cfg.aux_buses = {AuxBusDefinition{BusDefinition{"a0"}}, AuxBusDefinition{BusDefinition{"a1"}}};
    multi_cfg.aux_sends = {
        {"s0a0-pre", "s0", "a0", 0.0F, SendTapPoint::PreFader, true},
        {"s0a1-pre", "s0", "a1", 0.0F, SendTapPoint::PreFader, true},
        {"s1a0-pre", "s1", "a0", 0.0F, SendTapPoint::PreFader, true},
        {"s0a0-post", "s0", "a0", -6.0F, SendTapPoint::PostFader, true},
    };
    const auto multi_plan = kestrel::build_bus_routing_plan(multi_manifest, multi_cfg);
    require(multi_plan.ok(), "IMP-003 multi-route plan failed");
    auto render_multi = [&]() {
        BusMixerState state{};
        require(kestrel::allocate_bus_mixer_state(*multi_plan.plan, 0U, 1U, state).code == BusMixerErrorCode::None,
                "IMP-003 multi-route allocation failed");
        state.bus_left[0] = 0.25F; state.bus_right[0] = 0.5F;
        state.bus_left[1] = 1.0F; state.bus_right[1] = -0.25F;
        std::array<float, 1U> left{}, right{};
        require(kestrel::mix_and_process_buses(*multi_plan.plan, state, left, right) == BusMixerErrorCode::None,
                "IMP-003 multi-route mix failed");
        return std::array<std::uint32_t, 2U>{std::bit_cast<std::uint32_t>(left[0]), std::bit_cast<std::uint32_t>(right[0])};
    };
    const auto multi_a = render_multi();
    require(multi_a == render_multi(), "IMP-003 accumulation must be bitwise repeatable");
    require_near(std::bit_cast<float>(multi_a[0]), 2.8752968, 1e-6, "IMP-003 direct plus multiple returns L");
    require_near(std::bit_cast<float>(multi_a[1]), 1.2505936, 1e-6, "IMP-003 direct plus multiple returns R");

    auto order_manifest = make_two_group_manifest("s0", "s1");
    BusMixerConfig order_cfg{};
    order_cfg.enabled = true;
    order_cfg.buses = {BusDefinition{"s0"}, BusDefinition{"s1"}, BusDefinition{"s2"}};
    order_cfg.aux_buses = {AuxBusDefinition{BusDefinition{"a0"}}};
    order_cfg.aux_sends = {
        {"first-declared", "s0", "a0", 0.0F, SendTapPoint::PreFader, true},
        {"second-declared", "s2", "a0", 0.0F, SendTapPoint::PreFader, true},
        {"third-declared", "s1", "a0", 0.0F, SendTapPoint::PreFader, true},
    };
    const auto order_plan = kestrel::build_bus_routing_plan(order_manifest, order_cfg);
    BusMixerState order_state{};
    require(order_plan.ok() && kestrel::allocate_bus_mixer_state(*order_plan.plan, 0U, 1U, order_state).code ==
                BusMixerErrorCode::None,
            "IMP-003 deterministic order setup failed");
    order_state.bus_left[0] = 1.0e20F;
    order_state.bus_left[1] = -1.0e20F;
    order_state.bus_left[2] = 3.0F;
    std::array<float, 1U> order_l{}, order_r{};
    require(kestrel::mix_and_process_buses(*order_plan.plan, order_state, order_l, order_r) == BusMixerErrorCode::None &&
            order_state.aux_left[0] == 3.0F && order_l[0] == 6.0F,
            "IMP-003 sends must accumulate by source index, then configured index");

    // Active DSP processing remains invariant when identical samples are split
    // across blocks of different sizes.
    auto partition_manifest = make_two_group_manifest("p0", "p0");
    BusMixerConfig partition_cfg{};
    partition_cfg.enabled = true;
    partition_cfg.buses = {BusDefinition{"p0"}};
    auto partition_aux = BusDefinition{"pa"};
    partition_aux.filter = kestrel::StaticFilterConfig{true, kestrel::FilterMode::LowPass, 2200.0F, 0.9F};
    partition_aux.eq.enabled = true;
    partition_aux.eq.bands[0] = kestrel::EqBandConfig{true, kestrel::EqBandType::Peaking, 900.0F, 3.0F, 1.0F, 1.0F};
    partition_aux.compressor.enabled = true;
    partition_aux.compressor.threshold_db = -28.0F;
    partition_cfg.aux_buses = {AuxBusDefinition{partition_aux}};
    partition_cfg.aux_sends = {{"partition-send", "p0", "pa", -3.0F, SendTapPoint::PreFader, true}};
    const auto partition_plan = kestrel::build_bus_routing_plan(partition_manifest, partition_cfg);
    require(partition_plan.ok(), "IMP-003 partition plan failed");
    auto render_partitioned = [&](const std::size_t block_size, const std::size_t chunk_size) {
        BusMixerState state{};
        require(kestrel::allocate_bus_mixer_state(*partition_plan.plan, 0U, block_size, state).code ==
                    BusMixerErrorCode::None,
                "IMP-003 partition allocation failed");
        std::array<float, 64U> all_l{}, all_r{};
        for (std::size_t offset = 0U; offset < all_l.size(); offset += chunk_size) {
            const std::size_t frames_this = std::min(chunk_size, all_l.size() - offset);
            std::fill(state.bus_left.begin(), state.bus_left.end(), 0.0F);
            std::fill(state.bus_right.begin(), state.bus_right.end(), 0.0F);
            for (std::size_t f = 0U; f < frames_this; ++f) {
                const std::size_t global_frame = offset + f;
                state.bus_left[f] = global_frame == 0U ? 0.8F : 0.15F * std::sin(0.19F * static_cast<float>(global_frame));
                state.bus_right[f] = -0.6F * state.bus_left[f];
            }
            require(kestrel::mix_and_process_buses(*partition_plan.plan, state,
                        std::span<float>(all_l.data() + offset, frames_this),
                        std::span<float>(all_r.data() + offset, frames_this)) == BusMixerErrorCode::None,
                    "IMP-003 partition mix failed");
        }
        return std::pair{all_l, all_r};
    };
    const auto whole = render_partitioned(64U, 64U);
    const auto chunks = render_partitioned(16U, 16U);
    const auto repeated = render_partitioned(64U, 64U);
    for (std::size_t f = 0U; f < whole.first.size(); ++f) {
        require(std::bit_cast<std::uint32_t>(whole.first[f]) == std::bit_cast<std::uint32_t>(chunks.first[f]) &&
                std::bit_cast<std::uint32_t>(whole.second[f]) == std::bit_cast<std::uint32_t>(chunks.second[f]) &&
                std::bit_cast<std::uint32_t>(whole.first[f]) == std::bit_cast<std::uint32_t>(repeated.first[f]) &&
                std::bit_cast<std::uint32_t>(whole.second[f]) == std::bit_cast<std::uint32_t>(repeated.second[f]),
                "IMP-003 active route must be bitwise repeatable and block-partition invariant");
    }

    // Full return and master order, including fader/pan and all existing DSP stages.
    auto full_cfg = multi_cfg;
    full_cfg.buses = {BusDefinition{"s0", -96.0F, 0.0F}, BusDefinition{"s1", 0.0F, 0.0F, true}};
    full_cfg.aux_sends = {AuxSendDefinition{"full-send", "s0", "a0", 0.0F, SendTapPoint::PreFader, true}};
    full_cfg.aux_buses[0].processing.gain_db = -3.0F;
    full_cfg.aux_buses[0].processing.pan = 0.5F;
    full_cfg.aux_buses[0].processing.filter =
        kestrel::StaticFilterConfig{true, kestrel::FilterMode::LowPass, 1400.0F, 0.9F};
    full_cfg.aux_buses[0].processing.eq.enabled = true;
    full_cfg.aux_buses[0].processing.eq.bands[0] =
        kestrel::EqBandConfig{true, kestrel::EqBandType::Peaking, 1800.0F, 5.0F, 1.1F, 1.0F};
    full_cfg.aux_buses[0].processing.compressor.enabled = true;
    full_cfg.aux_buses[0].processing.compressor.threshold_db = -25.0F;
    full_cfg.aux_buses[0].processing.compressor.ratio = 5.0F;
    full_cfg.master_eq.enabled = true;
    full_cfg.master_eq.bands[0] = kestrel::EqBandConfig{true, kestrel::EqBandType::HighPass, 80.0F, 0.0F, 0.8F, 1.0F};
    full_cfg.master_compressor.enabled = true;
    full_cfg.master_compressor.threshold_db = -18.0F;
    const auto full_plan = kestrel::build_bus_routing_plan(multi_manifest, full_cfg);
    require(full_plan.ok(), "IMP-003 complete DSP plan failed");
    BusMixerState full_state{};
    constexpr std::size_t frames = 64U;
    require(kestrel::allocate_bus_mixer_state(*full_plan.plan, 0U, frames, full_state).code == BusMixerErrorCode::None,
            "IMP-003 complete DSP allocation failed");
    for (std::size_t f = 0U; f < frames; ++f) {
        const float sample = f == 0U ? 1.0F : 0.2F * std::sin(0.23F * static_cast<float>(f));
        full_state.bus_left[f] = sample;
        full_state.bus_right[f] = -0.4F * sample;
    }
    std::array<float, frames> full_l{}, full_r{};
    {
        ScopedNoAllocations no_alloc;
        require(kestrel::mix_and_process_buses(*full_plan.plan, full_state, full_l, full_r) == BusMixerErrorCode::None,
                "IMP-003 complete DSP RT mix failed");
    }
    require(g_allocation_count.load(std::memory_order_relaxed) == 0U,
            "IMP-003 active sends/return DSP must remain zero-allocation");
    kestrel::StereoFilterState ref_aux_filter{};
    kestrel::StereoEqState ref_aux_eq{}, ref_master_eq{};
    kestrel::CompressorState ref_aux_comp{}, ref_master_comp{};
    for (std::size_t f = 0U; f < frames; ++f) {
        float al = full_state.bus_left[f] * full_plan.plan->sends[0].linear_gain;
        float ar = full_state.bus_right[f] * full_plan.plan->sends[0].linear_gain;
        const auto& aux = full_plan.plan->aux_buses[0];
        require(kestrel::process_svf_sample(al, ref_aux_filter.ch[0], aux.filter.mode, aux.filter.cutoff_hz,
                                            aux.filter.resonance_q, al) == kestrel::FilterErrorCode::None &&
                kestrel::process_svf_sample(ar, ref_aux_filter.ch[1], aux.filter.mode, aux.filter.cutoff_hz,
                                            aux.filter.resonance_q, ar) == kestrel::FilterErrorCode::None,
                "IMP-003 reference aux SVF failed");
        require(kestrel::process_stereo_eq_frame(al, ar, ref_aux_eq, aux.eq) == kestrel::EqErrorCode::None &&
                kestrel::process_stereo_compressor_frame(al, ar, ref_aux_comp, aux.compressor) ==
                    kestrel::CompressorErrorCode::None,
                "IMP-003 reference aux EQ/compressor failed");
        al *= aux.linear_gain * aux.pan_gain_l;
        ar *= aux.linear_gain * aux.pan_gain_r;
        float expected_l = full_state.bus_left[f] * full_plan.plan->source_buses[0].linear_gain + al;
        float expected_r = full_state.bus_right[f] * full_plan.plan->source_buses[0].linear_gain + ar;
        require(kestrel::process_stereo_eq_frame(expected_l, expected_r, ref_master_eq, full_plan.plan->master_eq) ==
                    kestrel::EqErrorCode::None &&
                kestrel::process_stereo_compressor_frame(expected_l, expected_r, ref_master_comp,
                                                         full_plan.plan->master_compressor) ==
                    kestrel::CompressorErrorCode::None,
                "IMP-003 reference master EQ/compressor failed");
        const float scale_l = std::max(std::abs(expected_l), std::abs(full_l[f]));
        const float scale_r = std::max(std::abs(expected_r), std::abs(full_r[f]));
        require(std::abs(full_l[f] - expected_l) <= 1e-7F + 1e-6F * scale_l &&
                std::abs(full_r[f] - expected_r) <= 1e-7F + 1e-6F * scale_r,
                "IMP-003 aux/master processing order or active-path tolerance mismatch");
    }

    // Source mute suppresses direct and sends; aux mute freezes DSP state and
    // excludes return contribution while leaving the direct path intact.
    auto muted_source_cfg = cfg;
    muted_source_cfg.buses[0].muted = true;
    const auto muted_source_plan = kestrel::build_bus_routing_plan(manifest, muted_source_cfg);
    BusMixerState muted_source_state{};
    require(muted_source_plan.ok() && kestrel::allocate_bus_mixer_state(*muted_source_plan.plan, 0U, 1U, muted_source_state).code ==
                BusMixerErrorCode::None,
            "IMP-003 muted source state setup failed");
    muted_source_state.bus_left[0] = 1.0F; muted_source_state.bus_right[0] = -1.0F;
    std::array<float, 1U> muted_source_l{}, muted_source_r{};
    require(kestrel::mix_and_process_buses(*muted_source_plan.plan, muted_source_state,
                                           muted_source_l, muted_source_r) == BusMixerErrorCode::None &&
            muted_source_l[0] == 0.0F && muted_source_r[0] == 0.0F && muted_source_state.aux_left[0] == 0.0F &&
            muted_source_state.aux_right[0] == 0.0F,
            "IMP-003 muted source must suppress direct and pre/post sends");

    auto muted_aux_cfg = full_cfg;
    muted_aux_cfg.buses[0].gain_db = 0.0F;
    muted_aux_cfg.aux_buses[0].processing.muted = true;
    muted_aux_cfg.aux_sends.resize(1U);
    muted_aux_cfg.master_eq.enabled = false;
    muted_aux_cfg.master_compressor.enabled = false;
    const auto muted_aux_plan = kestrel::build_bus_routing_plan(multi_manifest, muted_aux_cfg);
    BusMixerState muted_aux_state{};
    require(muted_aux_plan.ok() && kestrel::allocate_bus_mixer_state(*muted_aux_plan.plan, 0U, 1U, muted_aux_state).code ==
                BusMixerErrorCode::None,
            "IMP-003 muted aux state setup failed");
    muted_aux_state.bus_left[0] = 0.5F; muted_aux_state.bus_right[0] = -0.25F;
    muted_aux_state.aux_states[0].ch[0].ic1eq = 0.125;
    muted_aux_state.aux_eq_states[0].bands[0].ch[0].s1 = 0.25;
    muted_aux_state.aux_comp_states[0].env_db = -7.0;
    const auto frozen_filter = muted_aux_state.aux_states[0];
    const auto frozen_eq = muted_aux_state.aux_eq_states[0];
    const auto frozen_comp = muted_aux_state.aux_comp_states[0];
    std::array<float, 1U> muted_aux_l{}, muted_aux_r{};
    const auto muted_aux_err = kestrel::mix_and_process_buses(*muted_aux_plan.plan, muted_aux_state, muted_aux_l, muted_aux_r);
    require(muted_aux_err == BusMixerErrorCode::None && muted_aux_l[0] == 0.5F && muted_aux_r[0] == -0.25F &&
            std::memcmp(&muted_aux_state.aux_states[0], &frozen_filter, sizeof(frozen_filter)) == 0 &&
            std::memcmp(&muted_aux_state.aux_eq_states[0], &frozen_eq, sizeof(frozen_eq)) == 0 &&
            std::memcmp(&muted_aux_state.aux_comp_states[0], &frozen_comp, sizeof(frozen_comp)) == 0,
            "IMP-003 muted aux must output exact silence and freeze all return DSP states");

    auto tail_cfg = cfg;
    tail_cfg.aux_buses[0].processing.filter =
        kestrel::StaticFilterConfig{true, kestrel::FilterMode::BandPass, 1000.0F, 10.0F};
    const auto tail_plan = kestrel::build_bus_routing_plan(manifest, tail_cfg);
    BusMixerState tail_state{};
    require(tail_plan.ok() && kestrel::allocate_bus_mixer_state(*tail_plan.plan, 0U, 1U, tail_state).code ==
                BusMixerErrorCode::None,
            "IMP-003 aux tail state setup failed");
    tail_state.aux_states[0].ch[0].ic1eq = 1e-5;
    require(kestrel::has_pending_mixer_tail(*tail_plan.plan, tail_state), "IMP-003 audible aux SVF should extend tail");
    auto tail_muted_cfg = tail_cfg;
    tail_muted_cfg.aux_buses[0].processing.muted = true;
    const auto tail_muted_plan = kestrel::build_bus_routing_plan(manifest, tail_muted_cfg);
    BusMixerState tail_muted_state{};
    require(tail_muted_plan.ok() && kestrel::allocate_bus_mixer_state(*tail_muted_plan.plan, 0U, 1U, tail_muted_state).code ==
                BusMixerErrorCode::None,
            "IMP-003 muted tail setup failed");
    tail_muted_state.aux_states[0].ch[0].ic1eq = 1e-5;
    require(!kestrel::has_pending_mixer_tail(*tail_muted_plan.plan, tail_muted_state),
            "IMP-003 muted aux must not extend tail");
    auto eq_tail_cfg = cfg;
    eq_tail_cfg.aux_buses[0].processing.eq.enabled = true;
    eq_tail_cfg.aux_buses[0].processing.eq.bands[0] =
        kestrel::EqBandConfig{true, kestrel::EqBandType::Peaking, 1000.0F, 6.0F, 1.0F, 1.0F};
    const auto eq_tail_plan = kestrel::build_bus_routing_plan(manifest, eq_tail_cfg);
    BusMixerState eq_tail_state{};
    require(eq_tail_plan.ok() && kestrel::allocate_bus_mixer_state(*eq_tail_plan.plan, 0U, 1U, eq_tail_state).code ==
                BusMixerErrorCode::None,
            "IMP-003 aux EQ tail setup failed");
    eq_tail_state.aux_eq_states[0].bands[0].ch[0].s1 = 1e-5;
    require(kestrel::has_pending_mixer_tail(*eq_tail_plan.plan, eq_tail_state),
            "IMP-003 audible aux EQ should extend tail");
    auto comp_tail_cfg = cfg;
    comp_tail_cfg.aux_buses[0].processing.compressor.enabled = true;
    const auto comp_tail_plan = kestrel::build_bus_routing_plan(manifest, comp_tail_cfg);
    BusMixerState comp_tail_state{};
    require(comp_tail_plan.ok() && kestrel::allocate_bus_mixer_state(*comp_tail_plan.plan, 0U, 1U, comp_tail_state).code ==
                BusMixerErrorCode::None,
            "IMP-003 compressor tail setup failed");
    comp_tail_state.aux_comp_states[0].env_db = -10.0;
    require(!kestrel::has_pending_mixer_tail(*comp_tail_plan.plan, comp_tail_state),
            "IMP-003 compressor envelope must not extend tail");

    TempDir tail_dir("kestrel_dsp006_imp003_aux_tail");
    std::vector<float> pulse(128U, 0.0F);
    pulse[0] = 0.8F;
    write_test_wav(tail_dir.path / "a.wav", pulse, {});
    write_test_wav(tail_dir.path / "b.wav", pulse, {});
    const auto tail_manifest = make_two_group_manifest("bus_1", "bus_1", 128U);
    const auto tail_bank = load_bank(tail_manifest, tail_dir.path);
    const auto tail_sequence = make_note_seq(60U, 0U, 64U);
    kestrel::OfflineRenderConfig offline_cfg{};
    offline_cfg.voice_config.default_envelope.release_ms = 0.0F;
    offline_cfg.max_tail_frames = 256U;
    offline_cfg.bus_config.enabled = true;
    offline_cfg.bus_config.buses = {BusDefinition{"bus_1"}};
    auto offline_aux = BusDefinition{"aux_tail"};
    offline_aux.filter = kestrel::StaticFilterConfig{true, kestrel::FilterMode::BandPass, 1000.0F, 10.0F};
    offline_cfg.bus_config.aux_buses = {AuxBusDefinition{offline_aux}};
    offline_cfg.bus_config.aux_sends = {AuxSendDefinition{"tail-send", "bus_1", "aux_tail", 0.0F,
                                                           SendTapPoint::PreFader, true}};
    kestrel::AudioBuffer tail_output;
    kestrel::RenderReport tail_report;
    require(render_offline(tail_manifest, tail_bank, tail_sequence, offline_cfg, tail_output, tail_report).code ==
                kestrel::RenderErrorCode::None && tail_report.tail_frames == 256U,
            "IMP-003 offline aux SVF tail should continue and respect max_tail_frames");
    offline_cfg.bus_config.aux_buses[0].processing.muted = true;
    kestrel::AudioBuffer muted_tail_output;
    kestrel::RenderReport muted_tail_report;
    require(render_offline(tail_manifest, tail_bank, tail_sequence, offline_cfg, muted_tail_output, muted_tail_report).code ==
                kestrel::RenderErrorCode::None && muted_tail_report.tail_frames == 0U,
            "IMP-003 muted aux return must not extend offline tail");

    auto invalid_offline_cfg = offline_cfg;
    invalid_offline_cfg.bus_config.aux_sends[0].destination_aux_id = "missing-return";
    const auto failed_offline = kestrel::render_midi_to_buffer(
        tail_manifest, tail_bank, tail_sequence, invalid_offline_cfg);
    require(failed_offline.error.code != kestrel::RenderErrorCode::None &&
            !failed_offline.buffer.has_value() && !failed_offline.report.has_value(),
            "IMP-003 offline renderer must propagate routing errors without successful output");
}

void test_bus20_legacy_v1_compat() {
    const char* legacy_json = R"({
        "schema_version": 1,
        "instrument": { "id": "legacy", "name": "Legacy" },
        "groups": [ { "id": "g1", "output_bus": "bus_2" } ],
        "zones": [ { "id": "z1", "group_id": "g1", "sample_path": "a.wav", "key_low": 0, "key_high": 127, "root_key": 60, "velocity_low": 1, "velocity_high": 127, "sample_rate": 48000, "channel_count": 1, "frame_count": 64 } ]
    })";
    const auto parsed = kestrel::parse_instrument_manifest_json(legacy_json);
    require(parsed.ok() && parsed.manifest->buses.empty(), "BUS-20 legacy manifest parse failed");
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = false;
    const auto plan = kestrel::build_bus_routing_plan(*parsed.manifest, cfg);
    require(plan.ok() && plan.plan->use_legacy_fast_path, "BUS-20 fast path expected");
}

void test_bus21_bus23_steal_and_routing_clear() {
    TempDir dir("kestrel_bus21_23");
    write_test_wav(dir.path / "a.wav", make_constant(2048U, 0.5F), {});
    write_test_wav(dir.path / "b.wav", make_constant(2048U, -0.5F), {});
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2", 2048U);
    const kestrel::SampleBank bank = load_bank(m, dir.path);
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    require(sel_res.ok(), "BUS-21 selector failed");

    kestrel::VoiceEngineConfig vec{};
    vec.max_voices = 1U;
    vec.sample_rate = 48000.0;
    vec.default_envelope.release_ms = 0.0F;
    kestrel::VoiceEngineCreateResult eng_res = kestrel::VoiceEngine::create(vec);
    require(eng_res.ok(), "BUS-21 engine failed");
    kestrel::VoiceEngine& engine = *eng_res.engine;

    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {
        kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}},
        kestrel::BusDefinition{"bus_2", 0.0F, 0.0F, false, {}},
    };
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "BUS-21 plan failed");
    kestrel::BusMixerState st;
    require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 64U, st).code == kestrel::BusMixerErrorCode::None,
            "BUS-21 alloc failed");

    std::vector<kestrel::SampleCursor> cursors(1U);
    std::vector<float> env(64U, 0.0F);

    require(engine.note_on(*sel_res.selector, 0U, 60U, 127U).status == kestrel::VoiceEventStatus::Ok, "BUS-21 note A failed");
    require(kestrel::render_active_voices_routed(engine, bank, cursors, env, *plan_res.plan, st, 64U) == kestrel::PlaybackErrorCode::None,
            "BUS-21 render A failed");
    require(st.voice_routing[0].group_index == 0U && st.bus_left[0] > 0.0F && st.bus_left[64] == 0.0F,
            "BUS-21 note A should route solely to bus_1");

    require(engine.note_on(*sel_res.selector, 0U, 64U, 127U).status == kestrel::VoiceEventStatus::Ok, "BUS-21 note B steal failed");
    require(kestrel::render_active_voices_routed(engine, bank, cursors, env, *plan_res.plan, st, 64U) == kestrel::PlaybackErrorCode::None,
            "BUS-21 render B failed");
    require(st.voice_routing[0].group_index == 1U && st.bus_left[0] == 0.0F && st.bus_left[64] < 0.0F,
            "BUS-21 stolen voice must immediately route to bus_2 with zero leak to bus_1");

    (void)engine.note_off(0U, 64U);
    require(engine.active_voice_count() == 0U, "BUS-23 note_off should immediately idle 0ms release voice");
    require(kestrel::render_active_voices_routed(engine, bank, cursors, env, *plan_res.plan, st, 64U) == kestrel::PlaybackErrorCode::None,
            "BUS-23 inactive render failed");
    require(st.voice_routing[0].voice_id == 0U && st.voice_routing[0].group_index == 0U,
            "BUS-23 VoiceRoutingState not cleared on inactive slot");
}

void test_bus22_bus31_filter_validation() {
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_1");
    const std::array<kestrel::StaticFilterConfig, 6> bad_filters{{
        {false, static_cast<kestrel::FilterMode>(99), 1000.0F, 0.70710677F},
        {false, kestrel::FilterMode::LowPass, 19.9F, 0.70710677F},
        {false, kestrel::FilterMode::LowPass, 21600.1F, 0.70710677F},
        {false, kestrel::FilterMode::LowPass, 1000.0F, 0.49F},
        {false, kestrel::FilterMode::LowPass, 1000.0F, 10.01F},
        {false, kestrel::FilterMode::LowPass, std::numeric_limits<float>::quiet_NaN(), 1.0F},
    }};
    for (const auto& bf : bad_filters) {
        require(kestrel::validate_static_filter_config(bf) == kestrel::FilterErrorCode::InvalidConfig,
                "BUS-31 invalid StaticFilterConfig must fail even when disabled");
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        cfg.group_filters.push_back(kestrel::GroupFilterSetting{"grp_a", bf});
        require(kestrel::build_bus_routing_plan(m, cfg).error.code == kestrel::BusMixerErrorCode::InvalidConfig,
                "BUS-22 invalid group filter must fail");
    }

    kestrel::BusMixerConfig dup_cfg{};
    dup_cfg.enabled = true;
    dup_cfg.group_filters = {{"grp_a", {}}, {"grp_a", {}}};
    require(kestrel::build_bus_routing_plan(m, dup_cfg).error.code == kestrel::BusMixerErrorCode::DuplicateIdentifier,
            "BUS-22 duplicate group_id failed");

    kestrel::BusMixerConfig unk_cfg{};
    unk_cfg.enabled = true;
    unk_cfg.group_filters = {{"missing_grp", {}}};
    require(kestrel::build_bus_routing_plan(m, unk_cfg).error.code == kestrel::BusMixerErrorCode::UnknownGroupReference,
            "BUS-22 unknown group_id failed");
}

void test_bus24_bus25_bus26_bus27_bus28_tails_and_mute() {
    TempDir dir("kestrel_bus24_27");
    std::vector<float> pulse(128U, 0.0F);
    pulse[0] = 0.8F;
    write_test_wav(dir.path / "a.wav", pulse, {});
    write_test_wav(dir.path / "b.wav", pulse, {});

    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2", 128U);
    const kestrel::SampleBank bank = load_bank(m, dir.path);
    const kestrel::MidiSequence seq = make_note_seq(60U, 0U, 64U);

    {
        kestrel::OfflineRenderConfig cfg{};
        cfg.voice_config.default_envelope.release_ms = 0.0F;
        cfg.max_tail_frames = 2000U;
        cfg.bus_config.enabled = true;
        cfg.bus_config.buses = {
            kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}},
            kestrel::BusDefinition{"bus_2", 0.0F, 0.0F, false, {}},
        };
        cfg.bus_config.group_filters = {
            kestrel::GroupFilterSetting{"grp_a", {true, kestrel::FilterMode::BandPass, 1000.0F, 10.0F}},
        };
        kestrel::AudioBuffer out;
        kestrel::RenderReport rep;
        require(render_offline(m, bank, seq, cfg, out, rep).code == kestrel::RenderErrorCode::None,
                "BUS-24/26 render failed");
        require(rep.tail_frames == 2000U && out.frame_count() == 2064U,
                "BUS-24/26 expected tail capped at max_tail_frames=2000");
        const double rms_early = compute_rms(out.channel_data(0U), 128U, 128U);
        const double rms_late = compute_rms(out.channel_data(0U), 512U, 128U);
        require(rms_early > rms_late && rms_late > 1e-5, "BUS-24 expected decaying resonant tail");
    }

    for (const bool muted : {false, true}) {
        kestrel::OfflineRenderConfig cfg{};
        cfg.voice_config.default_envelope.release_ms = 0.0F;
        cfg.max_tail_frames = 2000U;
        cfg.bus_config.enabled = true;
        cfg.bus_config.buses = {
            kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, muted, {true, kestrel::FilterMode::BandPass, 1000.0F, 10.0F}},
            kestrel::BusDefinition{"bus_2", 0.0F, 0.0F, false, {}},
        };
        kestrel::AudioBuffer out;
        kestrel::RenderReport rep;
        require(render_offline(m, bank, seq, cfg, out, rep).code == kestrel::RenderErrorCode::None,
                "BUS-25/27 render failed");
        if (muted) {
            require(rep.tail_frames == 0U, "BUS-27 muted bus must not extend tail");
            for (std::size_t f = 0U; f < out.frame_count(); ++f) {
                require(out.sample(0U, f) == 0.0F, "BUS-27 muted bus must output exact 0.0F");
            }
        } else {
            require(rep.tail_frames == 2000U, "BUS-25 bus SVF tail expected");
        }
    }

    {
        kestrel::OfflineRenderConfig cfg_off{};
        cfg_off.bus_config.enabled = true;
        cfg_off.bus_config.buses = {
            kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {false, kestrel::FilterMode::LowPass, 500.0F, 1.0F}},
            kestrel::BusDefinition{"bus_2", 0.0F, 0.0F, false, {}},
        };
        kestrel::OfflineRenderConfig cfg_on = cfg_off;
        cfg_on.bus_config.buses[0].filter.enabled = true;
        kestrel::AudioBuffer o_off, o_on;
        kestrel::RenderReport r;
        require(render_offline(m, bank, seq, cfg_off, o_off, r).code == kestrel::RenderErrorCode::None &&
                render_offline(m, bank, seq, cfg_on, o_on, r).code == kestrel::RenderErrorCode::None,
                "BUS-28 static A/B failed");
    }
}

void test_bus29_bus30_manifest_parsing_and_precedence() {
    const char* valid_json = R"({
        "schema_version": 1,
        "instrument": { "id": "i", "name": "I" },
        "buses": [
            { "id": "bus_1", "gain_db": -6.0, "pan": -0.5, "muted": false,
              "filter": { "enabled": true, "mode": "low_pass", "cutoff_hz": 1200.0, "resonance_q": 1.2 } }
        ],
        "groups": [ { "id": "g1", "output_bus": "bus_1" } ],
        "zones": [ { "id": "z1", "group_id": "g1", "sample_path": "a.wav", "key_low": 0, "key_high": 127, "root_key": 60, "velocity_low": 1, "velocity_high": 127, "sample_rate": 48000, "channel_count": 1, "frame_count": 64 } ]
    })";
    const auto ok_res = kestrel::parse_instrument_manifest_json(valid_json);
    require(ok_res.ok() && ok_res.manifest->buses.size() == 1U &&
            ok_res.manifest->buses[0].filter.enabled &&
            ok_res.manifest->buses[0].filter.mode == kestrel::FilterMode::LowPass,
            "BUS-29 valid buses parse failed");

    const char* dup_json = R"({
        "schema_version": 1,
        "instrument": { "id": "i", "name": "I" },
        "buses": [ { "id": "bus_1" }, { "id": "bus_1" } ],
        "groups": [ { "id": "g1" } ],
        "zones": [ { "id": "z1", "group_id": "g1", "sample_path": "a.wav", "key_low": 0, "key_high": 127, "root_key": 60, "velocity_low": 1, "velocity_high": 127, "sample_rate": 48000, "channel_count": 1, "frame_count": 64 } ]
    })";
    require(kestrel::parse_instrument_manifest_json(dup_json).error.code == kestrel::ManifestErrorCode::DuplicateIdentifier,
            "BUS-29 duplicate bus id failed");

    const char* bad_gain_json = R"({
        "schema_version": 1,
        "instrument": { "id": "i", "name": "I" },
        "buses": [ { "id": "bus_1", "gain_db": 30.0 } ],
        "groups": [ { "id": "g1" } ],
        "zones": [ { "id": "z1", "group_id": "g1", "sample_path": "a.wav", "key_low": 0, "key_high": 127, "root_key": 60, "velocity_low": 1, "velocity_high": 127, "sample_rate": 48000, "channel_count": 1, "frame_count": 64 } ]
    })";
    require(kestrel::parse_instrument_manifest_json(bad_gain_json).error.code == kestrel::ManifestErrorCode::InvalidFieldValue,
            "BUS-29 invalid gain_db failed");

    const kestrel::InstrumentManifest m = *ok_res.manifest;
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    const auto p_manifest = kestrel::build_bus_routing_plan(m, cfg);
    require(p_manifest.ok() && !p_manifest.plan->use_legacy_fast_path &&
            p_manifest.plan->source_buses[0].filter.enabled,
            "BUS-30 fallback to manifest.buses failed");
    cfg.buses.push_back(kestrel::BusDefinition{"bus_1", 3.0F, 0.0F, false, {}});
    const auto p_api = kestrel::build_bus_routing_plan(m, cfg);
    require(p_api.ok() && !p_api.plan->source_buses[0].filter.enabled &&
            p_api.plan->source_buses[0].linear_gain > 1.3F,
            "BUS-30 API override failed");
}

void test_bus34_routed_preflight_validation() {
    TempDir dir("kestrel_bus34");
    write_test_wav(dir.path / "a.wav", make_sine(512U, 440.0, 0.4F), {});
    write_test_wav(dir.path / "b.wav", make_sine(512U, 880.0, 0.4F), {});
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2", 512U);
    const kestrel::SampleBank bank = load_bank(m, dir.path);
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    require(sel_res.ok(), "BUS-34 selector failed");

    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {
        kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
        kestrel::BusDefinition{"bus_2", 0.0F, 0.0F, false, {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
    };
    cfg.group_filters = {
        kestrel::GroupFilterSetting{"grp_a", {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
    };
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "BUS-34 plan failed");
    const kestrel::BusRoutingPlan valid_plan = *plan_res.plan;

    auto eng_res = kestrel::VoiceEngine::create({48000.0, 2U});
    require(eng_res.ok(), "BUS-34 engine failed");
    kestrel::VoiceEngine& engine = *eng_res.engine;
    const auto n0 = engine.note_on(*sel_res.selector, 0U, 60U, 127U);
    const auto n1 = engine.note_on(*sel_res.selector, 0U, 64U, 127U);
    require(n0.status == kestrel::VoiceEventStatus::Ok && n1.status == kestrel::VoiceEventStatus::Ok, "BUS-34 note_on failed");

    kestrel::BusMixerState st;
    require(kestrel::allocate_bus_mixer_state(valid_plan, 2U, 16U, st).code == kestrel::BusMixerErrorCode::None,
            "BUS-34 alloc failed");
    std::vector<kestrel::SampleCursor> cursors(2U);
    std::vector<kestrel::VoiceFilterState> vfs(2U);
    std::vector<float> env(16U, 0.25F);
    const kestrel::VoiceFilterConfig vfc{true, kestrel::FilterMode::LowPass, 2000.0F, 0.70710677F, 0.0F, 0.0F, 0.0F};

    require(kestrel::render_active_voices_routed(
                engine, bank, cursors, env, valid_plan, st, 16U,
                kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::None,
            "BUS-34 prime failed");

    // Active auxiliary routes must pass render preflight and the complete mixer
    // pipeline. Corrupting a later send must reject before touching any engine,
    // cursor, voice routing/filter state, scratch, or envelope output.
    auto active_aux_cfg = cfg;
    active_aux_cfg.aux_buses = {
        kestrel::AuxBusDefinition{kestrel::BusDefinition{"aux_a"}},
        kestrel::AuxBusDefinition{kestrel::BusDefinition{"aux_b"}},
    };
    active_aux_cfg.aux_sends = {
        {"send-a0", "bus_1", "aux_a", 0.0F, kestrel::SendTapPoint::PreFader, true},
        {"send-a1", "bus_1", "aux_b", -3.0F, kestrel::SendTapPoint::PostFader, true},
        {"send-b0", "bus_2", "aux_a", -6.0F, kestrel::SendTapPoint::PreFader, true},
    };
    const auto active_aux_plan_result = kestrel::build_bus_routing_plan(m, active_aux_cfg);
    require(active_aux_plan_result.ok(), "BUS-34 active aux plan failed");
    const kestrel::BusRoutingPlan active_aux_plan = *active_aux_plan_result.plan;
    kestrel::BusMixerState active_aux_state{};
    require(kestrel::allocate_bus_mixer_state(active_aux_plan, 2U, 16U, active_aux_state).code ==
                kestrel::BusMixerErrorCode::None,
            "BUS-34 active aux allocation failed");
    std::vector<kestrel::SampleCursor> active_aux_cursors(2U);
    std::vector<kestrel::VoiceFilterState> active_aux_filters(2U);
    std::vector<float> active_aux_env(16U, -9.0F);
    require(kestrel::render_active_voices_routed(
                engine, bank, active_aux_cursors, active_aux_env, active_aux_plan, active_aux_state, 16U,
                kestrel::InterpolationMode::Linear, nullptr, {}, active_aux_filters, vfc) ==
                kestrel::PlaybackErrorCode::None,
            "BUS-34 valid active aux render preflight failed");
    std::array<float, 16U> active_aux_left{}, active_aux_right{};
    require(kestrel::mix_and_process_buses(
                active_aux_plan, active_aux_state, active_aux_left, active_aux_right) ==
                kestrel::BusMixerErrorCode::None,
            "BUS-34 valid active aux mixer failed");
    require(std::any_of(active_aux_state.aux_left.begin(), active_aux_state.aux_left.end(),
                        [](const float x) { return x != 0.0F; }) &&
            std::any_of(active_aux_state.aux_right.begin(), active_aux_state.aux_right.end(),
                        [](const float x) { return x != 0.0F; }),
            "BUS-34 active sends to multiple returns produced no stereo return signal");

    const auto active_voice_before = engine.voice_snapshot_at_slot(0U);
    require(active_voice_before.has_value(), "BUS-34 active voice snapshot missing");
    const auto active_cursor_before = snapshot_bytes(std::span<const kestrel::SampleCursor>(active_aux_cursors));
    const auto active_routing_before = snapshot_bytes(std::span<const kestrel::VoiceRoutingState>(active_aux_state.voice_routing));
    const auto active_filter_before = snapshot_bytes(std::span<const kestrel::VoiceFilterState>(active_aux_filters));
    const auto active_bus_left_before = snapshot_bytes(std::span<const float>(active_aux_state.bus_left));
    const auto active_bus_right_before = snapshot_bytes(std::span<const float>(active_aux_state.bus_right));
    const auto active_group_left_before = snapshot_bytes(std::span<const float>(active_aux_state.group_left));
    const auto active_group_right_before = snapshot_bytes(std::span<const float>(active_aux_state.group_right));
    const auto active_aux_left_before = snapshot_bytes(std::span<const float>(active_aux_state.aux_left));
    const auto active_aux_right_before = snapshot_bytes(std::span<const float>(active_aux_state.aux_right));
    const auto active_env_before = snapshot_bytes(std::span<const float>(active_aux_env));
    auto active_bad_plan = active_aux_plan;
    active_bad_plan.sends.back().aux_bus_index = 7U;
    require(kestrel::render_active_voices_routed(
                engine, bank, active_aux_cursors, active_aux_env, active_bad_plan, active_aux_state, 16U,
                kestrel::InterpolationMode::Linear, nullptr, {}, active_aux_filters, vfc) ==
                kestrel::PlaybackErrorCode::InvalidBufferSize,
            "BUS-34 malformed later aux send must fail active-voice preflight");
    const auto active_voice_after = engine.voice_snapshot_at_slot(0U);
    require(active_voice_after.has_value() &&
            active_voice_before->voice_id == active_voice_after->voice_id &&
            active_voice_before->stage == active_voice_after->stage &&
            active_voice_before->envelope_level == active_voice_after->envelope_level &&
            bytes_equal(std::span<const kestrel::SampleCursor>(active_aux_cursors), active_cursor_before) &&
            bytes_equal(std::span<const kestrel::VoiceRoutingState>(active_aux_state.voice_routing), active_routing_before) &&
            bytes_equal(std::span<const kestrel::VoiceFilterState>(active_aux_filters), active_filter_before) &&
            bytes_equal(std::span<const float>(active_aux_state.bus_left), active_bus_left_before) &&
            bytes_equal(std::span<const float>(active_aux_state.bus_right), active_bus_right_before) &&
            bytes_equal(std::span<const float>(active_aux_state.group_left), active_group_left_before) &&
            bytes_equal(std::span<const float>(active_aux_state.group_right), active_group_right_before) &&
            bytes_equal(std::span<const float>(active_aux_state.aux_left), active_aux_left_before) &&
            bytes_equal(std::span<const float>(active_aux_state.aux_right), active_aux_right_before) &&
            bytes_equal(std::span<const float>(active_aux_env), active_env_before),
            "BUS-34 rejected active aux preflight mutated engine or render state");

    st.bus_left[0] = 0.75F;
    st.group_left[0] = 0.35F;
    const auto snap_c = snapshot_bytes(std::span<const kestrel::SampleCursor>(cursors));
    const auto snap_r = snapshot_bytes(std::span<const kestrel::VoiceRoutingState>(st.voice_routing));
    const auto snap_f = snapshot_bytes(std::span<const kestrel::VoiceFilterState>(vfs));
    const auto snap_bl = snapshot_bytes(std::span<const float>(st.bus_left));
    const auto snap_br = snapshot_bytes(std::span<const float>(st.bus_right));
    const auto snap_gl = snapshot_bytes(std::span<const float>(st.group_left));
    const auto snap_gr = snapshot_bytes(std::span<const float>(st.group_right));
    const auto snap_gs = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.group_states));
    const auto snap_bs = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.bus_states));
    const auto snap_e = snapshot_bytes(std::span<const float>(env));

    auto assert_zero_mutation = [&]() {
        require(bytes_equal(std::span<const kestrel::SampleCursor>(cursors), snap_c), "BUS-34 cursor mutated");
        require(bytes_equal(std::span<const kestrel::VoiceRoutingState>(st.voice_routing), snap_r), "BUS-34 routing mutated");
        require(bytes_equal(std::span<const kestrel::VoiceFilterState>(vfs), snap_f), "BUS-34 filter_states mutated");
        require(bytes_equal(std::span<const float>(st.bus_left), snap_bl), "BUS-34 bus_left mutated");
        require(bytes_equal(std::span<const float>(st.bus_right), snap_br), "BUS-34 bus_right mutated");
        require(bytes_equal(std::span<const float>(st.group_left), snap_gl), "BUS-34 group_left mutated");
        require(bytes_equal(std::span<const float>(st.group_right), snap_gr), "BUS-34 group_right mutated");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(st.group_states), snap_gs), "BUS-34 group_states mutated");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(st.bus_states), snap_bs), "BUS-34 bus_states mutated");
        require(bytes_equal(std::span<const float>(env), snap_e), "BUS-34 env mutated");
    };

    // (a) Invalid VoiceFilterState span when enabled
    require(kestrel::render_active_voices_routed(
                engine, bank, cursors, env, valid_plan, st, 16U,
                kestrel::InterpolationMode::Linear, nullptr, {}, std::span<kestrel::VoiceFilterState>(vfs.data(), 1U), vfc) ==
                kestrel::PlaybackErrorCode::InvalidBufferSize,
            "BUS-34(a) failed");
    assert_zero_mutation();

    // (b) Invalid VoiceRoutingState span
    {
        auto bad_st = st;
        bad_st.voice_routing.pop_back();
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, bad_st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(b) failed");
    }
    assert_zero_mutation();

    // (c) Invalid group_left/group_right when group filter enabled
    {
        auto bad_st = st;
        bad_st.group_left.pop_back();
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, bad_st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(c) group_left failed");
        bad_st = st;
        bad_st.group_right.pop_back();
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, bad_st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(c) group_right failed");
    }
    assert_zero_mutation();

    // (d) Invalid bus_left/bus_right
    {
        auto bad_st = st;
        bad_st.bus_left.pop_back();
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, bad_st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(d) bus_left failed");
        bad_st = st;
        bad_st.bus_right.pop_back();
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, bad_st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(d) bus_right failed");
    }
    assert_zero_mutation();

    // (e) Invalid group_states/bus_states
    {
        auto bad_st = st;
        bad_st.group_states.pop_back();
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, bad_st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(e) group_states failed");
        bad_st = st;
        bad_st.bus_states.pop_back();
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, bad_st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(e) bus_states failed");
    }
    assert_zero_mutation();

    // (f) mix_and_process_buses mismatched out_left/out_right or > block_size
    {
        std::vector<float> ol(16U, 0.2F), or_short(8U, 0.3F), ol_big(32U, 0.2F), or_big(32U, 0.3F);
        require(kestrel::mix_and_process_buses(valid_plan, st, ol, or_short) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-34(f) mismatched out failed");
        require(kestrel::mix_and_process_buses(valid_plan, st, ol_big, or_big) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-34(f) > block_size failed");
        require(ol[0] == 0.2F && or_short[0] == 0.3F, "BUS-34(f) mutated output");
    }
    assert_zero_mutation();

    // (g) Invalid group_to_bus[g] >= bus_count including for a group with NO active voice
    {
        kestrel::InstrumentManifest m3 = m;
        m3.groups.push_back(kestrel::GroupDefinition{"grp_idle", "Idle", kestrel::ArticulationType::Normal, 0.0F, 0.0F, "bus_1"});
        const auto p3 = kestrel::build_bus_routing_plan(m3, cfg);
        require(p3.ok(), "BUS-34(g) p3 failed");
        kestrel::BusMixerState st3;
        require(kestrel::allocate_bus_mixer_state(*p3.plan, 2U, 16U, st3).code == kestrel::BusMixerErrorCode::None, "BUS-34(g) alloc");
        kestrel::BusRoutingPlan bad_plan = *p3.plan;
        bad_plan.group_to_bus[2] = 2U; // grp_idle has 0 active voices!
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, bad_plan, st3, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(g) idle group bad bus must fail");
        require(!kestrel::has_pending_mixer_tail(bad_plan, st3), "BUS-34(g) tail must be false");
    }
    assert_zero_mutation();

    // (h) Inconsistent any_group_filter_enabled / any_bus_filter_enabled
    {
        auto bad_plan = valid_plan;
        bad_plan.any_group_filter_enabled = false;
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, bad_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(h) group flag failed");
        bad_plan = valid_plan;
        bad_plan.any_bus_filter_enabled = false;
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, bad_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(h) bus flag failed");
    }
    assert_zero_mutation();

    // (i) Malformed plan/state dimensions (bus_count == 0, use_legacy_fast_path == true)
    {
        auto bad_plan = valid_plan;
        bad_plan.use_legacy_fast_path = true;
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, bad_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(i) fast path rejected");
        require(!kestrel::has_pending_mixer_tail(bad_plan, st), "BUS-34(i) tail false");
        bad_plan = valid_plan;
        bad_plan.source_bus_count = 0U;
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, bad_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(i) bus_count=0 failed");
    }
    assert_zero_mutation();

    // (j) Invalid active voice group_index (later slot 1 while slot 0 is valid) -- snapshot exact st1 passed to call!
    {
        auto bad_plan = valid_plan;
        bad_plan.group_count = 1U;
        bad_plan.group_to_bus.resize(1U);
        bad_plan.group_filters.resize(1U);
        kestrel::BusMixerState st1;
        require(kestrel::allocate_bus_mixer_state(bad_plan, 2U, 16U, st1).code == kestrel::BusMixerErrorCode::None, "BUS-34(j) alloc");
        st1.voice_routing[0] = st.voice_routing[0];
        st1.voice_routing[1] = st.voice_routing[1];
        st1.bus_left[0] = 0.75F;
        st1.bus_right[0] = -0.25F;
        st1.group_left[0] = 0.35F;
        st1.group_right[0] = -0.15F;

        const auto s1_c = snapshot_bytes(std::span<const kestrel::SampleCursor>(cursors));
        const auto s1_r = snapshot_bytes(std::span<const kestrel::VoiceRoutingState>(st1.voice_routing));
        const auto s1_f = snapshot_bytes(std::span<const kestrel::VoiceFilterState>(vfs));
        const auto s1_bl = snapshot_bytes(std::span<const float>(st1.bus_left));
        const auto s1_br = snapshot_bytes(std::span<const float>(st1.bus_right));
        const auto s1_gl = snapshot_bytes(std::span<const float>(st1.group_left));
        const auto s1_gr = snapshot_bytes(std::span<const float>(st1.group_right));
        const auto s1_gs = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st1.group_states));
        const auto s1_bs = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st1.bus_states));
        const auto s1_e = snapshot_bytes(std::span<const float>(env));

        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, bad_plan, st1, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidCursorState,
                "BUS-34(j)/(m) later-slot active group_index >= group_count must fail");

        require(bytes_equal(std::span<const kestrel::SampleCursor>(cursors), s1_c), "BUS-34(j) cursor mutated");
        require(bytes_equal(std::span<const kestrel::VoiceRoutingState>(st1.voice_routing), s1_r), "BUS-34(j) st1 routing mutated");
        require(bytes_equal(std::span<const kestrel::VoiceFilterState>(vfs), s1_f), "BUS-34(j) filter mutated");
        require(bytes_equal(std::span<const float>(st1.bus_left), s1_bl), "BUS-34(j) st1 bus_left mutated");
        require(bytes_equal(std::span<const float>(st1.bus_right), s1_br), "BUS-34(j) st1 bus_right mutated");
        require(bytes_equal(std::span<const float>(st1.group_left), s1_gl), "BUS-34(j) st1 group_left mutated");
        require(bytes_equal(std::span<const float>(st1.group_right), s1_gr), "BUS-34(j) st1 group_right mutated");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(st1.group_states), s1_gs), "BUS-34(j) st1 group_states mutated");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(st1.bus_states), s1_bs), "BUS-34(j) st1 bus_states mutated");
        require(bytes_equal(std::span<const float>(env), s1_e), "BUS-34(j) env mutated");
    }
    assert_zero_mutation();

    // (k) Explicit invalid bus mapping for an ACTIVE voice (slot 1 group 1 -> bus 2 >= bus_count 2)
    {
        auto bad_plan = valid_plan;
        bad_plan.group_to_bus[1] = 2U;
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, bad_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-34(k) active voice invalid bus mapping must fail");
    }
    assert_zero_mutation();

    // (l) & (m) Stale/inconsistent VoiceRoutingState group_index in later slot 1
    st.voice_routing[1].group_index = 0U;
    require(kestrel::render_active_voices_routed(
                engine, bank, cursors, env, valid_plan, st, 16U,
                kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidCursorState,
            "BUS-34(l)/(m) later-slot routing group mismatch failed");
    st.voice_routing[1].group_index = 1U;
    assert_zero_mutation();

    // Disabled state/buffer arrays are never accessed when disabled
    {
        kestrel::BusMixerConfig dcfg{};
        dcfg.enabled = true;
        dcfg.buses = {{"bus_1", 0.0F, -0.5F, false, {}}, {"bus_2", 0.0F, 0.5F, false, {}}};
        const auto dplan = kestrel::build_bus_routing_plan(m, dcfg);
        kestrel::BusMixerState dst;
        require(kestrel::allocate_bus_mixer_state(*dplan.plan, 2U, 16U, dst).code == kestrel::BusMixerErrorCode::None, "BUS-34 disabled alloc");
        require(dst.group_left.empty() && dst.group_states.empty() && dst.bus_states.empty(), "BUS-34 disabled arrays must be empty");
        std::vector<kestrel::SampleCursor> dc(2U);
        require(kestrel::render_active_voices_routed(
                    engine, bank, dc, env, *dplan.plan, dst, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, {}, kestrel::VoiceFilterConfig{}) == kestrel::PlaybackErrorCode::None,
                "BUS-34 disabled arrays render failed");
    }
}

void test_bus35_identity_pairing_and_bus_bounds() {
    TempDir dir("kestrel_bus35");
    write_test_wav(dir.path / "a.wav", make_sine(512U, 440.0, 0.4F), {});
    write_test_wav(dir.path / "b.wav", make_sine(512U, 880.0, 0.4F), {});
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2", 512U);
    const kestrel::SampleBank bank = load_bank(m, dir.path);
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    require(sel_res.ok(), "BUS-35 sel failed");

    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {{"bus_1", 0.0F, 0.0F, false, {}}, {"bus_2", 0.0F, -0.5F, false, {}}};
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "BUS-35 plan failed");
    const kestrel::BusRoutingPlan valid_plan = *plan_res.plan;

    auto eng_res = kestrel::VoiceEngine::create({48000.0, 1U});
    require(eng_res.ok(), "BUS-35 engine failed");
    kestrel::VoiceEngine& engine = *eng_res.engine;
    const auto n0 = engine.note_on(*sel_res.selector, 0U, 60U, 127U);
    require(n0.status == kestrel::VoiceEventStatus::Ok, "BUS-35 n0 failed");

    kestrel::BusMixerState st;
    require(kestrel::allocate_bus_mixer_state(valid_plan, 1U, 16U, st).code == kestrel::BusMixerErrorCode::None, "BUS-35 alloc");
    std::vector<kestrel::SampleCursor> cursors(1U);
    std::vector<float> env(16U, 0.25F);

    // (A) First activation (0/0 -> current)
    require(kestrel::render_active_voices_routed(engine, bank, cursors, env, valid_plan, st, 16U) == kestrel::PlaybackErrorCode::None,
            "BUS-35(A) failed");
    require(cursors[0].voice_id == n0.voice_id && st.voice_routing[0].voice_id == n0.voice_id && st.voice_routing[0].group_index == 0U,
            "BUS-35(A) pairing failed");

    // (B) Existing voice matching ID & group_index
    require(kestrel::render_active_voices_routed(engine, bank, cursors, env, valid_plan, st, 16U) == kestrel::PlaybackErrorCode::None,
            "BUS-35(B) failed");

    // (C) Valid hard-cut steal (cursor & sidecar share old ID, current ID new)
    const auto n1 = engine.note_on(*sel_res.selector, 0U, 64U, 127U);
    require(n1.status == kestrel::VoiceEventStatus::Ok && n1.voice_id != n0.voice_id, "BUS-35(C) steal failed");
    require(kestrel::render_active_voices_routed(engine, bank, cursors, env, valid_plan, st, 16U) == kestrel::PlaybackErrorCode::None,
            "BUS-35(C) failed");
    require(cursors[0].voice_id == n1.voice_id && st.voice_routing[0].voice_id == n1.voice_id && st.voice_routing[0].group_index == 1U,
            "BUS-35(C) replacement pairing failed");

    st.bus_left[0] = 0.5F;
    const auto snap_c = snapshot_bytes(std::span<const kestrel::SampleCursor>(cursors));
    const auto snap_r = snapshot_bytes(std::span<const kestrel::VoiceRoutingState>(st.voice_routing));
    const auto snap_bl = snapshot_bytes(std::span<const float>(st.bus_left));
    auto assert_unmodified = [&]() {
        require(bytes_equal(std::span<const kestrel::SampleCursor>(cursors), snap_c), "BUS-35 cursor mutated");
        require(bytes_equal(std::span<const kestrel::VoiceRoutingState>(st.voice_routing), snap_r), "BUS-35 routing mutated");
        require(bytes_equal(std::span<const float>(st.bus_left), snap_bl), "BUS-35 bus_left mutated");
    };

    // (D) Inconsistent cursor == current with old sidecar
    st.voice_routing[0].voice_id = n0.voice_id;
    require(kestrel::render_active_voices_routed(engine, bank, cursors, env, valid_plan, st, 16U) == kestrel::PlaybackErrorCode::InvalidCursorState,
            "BUS-35(D) failed");
    st.voice_routing[0].voice_id = n1.voice_id;
    assert_unmodified();

    // (E) Inconsistent sidecar == current with different cursor
    cursors[0].voice_id = n0.voice_id;
    require(kestrel::render_active_voices_routed(engine, bank, cursors, env, valid_plan, st, 16U) == kestrel::PlaybackErrorCode::InvalidCursorState,
            "BUS-35(E) failed");
    cursors[0].voice_id = n1.voice_id;
    assert_unmodified();

    // (F) Two different old IDs
    cursors[0].voice_id = n0.voice_id;
    st.voice_routing[0].voice_id = n0.voice_id + 123U;
    require(kestrel::render_active_voices_routed(engine, bank, cursors, env, valid_plan, st, 16U) == kestrel::PlaybackErrorCode::InvalidCursorState,
            "BUS-35(F) failed");
    cursors[0].voice_id = n1.voice_id;
    st.voice_routing[0].voice_id = n1.voice_id;
    assert_unmodified();

    // (G) Invalid active voice snapshot conditions via detail::is_valid_active_voice_snapshot
    {
        const auto valid_snap = engine.voice_snapshot_at_slot(0U);
        require(valid_snap.has_value() &&
                kestrel::detail::is_valid_active_voice_snapshot(valid_snap, 0U, n1.voice_id),
                "BUS-35(G) valid snapshot failed");
        require(!kestrel::detail::is_valid_active_voice_snapshot(std::nullopt, 0U, n1.voice_id),
                "BUS-35(G) nullopt must fail");
        auto bad_snap = *valid_snap;
        bad_snap.active = false;
        require(!kestrel::detail::is_valid_active_voice_snapshot(bad_snap, 0U, n1.voice_id),
                "BUS-35(G) active==false must fail");
        bad_snap = *valid_snap;
        bad_snap.slot_index = 1U;
        require(!kestrel::detail::is_valid_active_voice_snapshot(bad_snap, 0U, n1.voice_id),
                "BUS-35(G) slot_index mismatch must fail");
        bad_snap = *valid_snap;
        bad_snap.voice_id = n1.voice_id + 1U;
        require(!kestrel::detail::is_valid_active_voice_snapshot(bad_snap, 0U, n1.voice_id),
                "BUS-35(G) voice_id mismatch must fail");
    }

    // (H) Invalid resolved linear_gain
    for (const float bad_g : {kestrel::kMinBusLinearGain * 0.5F, kestrel::kMaxBusLinearGain * 1.1F, -1.0F, 0.0F,
                              std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        auto bp = valid_plan;
        bp.source_buses[0].linear_gain = bad_g;
        require(kestrel::render_active_voices_routed(engine, bank, cursors, env, bp, st, 16U) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-35(H) failed");
        assert_unmodified();
    }

    // (I) Invalid pan_gain_l and pan_gain_r tested independently across negative, >1, +Inf, -Inf, NaN
    for (const float bad_p : {-0.1F, 1.01F, std::numeric_limits<float>::infinity(),
                              -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        auto bp_l = valid_plan;
        bp_l.source_buses[0].pan_gain_l = bad_p;
        require(kestrel::render_active_voices_routed(engine, bank, cursors, env, bp_l, st, 16U) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-35(I) pan_gain_l failed");
        assert_unmodified();

        auto bp_r = valid_plan;
        bp_r.source_buses[0].pan_gain_r = bad_p;
        require(kestrel::render_active_voices_routed(engine, bank, cursors, env, bp_r, st, 16U) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-35(I) pan_gain_r failed");
        assert_unmodified();
    }

    // (J) Both pan gains < 1.0
    {
        auto bp = valid_plan;
        bp.source_buses[0].pan_gain_l = 0.5F;
        bp.source_buses[0].pan_gain_r = 0.5F;
        require(kestrel::render_active_voices_routed(engine, bank, cursors, env, bp, st, 16U) == kestrel::PlaybackErrorCode::InvalidBufferSize,
                "BUS-35(J) failed");
        assert_unmodified();
    }

    // (K) Valid edge values -96 dB, +24 dB, pan = +/-1.0
    {
        kestrel::BusMixerConfig ecfg{};
        ecfg.enabled = true;
        ecfg.buses = {{"bus_1", -96.0F, -1.0F, false, {}}, {"bus_2", 24.0F, 1.0F, false, {}}};
        const auto ep = kestrel::build_bus_routing_plan(m, ecfg);
        require(ep.ok(), "BUS-35(K) plan failed");
        require(kestrel::render_active_voices_routed(engine, bank, cursors, env, *ep.plan, st, 16U) == kestrel::PlaybackErrorCode::None,
                "BUS-35(K) render failed");
    }
}

void test_bus36_endpoints_candidate_preflight_and_nan() {
    // (A)-(D) Verify REAL build_bus_routing_plan() at -96.0F, +24.0F, and nextafter endpoints
    const kestrel::InstrumentManifest m_ep = make_two_group_manifest("bus_1", "bus_2", 256U);
    {
        kestrel::BusMixerConfig c{};
        c.enabled = true;
        c.buses = {
            {"bus_1", -96.0F, 0.0F, false, {}},
            {"bus_2", 24.0F, 0.0F, false, {}},
        };
        const auto p = kestrel::build_bus_routing_plan(m_ep, c);
        require(p.ok(), "BUS-36(A/B) real plan failed");
        require(std::bit_cast<std::uint32_t>(p.plan->source_buses[0].linear_gain) == 0x3784F352U &&
                p.plan->source_buses[0].linear_gain >= kestrel::kMinBusLinearGain,
                "BUS-36(A/D) -96 dB real plan mismatch");
        require(std::bit_cast<std::uint32_t>(p.plan->source_buses[1].linear_gain) == 0x417D953AU &&
                p.plan->source_buses[1].linear_gain <= kestrel::kMaxBusLinearGain,
                "BUS-36(B/D) +24 dB real plan mismatch");

        c.buses[0].gain_db = std::nextafter(-96.0F, 0.0F);
        c.buses[1].gain_db = std::nextafter(24.0F, 0.0F);
        const auto p_next = kestrel::build_bus_routing_plan(m_ep, c);
        require(p_next.ok() &&
                p_next.plan->source_buses[0].linear_gain >= kestrel::kMinBusLinearGain &&
                p_next.plan->source_buses[1].linear_gain <= kestrel::kMaxBusLinearGain,
                "BUS-36(C) nextafter endpoints failed");
    }

    // (E)-(K) Pass 1 candidate/existing-voice/filter-state preflight + later-slot zero mutation
    TempDir dir("kestrel_bus36");
    write_test_wav(dir.path / "a.wav", make_sine(256U, 440.0, 0.1F), {});
    write_test_wav(dir.path / "b.wav", make_sine(256U, 440.0, 0.1F), {});
    const kestrel::SampleBank bank = load_bank(m_ep, dir.path);
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m_ep);
    require(sel_res.ok(), "BUS-36 sel failed");

    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {
        {"bus_1", 0.0F, 0.0F, false, {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
        {"bus_2", 0.0F, 0.0F, false, {}},
    };
    cfg.group_filters = {
        {"grp_a", {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
    };
    const auto plan_res = kestrel::build_bus_routing_plan(m_ep, cfg);
    require(plan_res.ok(), "BUS-36 plan failed");
    const kestrel::BusRoutingPlan valid_plan = *plan_res.plan;

    {
        auto eng_res = kestrel::VoiceEngine::create({48000.0, 2U});
        require(eng_res.ok(), "BUS-36 engine failed");
        kestrel::VoiceEngine& engine = *eng_res.engine;
        const auto n0 = engine.note_on(*sel_res.selector, 0U, 60U, 127U);
        require(n0.status == kestrel::VoiceEventStatus::Ok, "BUS-36 n0 failed");

        kestrel::BusMixerState st;
        require(kestrel::allocate_bus_mixer_state(valid_plan, 2U, 16U, st).code == kestrel::BusMixerErrorCode::None, "BUS-36 alloc");
        std::vector<kestrel::SampleCursor> cursors(2U);
        std::vector<kestrel::VoiceFilterState> vfs(2U);
        std::vector<float> env(16U, 0.25F);
        const kestrel::VoiceFilterConfig vfc{true, kestrel::FilterMode::LowPass, 2000.0F, 0.70710677F, 0.0F, 0.0F, 0.0F};

        // Prime slot 0
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::None,
                "BUS-36 prime slot 0");

        const auto snap_c0 = snapshot_bytes(std::span<const kestrel::SampleCursor>(&cursors[0], 1U));
        const auto snap_r0 = snapshot_bytes(std::span<const kestrel::VoiceRoutingState>(&st.voice_routing[0], 1U));
        const auto snap_f0 = snapshot_bytes(std::span<const kestrel::VoiceFilterState>(&vfs[0], 1U));
        const auto snap_bl = snapshot_bytes(std::span<const float>(st.bus_left));

        auto assert_slot0_intact = [&]() {
            require(bytes_equal(std::span<const kestrel::SampleCursor>(&cursors[0], 1U), snap_c0), "BUS-36 slot 0 cursor mutated");
            require(bytes_equal(std::span<const kestrel::VoiceRoutingState>(&st.voice_routing[0], 1U), snap_r0), "BUS-36 slot 0 routing mutated");
            require(bytes_equal(std::span<const kestrel::VoiceFilterState>(&vfs[0], 1U), snap_f0), "BUS-36 slot 0 filter mutated");
            require(bytes_equal(std::span<const float>(st.bus_left), snap_bl), "BUS-36 bus_left mutated");
        };

        auto verify_no_mutation_after_call = [&](const kestrel::PlaybackErrorCode expected_err, const char* label) {
            const auto s_c = snapshot_bytes(std::span<const kestrel::SampleCursor>(cursors));
            const auto s_r = snapshot_bytes(std::span<const kestrel::VoiceRoutingState>(st.voice_routing));
            const auto s_f = snapshot_bytes(std::span<const kestrel::VoiceFilterState>(vfs));
            const auto s_gs = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.group_states));
            const auto s_bs = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.bus_states));
            const auto s_gl = snapshot_bytes(std::span<const float>(st.group_left));
            const auto s_gr = snapshot_bytes(std::span<const float>(st.group_right));
            const auto s_bl = snapshot_bytes(std::span<const float>(st.bus_left));
            const auto s_br = snapshot_bytes(std::span<const float>(st.bus_right));
            const auto s_e = snapshot_bytes(std::span<const float>(env));

            require(kestrel::render_active_voices_routed(
                        engine, bank, cursors, env, valid_plan, st, 16U,
                        kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == expected_err,
                    label);

            require(bytes_equal(std::span<const kestrel::SampleCursor>(cursors), s_c), "BUS-36 cursor mutated");
            require(bytes_equal(std::span<const kestrel::VoiceRoutingState>(st.voice_routing), s_r), "BUS-36 routing mutated");
            require(bytes_equal(std::span<const kestrel::VoiceFilterState>(vfs), s_f), "BUS-36 filter_states mutated");
            require(bytes_equal(std::span<const kestrel::StereoFilterState>(st.group_states), s_gs), "BUS-36 group_states mutated");
            require(bytes_equal(std::span<const kestrel::StereoFilterState>(st.bus_states), s_bs), "BUS-36 bus_states mutated");
            require(bytes_equal(std::span<const float>(st.group_left), s_gl), "BUS-36 group_left mutated");
            require(bytes_equal(std::span<const float>(st.group_right), s_gr), "BUS-36 group_right mutated");
            require(bytes_equal(std::span<const float>(st.bus_left), s_bl), "BUS-36 bus_left mutated");
            require(bytes_equal(std::span<const float>(st.bus_right), s_br), "BUS-36 bus_right mutated");
            require(bytes_equal(std::span<const float>(env), s_e), "BUS-36 env mutated");
        };

        // (G) Existing voice full numeric domain: snapshot AFTER invalid assignment, compare BEFORE restore
        {
            const double orig_pos = cursors[0].position_frames;
            for (const double bad_pos : {-1.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
                cursors[0].position_frames = bad_pos;
                verify_no_mutation_after_call(kestrel::PlaybackErrorCode::InvalidCursorState, "BUS-36(G) bad position_frames");
                cursors[0].position_frames = orig_pos;
            }

            const double orig_inc = cursors[0].phase_increment;
            for (const double bad_inc : {-0.5, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
                cursors[0].phase_increment = bad_inc;
                verify_no_mutation_after_call(kestrel::PlaybackErrorCode::InvalidCursorState, "BUS-36(G) bad phase_increment");
                cursors[0].phase_increment = orig_inc;
            }

            const float orig_gain = cursors[0].linear_gain;
            for (const float bad_gain : {-0.01F, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
                cursors[0].linear_gain = bad_gain;
                verify_no_mutation_after_call(kestrel::PlaybackErrorCode::InvalidCursorState, "BUS-36(G) bad linear_gain");
                cursors[0].linear_gain = orig_gain;
            }

            const float orig_pan = cursors[0].pan;
            for (const float bad_pan : {-1.01F, 1.01F, std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::infinity()}) {
                cursors[0].pan = bad_pan;
                verify_no_mutation_after_call(kestrel::PlaybackErrorCode::InvalidCursorState, "BUS-36(G) bad pan");
                cursors[0].pan = orig_pan;
            }
        }

        // (H) Existing voice with inconsistent zone_index / asset_index
        const std::size_t orig_zi = cursors[0].zone_index;
        cursors[0].zone_index = 1U;
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidCursorState,
                "BUS-36(H) zone_index mismatch");
        cursors[0].zone_index = orig_zi;
        assert_slot0_intact();

        const std::size_t orig_ai = cursors[0].asset_index;
        cursors[0].asset_index = 99U;
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidAsset,
                "BUS-36(H) asset_index mismatch");
        cursors[0].asset_index = orig_ai;
        assert_slot0_intact();

        // (I) Non-finite active VoiceFilterState rejected in Pass 1
        const double orig_ic1 = vfs[0].ch[0].ic1eq;
        vfs[0].ch[0].ic1eq = std::numeric_limits<double>::quiet_NaN();
        require(kestrel::render_active_voices_routed(
                    engine, bank, cursors, env, valid_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::NonFiniteOutput,
                "BUS-36(I) active VoiceFilterState NaN");
        vfs[0].ch[0].ic1eq = orig_ic1;
        assert_slot0_intact();

        // (J) Non-finite enabled group AND enabled bus StereoFilterState: snapshot AFTER injection, compare BEFORE restore
        // Case A: Enabled group filter state (Inf)
        st.group_states[0].ch[0].ic2eq = std::numeric_limits<double>::infinity();
        verify_no_mutation_after_call(kestrel::PlaybackErrorCode::NonFiniteOutput, "BUS-36(J) Case A group state Inf");
        st.group_states[0].ch[0].ic2eq = 0.0;

        // Case B: Enabled bus filter state (NaN)
        st.bus_states[0].ch[1].ic1eq = std::numeric_limits<double>::quiet_NaN();
        verify_no_mutation_after_call(kestrel::PlaybackErrorCode::NonFiniteOutput, "BUS-36(J) Case B bus state NaN");
        st.bus_states[0].ch[1].ic1eq = 0.0;

        // (E) & (K) Trigger slot 1 replacement whose zone_index is missing from a smaller SampleBank -> fails in Pass 1 with slot 0 intact!
        kestrel::InstrumentManifest m1 = m_ep;
        m1.zones.pop_back(); // only zone 0 in bank_missing
        const kestrel::SampleBank bank_missing = load_bank(m1, dir.path);
        const auto n1 = engine.note_on(*sel_res.selector, 0U, 64U, 127U); // zone_index = 1
        require(n1.status == kestrel::VoiceEventStatus::Ok, "BUS-36(E/K) n1 failed");
        require(kestrel::render_active_voices_routed(
                    engine, bank_missing, cursors, env, valid_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidSampleBounds,
                "BUS-36(E/K) later-slot missing binding must fail in Pass 1");
        assert_slot0_intact();

        // (F) Separate replacement-candidate preflight test for invalid asset metadata/bounds (zone_binding(1) exists, asset 1 corrupted)
        kestrel::SampleBank bank_bad_asset = load_bank(m_ep, dir.path);
        const_cast<kestrel::BoundedSampleAsset*>(bank_bad_asset.asset(1U))->frame_count = 0U;
        require(bank_bad_asset.zone_binding(1U) != nullptr, "BUS-36(F) binding must exist");
        require(kestrel::render_active_voices_routed(
                    engine, bank_bad_asset, cursors, env, valid_plan, st, 16U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::InvalidAsset,
                "BUS-36(F) replacement candidate invalid asset metadata must fail in Pass 1");
        assert_slot0_intact();
    }

    // (L) Runtime NaN in sample buffer aborts offline render
    const_cast<float*>(bank.asset_channel_data(0U, 0U))[10] = std::numeric_limits<float>::quiet_NaN();
    kestrel::OfflineRenderConfig ocfg{};
    ocfg.max_tail_frames = 1024U;
    ocfg.bus_config.enabled = true;
    ocfg.bus_config.buses = {{"bus_1", 0.0F, 0.0F, false, {}}, {"bus_2", 0.0F, 0.0F, false, {}}};
    kestrel::AudioBuffer out;
    kestrel::RenderReport rep;
    const auto err = render_offline(m_ep, bank, make_note_seq(60U, 0U, 128U), ocfg, out, rep);
    require(err.code == kestrel::RenderErrorCode::NonFiniteOutput, "BUS-36(L) runtime NaN must abort render");
}

void test_bus37_voice_filter_state_lifecycle() {
    TempDir dir("kestrel_bus37");
    write_test_wav(dir.path / "a.wav", make_sine(1024U, 600.0, 0.4F), {});
    write_test_wav(dir.path / "b.wav", make_sine(1024U, 800.0, 0.4F), {});
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2", 1024U);
    const kestrel::SampleBank bank = load_bank(m, dir.path);
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    require(sel_res.ok(), "BUS-37 selector failed");

    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {{"bus_1", 0.0F, 0.0F, false, {}}, {"bus_2", 0.0F, 0.0F, false, {}}};
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "BUS-37 plan failed");
    const kestrel::VoiceFilterConfig vfc{true, kestrel::FilterMode::LowPass, 1200.0F, 1.5F, 0.0F, 0.0F, 0.0F};

    // (A) First activation: resets pre-seeded filter state and assigns current_id
    {
        kestrel::VoiceEngineConfig vec{};
        vec.max_voices = 1U;
        vec.default_envelope.release_ms = 0.0F;
        auto eng_res = kestrel::VoiceEngine::create(vec);
        require(eng_res.ok(), "BUS-37(A) engine");
        const auto on0 = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 127U);
        kestrel::BusMixerState st;
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 64U, st).code == kestrel::BusMixerErrorCode::None, "BUS-37(A) alloc");
        std::vector<kestrel::SampleCursor> cursors(1U);
        std::vector<kestrel::VoiceFilterState> vfs(1U);
        vfs[0].ch[0].ic1eq = 999.0; // stale garbage with voice_id=0
        std::vector<float> env(64U, 0.0F);
        require(kestrel::render_active_voices_routed(
                    *eng_res.engine, bank, cursors, env, *plan_res.plan, st, 64U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::None,
                "BUS-37(A) render failed");
        require(vfs[0].voice_id == on0.voice_id && std::fabs(vfs[0].ch[0].ic1eq) < 10.0,
                "BUS-37(A) must reset old state and assign voice_id");

        // (B) Hard-cut replacement: resets filter state and assigns new VoiceId
        const auto on1 = eng_res.engine->note_on(*sel_res.selector, 0U, 64U, 127U);
        require(on1.voice_id != on0.voice_id, "BUS-37(B) steal");
        vfs[0].ch[0].ic1eq = 500.0;
        require(kestrel::render_active_voices_routed(
                    *eng_res.engine, bank, cursors, env, *plan_res.plan, st, 64U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::None,
                "BUS-37(B) render failed");
        require(vfs[0].voice_id == on1.voice_id && std::fabs(vfs[0].ch[0].ic1eq) < 10.0,
                "BUS-37(B) must reset state on steal and assign new voice_id");

        // (G) Inactive slot: clears filter state to VoiceFilterState{}
        (void)eng_res.engine->note_off(0U, 64U);
        require(eng_res.engine->active_voice_count() == 0U, "BUS-37(G) idle");
        require(kestrel::render_active_voices_routed(
                    *eng_res.engine, bank, cursors, env, *plan_res.plan, st, 64U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::None,
                "BUS-37(G) render failed");
        require(vfs[0].voice_id == 0U && vfs[0].ch[0].ic1eq == 0.0 && vfs[0].ch[0].ic2eq == 0.0,
                "BUS-37(G) inactive slot must clear filter_states[0]");
    }

    // (C) Continuous vs segmented reference render (preserved verbatim)
    auto run_setup = [&](const std::size_t block_frames, const std::size_t num_blocks,
                         std::vector<float>& out_concat, kestrel::VoiceFilterState& out_final_fs) {
        auto eng_res = kestrel::VoiceEngine::create({48000.0, 1U});
        require(eng_res.ok(), "BUS-37(C) engine failed");
        kestrel::VoiceEngine& engine = *eng_res.engine;
        const auto on = engine.note_on(*sel_res.selector, 0U, 60U, 127U);
        require(on.status == kestrel::VoiceEventStatus::Ok, "BUS-37(C) note_on failed");
        const auto snap = engine.voice_snapshot_at_slot(0U);
        require(snap.has_value(), "BUS-37(C) snapshot failed");

        kestrel::BusMixerState st;
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, block_frames, st).code == kestrel::BusMixerErrorCode::None,
                "BUS-37(C) alloc failed");
        std::vector<kestrel::SampleCursor> cursors(1U);
        require(kestrel::initialize_sample_cursor(cursors[0], *snap, bank) == kestrel::PlaybackErrorCode::None,
                "BUS-37(C) cursor init failed");
        st.voice_routing[0] = kestrel::VoiceRoutingState{on.voice_id, snap->zone.group_index};

        std::vector<kestrel::VoiceFilterState> vfs(1U);
        vfs[0].voice_id = on.voice_id;
        vfs[0].ch[0].ic1eq = 0.05;
        vfs[0].ch[0].ic2eq = -0.025;

        std::vector<float> env(block_frames, 0.0F);
        std::vector<float> ol(block_frames, 0.0F), or_(block_frames, 0.0F);
        out_concat.clear();

        for (std::size_t b = 0U; b < num_blocks; ++b) {
            require(kestrel::render_active_voices_routed(
                        engine, bank, cursors, env, *plan_res.plan, st, block_frames,
                        kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::None,
                    "BUS-37(C) render failed");
            require(vfs[0].voice_id == on.voice_id, "BUS-37(C) voice_id changed across block boundary");
            require(kestrel::mix_and_process_buses(*plan_res.plan, st, ol, or_) == kestrel::BusMixerErrorCode::None,
                    "BUS-37(C) mix failed");
            out_concat.insert(out_concat.end(), ol.begin(), ol.end());
        }
        out_final_fs = vfs[0];
    };

    std::vector<float> cont_out, seg_out;
    kestrel::VoiceFilterState cont_fs, seg_fs;
    run_setup(256U, 1U, cont_out, cont_fs);
    run_setup(64U, 4U, seg_out, seg_fs);

    require(cont_out.size() == seg_out.size(), "BUS-37(C) output size mismatch");
    for (std::size_t f = 0U; f < cont_out.size(); ++f) {
        require(std::bit_cast<std::uint32_t>(cont_out[f]) == std::bit_cast<std::uint32_t>(seg_out[f]),
                "BUS-37(C) continuous vs segmented output must be 0-ULP identical");
    }
    require(std::bit_cast<std::uint64_t>(cont_fs.ch[0].ic1eq) == std::bit_cast<std::uint64_t>(seg_fs.ch[0].ic1eq) &&
            std::bit_cast<std::uint64_t>(cont_fs.ch[0].ic2eq) == std::bit_cast<std::uint64_t>(seg_fs.ch[0].ic2eq),
            "BUS-37(C) final SVF integrators must be bit-identical");
    require(cont_fs.ch[0].ic1eq != 0.05 || cont_fs.ch[0].ic2eq != -0.025,
            "BUS-37(C) SVF integrators must actually change during processing");

    // (D), (E), (F), (H)
    {
        auto eng_res = kestrel::VoiceEngine::create({48000.0, 1U});
        require(eng_res.ok(), "BUS-37(D/E/F/H) engine failed");
        const auto on = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 127U);
        const auto snap = eng_res.engine->voice_snapshot_at_slot(0U);
        kestrel::BusMixerState st;
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 64U, st).code == kestrel::BusMixerErrorCode::None, "BUS-37 alloc");
        std::vector<kestrel::SampleCursor> cursors(1U);
        require(kestrel::initialize_sample_cursor(cursors[0], *snap, bank) == kestrel::PlaybackErrorCode::None, "BUS-37 cursor init");
        st.voice_routing[0] = kestrel::VoiceRoutingState{on.voice_id, snap->zone.group_index};
        std::vector<float> env(64U, 0.0F);

        // (D) Existing voice with stale finite filter voice_id != current_id resets and assigns current_id
        std::vector<kestrel::VoiceFilterState> vfs(1U);
        vfs[0].voice_id = on.voice_id + 10U;
        vfs[0].ch[0].ic1eq = 77.0;
        require(kestrel::render_active_voices_routed(
                    *eng_res.engine, bank, cursors, env, *plan_res.plan, st, 64U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::None,
                "BUS-37(D) stale finite state must reset cleanly");
        require(vfs[0].voice_id == on.voice_id && std::fabs(vfs[0].ch[0].ic1eq) < 10.0,
                "BUS-37(D) stale finite state not reset");

        // (E) Existing voice with stale NaN filter voice_id != current_id resets without rejection
        vfs[0].voice_id = on.voice_id + 42U;
        vfs[0].ch[0].ic1eq = std::numeric_limits<double>::quiet_NaN();
        require(kestrel::render_active_voices_routed(
                    *eng_res.engine, bank, cursors, env, *plan_res.plan, st, 64U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::None,
                "BUS-37(E) stale NaN filter state must reset cleanly");
        require(vfs[0].voice_id == on.voice_id && std::isfinite(vfs[0].ch[0].ic1eq),
                "BUS-37(E) stale NaN state not reset");

        // (F) Matching active voice_id with non-finite integrators rejected in Pass 1 with zero mutation
        vfs[0].ch[0].ic2eq = std::numeric_limits<double>::infinity();
        const auto snap_fs = snapshot_bytes(std::span<const kestrel::VoiceFilterState>(vfs));
        const auto snap_c = snapshot_bytes(std::span<const kestrel::SampleCursor>(cursors));
        require(kestrel::render_active_voices_routed(
                    *eng_res.engine, bank, cursors, env, *plan_res.plan, st, 64U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, vfs, vfc) == kestrel::PlaybackErrorCode::NonFiniteOutput,
                "BUS-37(F) matching active Inf filter state must reject");
        require(bytes_equal(std::span<const kestrel::VoiceFilterState>(vfs), snap_fs) &&
                bytes_equal(std::span<const kestrel::SampleCursor>(cursors), snap_c),
                "BUS-37(F) mutated state on rejection");

        // (H) Disabled filter_config never accesses filter_states (empty span succeeds)
        require(kestrel::render_active_voices_routed(
                    *eng_res.engine, bank, cursors, env, *plan_res.plan, st, 64U,
                    kestrel::InterpolationMode::Linear, nullptr, {}, {}, kestrel::VoiceFilterConfig{}) ==
                    kestrel::PlaybackErrorCode::None,
                "BUS-37(H) empty filter_states with disabled filter must succeed");
    }
}

void test_bus38_direct_mixer_preflight() {
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2", 64U);
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {
        {"bus_1", 0.0F, 0.0F, false, {true, kestrel::FilterMode::BandPass, 1000.0F, 5.0F}},
        {"bus_2", 0.0F, 0.0F, true, {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
    };
    cfg.group_filters = {
        {"grp_a", {true, kestrel::FilterMode::BandPass, 1000.0F, 5.0F}},
        {"grp_b", {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
    };
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "BUS-38 plan failed");
    const kestrel::BusRoutingPlan plan = *plan_res.plan;

    kestrel::BusMixerState st;
    require(kestrel::allocate_bus_mixer_state(plan, 1U, 16U, st).code == kestrel::BusMixerErrorCode::None, "BUS-38 alloc");

    // (E) Muted bus_2 NaN state neither accessed nor rejected
    st.bus_states[1].ch[0].ic1eq = std::numeric_limits<double>::quiet_NaN();
    std::vector<float> ol(16U, 0.33F), or_(16U, 0.44F);
    require(kestrel::mix_and_process_buses(plan, st, ol, or_) == kestrel::BusMixerErrorCode::None,
            "BUS-38(E) muted bus state must be ignored");

    // (A)-(D) Non-finite early group (0), later group (1), and bus (0) states with complete zero-mutation verification
    st.group_left[0] = 0.25F;
    st.group_right[0] = -0.15F;
    st.bus_left[0] = 0.5F;
    st.bus_right[0] = -0.5F;
    ol[0] = 0.33F;
    or_[0] = 0.44F;
    const auto snap_gs = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.group_states));
    const auto snap_bs = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.bus_states));
    const auto snap_gl = snapshot_bytes(std::span<const float>(st.group_left));
    const auto snap_gr = snapshot_bytes(std::span<const float>(st.group_right));
    const auto snap_bl = snapshot_bytes(std::span<const float>(st.bus_left));
    const auto snap_br = snapshot_bytes(std::span<const float>(st.bus_right));
    const auto snap_ol = snapshot_bytes(std::span<const float>(ol));
    const auto snap_or = snapshot_bytes(std::span<const float>(or_));

    auto check_reject = [&](const char* label,
                            const std::vector<std::uint8_t>& cur_gs,
                            const std::vector<std::uint8_t>& cur_bs) {
        require(kestrel::mix_and_process_buses(plan, st, ol, or_) == kestrel::BusMixerErrorCode::NonFiniteOutput, label);
        require(!kestrel::has_pending_mixer_tail(plan, st), "BUS-38(F) tail must be false on non-finite");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(st.group_states), cur_gs) &&
                bytes_equal(std::span<const kestrel::StereoFilterState>(st.bus_states), cur_bs) &&
                bytes_equal(std::span<const float>(st.group_left), snap_gl) &&
                bytes_equal(std::span<const float>(st.group_right), snap_gr) &&
                bytes_equal(std::span<const float>(st.bus_left), snap_bl) &&
                bytes_equal(std::span<const float>(st.bus_right), snap_br) &&
                bytes_equal(std::span<const float>(ol), snap_ol) &&
                bytes_equal(std::span<const float>(or_), snap_or),
                "BUS-38(D) state/scratch/output mutated");
    };

    st.group_states[0].ch[0].ic1eq = std::numeric_limits<double>::quiet_NaN();
    check_reject("BUS-38(A) early group NaN",
                 snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.group_states)),
                 snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.bus_states)));
    std::memcpy(st.group_states.data(), snap_gs.data(), snap_gs.size());

    st.group_states[1].ch[1].ic2eq = std::numeric_limits<double>::infinity();
    check_reject("BUS-38(B) later group Inf",
                 snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.group_states)),
                 snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.bus_states)));
    std::memcpy(st.group_states.data(), snap_gs.data(), snap_gs.size());

    st.bus_states[0].ch[0].ic1eq = std::numeric_limits<double>::quiet_NaN();
    check_reject("BUS-38(C) bus NaN",
                 snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.group_states)),
                 snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.bus_states)));
    std::memcpy(st.bus_states.data(), snap_bs.data(), snap_bs.size());

    // (G) Successful direct calls preserve group/bus tails across blocks
    st.group_left[0] = 1.0F;
    require(kestrel::mix_and_process_buses(plan, st, ol, or_) == kestrel::BusMixerErrorCode::None, "BUS-38(G) block 1");
    require(kestrel::has_pending_mixer_tail(plan, st), "BUS-38(G) tail expected after impulse");
    std::fill(st.group_left.begin(), st.group_left.end(), 0.0F);
    std::fill(st.bus_left.begin(), st.bus_left.end(), 0.0F);
    require(kestrel::mix_and_process_buses(plan, st, ol, or_) == kestrel::BusMixerErrorCode::None, "BUS-38(G) block 2");
    require(compute_rms(ol.data(), 0U, 16U) > 1e-4, "BUS-38(G) tail must continue across blocks");
}

void test_bus39_cursor_numeric_domain() {
    TempDir dir("kestrel_bus39");
    write_test_wav(dir.path / "a.wav", make_sine(256U, 440.0, 0.4F), {});
    write_test_wav(dir.path / "b.wav", make_sine(256U, 440.0, 0.4F), {});
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2", 256U);
    const kestrel::SampleBank bank = load_bank(m, dir.path);
    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
    require(sel_res.ok(), "BUS-39 sel");
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {{"bus_1", 0.0F, 0.0F, false, {}}, {"bus_2", 0.0F, 0.0F, false, {}}};
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    auto eng_res = kestrel::VoiceEngine::create({48000.0, 1U});
    const auto n0 = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 127U);
    require(n0.status == kestrel::VoiceEventStatus::Ok, "BUS-39 n0");

    kestrel::BusMixerState st;
    require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 16U, st).code == kestrel::BusMixerErrorCode::None, "BUS-39 alloc");
    std::vector<kestrel::SampleCursor> cursors(1U);
    std::vector<float> env(16U, 0.25F);
    require(kestrel::render_active_voices_routed(*eng_res.engine, bank, cursors, env, *plan_res.plan, st, 16U) ==
                kestrel::PlaybackErrorCode::None,
            "BUS-39 prime");

    // Zero linear_gain and exact pan = +/-1.0 accepted
    cursors[0].linear_gain = 0.0F;
    cursors[0].pan = -1.0F;
    require(kestrel::render_active_voices_routed(*eng_res.engine, bank, cursors, env, *plan_res.plan, st, 16U) ==
                kestrel::PlaybackErrorCode::None,
            "BUS-39 zero gain and pan=-1 must pass");
    cursors[0].pan = 1.0F;
    require(kestrel::render_active_voices_routed(*eng_res.engine, bank, cursors, env, *plan_res.plan, st, 16U) ==
                kestrel::PlaybackErrorCode::None,
            "BUS-39 pan=+1 must pass");

    auto assert_bus39_reject = [&](const char* label) {
        const auto snap_c = snapshot_bytes(std::span<const kestrel::SampleCursor>(cursors));
        const auto snap_r = snapshot_bytes(std::span<const kestrel::VoiceRoutingState>(st.voice_routing));
        const auto snap_bl = snapshot_bytes(std::span<const float>(st.bus_left));
        const auto snap_br = snapshot_bytes(std::span<const float>(st.bus_right));
        const auto snap_e = snapshot_bytes(std::span<const float>(env));
        require(kestrel::render_active_voices_routed(*eng_res.engine, bank, cursors, env, *plan_res.plan, st, 16U) ==
                    kestrel::PlaybackErrorCode::InvalidCursorState,
                label);
        require(bytes_equal(std::span<const kestrel::SampleCursor>(cursors), snap_c) &&
                bytes_equal(std::span<const kestrel::VoiceRoutingState>(st.voice_routing), snap_r) &&
                bytes_equal(std::span<const float>(st.bus_left), snap_bl) &&
                bytes_equal(std::span<const float>(st.bus_right), snap_br) &&
                bytes_equal(std::span<const float>(env), snap_e),
                "BUS-39 mutated state or buffers on rejection");
    };

    for (const float bad_g : {-0.01F, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        cursors[0].linear_gain = bad_g;
        assert_bus39_reject("BUS-39 bad linear_gain");
    }
    cursors[0].linear_gain = 1.0F;
    for (const float bad_p : {-1.01F, 1.01F, std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::infinity()}) {
        cursors[0].pan = bad_p;
        assert_bus39_reject("BUS-39 bad pan");
    }
}

void test_bus40_public_validator_standalone() {
    const kestrel::InstrumentManifest m = make_two_group_manifest("bus_1", "bus_2", 64U);
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = {
        {"bus_1", 0.0F, 0.0F, false, {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
        {"bus_2", 0.0F, 0.0F, true, {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
    };
    cfg.group_filters = {
        {"grp_a", {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
        {"grp_b", {true, kestrel::FilterMode::LowPass, 1000.0F, 0.70710677F}},
    };
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "BUS-40 plan failed");
    const kestrel::BusRoutingPlan valid_plan = *plan_res.plan;

    kestrel::BusMixerState st;
    require(kestrel::allocate_bus_mixer_state(valid_plan, 2U, 16U, st).code == kestrel::BusMixerErrorCode::None, "BUS-40 alloc");

    // (A) Valid dimensions & finite states + (G) muted bus_2 NaN uninspected
    st.bus_states[1].ch[0].ic1eq = std::numeric_limits<double>::quiet_NaN();
    require(kestrel::validate_enabled_mixer_filter_states(valid_plan, st) == kestrel::BusMixerErrorCode::None,
            "BUS-40(A/G) failed");

    // (B) Undersized group_states
    {
        auto bad_st = st;
        bad_st.group_states.pop_back();
        const auto snap_g = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.group_states));
        const auto snap_b = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.bus_states));
        require(kestrel::validate_enabled_mixer_filter_states(valid_plan, bad_st) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-40(B) failed");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.group_states), snap_g) &&
                bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.bus_states), snap_b),
                "BUS-40(H) B");
    }

    // (C) Undersized bus_states
    {
        auto bad_st = st;
        bad_st.bus_states.pop_back();
        const auto snap_g = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.group_states));
        const auto snap_b = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.bus_states));
        require(kestrel::validate_enabled_mixer_filter_states(valid_plan, bad_st) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-40(C) failed");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.group_states), snap_g) &&
                bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.bus_states), snap_b),
                "BUS-40(H) C");
    }

    // (D) Mismatched group_filters / buses vectors
    {
        const auto snap_g = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.group_states));
        const auto snap_b = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.bus_states));
        auto bp = valid_plan;
        bp.group_filters.pop_back();
        require(kestrel::validate_enabled_mixer_filter_states(bp, st) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-40(D) group_filters failed");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(st.group_states), snap_g) &&
                bytes_equal(std::span<const kestrel::StereoFilterState>(st.bus_states), snap_b),
                "BUS-40(H) D1");
        bp = valid_plan;
        bp.source_buses.pop_back();
        require(kestrel::validate_enabled_mixer_filter_states(bp, st) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-40(D) buses failed");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(st.group_states), snap_g) &&
                bytes_equal(std::span<const kestrel::StereoFilterState>(st.bus_states), snap_b),
                "BUS-40(H) D2");
    }

    // (E) Invalid group_count / bus_count / inconsistent flags
    {
        const auto snap_g = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.group_states));
        const auto snap_b = snapshot_bytes(std::span<const kestrel::StereoFilterState>(st.bus_states));
        auto bp = valid_plan;
        bp.group_count = kestrel::kMaxMixerGroups + 1U;
        require(kestrel::validate_enabled_mixer_filter_states(bp, st) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-40(E) group_count failed");
        bp = valid_plan;
        bp.source_bus_count = 0U;
        require(kestrel::validate_enabled_mixer_filter_states(bp, st) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-40(E) bus_count=0 failed");
        bp = valid_plan;
        bp.any_group_filter_enabled = false;
        require(kestrel::validate_enabled_mixer_filter_states(bp, st) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-40(E) group flag failed");
        bp = valid_plan;
        bp.any_bus_filter_enabled = false;
        require(kestrel::validate_enabled_mixer_filter_states(bp, st) == kestrel::BusMixerErrorCode::InvalidBufferSize,
                "BUS-40(E) bus flag failed");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(st.group_states), snap_g) &&
                bytes_equal(std::span<const kestrel::StereoFilterState>(st.bus_states), snap_b),
                "BUS-40(H) E");
    }

    // (F) & (H) Early and later enabled group/bus non-finite integrators preserve all state bit-for-bit
    {
        auto bad_st = st;
        bad_st.group_states[0].ch[0].ic1eq = std::numeric_limits<double>::quiet_NaN();
        auto snap_g = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.group_states));
        auto snap_b = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.bus_states));
        require(kestrel::validate_enabled_mixer_filter_states(valid_plan, bad_st) == kestrel::BusMixerErrorCode::NonFiniteOutput,
                "BUS-40(F) early group failed");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.group_states), snap_g) &&
                bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.bus_states), snap_b),
                "BUS-40(H) F1");

        bad_st = st;
        bad_st.group_states[1].ch[1].ic2eq = std::numeric_limits<double>::infinity();
        snap_g = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.group_states));
        snap_b = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.bus_states));
        require(kestrel::validate_enabled_mixer_filter_states(valid_plan, bad_st) == kestrel::BusMixerErrorCode::NonFiniteOutput,
                "BUS-40(F) later group failed");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.group_states), snap_g) &&
                bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.bus_states), snap_b),
                "BUS-40(H) F2");

        bad_st = st;
        bad_st.bus_states[0].ch[1].ic1eq = -std::numeric_limits<double>::infinity();
        snap_g = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.group_states));
        snap_b = snapshot_bytes(std::span<const kestrel::StereoFilterState>(bad_st.bus_states));
        require(kestrel::validate_enabled_mixer_filter_states(valid_plan, bad_st) == kestrel::BusMixerErrorCode::NonFiniteOutput,
                "BUS-40(F) bus 0 failed");
        require(bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.group_states), snap_g) &&
                bytes_equal(std::span<const kestrel::StereoFilterState>(bad_st.bus_states), snap_b),
                "BUS-40(H) F3");
    }
}

void test_dsp007d_plan_and_state_validation() {
    kestrel::InstrumentManifest m{};
    m.instrument.id = "dsp007d_plan";
    kestrel::GroupDefinition g0{};
    g0.id = "g0";
    g0.output_bus = "main";
    m.groups.push_back(g0);
    m.buses.push_back(kestrel::BusDefinition{"main", 0.0F, 0.0F, false, {}});

    kestrel::ConvolutionIrRegistry reg;
    kestrel::ConvolutionIrSource src{};
    src.interleaved_samples = {1.0F, 0.5F};
    src.sample_rate = 48000U;
    src.channel_count = 2U;
    src.layout = kestrel::IrChannelLayout::Stereo;
    const auto prep = kestrel::prepare_impulse_response(src, reg);
    require(prep.ok(), "DSP-007d prep IR failed");

    // 1. Unconditional wet_trim_db validation (even when convolution is disabled)
    for (const float bad_trim : {
             std::numeric_limits<float>::quiet_NaN(),
             std::numeric_limits<float>::infinity(),
             -std::numeric_limits<float>::infinity(),
             -24.1F,
             24.1F}) {
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux0";
        aux.convolution.enabled = false;
        aux.convolution.wet_trim_db = bad_trim;
        cfg.aux_buses.push_back(aux);
        const auto res = kestrel::build_bus_routing_plan(m, cfg);
        require(!res.ok() && res.error.code == kestrel::BusMixerErrorCode::InvalidConfig,
                "DSP-007d invalid wet_trim_db must be rejected unconditionally");
    }

    // 2. Enabled convolution requires non-null prepared IR
    {
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux0";
        aux.convolution.enabled = true;
        aux.convolution.ir = nullptr;
        cfg.aux_buses.push_back(aux);
        const auto res = kestrel::build_bus_routing_plan(m, cfg);
        require(!res.ok() && res.error.code == kestrel::BusMixerErrorCode::InvalidConfig,
                "DSP-007d enabled convolution with null IR must be rejected");
    }

    // 3. Disabled convolution with valid wet_trim_db preserves any_aux_convolution_enabled == false
    {
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux0";
        aux.convolution.enabled = false;
        aux.convolution.wet_trim_db = -6.0F;
        cfg.aux_buses.push_back(aux);
        const auto res = kestrel::build_bus_routing_plan(m, cfg);
        require(res.ok(), "DSP-007d disabled convolution with valid wet_trim_db should succeed");
        require(!res.plan->any_aux_convolution_enabled, "any_aux_convolution_enabled should be false");
        require(!res.plan->requires_aux_processing, "requires_aux_processing should be false");
        kestrel::BusMixerState st{};
        require(kestrel::allocate_bus_mixer_state(*res.plan, 4U, 128U, st).code == kestrel::BusMixerErrorCode::None,
                "allocate_bus_mixer_state failed for disabled conv");
        require(st.aux_convolver_states.empty(), "aux_convolver_states must be empty when disabled");
    }

    // 4. Enabled + disabled aux returns: only enabled return allocates FDL buffers
    kestrel::BusMixerConfig cfg{};
    cfg.enabled = true;
    kestrel::AuxBusDefinition aux0{};
    aux0.processing.id = "aux_conv";
    aux0.convolution.enabled = true;
    aux0.convolution.ir = prep.ir;
    aux0.convolution.wet_trim_db = -6.0F;
    kestrel::AuxBusDefinition aux1{};
    aux1.processing.id = "aux_dry";
    aux1.convolution.enabled = false;
    cfg.aux_buses.push_back(aux0);
    cfg.aux_buses.push_back(aux1);
    const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "DSP-007d mixed aux plan failed");
    require(plan_res.plan->any_aux_convolution_enabled, "any_aux_convolution_enabled must be true");
    require(plan_res.plan->requires_aux_processing, "requires_aux_processing must be true");
    require(!plan_res.plan->use_legacy_fast_path, "use_legacy_fast_path must be false");

    kestrel::BusMixerState state{};
    require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 4U, 128U, state).code == kestrel::BusMixerErrorCode::None,
            "DSP-007d allocate_bus_mixer_state failed");
    require(state.aux_convolver_states.size() == 2U, "aux_convolver_states size must equal aux_bus_count");
    require(!state.aux_convolver_states[0].fdl_re.empty(), "enabled aux must have allocated FDL");
    require(state.aux_convolver_states[1].fdl_re.empty(), "disabled aux must not allocate FDL");
    require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, state) == kestrel::BusMixerErrorCode::None,
            "DSP-007d valid state preflight failed");

    // 5. OOM rollback preserves existing out_state
    {
        kestrel::BusMixerState guard_state{};
        guard_state.block_size = 77U;
        g_fail_next_allocation.store(1, std::memory_order_relaxed);
        const auto oom_err = kestrel::allocate_bus_mixer_state(*plan_res.plan, 4U, 128U, guard_state);
        g_fail_next_allocation.store(0, std::memory_order_relaxed);
        require(oom_err.code == kestrel::BusMixerErrorCode::AllocationFailed,
                "DSP-007d OOM must return AllocationFailed");
        require(guard_state.block_size == 77U, "DSP-007d OOM must preserve out_state");
    }

    // 6. BusMixerState::swap() swaps aux_convolver_states
    {
        kestrel::BusMixerState other{};
        state.swap(other);
        require(other.aux_convolver_states.size() == 2U && state.aux_convolver_states.empty(),
                "BusMixerState::swap must swap aux_convolver_states");
        state.swap(other);
    }

    // 7. State count / metadata validation & O(aux_bus_count) FDL non-scan preflight
    {
        kestrel::BusMixerState bad_sz = state;
        bad_sz.aux_convolver_states.pop_back();
        require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, bad_sz) ==
                    kestrel::BusMixerErrorCode::InvalidBufferSize,
                "DSP-007d mismatched aux_convolver_states size must fail preflight");

        bad_sz = state;
        bad_sz.aux_convolver_states.clear();
        require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, bad_sz) ==
                    kestrel::BusMixerErrorCode::InvalidBufferSize,
                "DSP-007d empty aux_convolver_states must fail preflight");

        bad_sz = state;
        bad_sz.aux_convolver_states.push_back(kestrel::AuxConvolverState{});
        require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, bad_sz) ==
                    kestrel::BusMixerErrorCode::InvalidBufferSize,
                "DSP-007d oversized aux_convolver_states must fail preflight");

        kestrel::BusMixerState bad_meta = state;
        bad_meta.aux_convolver_states[0].metadata.partition_count = 99U;
        require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, bad_meta) ==
                    kestrel::BusMixerErrorCode::InvalidBufferSize,
                "DSP-007d corrupted convolver metadata must fail preflight");

        // Invalid state indices (fdl_head, fifo_pos) and malformed state dimensions
        kestrel::BusMixerState bad_idx = state;
        bad_idx.aux_convolver_states[0].metadata.fdl_head =
            bad_idx.aux_convolver_states[0].metadata.partition_count;
        require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, bad_idx) ==
                    kestrel::BusMixerErrorCode::InvalidBufferSize,
                "DSP-007d out-of-range fdl_head must fail preflight");

        bad_idx = state;
        bad_idx.aux_convolver_states[0].metadata.fifo_pos = kestrel::kConvolutionPartitionSize;
        require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, bad_idx) ==
                    kestrel::BusMixerErrorCode::InvalidBufferSize,
                "DSP-007d out-of-range fifo_pos must fail preflight");

        kestrel::BusMixerState bad_dim = state;
        bad_dim.aux_convolver_states[0].fdl_re.resize(1U);
        require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, bad_dim) ==
                    kestrel::BusMixerErrorCode::InvalidBufferSize,
                "DSP-007d malformed fdl_re dimension must fail preflight");

        bad_dim = state;
        bad_dim.aux_convolver_states[0].output_fifo_l.resize(1U);
        require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, bad_dim) ==
                    kestrel::BusMixerErrorCode::InvalidBufferSize,
                "DSP-007d malformed output_fifo_l dimension must fail preflight");

        // Scratch memory budget exhaustion with convolution enabled
        kestrel::BusMixerState scratch_oom{};
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 2000000U, scratch_oom).code ==
                    kestrel::BusMixerErrorCode::MemoryBudgetExceeded,
                "DSP-007d mixer scratch budget exhaustion must return MemoryBudgetExceeded");

        // O(1) preflight must NOT scan FDL samples (put NaN in FDL, preflight still returns None)
        kestrel::BusMixerState nan_fdl = state;
        nan_fdl.aux_convolver_states[0].fdl_re[0] = std::numeric_limits<float>::quiet_NaN();
        require(kestrel::validate_enabled_mixer_filter_states(*plan_res.plan, nan_fdl) ==
                    kestrel::BusMixerErrorCode::None,
                "DSP-007d O(aux_bus_count) preflight must not scan FDL");
    }

    // 8. Separate convolution-state budget (kMaxConvolutionStateBytes vs kMaxMixerScratchBytes)
    {
        // Note: With kMaxBuses=8 (aux<=7) and kMaxIrFrames=240000 (469 partitions), worst-case
        // valid BusRoutingPlan uses 7 * 3,878,288 = 27,148,016 bytes (< 32 MiB kMaxConvolutionStateBytes).
        // First verify 7 max-length 5s IR returns succeed under public allocate_bus_mixer_state()
        // even though 27.1 MB > 16 MB kMaxMixerScratchBytes.
        kestrel::ConvolutionIrRegistry big_reg;
        kestrel::ConvolutionIrSource big_src{};
        big_src.interleaved_samples.assign(240000U, 0.0F);
        big_src.interleaved_samples[0] = 1.0F;
        big_src.sample_rate = 48000U;
        big_src.channel_count = 1U;
        big_src.layout = kestrel::IrChannelLayout::Mono;
        const auto big_prep = kestrel::prepare_impulse_response(big_src, big_reg);
        require(big_prep.ok(), "DSP-007d 5s Mono IR prep failed");

        kestrel::BusMixerConfig big_cfg{};
        big_cfg.enabled = true;
        for (int i = 0; i < 7; ++i) {
            kestrel::AuxBusDefinition a{};
            a.processing.id = "aux_" + std::to_string(i);
            a.convolution.enabled = true;
            a.convolution.ir = big_prep.ir;
            big_cfg.aux_buses.push_back(a);
        }
        const auto big_plan = kestrel::build_bus_routing_plan(m, big_cfg);
        require(big_plan.ok(), "DSP-007d 7-aux plan failed");
        kestrel::BusMixerState big_state{};
        require(kestrel::allocate_bus_mixer_state(*big_plan.plan, 1U, 128U, big_state).code ==
                    kestrel::BusMixerErrorCode::None,
                "DSP-007d 27.1 MB conv state must succeed separately from 16 MB scratch budget");

        // Now test the exact convolution-state budget enforcement directly using
        // detail::allocate_bus_mixer_state_with_budget() with a 2-enabled + 1-disabled return plan.
        // Single 1-partition AuxConvolverState logical bytes = 2 * 1 * 513 * 2 * 4 + 28,736 = 36,944 B.
        constexpr std::size_t kSinglePartStateBytes = 36944U;
        kestrel::BusMixerConfig b_cfg{};
        b_cfg.enabled = true;
        kestrel::AuxBusDefinition e0{}, e1{}, d0{};
        e0.processing.id = "e0";
        e0.convolution.enabled = true;
        e0.convolution.ir = prep.ir;
        e1.processing.id = "e1";
        e1.convolution.enabled = true;
        e1.convolution.ir = prep.ir;
        d0.processing.id = "d0";
        d0.convolution.enabled = false;
        b_cfg.aux_buses = {e0, e1, d0};
        const auto b_plan = kestrel::build_bus_routing_plan(m, b_cfg);
        require(b_plan.ok(), "DSP-007d budget test plan failed");

        // Below/at exact 2-return budget succeeds (disabled return adds 0 bytes)
        kestrel::BusMixerState exact_budget_st{};
        require(kestrel::detail::allocate_bus_mixer_state_with_budget(
                    *b_plan.plan, 1U, 128U, kestrel::kMaxMixerScratchBytes,
                    2U * kSinglePartStateBytes, exact_budget_st).code ==
                    kestrel::BusMixerErrorCode::None,
                "DSP-007d exact convolution state budget must succeed");

        // 1 byte below 2-return budget fails with MemoryBudgetExceeded and preserves pre-existing state
        kestrel::BusMixerState guard_st{};
        guard_st.block_size = 99U;
        require(kestrel::detail::allocate_bus_mixer_state_with_budget(
                    *b_plan.plan, 1U, 128U, kestrel::kMaxMixerScratchBytes,
                    2U * kSinglePartStateBytes - 1U, guard_st).code ==
                    kestrel::BusMixerErrorCode::MemoryBudgetExceeded,
                "DSP-007d exceeding convolution state budget must return MemoryBudgetExceeded");
        require(guard_st.block_size == 99U,
                "DSP-007d MemoryBudgetExceeded must leave pre-existing BusMixerState unchanged");
    }
}

void test_dsp007d_processing_chain_mute_tail_and_no_alloc() {
    kestrel::InstrumentManifest m{};
    m.instrument.id = "dsp007d_proc";
    kestrel::GroupDefinition g0{};
    g0.id = "g0";
    g0.output_bus = "main";
    m.groups.push_back(g0);
    m.buses.push_back(kestrel::BusDefinition{"main", 0.0F, 0.0F, false, {}});

    kestrel::ConvolutionIrRegistry reg;
    auto prep_ir = [&](std::vector<float> samples, std::uint16_t ch, kestrel::IrChannelLayout layout) {
        kestrel::ConvolutionIrSource s{};
        s.interleaved_samples = std::move(samples);
        s.sample_rate = 48000U;
        s.channel_count = ch;
        s.layout = layout;
        const auto r = kestrel::prepare_impulse_response(s, reg);
        require(r.ok(), "DSP-007d IR prep failed");
        return r.ir;
    };

    const auto mono_ir = prep_ir({1.0F}, 1U, kestrel::IrChannelLayout::Mono);
    const auto stereo_ir = prep_ir({1.0F, 0.5F}, 2U, kestrel::IrChannelLayout::Stereo);
    const auto ts4_ir = prep_ir({0.5F, 0.25F, 0.125F, 0.5F}, 4U, kestrel::IrChannelLayout::TrueStereo4);

    // Test Mono, Stereo, TrueStereo4 + wet_trim + aux gain + aux pan + mute + tail + 0-alloc
    for (const auto& ir : {mono_ir, stereo_ir, ts4_ir}) {
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux0";
        aux.processing.gain_db = -6.0F;
        aux.processing.pan = 0.0F;
        aux.processing.filter.enabled = true;
        aux.processing.filter.mode = kestrel::FilterMode::LowPass;
        aux.processing.filter.cutoff_hz = 2000.0F;
        aux.convolution.enabled = true;
        aux.convolution.ir = ir;
        aux.convolution.wet_trim_db = -6.0F;
        cfg.aux_buses.push_back(aux);

        kestrel::AuxSendDefinition send{};
        send.id = "s0";
        send.source_bus_id = "main";
        send.destination_aux_id = "aux0";
        send.tap_point = kestrel::SendTapPoint::PreFader;
        send.gain_db = 0.0F;
        send.enabled = true;
        cfg.aux_sends.push_back(send);

        const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
        require(plan_res.ok(), "DSP-007d proc plan failed");
        kestrel::BusMixerState state{};
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 512U, state).code ==
                    kestrel::BusMixerErrorCode::None,
                "DSP-007d proc alloc failed");

        std::vector<float> out_l(512U, 0.0F);
        std::vector<float> out_r(512U, 0.0F);
        state.bus_left[0] = 1.0F;
        state.bus_right[0] = 0.5F;

        {
            ScopedNoAllocations no_alloc;
            require(kestrel::mix_and_process_buses(*plan_res.plan, state, out_l, out_r) ==
                        kestrel::BusMixerErrorCode::None,
                    "DSP-007d mix_and_process_buses failed");
            require(kestrel::has_pending_mixer_tail(*plan_res.plan, state),
                    "DSP-007d has_pending_mixer_tail must be true after impulse");
            require(kestrel::max_pending_convolution_tail_frames(*plan_res.plan, state) == 1U,
                    "DSP-007d max_pending_convolution_tail_frames must equal 1 after 512-frame block with L_IR=1");
        }

        // Next 512-frame block produces wet output at frame 0 (due to B=512 latency)
        std::fill(state.bus_left.begin(), state.bus_left.end(), 0.0F);
        std::fill(state.bus_right.begin(), state.bus_right.end(), 0.0F);
        std::fill(out_l.begin(), out_l.end(), 0.0F);
        std::fill(out_r.begin(), out_r.end(), 0.0F);
        require(kestrel::mix_and_process_buses(*plan_res.plan, state, out_l, out_r) ==
                    kestrel::BusMixerErrorCode::None,
                "DSP-007d second block failed");
        require(std::fabs(out_l[0]) > 1e-4F && std::fabs(out_r[0]) > 1e-4F,
                "DSP-007d wet convolution output must arrive after B=512 latency");
        require(kestrel::max_pending_convolution_tail_frames(*plan_res.plan, state) == 0U,
                "DSP-007d convolution tail must be 0 after draining");
    }

    // Muted return emits exact silence and freezes AuxConvolverState
    {
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux_muted";
        aux.processing.muted = true;
        aux.convolution.enabled = true;
        aux.convolution.ir = stereo_ir;
        cfg.aux_buses.push_back(aux);

        kestrel::AuxSendDefinition send{};
        send.id = "s0";
        send.source_bus_id = "main";
        send.destination_aux_id = "aux_muted";
        send.enabled = true;
        cfg.aux_sends.push_back(send);

        const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
        require(plan_res.ok(), "DSP-007d mute plan failed");
        kestrel::BusMixerState state{};
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 128U, state).code ==
                    kestrel::BusMixerErrorCode::None,
                "DSP-007d mute alloc failed");
        state.aux_convolver_states[0].metadata.remaining_tail_frames = 42U;
        state.aux_convolver_states[0].metadata.fifo_pos = 7U;
        state.aux_convolver_states[0].input_fifo_l[0] = 0.25F;
        state.aux_convolver_states[0].output_fifo_l[0] = -0.125F;
        state.aux_convolver_states[0].fdl_re[0] = 0.5F;
        const auto snap_fdl_re = snapshot_bytes(std::span<const float>(state.aux_convolver_states[0].fdl_re));
        const auto snap_in_fifo = snapshot_bytes(std::span<const float>(state.aux_convolver_states[0].input_fifo_l));
        const auto snap_out_fifo = snapshot_bytes(std::span<const float>(state.aux_convolver_states[0].output_fifo_l));
        state.bus_left[0] = 1.0F;
        state.bus_right[0] = 1.0F;
        std::vector<float> out_l(128U, 0.0F);
        std::vector<float> out_r(128U, 0.0F);
        require(kestrel::mix_and_process_buses(*plan_res.plan, state, out_l, out_r) ==
                    kestrel::BusMixerErrorCode::None,
                "DSP-007d mute mix failed");
        require(out_l[0] == 1.0F && out_r[0] == 1.0F, "Muted aux return must emit exact silence");
        require(state.aux_convolver_states[0].metadata.remaining_tail_frames == 42U &&
                    state.aux_convolver_states[0].metadata.fifo_pos == 7U &&
                    bytes_equal(std::span<const float>(state.aux_convolver_states[0].fdl_re), snap_fdl_re) &&
                    bytes_equal(std::span<const float>(state.aux_convolver_states[0].input_fifo_l), snap_in_fifo) &&
                    bytes_equal(std::span<const float>(state.aux_convolver_states[0].output_fifo_l), snap_out_fifo),
                "Muted aux return must freeze entire AuxConvolverState (FIFO, FDL, tail counter)");
        require(!kestrel::has_pending_mixer_tail(*plan_res.plan, state),
                "Muted aux return must not report pending mixer tail");
        require(kestrel::max_pending_convolution_tail_frames(*plan_res.plan, state) == 0U,
                "Muted aux return must report 0 pending convolution tail");
    }

    // Direct max_pending_convolution_tail_frames() across multiple enabled returns + muted return
    {
        const auto long_ir = prep_ir(std::vector<float>(700U, 0.1F), 1U, kestrel::IrChannelLayout::Mono);
        const auto muted_ir = prep_ir(std::vector<float>(2000U, 0.1F), 1U, kestrel::IrChannelLayout::Mono);

        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        kestrel::AuxBusDefinition a0{}, a1{}, a2{};
        a0.processing.id = "aux_short";
        a0.convolution.enabled = true;
        a0.convolution.ir = mono_ir; // L_IR = 1
        a1.processing.id = "aux_long";
        a1.convolution.enabled = true;
        a1.convolution.ir = long_ir; // L_IR = 700
        a2.processing.id = "aux_muted";
        a2.processing.muted = true;
        a2.convolution.enabled = true;
        a2.convolution.ir = muted_ir; // L_IR = 2000 (muted)
        cfg.aux_buses = {a0, a1, a2};
        cfg.aux_sends = {
            {"s0", "bus_1", "aux_short", 0.0F, kestrel::SendTapPoint::PreFader, true},
            {"s1", "bus_1", "aux_long", 0.0F, kestrel::SendTapPoint::PreFader, true},
            {"s2", "bus_1", "aux_muted", 0.0F, kestrel::SendTapPoint::PreFader, true},
        };
        kestrel::InstrumentManifest m2 = m;
        m2.buses[0].id = "bus_1";
        m2.groups[0].output_bus = "bus_1";
        const auto plan_res = kestrel::build_bus_routing_plan(m2, cfg);
        require(plan_res.ok(), "DSP-007d multi-return direct tail plan failed");
        kestrel::BusMixerState st{};
        require(kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, 128U, st).code ==
                    kestrel::BusMixerErrorCode::None, "DSP-007d multi-return alloc failed");
        st.bus_left[0] = 1.0F;
        std::vector<float> ol(128U, 0.0F), or_s(128U, 0.0F);
        require(kestrel::mix_and_process_buses(*plan_res.plan, st, ol, or_s) ==
                    kestrel::BusMixerErrorCode::None, "DSP-007d multi-return mix failed");
        // aux_short tail = (512 + 1 - 1) - 127 = 385; aux_long tail = (512 + 700 - 1) - 127 = 1084; aux_muted = ignored
        require(st.aux_convolver_states[0].metadata.remaining_tail_frames == 385ULL,
                "short return must have shorter pending tail (385)");
        require(st.aux_convolver_states[1].metadata.remaining_tail_frames == 1084ULL,
                "long return must have longer pending tail (1084)");
        require(st.aux_convolver_states[2].metadata.remaining_tail_frames == 0ULL,
                "muted return must remain frozen at 0");
        require(kestrel::max_pending_convolution_tail_frames(*plan_res.plan, st) == 1084ULL,
                "max_pending_convolution_tail_frames must return max across non-muted enabled returns (1084)");
    }
}

} // namespace

int main() {
    try {
        test_bus01_default_single_bus_zero_ulp();
        test_bus02_bus03_multi_group_and_multi_bus();
        test_bus04_bus05_bus06_plan_validation_and_limits();
        test_dsp006_imp001_auxiliary_plan_validation();
        test_bus07_bus08_bus33_isolation_and_leakage_proof();
        test_bus09_bus10_bus11_svf_response_and_stereo_isolation();
        test_bus12_bus15_bus32_gain_pan_mute();
        test_bus14_no_rt_allocations();
        test_bus16_bus17_non_finite_and_denormal();
        test_bus18_block_partition_invariance();
        test_bus19_memory_budget_and_overflow();
        test_dsp006_imp002_auxiliary_state_preflight_and_failure_atomicity();
        test_dsp006_imp003_send_and_aux_processing();
        test_bus20_legacy_v1_compat();
        test_bus21_bus23_steal_and_routing_clear();
        test_bus22_bus31_filter_validation();
        test_bus24_bus25_bus26_bus27_bus28_tails_and_mute();
        test_bus29_bus30_manifest_parsing_and_precedence();
        test_bus34_routed_preflight_validation();
        test_bus35_identity_pairing_and_bus_bounds();
        test_bus36_endpoints_candidate_preflight_and_nan();
        test_bus37_voice_filter_state_lifecycle();
        test_bus38_direct_mixer_preflight();
        test_bus39_cursor_numeric_domain();
        test_bus40_public_validator_standalone();
        test_dsp007d_plan_and_state_validation();
        test_dsp007d_processing_chain_mute_tail_and_no_alloc();
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_bus_mixer_tests FAILED: " << ex.what() << '\n';
        return 1;
    }
    std::cout << "kestrel_bus_mixer_tests: all BUS-01..BUS-40 and DSP-006 IMP-001..003 checks passed\n";
    return 0;
}

#include "kestrel/sampler_session.hpp"

#include "kestrel/convolution_ir.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/midi_scheduler.hpp"
#include "kestrel/offline_renderer.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sample_cursor.hpp"
#include "kestrel/spsc_ring_buffer.hpp"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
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
    [[nodiscard]] std::size_t count() const noexcept {
        return g_allocation_count.load(std::memory_order_relaxed);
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

static_assert(
    sizeof(std::size_t) != 8U || sizeof(kestrel::SampleCursor) == 48U,
    "SampleCursor layout must remain 48 bytes on 64-bit targets");

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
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
    ofs.write(
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    require(ofs.good(), "failed to write temp WAV file");
}

struct TestInstrument final {
    TempDir dir;
    kestrel::InstrumentManifest manifest;
    std::shared_ptr<const kestrel::SampleBank> bank;
};

TestInstrument make_test_instrument(const char* temp_name) {
    TempDir dir(temp_name);
    std::vector<float> sine_48k;
    sine_48k.reserve(48000U);
    for (std::size_t i = 0U; i < 48000U; ++i) {
        const double phase = 2.0 * 3.14159265358979323846 * 220.0 * static_cast<double>(i) / 48000.0;
        sine_48k.push_back(static_cast<float>(0.35 * std::sin(phase)));
    }
    write_float32_wav(dir.path / "tone.wav", 48000U, 1U, sine_48k);

    kestrel::InstrumentManifest manifest;
    manifest.schema_version = 1U;
    manifest.instrument.id = "kse007a_test_inst";

    kestrel::GroupDefinition grp;
    grp.id = "main_grp";
    grp.name = "main_grp";
    grp.articulation = kestrel::ArticulationType::Normal;
    grp.gain_db = 0.0F;
    grp.pan = 0.0F;
    manifest.groups.push_back(grp);

    kestrel::ZoneDefinition zone;
    zone.id = "z_all";
    zone.group_id = "main_grp";
    zone.key_low = 0U;
    zone.key_high = 127U;
    zone.root_key = 60U;
    zone.velocity_low = 1U;
    zone.velocity_high = 127U;
    zone.sample_path = "tone.wav";
    zone.sample_rate = 48000U;
    zone.channel_count = static_cast<std::uint16_t>(1U);
    zone.frame_count = 48000U;
    zone.sample_start = 0U;
    zone.sample_end = 48000U;
    manifest.zones.push_back(zone);

    kestrel::SampleBankLoadResult bank_res = kestrel::load_sample_bank(manifest, dir.path);
    require(bank_res.ok(), "load_sample_bank must succeed for test instrument");
    auto shared_bank = std::make_shared<kestrel::SampleBank>(std::move(*bank_res.bank));
    return TestInstrument{std::move(dir), std::move(manifest), std::move(shared_bank)};
}

kestrel::LiveMidiEvent make_live_event(
    const std::uint64_t frame,
    const kestrel::LiveMidiEventType type,
    const std::uint8_t ch,
    const std::uint8_t d1,
    const std::uint8_t d2) noexcept {
    kestrel::LiveMidiEvent ev;
    ev.target_frame = frame;
    ev.generation = 1U;
    ev.type = type;
    ev.channel = ch;
    ev.data1 = d1;
    ev.data2 = d2;
    return ev;
}

double compute_rms(const std::vector<float>& buf) noexcept {
    if (buf.empty()) {
        return 0.0;
    }
    double sum_sq = 0.0;
    for (const float s : buf) {
        sum_sq += static_cast<double>(s) * static_cast<double>(s);
    }
    return std::sqrt(sum_sq / static_cast<double>(buf.size()));
}

void test_creation_lifetime_and_live_convolution_rejection() {
    TestInstrument inst = make_test_instrument("kse007a_create_test");

    // 1. Null SampleBank rejected.
    {
        auto res = kestrel::SamplerSession::create(inst.manifest, nullptr);
        require(!res.ok(), "Null SampleBank must fail creation");
        require(res.error.code == kestrel::SamplerSessionErrorCode::SampleBankMismatch,
                "Null SampleBank must report SampleBankMismatch");
    }

    // 2. Invalid block size rejected.
    {
        kestrel::SamplerSessionConfig cfg;
        cfg.max_block_size = 0U;
        auto res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
        require(!res.ok(), "Zero max_block_size must fail");
        require(res.error.code == kestrel::SamplerSessionErrorCode::InvalidConfig,
                "Zero max_block_size must report InvalidConfig");
    }

    // 3. Invalid sample rate rejected.
    {
        kestrel::SamplerSessionConfig cfg;
        cfg.voice_config.sample_rate = 44100.0;
        auto res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
        require(!res.ok(), "Non-48kHz sample rate must fail");
    }

    // 4. Live convolution rejected during preflight.
    {
        kestrel::ConvolutionIrRegistry registry;
        kestrel::ConvolutionIrSource ir_src;
        ir_src.interleaved_samples.assign(64U, 0.0F);
        ir_src.interleaved_samples[0] = 1.0F;
        ir_src.sample_rate = 48000U;
        ir_src.channel_count = 1U;
        ir_src.layout = kestrel::IrChannelLayout::Mono;
        auto ir_res = kestrel::prepare_impulse_response(ir_src, registry);
        require(ir_res.ok(), "IR preparation must succeed");

        kestrel::SamplerSessionConfig cfg;
        cfg.bus_config.enabled = true;
        kestrel::BusDefinition src_bus;
        src_bus.id = "bus_1";
        cfg.bus_config.buses.push_back(src_bus);

        kestrel::AuxBusDefinition aux_bus;
        aux_bus.processing.id = "aux_reverb";
        aux_bus.convolution.enabled = true;
        aux_bus.convolution.ir = ir_res.ir;
        cfg.bus_config.aux_buses.push_back(aux_bus);

        kestrel::AuxSendDefinition send_def;
        send_def.id = "send_1";
        send_def.source_bus_id = "bus_1";
        send_def.destination_aux_id = "aux_reverb";
        cfg.bus_config.aux_sends.push_back(send_def);

        auto res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
        require(!res.ok(), "Enabled aux convolution must be rejected in live SamplerSession");
        require(res.error.code == kestrel::SamplerSessionErrorCode::LiveConvolutionRejected,
                "Must report LiveConvolutionRejected");
    }

    // 5. Lifetime independence: destroy manifest after session creation, render still works.
    std::unique_ptr<kestrel::SamplerSession> session;
    {
        kestrel::InstrumentManifest temp_manifest = inst.manifest;
        auto res = kestrel::SamplerSession::create(temp_manifest, inst.bank);
        require(res.ok(), "Valid SamplerSession::create must succeed");
        session = std::move(res.session);
    }
    require(session->base_phase_increment_capacity() == session->max_voices(),
            "base_phase_increment_ sidecar must be preallocated to max_voices");

    std::vector<float> left(128U, 1.0F);
    std::vector<float> right(128U, 1.0F);
    kestrel::RenderBlockTelemetry tel{};
    require(session->render_block({}, left, right, tel), "Silence render must succeed");
    require(tel.rendered_frames == 128U, "Telemetry rendered_frames mismatch");
    require(compute_rms(left) == 0.0 && compute_rms(right) == 0.0,
            "Silence render must produce exact zeros");
}

void test_rt_no_allocations_and_subblock_events() {
    TestInstrument inst = make_test_instrument("kse007a_rt_test");
    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 128U;
    cfg.voice_config.max_voices = 4U;
    cfg.voice_config.default_envelope = {1.0F, 50.0F, 0.8F, 50.0F};
    auto res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
    require(res.ok(), "Session creation must succeed");
    kestrel::SamplerSession& session = *res.session;

    kestrel::LiveMidiEventQueue queue;
    std::vector<float> left(128U, 0.0F);
    std::vector<float> right(128U, 0.0F);
    kestrel::RenderBlockTelemetry tel{};

    // Enqueue events before entering ScopedNoAllocations.
    require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                kestrel::SpscPushStatus::Ok,
            "Enqueue NoteOn must succeed");
    require(queue.push(make_live_event(64U, kestrel::LiveMidiEventType::NoteOn, 0U, 64U, 100U)) ==
                kestrel::SpscPushStatus::Ok,
            "Enqueue mid-block NoteOn must succeed");
    require(queue.push(make_live_event(200U, kestrel::LiveMidiEventType::NoteOn, 0U, 67U, 100U)) ==
                kestrel::SpscPushStatus::Ok,
            "Enqueue future NoteOn must succeed");

    {
        ScopedNoAllocations guard;
        // Block 0: [0, 128) -> processes frame 0 & frame 64, leaves frame 200 queued.
        require(session.render_block(queue, left, right, tel), "Queue render_block 0 must succeed");
        require(tel.events_processed == 2U, "Block 0 must process 2 events");
        require(tel.active_voices == 2U, "Block 0 must have 2 active voices");

        // Block 1: [128, 256) -> processes frame 200.
        require(session.render_block(queue, left, right, tel), "Queue render_block 1 must succeed");
        require(tel.events_processed == 1U, "Block 1 must process 1 future event");
        require(tel.active_voices == 3U, "Block 1 must have 3 active voices");

        // Span overload with NoteOn vel=0 (NoteOff) & voice stealing.
        const kestrel::LiveMidiEvent span_events[] = {
            make_live_event(256U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U),
            make_live_event(256U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 0U),
            make_live_event(260U, kestrel::LiveMidiEventType::NoteOn, 0U, 69U, 100U),
            make_live_event(270U, kestrel::LiveMidiEventType::NoteOn, 0U, 71U, 100U),
        };
        require(session.render_block(span_events, left, right, tel), "Span render_block must succeed");
        require(tel.events_processed == 4U, "Span block must process 4 events");
        require(tel.stolen_voice_count >= 1U, "Exceeding max_voices=4 must trigger voice steal");

        require(guard.count() == 0U, "render_block must perform ZERO heap allocations");
    }

    require(compute_rms(left) > 0.01, "Active voices must produce non-zero audio");
}

void test_spsc_overflow_recovery_in_session() {
    TestInstrument inst = make_test_instrument("kse007a_recovery_test");
    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 128U;
    cfg.voice_config.max_voices = 16U;
    cfg.voice_config.default_envelope = {1.0F, 50.0F, 0.8F, 50.0F};
    auto res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
    require(res.ok(), "Session creation must succeed");
    kestrel::SamplerSession& session = *res.session;

    kestrel::LiveMidiEventQueue queue;
    std::vector<float> left(128U, 0.0F);
    std::vector<float> right(128U, 0.0F);
    kestrel::RenderBlockTelemetry tel{};

    // Scenario 1: Dropped NoteOff + stale NoteOn in queue before overflow.
    require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                kestrel::SpscPushStatus::Ok,
            "Initial NoteOn must enqueue");
    require(session.render_block(queue, left, right, tel), "Render initial NoteOn");
    require(session.active_voice_count() == 1U, "One voice must be active");

    // Push a dense chord + fill queue to capacity (2048) without consumer draining, then drop NoteOff.
    for (std::size_t i = 0U; i < 2048U; ++i) {
        const auto st = queue.push(make_live_event(
            128U + static_cast<std::uint64_t>(i),
            kestrel::LiveMidiEventType::NoteOn,
            0U,
            static_cast<std::uint8_t>(60U + (i % 12U)),
            90U));
        require(st == kestrel::SpscPushStatus::Ok, "Fill to 2048 must succeed");
    }
    // Dropped NoteOff causes overflow -> producer_generation increments to 2.
    require(queue.push(make_live_event(128U, kestrel::LiveMidiEventType::NoteOff, 0U, 60U, 0U)) ==
                kestrel::SpscPushStatus::Overflowed,
            "2049th push (NoteOff) must overflow");

    {
        ScopedNoAllocations guard;
        // Drain up to kMaxEventsPerRenderBlock (256): must reset active voice 60 AND discard stale gen-1 NoteOns!
        require(session.render_block(queue, left, right, tel), "Recovery block 1 must succeed");
        require(tel.overflow_recoveries >= 1U, "Overflow recovery must be recorded");
        require(tel.stale_events_discarded == 256U, "All 256 inspected gen-1 events must be discarded");
        require(tel.events_processed == 0U, "Zero stale gen-1 NoteOns may replay");
        require(session.active_voice_count() == 0U, "Dropped NoteOff must not leave stuck voice");

        // Drain remaining 2048 - 256 = 1792 stale gen-1 events across subsequent blocks.
        for (int b = 0; b < 7; ++b) {
            require(session.render_block(queue, left, right, tel), "Stale drain block must succeed");
            require(tel.events_processed == 0U, "No stale gen-1 event may ever replay");
        }
        require(queue.empty_approx(), "Queue must be empty after draining all stale events");
        require(guard.count() == 0U, "Overflow recovery must perform ZERO heap allocations");
    }

    // Scenario 2: Dropped CC64 sustain release -> overflow resets sustain & voices, then new gen-2 NoteOn works.
    require(queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U)) ==
                kestrel::SpscPushStatus::Ok,
            "Sustain down must enqueue");
    require(queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOn, 0U, 62U, 100U)) ==
                kestrel::SpscPushStatus::Ok,
            "NoteOn under sustain must enqueue");
    require(session.render_block(queue, left, right, tel), "Render sustain + NoteOn");
    require(session.active_voice_count() == 1U, "Voice 62 must be active");

    // Fill queue & drop CC64=0 -> gen becomes 3.
    for (std::size_t i = 0U; i < 2048U; ++i) {
        (void)queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOn, 0U, 64U, 80U));
    }
    require(queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 0U)) ==
                kestrel::SpscPushStatus::Overflowed,
            "Dropped CC64=0 must overflow");

    // Repeated overflow.
    require(queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOff, 0U, 64U, 0U)) ==
                kestrel::SpscPushStatus::Overflowed,
            "Repeated overflow must increment generation again");

    for (int b = 0; b < 8; ++b) {
        require(session.render_block(queue, left, right, tel), "Drain after repeated overflow");
        require(tel.events_processed == 0U, "Stale events must not replay");
    }
    require(session.active_voice_count() == 0U, "Voices & sustain must be reset");

    // New-generation event works after recovery.
    require(queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOn, 0U, 65U, 110U)) ==
                kestrel::SpscPushStatus::Ok,
            "New-generation NoteOn must enqueue");
    require(session.render_block(queue, left, right, tel), "Render new-gen NoteOn");
    require(tel.events_processed == 1U, "New-generation NoteOn must be processed");
    require(session.active_voice_count() == 1U, "New-generation voice must be active");

    // Scenario 3: UINT64_MAX exhaustion fails closed, disables source, and clean quiescence reset restores playback.
    require(queue.reset_after_quiescence(true, true, std::numeric_limits<std::uint64_t>::max()),
            "Seed UINT64_MAX after quiescence");
    for (std::size_t i = 0U; i < 2048U; ++i) {
        (void)queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 90U));
    }
    require(queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOff, 0U, 60U, 0U)) ==
                kestrel::SpscPushStatus::GenerationExhausted,
            "Exhaustion at UINT64_MAX must fail closed");
    require(session.render_block(queue, left, right, tel), "Session must handle disabled source cleanly");
    require(tel.source_disabled, "Telemetry must report source_disabled");
    require(session.active_voice_count() == 0U, "Disabled source must silence active voices");

    // Clean restart after quiescence.
    require(queue.reset_after_quiescence(true, true), "Clean restart after quiescence must succeed");
    require(queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOn, 0U, 67U, 100U)) ==
                kestrel::SpscPushStatus::Ok,
            "Push after clean restart must succeed");
    require(session.render_block(queue, left, right, tel), "Render after clean restart must succeed");
    require(!tel.source_disabled, "Source must no longer be disabled");
    require(tel.events_processed == 1U, "Post-restart NoteOn must process");
    require(session.active_voice_count() == 1U, "Post-restart voice must be active");
}

void verify_live_offline_parity(
    const char* fixture_name,
    const TestInstrument& inst,
    const kestrel::MidiSequence& midi,
    const kestrel::OfflineRenderConfig& off_cfg) {
    // 1. Offline render.
    const kestrel::OfflineRenderResult off_res =
        kestrel::render_midi_to_buffer(inst.manifest, *inst.bank, midi, off_cfg);
    require(off_res.ok(), "Offline render must succeed for parity fixture");

    // 2. Live SamplerSession render using identical configuration, ordered events,
    //    absolute event frames, and block partitioning.
    const kestrel::MidiScheduleResult sched_res =
        kestrel::schedule_midi_sequence(midi, off_cfg.max_render_frames);
    require(sched_res.ok(), "Schedule must succeed for parity fixture");
    const kestrel::MidiSchedule& schedule = *sched_res.schedule;

    kestrel::SamplerSessionConfig ses_cfg;
    ses_cfg.max_block_size = off_cfg.block_size;
    ses_cfg.fail_on_missing_or_ambiguous_zone = off_cfg.fail_on_missing_or_ambiguous_zone;
    ses_cfg.selector_limits = off_cfg.selector_limits;
    ses_cfg.voice_config = off_cfg.voice_config;
    ses_cfg.interpolation_mode = off_cfg.interpolation_mode;
    ses_cfg.velocity_config = off_cfg.velocity_config;
    ses_cfg.filter_config = off_cfg.filter_config;
    ses_cfg.bus_config = off_cfg.bus_config;

    auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, ses_cfg);
    require(ses_res.ok(), "Live SamplerSession creation must succeed for parity fixture");
    kestrel::SamplerSession& session = *ses_res.session;

    const std::size_t total_frames = off_res.buffer->frame_count();
    std::vector<float> live_left(total_frames, 0.0F);
    std::vector<float> live_right(total_frames, 0.0F);

    std::size_t ev_idx = 0U;
    std::uint64_t current_frame = 0U;
    bool eot_handled = false;
    std::vector<kestrel::LiveMidiEvent> block_events;

    while (current_frame < total_frames) {
        block_events.clear();
        if (!eot_handled) {
            while (ev_idx < schedule.events.size() &&
                   schedule.events[ev_idx].frame == current_frame) {
                const auto& s_ev = schedule.events[ev_idx];
                kestrel::LiveMidiEvent l_ev;
                l_ev.target_frame = s_ev.frame;
                l_ev.type = (s_ev.event.type == kestrel::MidiEventType::NoteOn)
                    ? kestrel::LiveMidiEventType::NoteOn
                    : (s_ev.event.type == kestrel::MidiEventType::NoteOff)
                        ? kestrel::LiveMidiEventType::NoteOff
                        : kestrel::LiveMidiEventType::SustainPedal;
                l_ev.channel = s_ev.event.channel;
                l_ev.data1 = s_ev.event.data1;
                l_ev.data2 = s_ev.event.data2;
                block_events.push_back(l_ev);
                ++ev_idx;
            }
        }

        if (!eot_handled && current_frame == schedule.eot_frame) {
            kestrel::RenderBlockTelemetry ev_tel{};
            if (!block_events.empty()) {
                require(session.apply_events(block_events, ev_tel), "apply_events at EOT failed");
                block_events.clear();
            }
            eot_handled = true;
            if (off_cfg.auto_all_notes_off_at_eot) {
                std::uint64_t s_cnt = 0U;
                std::uint64_t id_cnt = 0U;
                session.apply_eot_release(s_cnt, id_cnt);
            }
        }

        std::uint64_t chunk_u64 = 0U;
        if (!eot_handled) {
            const std::uint64_t next_frame =
                (ev_idx < schedule.events.size())
                    ? std::min(schedule.events[ev_idx].frame, schedule.eot_frame)
                    : schedule.eot_frame;
            chunk_u64 = std::min<std::uint64_t>(
                static_cast<std::uint64_t>(off_cfg.block_size),
                next_frame - current_frame);
        } else {
            chunk_u64 = std::min<std::uint64_t>(
                static_cast<std::uint64_t>(off_cfg.block_size),
                static_cast<std::uint64_t>(total_frames) - current_frame);
        }

        const std::size_t chunk = static_cast<std::size_t>(chunk_u64);
        kestrel::RenderBlockTelemetry tel{};
        require(
            session.render_block(
                block_events,
                std::span<float>(live_left.data() + current_frame, chunk),
                std::span<float>(live_right.data() + current_frame, chunk),
                tel),
            "Live render_block failed during parity check");
        current_frame += chunk_u64;
    }

    const float* off_l = off_res.buffer->channel_data(0U);
    const float* off_r = off_res.buffer->channel_data(1U);
    for (std::size_t f = 0U; f < total_frames; ++f) {
        if (std::bit_cast<std::uint32_t>(live_left[f]) !=
                std::bit_cast<std::uint32_t>(off_l[f]) ||
            std::bit_cast<std::uint32_t>(live_right[f]) !=
                std::bit_cast<std::uint32_t>(off_r[f])) {
            throw std::runtime_error(
                std::string(fixture_name) + ": 0-ULP parity mismatch at frame " +
                std::to_string(f));
        }
    }
}

void test_live_offline_parity_suite() {
    TestInstrument inst = make_test_instrument("kse007a_parity_test");

    auto make_seq = [](std::vector<kestrel::MidiEvent> evs, const std::uint64_t eot_tick) {
        kestrel::MidiSequence seq;
        seq.ppqn = 480U;
        seq.tempo_events.push_back(kestrel::MidiTempoEvent{0U, 500000U}); // 120 BPM
        seq.events = std::move(evs);
        seq.end_tick = eot_tick;
        return seq;
    };

    auto ev = [](const std::uint64_t tick,
                 const std::uint64_t seq_idx,
                 const kestrel::MidiEventType type,
                 const std::uint8_t d1,
                 const std::uint8_t d2) {
        kestrel::MidiEvent e;
        e.tick = tick;
        e.track_index = 0U;
        e.sequence_in_track = seq_idx;
        e.type = type;
        e.channel = 0U;
        e.data1 = d1;
        e.data2 = d2;
        return e;
    };

    kestrel::OfflineRenderConfig cfg;
    cfg.block_size = 128U;
    cfg.voice_config.max_voices = 4U;
    cfg.voice_config.default_envelope = {2.0F, 50.0F, 0.7F, 40.0F};

    // 1. Multi-voice chord fixture.
    verify_live_offline_parity(
        "multi_voice",
        inst,
        make_seq(
            {
                ev(0U, 0U, kestrel::MidiEventType::NoteOn, 60U, 100U),
                ev(60U, 1U, kestrel::MidiEventType::NoteOn, 64U, 95U),
                ev(120U, 2U, kestrel::MidiEventType::NoteOn, 67U, 90U),
                ev(480U, 3U, kestrel::MidiEventType::NoteOff, 60U, 0U),
                ev(520U, 4U, kestrel::MidiEventType::NoteOff, 64U, 0U),
            },
            720U),
        cfg);

    // 2. Sustain CC64 fixture.
    verify_live_offline_parity(
        "sustain_cc64",
        inst,
        make_seq(
            {
                ev(0U, 0U, kestrel::MidiEventType::SustainPedal, 64U, 127U),
                ev(20U, 1U, kestrel::MidiEventType::NoteOn, 60U, 100U),
                ev(160U, 2U, kestrel::MidiEventType::NoteOff, 60U, 0U),
                ev(320U, 3U, kestrel::MidiEventType::SustainPedal, 64U, 0U),
            },
            480U),
        cfg);

    // 3. Voice-stealing fixture (max_voices=2, 4 overlapping notes).
    kestrel::OfflineRenderConfig steal_cfg = cfg;
    steal_cfg.voice_config.max_voices = 2U;
    verify_live_offline_parity(
        "voice_stealing",
        inst,
        make_seq(
            {
                ev(0U, 0U, kestrel::MidiEventType::NoteOn, 60U, 100U),
                ev(40U, 1U, kestrel::MidiEventType::NoteOn, 62U, 100U),
                ev(80U, 2U, kestrel::MidiEventType::NoteOn, 64U, 100U),
                ev(120U, 3U, kestrel::MidiEventType::NoteOn, 65U, 100U),
            },
            480U),
        steal_cfg);
}

} // namespace

int main() {
    try {
        test_creation_lifetime_and_live_convolution_rejection();
        test_rt_no_allocations_and_subblock_events();
        test_spsc_overflow_recovery_in_session();
        test_live_offline_parity_suite();
        std::cout << "kestrel_sampler_session_tests: PASS\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_sampler_session_tests FAIL: " << ex.what() << "\n";
        return 1;
    }
}

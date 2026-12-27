#include "kestrel/sampler_session.hpp"

#include "kestrel/convolution_ir.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/midi_scheduler.hpp"
#include "kestrel/offline_renderer.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/sample_bank.hpp"
static kestrel::GlobalAudioMemoryBudget& kse_test_budget() { static kestrel::GlobalAudioMemoryBudget b; return b; }
#include "kestrel/sample_cursor.hpp"
#include "kestrel/spsc_ring_buffer.hpp"

#include <algorithm>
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
#include <span>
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

namespace kestrel {

struct SamplerSessionTestAccess final {
    using Stage = SamplerSession::RenderConcurrencyStage;
    using Hook = SamplerSession::RenderConcurrencyTestHook;

    static bool render_block_with_hook(
        SamplerSession& session,
        LiveMidiEventQueue& queue,
        const std::span<float> out_left,
        const std::span<float> out_right,
        RenderBlockTelemetry& telemetry,
        const Hook& hook) noexcept {
        return session.render_block_with_queue_internal(
            &queue, {}, out_left, out_right, telemetry, &hook);
    }

    static bool is_sustain_down(
        const SamplerSession& session,
        const std::uint8_t ch) noexcept {
        return session.engine_->is_sustain_down(ch);
    }

    static void mutate_cursor_phase_increment_for_test(
        SamplerSession& session,
        const std::size_t slot,
        const double value) noexcept {
        if (slot < session.cursors_.size()) {
            session.cursors_[slot].phase_increment = value;
        }
    }

    static kestrel::SampleCursor cursor_at_slot_for_test(
        const SamplerSession& session,
        const std::size_t slot) noexcept {
        return (slot < session.cursors_.size()) ? session.cursors_[slot] : kestrel::SampleCursor{};
    }

    static kestrel::VoiceId slot_voice_id_for_test(
        const SamplerSession& session,
        const std::size_t slot) noexcept {
        return session.engine_->slot_voice_id(slot);
    }
};

} // namespace kestrel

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

    kestrel::SampleBankLoadResult bank_res = kestrel::load_sample_bank(manifest, dir.path, kse_test_budget());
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

void trigger_queue_overflow(
    kestrel::LiveMidiEventQueue& queue,
    const std::uint64_t frame) noexcept {
    // Fill remaining capacity so the next push overflows deterministically.
    while (queue.push(make_live_event(frame, kestrel::LiveMidiEventType::NoteOn, 0U, 72U, 64U)) ==
           kestrel::SpscPushStatus::Ok) {
    }
}

void test_deterministic_spsc_dispatch_interleavings() {
    TestInstrument inst = make_test_instrument("kse007a_interleaving_test");
    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 128U;
    cfg.voice_config.max_voices = 8U;
    cfg.voice_config.default_envelope = {1.0F, 50.0F, 0.8F, 50.0F};

    std::vector<float> left(128U, 0.0F);
    std::vector<float> right(128U, 0.0F);

    using Stage = kestrel::SamplerSessionTestAccess::Stage;
    using Hook = kestrel::SamplerSessionTestAccess::Hook;

    // 1. Overflow AFTER queue draining but BEFORE first staged event is dispatched.
    {
        auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
        require(ses_res.ok(), "Session create 1");
        kestrel::SamplerSession& session = *ses_res.session;
        kestrel::LiveMidiEventQueue queue;

        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push sustain");
        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push NoteOn");

        struct HookCtx final {
            kestrel::LiveMidiEventQueue* q{nullptr};
            bool fired{false};
        } ctx{&queue, false};

        Hook hook;
        hook.user_data = &ctx;
        hook.on_stage = [](const Stage stage, const std::size_t, void* ud) noexcept {
            auto* c = static_cast<HookCtx*>(ud);
            if (!c->fired && stage == Stage::AfterDrainBeforeFirstEvent) {
                c->fired = true;
                trigger_queue_overflow(*c->q, 0U);
            }
        };

        kestrel::RenderBlockTelemetry tel{};
        {
            ScopedNoAllocations guard;
            require(kestrel::SamplerSessionTestAccess::render_block_with_hook(
                        session, queue, left, right, tel, hook),
                    "Render 1 must succeed");
            require(guard.count() == 0U, "Zero allocations in hook render 1");
        }
        require(ctx.fired, "Hook 1 must have fired");
        require(tel.events_processed == 0U, "Scenario 1: no staged event may be applied");
        require(tel.stale_events_discarded >= 2U, "Scenario 1: both staged events must be discarded");
        require(tel.overflow_recoveries >= 1U, "Scenario 1: recovery must trigger");
        require(session.active_voice_count() == 0U, "Scenario 1: zero active voices");
        require(!kestrel::SamplerSessionTestAccess::is_sustain_down(session, 0U),
                "Scenario 1: sustain must be false");
        require(compute_rms(left) == 0.0 && compute_rms(right) == 0.0,
                "Scenario 1: output must be silence");
    }

    // 2. Overflow BETWEEN two staged events (event 0 committed, overflow before event 1).
    {
        auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
        require(ses_res.ok(), "Session create 2");
        kestrel::SamplerSession& session = *ses_res.session;
        kestrel::LiveMidiEventQueue queue;

        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push event 0");
        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push event 1");
        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 64U, 100U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push event 2");

        struct HookCtx final {
            kestrel::LiveMidiEventQueue* q{nullptr};
            bool fired{false};
        } ctx{&queue, false};

        Hook hook;
        hook.user_data = &ctx;
        hook.on_stage = [](const Stage stage, const std::size_t index, void* ud) noexcept {
            auto* c = static_cast<HookCtx*>(ud);
            if (!c->fired && stage == Stage::BeforeEventValidation && index == 1U) {
                c->fired = true;
                trigger_queue_overflow(*c->q, 0U);
            }
        };

        kestrel::RenderBlockTelemetry tel{};
        require(kestrel::SamplerSessionTestAccess::render_block_with_hook(
                    session, queue, left, right, tel, hook),
                "Render 2 must succeed");
        require(ctx.fired, "Hook 2 must have fired");
        require(tel.events_processed == 1U, "Scenario 2: only event 0 committed before overflow");
        require(tel.stale_events_discarded >= 2U, "Scenario 2: events 1 & 2 must be discarded");
        require(tel.overflow_recoveries >= 1U, "Scenario 2: recovery must trigger");
        require(session.active_voice_count() == 0U, "Scenario 2: voices reset");
        require(!kestrel::SamplerSessionTestAccess::is_sustain_down(session, 0U),
                "Scenario 2: sustain reset");
        require(compute_rms(left) == 0.0 && compute_rms(right) == 0.0,
                "Scenario 2: output silence after recovery");
    }

    // 3. Overflow IMMEDIATELY BEFORE event 0's generation validation.
    {
        auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
        require(ses_res.ok(), "Session create 3");
        kestrel::SamplerSession& session = *ses_res.session;
        kestrel::LiveMidiEventQueue queue;

        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push event 0");

        struct HookCtx final {
            kestrel::LiveMidiEventQueue* q{nullptr};
            bool fired{false};
        } ctx{&queue, false};

        Hook hook;
        hook.user_data = &ctx;
        hook.on_stage = [](const Stage stage, const std::size_t index, void* ud) noexcept {
            auto* c = static_cast<HookCtx*>(ud);
            if (!c->fired && stage == Stage::BeforeEventValidation && index == 0U) {
                c->fired = true;
                trigger_queue_overflow(*c->q, 0U);
            }
        };

        kestrel::RenderBlockTelemetry tel{};
        require(kestrel::SamplerSessionTestAccess::render_block_with_hook(
                    session, queue, left, right, tel, hook),
                "Render 3 must succeed");
        require(ctx.fired, "Hook 3 must have fired");
        require(tel.events_processed == 0U, "Scenario 3: event 0 must not be applied");
        require(tel.stale_events_discarded >= 1U, "Scenario 3: event 0 discarded");
        require(tel.overflow_recoveries >= 1U, "Scenario 3: recovery triggered");
        require(session.active_voice_count() == 0U, "Scenario 3: 0 active voices");
        require(compute_rms(left) == 0.0, "Scenario 3: silence");
    }

    // 4. Overflow AFTER event committed, WHILE its audio segment is being rendered.
    //    Recovery must complete within 1 render buffer period (next audio callback).
    {
        auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
        require(ses_res.ok(), "Session create 4");
        kestrel::SamplerSession& session = *ses_res.session;
        kestrel::LiveMidiEventQueue queue;

        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push sustain");
        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push NoteOn");

        struct HookCtx final {
            kestrel::LiveMidiEventQueue* q{nullptr};
            bool fired{false};
        } ctx{&queue, false};

        Hook hook;
        hook.user_data = &ctx;
        hook.on_stage = [](const Stage stage, const std::size_t, void* ud) noexcept {
            auto* c = static_cast<HookCtx*>(ud);
            if (!c->fired && stage == Stage::DuringAudioSegment) {
                c->fired = true;
                trigger_queue_overflow(*c->q, 128U);
            }
        };

        kestrel::RenderBlockTelemetry tel0{};
        require(kestrel::SamplerSessionTestAccess::render_block_with_hook(
                    session, queue, left, right, tel0, hook),
                "Render 4 block 0 must succeed");
        require(ctx.fired, "Hook 4 must have fired");
        require(tel0.events_processed == 2U, "Scenario 4: in-flight events committed for block 0");

        // Next callback (1 buffer period later) must immediately recover before rendering.
        kestrel::RenderBlockTelemetry tel1{};
        require(session.render_block(queue, left, right, tel1), "Render 4 block 1 must succeed");
        require(tel1.overflow_recoveries >= 1U, "Scenario 4: recovery on next block (<=1 period)");
        require(tel1.events_processed == 0U, "Scenario 4: stale events must not replay");
        require(session.active_voice_count() == 0U, "Scenario 4: voices reset within 1 period");
        require(!kestrel::SamplerSessionTestAccess::is_sustain_down(session, 0U),
                "Scenario 4: sustain reset within 1 period");
        require(compute_rms(left) == 0.0 && compute_rms(right) == 0.0,
                "Scenario 4: recovered block must output silence");
    }

    // 5. Source disablement (UINT64_MAX exhaustion) DURING event processing.
    {
        auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
        require(ses_res.ok(), "Session create 5");
        kestrel::SamplerSession& session = *ses_res.session;
        kestrel::LiveMidiEventQueue queue;
        require(queue.reset_after_quiescence(true, true, std::numeric_limits<std::uint64_t>::max()),
                "Seed UINT64_MAX");
        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push sustain");
        require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                    kestrel::SpscPushStatus::Ok,
                "Push NoteOn");

        struct HookCtx final {
            kestrel::LiveMidiEventQueue* q{nullptr};
            bool fired{false};
        } ctx{&queue, false};

        Hook hook;
        hook.user_data = &ctx;
        hook.on_stage = [](const Stage stage, const std::size_t index, void* ud) noexcept {
            auto* c = static_cast<HookCtx*>(ud);
            if (!c->fired && stage == Stage::BeforeEventValidation && index == 1U) {
                c->fired = true;
                trigger_queue_overflow(*c->q, 0U); // Hits UINT64_MAX -> GenerationExhausted
            }
        };

        kestrel::RenderBlockTelemetry tel{};
        require(kestrel::SamplerSessionTestAccess::render_block_with_hook(
                    session, queue, left, right, tel, hook),
                "Render 5 must succeed");
        require(ctx.fired, "Hook 5 must have fired");
        require(tel.source_disabled, "Scenario 5: source_disabled must be true");
        require(session.active_voice_count() == 0U, "Scenario 5: voices reset");
        require(!kestrel::SamplerSessionTestAccess::is_sustain_down(session, 0U),
                "Scenario 5: sustain reset");
        require(tel.stale_events_discarded >= 1U, "Scenario 5: staged NoteOn discarded");
    }
}

void test_base_phase_increment_ownership() {
    TempDir dir("kse007a_base_inc_test");
    std::vector<float> sine_44k(44100U, 0.0F);
    for (std::size_t i = 0U; i < sine_44k.size(); ++i) {
        const double ph = 2.0 * 3.14159265358979323846 * 440.0 * static_cast<double>(i) / 44100.0;
        sine_44k[i] = static_cast<float>(0.25 * std::sin(ph));
    }
    write_float32_wav(dir.path / "tone44k.wav", 44100U, 1U, sine_44k);

    kestrel::InstrumentManifest manifest;
    manifest.schema_version = 1U;
    manifest.instrument.id = "base_inc_inst";
    kestrel::GroupDefinition grp;
    grp.id = "g0";
    grp.name = "g0";
    manifest.groups.push_back(grp);

    // Zone A: key 60, root 60, tuning +25 cents.
    kestrel::ZoneDefinition z_a;
    z_a.id = "z_a";
    z_a.group_id = "g0";
    z_a.key_low = 60U;
    z_a.key_high = 60U;
    z_a.root_key = 60U;
    z_a.velocity_low = 1U;
    z_a.velocity_high = 127U;
    z_a.tuning_cents = 25.0F;
    z_a.sample_path = "tone44k.wav";
    z_a.sample_rate = 44100U;
    z_a.channel_count = static_cast<std::uint16_t>(1U);
    z_a.frame_count = 44100U;
    z_a.sample_start = 0U;
    z_a.sample_end = 44100U;
    manifest.zones.push_back(z_a);

    // Zone B: key 67, root 60 (+7 semitones), tuning -10 cents.
    kestrel::ZoneDefinition z_b = z_a;
    z_b.id = "z_b";
    z_b.key_low = 67U;
    z_b.key_high = 67U;
    z_b.tuning_cents = -10.0F;
    manifest.zones.push_back(z_b);

    auto bank_res = kestrel::load_sample_bank(manifest, dir.path, kse_test_budget());
    require(bank_res.ok(), "load_sample_bank must succeed");
    auto bank = std::make_shared<kestrel::SampleBank>(std::move(*bank_res.bank));

    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 128U;
    cfg.voice_config.max_voices = 1U; // Force voice stealing on single slot 0!
    cfg.voice_config.default_envelope = {1.0F, 10.0F, 1.0F, 5.0F};
    auto ses_res = kestrel::SamplerSession::create(manifest, bank, cfg);
    require(ses_res.ok(), "Session create must succeed");
    kestrel::SamplerSession& session = *ses_res.session;

    std::vector<float> left(128U, 0.0F);
    std::vector<float> right(128U, 0.0F);
    kestrel::RenderBlockTelemetry tel{};

    // 1. Trigger Zone A on slot 0.
    const double expected_a = (44100.0 / 48000.0) * std::exp2(0.25 / 12.0);
    const kestrel::LiveMidiEvent ev_a[] = {
        make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U),
    };
    require(session.render_block(ev_a, left, right, tel), "Render Zone A");
    const kestrel::VoiceId vid_a = session.base_phase_increment_voice_id_for_slot(0U);
    require(vid_a != 0U, "Slot 0 must record VoiceId A");
    require(std::fabs(session.base_phase_increment_for_slot(0U) - expected_a) < 1e-12,
            "Slot 0 must record exact base_phase_increment for Zone A");

    // 2. Mutate cursor's mutable phase_increment; repeated block for same VoiceId MUST NOT overwrite sidecar!
    kestrel::SamplerSessionTestAccess::mutate_cursor_phase_increment_for_test(session, 0U, 99.0);
    require(session.render_block({}, left, right, tel), "Render repeated block");
    require(session.base_phase_increment_voice_id_for_slot(0U) == vid_a,
            "VoiceId must remain A");
    require(std::fabs(session.base_phase_increment_for_slot(0U) - expected_a) < 1e-12,
            "Sidecar must NEVER be overwritten from mutable cursor.phase_increment");

    // 3. Steal slot 0 with Zone B -> sidecar MUST recalculate to Zone B's baseline!
    const double expected_b = (44100.0 / 48000.0) * std::exp2((7.0 - 0.10) / 12.0);
    const kestrel::LiveMidiEvent ev_b[] = {
        make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOn, 0U, 67U, 100U),
    };
    require(session.render_block(ev_b, left, right, tel), "Render stolen Zone B");
    const kestrel::VoiceId vid_b = session.base_phase_increment_voice_id_for_slot(0U);
    require(vid_b != 0U && vid_b != vid_a, "Slot 0 must record new VoiceId B after steal");
    require(std::fabs(session.base_phase_increment_for_slot(0U) - expected_b) < 1e-12,
            "Stolen slot must recalculate exact Zone B baseline without inheriting Zone A");

    // 4. Release Zone B and render until idle -> sidecar MUST clear to 0.0 / VoiceId 0.
    const kestrel::LiveMidiEvent ev_off[] = {
        make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOff, 0U, 67U, 0U),
    };
    require(session.render_block(ev_off, left, right, tel), "Render NoteOff");
    for (int i = 0; i < 10 && session.active_voice_count() > 0U; ++i) {
        require(session.render_block({}, left, right, tel), "Render release tail");
    }
    require(session.active_voice_count() == 0U, "Voice must become idle");
    require(session.base_phase_increment_voice_id_for_slot(0U) == 0U,
            "Inactive slot must clear cached VoiceId");
    require(session.base_phase_increment_for_slot(0U) == 0.0,
            "Inactive slot must clear cached base_phase_increment");
}

void test_offline_boundary_and_regression_audit() {
    TestInstrument inst = make_test_instrument("kse007a_offline_audit");

    // 1. Duplicate-frame events, frame 0, block boundary (128), before/after boundary (127, 129),
    //    and EOT exactly on block boundary (256 frames = 256 ticks @ 120 BPM? No: @120 BPM, 480 PPQN,
    //    1 tick = 0.5ms / 24 frames? Wait: 60s / (120 * 480) = 1/960 s/tick = 50 frames/tick!
    //    So 480 PPQN @ 120 BPM = 50 frames/tick -> 128 frames is not integer ticks, so use PPQN=480,
    //    tempo=500000 -> 1 tick = 50 frames; use block_size=100 so 100=2 ticks, 200=4 ticks!).
    kestrel::MidiSequence seq;
    seq.ppqn = 480U;
    seq.tempo_events.push_back(kestrel::MidiTempoEvent{0U, 500000U}); // 50 frames/tick
    seq.end_tick = 4U; // 200 frames = exact multiple of block_size=100

    auto mk_ev = [](const std::uint64_t tick,
                    const std::uint64_t sidx,
                    const kestrel::MidiEventType type,
                    const std::uint8_t d1,
                    const std::uint8_t d2) {
        kestrel::MidiEvent e;
        e.tick = tick;
        e.track_index = 0U;
        e.sequence_in_track = sidx;
        e.type = type;
        e.channel = 0U;
        e.data1 = d1;
        e.data2 = d2;
        return e;
    };

    seq.events.push_back(mk_ev(0U, 0U, kestrel::MidiEventType::NoteOn, 60U, 100U));
    seq.events.push_back(mk_ev(0U, 1U, kestrel::MidiEventType::NoteOn, 64U, 100U)); // duplicate frame 0
    seq.events.push_back(mk_ev(2U, 2U, kestrel::MidiEventType::NoteOff, 60U, 0U)); // exact boundary frame 100
    seq.events.push_back(mk_ev(4U, 3U, kestrel::MidiEventType::NoteOn, 67U, 100U)); // exact EOT frame 200

    kestrel::OfflineRenderConfig cfg;
    cfg.block_size = 100U;
    cfg.voice_config.default_envelope = {1.0F, 10.0F, 1.0F, 20.0F};
    cfg.auto_all_notes_off_at_eot = true;

    const auto res_eot_on = kestrel::render_midi_to_buffer(inst.manifest, *inst.bank, seq, cfg);
    require(res_eot_on.ok(), "EOT-on-boundary render must succeed");
    require(res_eot_on.report->eot_frame == 200U, "EOT frame must be 200");
    require(!res_eot_on.report->tail_budget_exhausted, "Auto EOT release must finish within tail budget");

    // 2. auto_all_notes_off_at_eot = false with tight max_tail_frames -> tail_budget_exhausted.
    kestrel::OfflineRenderConfig cfg_no_eot = cfg;
    cfg_no_eot.auto_all_notes_off_at_eot = false;
    cfg_no_eot.max_tail_frames = 300U;
    const auto res_eot_off = kestrel::render_midi_to_buffer(inst.manifest, *inst.bank, seq, cfg_no_eot);
    require(res_eot_off.ok(), "auto_all_notes_off_at_eot=false render must succeed");
    require(res_eot_off.report->tail_budget_exhausted, "Held voice must exhaust 300-frame tail");
    require(res_eot_off.report->rendered_frames == 500U, "Rendered frames must equal 200 + 300");

    // 3. Offline convolution still succeeds in render_midi_to_buffer while rejected in SamplerSession::create.
    kestrel::ConvolutionIrRegistry registry;
    kestrel::ConvolutionIrSource ir_src;
    ir_src.interleaved_samples.assign(64U, 0.0F);
    ir_src.interleaved_samples[0] = 1.0F;
    ir_src.sample_rate = 48000U;
    ir_src.channel_count = 1U;
    ir_src.layout = kestrel::IrChannelLayout::Mono;
    auto ir_res = kestrel::prepare_impulse_response(ir_src, registry);
    require(ir_res.ok(), "IR prepare must succeed");

    kestrel::OfflineRenderConfig conv_cfg = cfg;
    conv_cfg.bus_config.enabled = true;
    kestrel::BusDefinition src_bus;
    src_bus.id = "bus_1";
    conv_cfg.bus_config.buses.push_back(src_bus);
    kestrel::AuxBusDefinition aux_bus;
    aux_bus.processing.id = "aux_rev";
    aux_bus.convolution.enabled = true;
    aux_bus.convolution.ir = ir_res.ir;
    conv_cfg.bus_config.aux_buses.push_back(aux_bus);
    kestrel::AuxSendDefinition send_def;
    send_def.id = "s1";
    send_def.source_bus_id = "bus_1";
    send_def.destination_aux_id = "aux_rev";
    conv_cfg.bus_config.aux_sends.push_back(send_def);

    const auto conv_res = kestrel::render_midi_to_buffer(inst.manifest, *inst.bank, seq, conv_cfg);
    require(conv_res.ok(), "Offline convolution render must remain supported");
    require(conv_res.report->rendered_frames > conv_res.report->eot_frame,
            "Offline convolution must render tail frames");
}

void test_realtime_span_event_bound() {
    static_assert(kestrel::kMaxEventsPerRenderBlock == 256U,
                  "kMaxEventsPerRenderBlock must equal 256");

    TestInstrument inst = make_test_instrument("kse007a_rt_bound_test");
    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 128U;
    cfg.voice_config.max_voices = 8U;
    cfg.voice_config.default_envelope = {1.0F, 50.0F, 0.8F, 50.0F};
    auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
    require(ses_res.ok(), "Session creation must succeed");
    kestrel::SamplerSession& session = *ses_res.session;

    std::vector<kestrel::LiveMidiEvent> events_256(
        256U,
        make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U));
    std::vector<kestrel::LiveMidiEvent> events_257(
        257U,
        make_live_event(128U, kestrel::LiveMidiEventType::NoteOn, 0U, 64U, 100U));
    std::vector<kestrel::LiveMidiEvent> events_300(
        300U,
        make_live_event(128U, kestrel::LiveMidiEventType::NoteOn, 0U, 67U, 100U));

    std::vector<float> left(128U, 0.0F);
    std::vector<float> right(128U, 0.0F);
    kestrel::RenderBlockTelemetry tel{};

    {
        ScopedNoAllocations guard;

        // 1. Exactly 256 events: accepted.
        require(session.render_block(events_256, left, right, tel),
                "Exactly 256 events must be accepted");
        require(tel.error_code == kestrel::SamplerSessionErrorCode::None,
                "256 events must report ErrorCode::None");
        require(tel.events_processed == 256U, "All 256 events must be processed");
        require(session.current_frame() == 128U, "Frame must advance to 128");
        const std::size_t active_before_reject = session.active_voice_count();

        // 2. 257 events: rejected, deterministic telemetry, zeroed output, frame unchanged.
        std::fill(left.begin(), left.end(), 0.75F);
        std::fill(right.begin(), right.end(), -0.75F);
        require(!session.render_block(events_257, left, right, tel),
                "257 events must be rejected");
        require(tel.error_code == kestrel::SamplerSessionErrorCode::InvalidConfig,
                "257 events must report InvalidConfig");
        require(tel.events_processed == 0U, "Rejected 257-event call must process 0 events");
        require(session.current_frame() == 128U, "Rejected call must not advance frame");
        require(session.active_voice_count() == active_before_reject,
                "Rejected call must not alter active voices");
        require(compute_rms(left) == 0.0 && compute_rms(right) == 0.0,
                "Rejected 257-event call must zero output spans");

        // 3. > 257 events (300): rejected identically.
        std::fill(left.begin(), left.end(), 0.5F);
        std::fill(right.begin(), right.end(), -0.5F);
        require(!session.render_block(events_300, left, right, tel),
                "300 events must be rejected");
        require(tel.error_code == kestrel::SamplerSessionErrorCode::InvalidConfig,
                "300 events must report InvalidConfig");
        require(tel.events_processed == 0U, "Rejected 300-event call must process 0 events");
        require(session.current_frame() == 128U, "Rejected call must not advance frame");
        require(compute_rms(left) == 0.0 && compute_rms(right) == 0.0,
                "Rejected 300-event call must zero output spans");

        require(guard.count() == 0U, "256/257/300 span bound checks must perform 0 allocations");
    }
}

void test_dense_same_frame_offline_events() {
    TestInstrument inst = make_test_instrument("kse007a_dense_offline");

    kestrel::MidiSequence seq;
    seq.ppqn = 480U;
    seq.tempo_events.push_back(kestrel::MidiTempoEvent{0U, 500000U}); // 50 frames/tick
    seq.end_tick = 4U; // 200 frames

    std::vector<kestrel::LiveMidiEvent> frame_zero_events;
    std::uint64_t seq_idx = 0U;
    auto append_frame_zero_event = [&](const kestrel::MidiEventType type,
                                       const std::uint8_t d1,
                                       const std::uint8_t d2) {
        kestrel::MidiEvent midi_event;
        midi_event.tick = 0U;
        midi_event.track_index = 0U;
        midi_event.sequence_in_track = seq_idx++;
        midi_event.type = type;
        midi_event.channel = 0U;
        midi_event.data1 = d1;
        midi_event.data2 = d2;
        seq.events.push_back(midi_event);

        kestrel::LiveMidiEvent live_event;
        live_event.target_frame = 0U;
        live_event.generation = 1U;
        live_event.channel = 0U;
        live_event.data1 = d1;
        live_event.data2 = d2;
        switch (type) {
            case kestrel::MidiEventType::NoteOn:
                live_event.type = kestrel::LiveMidiEventType::NoteOn;
                break;
            case kestrel::MidiEventType::NoteOff:
                live_event.type = kestrel::LiveMidiEventType::NoteOff;
                break;
            case kestrel::MidiEventType::SustainPedal:
                live_event.type = kestrel::LiveMidiEventType::SustainPedal;
                break;
        }
        frame_zero_events.push_back(live_event);
    };

    // 296 alternating NoteOn/NoteOff events fill the first 296 positions.
    // The final four events deliberately cross the 256-event batch boundary:
    // sustain-up -> sustain-down -> NoteOn(60) -> NoteOff(60).
    // The final NoteOff must be deferred by sustain until the frame-100 pedal-up.
    for (int i = 0; i < 148; ++i) {
        append_frame_zero_event(kestrel::MidiEventType::NoteOn, 62U, 80U);
        append_frame_zero_event(kestrel::MidiEventType::NoteOff, 62U, 0U);
    }
    append_frame_zero_event(kestrel::MidiEventType::SustainPedal, 64U, 0U);
    append_frame_zero_event(kestrel::MidiEventType::SustainPedal, 64U, 127U);
    append_frame_zero_event(kestrel::MidiEventType::NoteOn, 60U, 110U);
    append_frame_zero_event(kestrel::MidiEventType::NoteOff, 60U, 0U);
    require(frame_zero_events.size() == 300U,
            "Dense fixture must contain exactly 300 events at frame 0");

    kestrel::MidiEvent pedal_up;
    pedal_up.tick = 2U; // frame 100
    pedal_up.track_index = 0U;
    pedal_up.sequence_in_track = seq_idx++;
    pedal_up.type = kestrel::MidiEventType::SustainPedal;
    pedal_up.channel = 0U;
    pedal_up.data1 = 64U;
    pedal_up.data2 = 0U;
    seq.events.push_back(pedal_up);

    kestrel::OfflineRenderConfig cfg;
    cfg.block_size = 128U;
    cfg.voice_config.max_voices = 8U;
    cfg.voice_config.default_envelope = {1.0F, 10.0F, 1.0F, 10.0F};

    const auto dense_res = kestrel::render_midi_to_buffer(inst.manifest, *inst.bank, seq, cfg);
    require(dense_res.ok(), "Dense (>256 same-frame) offline render must succeed");
    require(dense_res.report->rendered_frames > 200U,
            "Sustained voice from dense frame-0 batch must render past EOT");

    // Independent reference: apply the exact 300-event frame in explicit <=256 batches,
    // render [0, 100), apply the frame-100 pedal-up, then render [100, 200).
    // This checks both sides of the offline batching boundary against the same ordered stream.
    kestrel::SamplerSessionConfig session_cfg;
    session_cfg.max_block_size = cfg.block_size;
    session_cfg.voice_config = cfg.voice_config;
    auto reference_session_result =
        kestrel::SamplerSession::create(inst.manifest, inst.bank, session_cfg);
    require(reference_session_result.ok(), "Reference SamplerSession creation must succeed");
    kestrel::SamplerSession& reference_session = *reference_session_result.session;

    std::uint64_t reference_stolen_voice_count = 0U;
    for (std::size_t offset = 0U; offset < frame_zero_events.size();) {
        const std::size_t batch_count = std::min<std::size_t>(
            kestrel::kMaxEventsPerRenderBlock, frame_zero_events.size() - offset);
        kestrel::RenderBlockTelemetry batch_telemetry{};
        const auto batch = std::span<const kestrel::LiveMidiEvent>(
            frame_zero_events.data() + offset, batch_count);
        require(reference_session.apply_events(batch, batch_telemetry),
                "Reference event batch must apply successfully");
        require(batch_telemetry.events_processed == batch_count,
                "Reference must apply every event in each bounded batch");
        reference_stolen_voice_count += batch_telemetry.stolen_voice_count;
        offset += batch_count;
    }

    std::vector<float> reference_left(200U, 0.0F);
    std::vector<float> reference_right(200U, 0.0F);
    kestrel::RenderBlockTelemetry render_telemetry{};
    require(reference_session.render_block(
                {}, std::span<float>(reference_left.data(), 100U),
                std::span<float>(reference_right.data(), 100U), render_telemetry),
            "Reference render before frame-100 pedal-up must succeed");

    const kestrel::LiveMidiEvent pedal_up_live = make_live_event(
        100U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 0U);
    kestrel::RenderBlockTelemetry pedal_telemetry{};
    require(reference_session.apply_events(
                std::span<const kestrel::LiveMidiEvent>(&pedal_up_live, 1U), pedal_telemetry),
            "Reference frame-100 pedal-up must apply");
    require(pedal_telemetry.events_processed == 1U,
            "Reference must apply the frame-100 pedal-up exactly once");

    render_telemetry = kestrel::RenderBlockTelemetry{};
    require(reference_session.render_block(
                {}, std::span<float>(reference_left.data() + 100U, 100U),
                std::span<float>(reference_right.data() + 100U, 100U), render_telemetry),
            "Reference render after frame-100 pedal-up must succeed");

    require(dense_res.report->stolen_voice_count == reference_stolen_voice_count,
            "Offline batching must preserve voice-steal effects of all 300 ordered events");

    const float* dense_left = dense_res.buffer->channel_data(0U);
    const float* dense_right = dense_res.buffer->channel_data(1U);
    for (std::size_t frame = 0U; frame < 200U; ++frame) {
        require(std::bit_cast<std::uint32_t>(dense_left[frame]) ==
                    std::bit_cast<std::uint32_t>(reference_left[frame]),
                "Dense offline left channel must match the ordered-batch reference bit-for-bit");
        require(std::bit_cast<std::uint32_t>(dense_right[frame]) ==
                    std::bit_cast<std::uint32_t>(reference_right[frame]),
                "Dense offline right channel must match the ordered-batch reference bit-for-bit");
    }

    double sum_sq = 0.0;
    for (std::size_t frame = 10U; frame < 100U; ++frame) {
        sum_sq += static_cast<double>(dense_left[frame]) *
            static_cast<double>(dense_left[frame]);
    }
    require(sum_sq > 0.01,
            "Sustain-deferred note from the final events must produce audio before frame 100");
}

void test_pitch_bend_normalization_and_session_integration() {
    static_assert(
        sizeof(std::size_t) != 8U || sizeof(kestrel::SampleCursor) == 48U,
        "SampleCursor must remain 48 bytes");

    const auto pb_ratio = [](const std::uint16_t raw, const double st = 2.0) noexcept {
        return kestrel::compute_pitch_bend_ratio(
            static_cast<std::uint8_t>(raw & 0x7FU),
            static_cast<std::uint8_t>((raw >> 7U) & 0x7FU),
            st);
    };

    require(pb_ratio(8192U) == 1.0, "Raw 8192 must produce exact 1.0 ratio");
    require(std::fabs(pb_ratio(0U) - std::exp2(-2.0 / 12.0)) < 1e-15,
            "Raw 0 must produce -2 semitones");
    require(std::fabs(pb_ratio(16383U) - std::exp2(2.0 / 12.0)) < 1e-15,
            "Raw 16383 must produce +2 semitones");

    const double expected_8191 = std::exp2((-1.0 / 8192.0) * 2.0 / 12.0);
    const double expected_8193 = std::exp2((1.0 / 8191.0) * 2.0 / 12.0);
    require(std::fabs(pb_ratio(8191U) - expected_8191) < 1e-15,
            "Raw 8191 must use / 8192.0 lower normalization");
    require(std::fabs(pb_ratio(8193U) - expected_8193) < 1e-15,
            "Raw 8193 must use / 8191.0 upper normalization");
    require(pb_ratio(8191U) < 1.0 && pb_ratio(8193U) > 1.0,
            "8191 < 1.0 < 8193");
    require(std::fabs(pb_ratio(16383U, 12.0) - 2.0) < 1e-14,
            "Configurable 12-semitone range max must equal 2.0");
    require(std::fabs(pb_ratio(0U, 12.0) - 0.5) < 1e-14,
            "Configurable 12-semitone range min must equal 0.5");

    TestInstrument inst = make_test_instrument("kse007b_pb_test");
    for (const double bad_range : {0.0, -2.0, 49.0, std::numeric_limits<double>::quiet_NaN()}) {
        kestrel::SamplerSessionConfig bad_cfg;
        bad_cfg.pitch_bend_range_semitones = bad_range;
        auto bad_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, bad_cfg);
        require(!bad_res.ok(), "Invalid pitch_bend_range_semitones must fail");
        require(bad_res.error.code == kestrel::SamplerSessionErrorCode::InvalidConfig,
                "Invalid pitch_bend_range_semitones must report InvalidConfig");
    }

    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 64U;
    cfg.voice_config.max_voices = 2U;
    cfg.voice_config.default_envelope = {1.0F, 10.0F, 1.0F, 20.0F};
    cfg.pitch_bend_range_semitones = 12.0;
    auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
    require(ses_res.ok(), "Session create must succeed");
    auto& session = *ses_res.session;

    std::vector<float> left(64U, 0.0F);
    std::vector<float> right(64U, 0.0F);
    kestrel::RenderBlockTelemetry tel{};

    auto make_pb = [](const std::uint64_t frame, const std::uint8_t ch, const std::uint16_t raw) {
        return make_live_event(
            frame,
            kestrel::LiveMidiEventType::PitchBend,
            ch,
            static_cast<std::uint8_t>(raw & 0x7FU),
            static_cast<std::uint8_t>((raw >> 7U) & 0x7FU));
    };

    const kestrel::LiveMidiEvent start_evs[] = {
        make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U),
        make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 1U, 60U, 100U),
    };
    require(session.render_block(start_evs, left, right, tel), "Start ch0 and ch1 voices");
    const auto c0_before = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 0U);
    const auto c1_before = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 1U);
    require(std::fabs(c0_before.phase_increment - 1.0) < 1e-12, "Initial ch0 inc == 1.0");
    require(std::fabs(c1_before.phase_increment - 1.0) < 1e-12, "Initial ch1 inc == 1.0");

    {
        ScopedNoAllocations guard;
        const kestrel::LiveMidiEvent bend_up[] = {make_pb(64U, 0U, 16383U)};
        require(session.render_block(bend_up, left, right, tel), "Bend up +12st");
        const auto c0_up = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 0U);
        const auto c1_up = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 1U);
        require(std::fabs(c0_up.phase_increment - 2.0) < 1e-12, "Ch0 inc must be 2.0");
        require(std::fabs(c1_up.phase_increment - 1.0) < 1e-12, "Ch1 inc must stay 1.0");
        require(c0_up.position_frames > c0_before.position_frames + 64.0,
                "position_frames must advance, never reset on PitchBend");

        const kestrel::LiveMidiEvent bend_dn[] = {make_pb(128U, 0U, 0U)};
        require(session.render_block(bend_dn, left, right, tel), "Bend down -12st");
        const auto c0_dn = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 0U);
        require(std::fabs(c0_dn.phase_increment - 0.5) < 1e-12,
                "Repeated bend must compute base * 0.5, NOT 2.0 * 0.5");

        const kestrel::LiveMidiEvent bend_ctr[] = {make_pb(192U, 0U, 8192U)};
        require(session.render_block(bend_ctr, left, right, tel), "Bend center");
        const auto c0_ctr = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 0U);
        require(std::fabs(c0_ctr.phase_increment - 1.0) < 1e-12, "Center bend must restore 1.0");

        const kestrel::LiveMidiEvent steal_evs[] = {
            make_pb(256U, 0U, 16383U),
            make_live_event(256U, kestrel::LiveMidiEventType::NoteOn, 0U, 67U, 100U),
        };
        require(session.render_block(steal_evs, left, right, tel), "Steal slot 0 with bent ch0 note");
        require(tel.stolen_voice_count == 1U, "Slot 0 must be stolen");
        const double expected_base_67 = std::exp2(7.0 / 12.0);
        require(std::fabs(session.base_phase_increment_for_slot(0U) - expected_base_67) < 1e-12,
                "Stolen slot must recalculate unbent base_phase_increment for note 67");
        const auto c0_stolen = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 0U);
        require(std::fabs(c0_stolen.phase_increment - expected_base_67 * 2.0) < 1e-12,
                "New stolen voice must inherit ch 0's current 2.0 pitch bend ratio");

        require(guard.count() == 0U, "PitchBend and steal path must perform 0 allocations");
    }
}

void test_note_on_vel_zero_cc120_cc123_and_rt_safety() {
    TestInstrument inst = make_test_instrument("kse007b_cc_test");
    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 64U;
    cfg.voice_config.max_voices = 4U;
    cfg.voice_config.default_envelope = {1.0F, 10.0F, 1.0F, 40.0F};
    auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
    require(ses_res.ok(), "Session create must succeed");
    auto& session = *ses_res.session;

    std::vector<float> left(64U, 0.0F);
    std::vector<float> right(64U, 0.0F);
    kestrel::RenderBlockTelemetry tel{};

    ScopedNoAllocations guard;

    const kestrel::LiveMidiEvent vel0_idle[] = {
        make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 0U),
    };
    require(session.render_block(vel0_idle, left, right, tel), "vel=0 on idle");
    require(session.active_voice_count() == 0U, "vel=0 NoteOn must not allocate a voice");

    const kestrel::LiveMidiEvent sus_and_vel0[] = {
        make_live_event(64U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U),
        make_live_event(64U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U),
        make_live_event(64U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 0U),
    };
    require(session.render_block(sus_and_vel0, left, right, tel), "Sustain + NoteOn + vel=0");
    require(session.active_voice_count() == 1U, "vel=0 NoteOn must be deferred by CC64");

    const kestrel::LiveMidiEvent ch1_and_cc120[] = {
        make_live_event(128U, kestrel::LiveMidiEventType::NoteOn, 1U, 64U, 100U),
        make_live_event(128U, kestrel::LiveMidiEventType::AllSoundOff, 0U, 120U, 0U),
    };
    require(session.render_block(ch1_and_cc120, left, right, tel), "CC120 on ch 0");
    require(session.active_voice_count() == 1U, "Only ch 1 voice must remain active after CC120 on ch 0");
    require(!kestrel::SamplerSessionTestAccess::is_sustain_down(session, 0U),
            "CC120 must clear ch 0 sustain");

    const kestrel::LiveMidiEvent cc123_sus[] = {
        make_live_event(192U, kestrel::LiveMidiEventType::SustainPedal, 1U, 64U, 127U),
        make_live_event(192U, kestrel::LiveMidiEventType::AllNotesOff, 1U, 123U, 0U),
    };
    require(session.render_block(cc123_sus, left, right, tel), "CC123 on ch 1 with sustain down");
    require(session.active_voice_count() == 1U, "CC123 under sustain must keep voice deferred");

    const kestrel::LiveMidiEvent ped_up[] = {
        make_live_event(256U, kestrel::LiveMidiEventType::SustainPedal, 1U, 64U, 0U),
    };
    require(session.render_block(ped_up, left, right, tel), "Pedal-up releases CC123 deferred voice");
    for (int b = 0; b < 40 && session.active_voice_count() > 0U; ++b) {
        require(session.render_block({}, left, right, tel), "Render release tail");
    }
    require(session.active_voice_count() == 0U, "Deferred voice must finish releasing after pedal-up");

    require(guard.count() == 0U,
            "NoteOn vel=0, CC120, and CC123 in SamplerSession must perform 0 allocations");
}

TestInstrument make_release_test_instrument(const char* temp_name) {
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
    manifest.instrument.id = "kse007b_rel_inst";

    kestrel::GroupDefinition norm_grp;
    norm_grp.id = "norm_grp";
    norm_grp.name = "norm_grp";
    norm_grp.articulation = kestrel::ArticulationType::Normal;
    manifest.groups.push_back(norm_grp);

    kestrel::GroupDefinition rel_grp;
    rel_grp.id = "rel_grp";
    rel_grp.name = "rel_grp";
    rel_grp.articulation = kestrel::ArticulationType::Release;
    manifest.groups.push_back(rel_grp);

    kestrel::ZoneDefinition nz;
    nz.id = "z_norm";
    nz.group_id = "norm_grp";
    nz.key_low = 0U;
    nz.key_high = 127U;
    nz.root_key = 60U;
    nz.velocity_low = 1U;
    nz.velocity_high = 127U;
    nz.sample_path = "tone.wav";
    nz.sample_rate = 48000U;
    nz.channel_count = static_cast<std::uint16_t>(1U);
    nz.frame_count = 48000U;
    nz.sample_start = 0U;
    nz.sample_end = 48000U;
    manifest.zones.push_back(nz);

    kestrel::ZoneDefinition rz = nz;
    rz.id = "z_rel";
    rz.group_id = "rel_grp";
    rz.tuning_cents = 50.0F; // Distinct +50 cents baseline for release articulation
    manifest.zones.push_back(rz);

    auto bank_res = kestrel::load_sample_bank(manifest, dir.path, kse_test_budget());
    require(bank_res.ok(), "load_sample_bank must succeed for release instrument");
    auto shared_bank = std::make_shared<kestrel::SampleBank>(std::move(*bank_res.bank));
    return TestInstrument{std::move(dir), std::move(manifest), std::move(shared_bank)};
}

void test_cc120_immediate_cursor_and_sidecar_cleanup() {
    TestInstrument inst = make_release_test_instrument("kse007b_cc120_cleanup");
    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 64U;
    cfg.voice_config.max_voices = 4U;
    cfg.voice_config.default_envelope = {1.0F, 10.0F, 1.0F, 40.0F};
    cfg.voice_config.trigger_release_articulation = true;
    cfg.voice_config.release_articulation_envelope = {0.0F, 20.0F};
    cfg.pitch_bend_range_semitones = 12.0;

    auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
    require(ses_res.ok(), "Session create must succeed");
    auto& session = *ses_res.session;

    std::vector<float> left(64U, 0.0F);
    std::vector<float> right(64U, 0.0F);
    kestrel::RenderBlockTelemetry tel{};

    ScopedNoAllocations guard;

    // 1. Start simultaneous voices on ch 0 (bent to 2.0) and ch 1 (unbent 1.0), plus ch 0 sustain.
    const kestrel::LiveMidiEvent setup[] = {
        make_live_event(0U, kestrel::LiveMidiEventType::PitchBend, 0U, 0x7FU, 0x7FU),
        make_live_event(0U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U),
        make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U),
        make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 1U, 64U, 100U),
    };
    require(session.render_block(setup, left, right, tel), "Start ch0 and ch1 voices");
    require(session.active_voice_count() == 2U, "Both voices must be active");
    const auto c0_before = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 0U);
    const auto c1_before = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 1U);
    require(c0_before.voice_id != 0U && c1_before.voice_id != 0U, "Both cursors must be populated");

    // 2. Send CC120 to ch 0 only.
    const kestrel::LiveMidiEvent cc120[] = {
        make_live_event(64U, kestrel::LiveMidiEventType::AllSoundOff, 0U, 120U, 0U),
    };
    require(session.render_block(cc120, left, right, tel), "CC120 on ch 0");

    // 3-8. Verify full slot 0 cleanup, slot 1 preservation, pitch bend preservation, no release.
    require(session.active_voice_count() == 1U, "Only ch 1 voice must remain active (no release spawned)");
    require(kestrel::SamplerSessionTestAccess::slot_voice_id_for_test(session, 0U) == 0U,
            "Ch 0 VoiceEngine slot must be inactive");
    const auto c0_after = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 0U);
    require(c0_after.voice_id == 0U, "Ch 0 SampleCursor.voice_id must be cleared");
    require(session.base_phase_increment_for_slot(0U) == 0.0,
            "Ch 0 cached base_phase_increment must be cleared");
    require(session.base_phase_increment_voice_id_for_slot(0U) == 0U,
            "Ch 0 sidecar VoiceId must be cleared");
    require(!kestrel::SamplerSessionTestAccess::is_sustain_down(session, 0U),
            "Ch 0 sustain must be cleared");

    const auto c1_after = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 1U);
    require(kestrel::SamplerSessionTestAccess::slot_voice_id_for_test(session, 1U) == c1_before.voice_id,
            "Ch 1 VoiceEngine slot must remain intact");
    require(c1_after.voice_id == c1_before.voice_id, "Ch 1 SampleCursor must remain intact");
    require(session.base_phase_increment_voice_id_for_slot(1U) == c1_before.voice_id &&
                session.base_phase_increment_for_slot(1U) > 0.0,
            "Ch 1 sidecar must remain intact");
    require(std::fabs(session.channel_pitch_ratio(0U) - 2.0) < 1e-12,
            "CC120 must NOT reset ch 0 pitch bend ratio");

    require(guard.count() == 0U, "CC120 cleanup path must perform 0 allocations");
}

void test_release_articulation_pitch_bend_inheritance() {
    static_assert(
        sizeof(std::size_t) != 8U || sizeof(kestrel::SampleCursor) == 48U,
        "SampleCursor must remain 48 bytes");

    TestInstrument inst = make_release_test_instrument("kse007b_rel_pb");
    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 64U;
    cfg.voice_config.max_voices = 2U;
    cfg.voice_config.default_envelope = {1.0F, 10.0F, 1.0F, 40.0F};
    cfg.voice_config.trigger_release_articulation = true;
    cfg.voice_config.release_articulation_envelope = {0.0F, 30.0F};
    cfg.pitch_bend_range_semitones = 12.0;

    auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
    require(ses_res.ok(), "Session create must succeed");
    auto& session = *ses_res.session;

    std::vector<float> left(64U, 0.0F);
    std::vector<float> right(64U, 0.0F);
    kestrel::RenderBlockTelemetry tel{};

    // Bend ch 0 to +12 st (2.0) and ch 1 to -12 st (0.5). Trigger ch 0 note 60, then NoteOff.
    const kestrel::LiveMidiEvent evs[] = {
        make_live_event(0U, kestrel::LiveMidiEventType::PitchBend, 0U, 0x7FU, 0x7FU),
        make_live_event(0U, kestrel::LiveMidiEventType::PitchBend, 1U, 0x00U, 0x00U),
        make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U),
        make_live_event(32U, kestrel::LiveMidiEventType::NoteOff, 0U, 60U, 0U),
    };
    require(session.render_block(evs, left, right, tel), "Render NoteOn + NoteOff with release voice");
    require(session.active_voice_count() == 2U, "Original releasing + 1 release voice active");

    // Slot 1 holds the spawned one-shot release voice on ch 0 (tuning +50 cents).
    const double expected_rel_base = std::exp2(0.50 / 12.0);
    const auto rel_cursor = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 1U);
    require(rel_cursor.voice_id != 0U, "Release voice must occupy slot 1");
    require(std::fabs(session.base_phase_increment_for_slot(1U) - expected_rel_base) < 1e-12,
            "Release voice must get unbent +50-cent baseline");
    require(std::fabs(rel_cursor.phase_increment - expected_rel_base * 2.0) < 1e-12,
            "Release voice must inherit ch 0's 2.0 ratio, NOT ch 1's 0.5 ratio");

    // Stealing the release voice with a ch 1 note 60 must recalculate baseline (1.0) * ch 1 (0.5).
    const kestrel::LiveMidiEvent steal_evs[] = {
        make_live_event(64U, kestrel::LiveMidiEventType::NoteOn, 1U, 60U, 100U),
    };
    require(session.render_block(steal_evs, left, right, tel), "Steal slot with ch 1 note");
    require(tel.stolen_voice_count == 1U, "Expected 1 steal");
    bool found_ch1 = false;
    for (std::size_t s = 0U; s < 2U; ++s) {
        const auto cur = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, s);
        if (cur.voice_id != 0U && std::fabs(cur.phase_increment - 0.5) < 1e-12) {
            require(std::fabs(session.base_phase_increment_for_slot(s) - 1.0) < 1e-12,
                    "Stolen slot must recalculate ch 1 baseline (1.0)");
            found_ch1 = true;
        }
    }
    require(found_ch1, "Stolen slot must apply ch 1's 0.5 pitch ratio");
}

void test_panic_and_overflow_recovery_preserves_pitch_bend() {
    TestInstrument inst = make_test_instrument("kse007b_panic_pb");
    kestrel::SamplerSessionConfig cfg;
    cfg.max_block_size = 64U;
    cfg.voice_config.max_voices = 8U;
    cfg.voice_config.default_envelope = {1.0F, 10.0F, 1.0F, 40.0F};
    cfg.pitch_bend_range_semitones = 12.0;

    auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
    require(ses_res.ok(), "Session create must succeed");
    auto& session = *ses_res.session;

    kestrel::LiveMidiEventQueue queue;
    std::vector<float> left(64U, 0.0F);
    std::vector<float> right(64U, 0.0F);
    kestrel::RenderBlockTelemetry tel{};

    // 1. Set ch 0 bend = 2.0, ch 1 bend = 0.5, start voices + sustain.
    require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::PitchBend, 0U, 0x7FU, 0x7FU)) ==
                kestrel::SpscPushStatus::Ok,
            "Push ch0 bend");
    require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::PitchBend, 1U, 0x00U, 0x00U)) ==
                kestrel::SpscPushStatus::Ok,
            "Push ch1 bend");
    require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U)) ==
                kestrel::SpscPushStatus::Ok,
            "Push sustain");
    require(queue.push(make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                kestrel::SpscPushStatus::Ok,
            "Push NoteOn");
    require(session.render_block(queue, left, right, tel), "Render initial state");
    require(session.active_voice_count() == 1U, "Voice active");

    // 2. Direct reset_voices_and_sustain() clears voices & sustain, preserves pitch_bend.
    session.reset_voices_and_sustain();
    require(session.active_voice_count() == 0U, "Panic clears voices");
    require(!kestrel::SamplerSessionTestAccess::is_sustain_down(session, 0U), "Panic clears sustain");
    require(std::fabs(session.channel_pitch_ratio(0U) - 2.0) < 1e-12 &&
                std::fabs(session.channel_pitch_ratio(1U) - 0.5) < 1e-12,
            "reset_voices_and_sustain preserves per-channel pitch_bend");

    // 3. SPSC overflow recovery clears voices/sustain, preserves pitch_bend,
    //    and post-recovery NoteOn inherits preserved 2.0 ratio.
    require(queue.push(make_live_event(64U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U)) ==
                kestrel::SpscPushStatus::Ok,
            "Push sustain");
    require(queue.push(make_live_event(64U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                kestrel::SpscPushStatus::Ok,
            "Push NoteOn");
    require(session.render_block(queue, left, right, tel), "Render before overflow");

    trigger_queue_overflow(queue, 128U);
    for (int b = 0; b < 10 && !queue.empty_approx(); ++b) {
        require(session.render_block(queue, left, right, tel), "Drain overflow");
    }
    require(session.active_voice_count() == 0U, "Overflow recovery cleared voices");
    require(!kestrel::SamplerSessionTestAccess::is_sustain_down(session, 0U),
            "Overflow recovery cleared sustain");
    require(std::fabs(session.channel_pitch_ratio(0U) - 2.0) < 1e-12,
            "Overflow recovery preserved ch 0 pitch bend");

    require(queue.push(make_live_event(session.current_frame(), kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U)) ==
                kestrel::SpscPushStatus::Ok,
            "Post-recovery NoteOn");
    require(session.render_block(queue, left, right, tel), "Render post-recovery NoteOn");
    const auto post_cur = kestrel::SamplerSessionTestAccess::cursor_at_slot_for_test(session, 0U);
    require(std::fabs(post_cur.phase_increment - 2.0) < 1e-12,
            "Post-recovery voice must inherit preserved ch 0 pitch ratio 2.0");

    // 4. UINT64_MAX source disablement clears voices/sustain and preserves pitch_bend.
    require(queue.reset_after_quiescence(true, true, std::numeric_limits<std::uint64_t>::max()),
            "Seed UINT64_MAX");
    trigger_queue_overflow(queue, session.current_frame());
    require(session.render_block(queue, left, right, tel), "Handle disabled source");
    require(tel.source_disabled && session.active_voice_count() == 0U,
            "Disabled source clears active voices");
    require(std::fabs(session.channel_pitch_ratio(0U) - 2.0) < 1e-12,
            "Generation exhaustion preserves ch 0 pitch bend");
}

void test_note_on_vel_zero_equivalence_to_note_off() {
    TestInstrument inst = make_release_test_instrument("kse007b_vel0_equiv");

    auto run_sequence = [&](const bool use_vel_zero, const bool with_sustain) {
        kestrel::SamplerSessionConfig cfg;
        cfg.max_block_size = 64U;
        cfg.voice_config.max_voices = 8U;
        cfg.voice_config.default_envelope = {1.0F, 10.0F, 1.0F, 30.0F};
        cfg.voice_config.trigger_release_articulation = true;
        cfg.voice_config.release_articulation_envelope = {0.0F, 20.0F};
        auto ses_res = kestrel::SamplerSession::create(inst.manifest, inst.bank, cfg);
        require(ses_res.ok(), "Session create must succeed");
        auto& session = *ses_res.session;

        const auto off_type = use_vel_zero
            ? kestrel::LiveMidiEventType::NoteOn
            : kestrel::LiveMidiEventType::NoteOff;

        std::vector<float> out_l(256U, 0.0F);
        std::vector<float> out_r(256U, 0.0F);
        kestrel::RenderBlockTelemetry tel{};

        ScopedNoAllocations guard;
        if (with_sustain) {
            const kestrel::LiveMidiEvent b0[] = {
                make_live_event(0U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 127U),
                make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U),
                make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 1U, 64U, 90U),
            };
            require(session.render_block(b0, std::span<float>(out_l.data(), 64U),
                                         std::span<float>(out_r.data(), 64U), tel),
                    "b0 sus");
            const kestrel::LiveMidiEvent b1[] = {
                make_live_event(64U, off_type, 0U, 60U, 0U),
                make_live_event(80U, off_type, 0U, 60U, 0U), // repeated
            };
            require(session.render_block(b1, std::span<float>(out_l.data() + 64U, 64U),
                                         std::span<float>(out_r.data() + 64U, 64U), tel),
                    "b1 sus");
            require(session.active_voice_count() == 2U,
                    "Under sustain, repeated vel=0/NoteOff must keep 2 voices, no release spawned");
            const kestrel::LiveMidiEvent b2[] = {
                make_live_event(128U, kestrel::LiveMidiEventType::SustainPedal, 0U, 64U, 0U),
            };
            require(session.render_block(b2, std::span<float>(out_l.data() + 128U, 64U),
                                         std::span<float>(out_r.data() + 128U, 64U), tel),
                    "b2 sus pedal up");
            require(session.active_voice_count() == 3U,
                    "Pedal-up must spawn exactly 1 release voice (2 -> 3)");
        } else {
            const kestrel::LiveMidiEvent b0[] = {
                make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U),
                make_live_event(0U, kestrel::LiveMidiEventType::NoteOn, 1U, 64U, 90U),
            };
            require(session.render_block(b0, std::span<float>(out_l.data(), 64U),
                                         std::span<float>(out_r.data(), 64U), tel),
                    "b0 nosus");
            const kestrel::LiveMidiEvent b1[] = {
                make_live_event(64U, off_type, 0U, 60U, 0U),
                make_live_event(80U, off_type, 0U, 60U, 0U), // repeated
            };
            require(session.render_block(b1, std::span<float>(out_l.data() + 64U, 64U),
                                         std::span<float>(out_r.data() + 64U, 64U), tel),
                    "b1 nosus");
            require(session.active_voice_count() == 3U,
                    "Repeated vel=0/NoteOff must spawn exactly 1 release voice (not 2)");
            require(session.render_block({}, std::span<float>(out_l.data() + 128U, 64U),
                                         std::span<float>(out_r.data() + 128U, 64U), tel),
                    "b2 nosus");
        }
        require(session.render_block({}, std::span<float>(out_l.data() + 192U, 64U),
                                     std::span<float>(out_r.data() + 192U, 64U), tel),
                "b3");
        require(guard.count() == 0U, "vel=0 vs NoteOff equivalence must allocate 0 bytes");
        return std::pair{out_l, out_r};
    };

    for (const bool sus : {false, true}) {
        const auto [vel0_l, vel0_r] = run_sequence(true, sus);
        const auto [off_l, off_r] = run_sequence(false, sus);
        for (std::size_t i = 0U; i < vel0_l.size(); ++i) {
            require(std::bit_cast<std::uint32_t>(vel0_l[i]) ==
                        std::bit_cast<std::uint32_t>(off_l[i]) &&
                    std::bit_cast<std::uint32_t>(vel0_r[i]) ==
                        std::bit_cast<std::uint32_t>(off_r[i]),
                    "NoteOn vel=0 must produce 0-ULP bit-exact output to NoteOff");
        }
    }
}

} // namespace

int main() {
    try {
        test_creation_lifetime_and_live_convolution_rejection();
        test_rt_no_allocations_and_subblock_events();
        test_spsc_overflow_recovery_in_session();
        test_deterministic_spsc_dispatch_interleavings();
        test_base_phase_increment_ownership();
        test_live_offline_parity_suite();
        test_offline_boundary_and_regression_audit();
        test_realtime_span_event_bound();
        test_dense_same_frame_offline_events();
        test_pitch_bend_normalization_and_session_integration();
        test_note_on_vel_zero_cc120_cc123_and_rt_safety();
        test_cc120_immediate_cursor_and_sidecar_cleanup();
        test_release_articulation_pitch_bend_inheritance();
        test_panic_and_overflow_recovery_preserves_pitch_bend();
        test_note_on_vel_zero_equivalence_to_note_off();
        std::cout << "kestrel_sampler_session_tests: PASS\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_sampler_session_tests FAIL: " << ex.what() << "\n";
        return 1;
    }
}

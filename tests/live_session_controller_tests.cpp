#include "kestrel/live_session_controller.hpp"

#include "kestrel/instrument_manifest.hpp"
#include "kestrel/sample_bank.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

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
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(ofs.good(), "write_float32_wav failed");
}

struct MockAudio final : public kestrel::IAudioOutputDevice {
    std::vector<std::string>* log{nullptr};
    bool fail_open{false};
    std::int32_t open_platform_code{-1};
    bool fail_start{false};
    bool quiesce_ok{true};
    int fail_quiesce_countdown{-1};
    bool stop_hr_ok{true};
    bool running{false};
    bool quiesced{true};

    std::vector<kestrel::AudioDeviceInfo> enumerate_devices() override { return {}; }
    kestrel::AudioDeviceError open(
        const kestrel::LiveHostConfig&,
        kestrel::SamplerSession&,
        kestrel::LiveMidiEventQueue&) override {
        if (log) log->push_back("audio_open");
        if (fail_open) {
            return {kestrel::AudioDeviceErrorCode::InitializationFailed,
                    open_platform_code,
                    "mock fail open"};
        }
        return {};
    }
    kestrel::AudioDeviceError start() override {
        if (log) log->push_back("audio_start");
        if (fail_start) {
            return {kestrel::AudioDeviceErrorCode::InitializationFailed, -1, "mock fail start"};
        }
        running = true;
        quiesced = false;
        return {};
    }
    bool stop_and_quiesce() noexcept override {
        if (log) log->push_back("audio_stop");
        running = false;
        bool q = quiesce_ok;
        if (fail_quiesce_countdown == 0) {
            q = false;
        } else if (fail_quiesce_countdown > 0) {
            --fail_quiesce_countdown;
        }
        quiesced = q;
        return q && stop_hr_ok;
    }
    void close() noexcept override {
        if (log) log->push_back("audio_close");
        running = false;
    }
    bool is_running() const noexcept override { return running; }
    bool is_consumer_quiesced() const noexcept override { return quiesced; }
    std::uint32_t negotiated_buffer_frames() const noexcept override { return 480U; }
    kestrel::AudioOutputTelemetry telemetry_snapshot() const noexcept override { return {}; }
};

struct MockMidi final : public kestrel::IMidiInputDevice {
    std::vector<std::string>* log{nullptr};
    bool fail_open{false};
    bool fail_start{false};
    bool quiesce_ok{true};
    int fail_quiesce_countdown{-1};
    bool open_state{false};
    bool running{false};
    bool quiesced{true};
    bool enqueues{false};

    std::vector<kestrel::MidiPortInfo> enumerate_ports() override { return {}; }
    kestrel::MidiDeviceError open(const std::string&, kestrel::LiveMidiEventQueue&) override {
        if (log) log->push_back("midi_open");
        if (fail_open) {
            return {kestrel::MidiDeviceErrorCode::OpenFailed, 1U, "mock midi open fail"};
        }
        open_state = true;
        return {};
    }
    kestrel::MidiDeviceError start() override {
        if (log) log->push_back("midi_start");
        if (fail_start) {
            return {kestrel::MidiDeviceErrorCode::StartFailed, 1U, "mock midi start fail"};
        }
        running = true;
        quiesced = false;
        return {};
    }
    bool stop_and_quiesce() noexcept override {
        if (log) log->push_back("midi_stop");
        open_state = false;
        running = false;
        bool q = quiesce_ok;
        if (fail_quiesce_countdown == 0) {
            q = false;
        } else if (fail_quiesce_countdown > 0) {
            --fail_quiesce_countdown;
        }
        quiesced = q;
        return q;
    }
    void set_enqueues_enabled(const bool enabled) noexcept override {
        enqueues = enabled;
        if (log) log->push_back(enabled ? "midi_enable" : "midi_disable");
    }
    bool is_open() const noexcept override { return open_state; }
    bool is_running() const noexcept override { return running; }
    bool is_producer_quiesced() const noexcept override { return quiesced; }
    kestrel::MidiInputTelemetry telemetry_snapshot() const noexcept override { return {}; }
};

std::unique_ptr<kestrel::SamplerSession> make_test_session(TempDir& dir) {
    std::vector<float> pcm(4800U, 0.25F);
    write_float32_wav(dir.path / "s.wav", 48000U, 1U, pcm);

    kestrel::InstrumentManifest m;
    m.schema_version = 1U;
    m.instrument.id = "ctrl_inst";
    m.groups.push_back({"g0", "g0", kestrel::ArticulationType::Normal, 0.0F, 0.0F, "bus_1"});
    kestrel::ZoneDefinition z;
    z.id = "z0";
    z.group_id = "g0";
    z.key_low = 0U;
    z.key_high = 127U;
    z.root_key = 60U;
    z.velocity_low = 1U;
    z.velocity_high = 127U;
    z.sample_path = "s.wav";
    z.sample_rate = 48000U;
    z.channel_count = static_cast<std::uint16_t>(1U);
    z.frame_count = 4800U;
    z.sample_start = 0U;
    z.sample_end = 4800U;
    m.zones.push_back(z);

    auto bank_res = kestrel::load_sample_bank(m, dir.path);
    require(bank_res.ok(), "load_sample_bank");
    auto bank = std::make_shared<kestrel::SampleBank>(std::move(*bank_res.bank));
    auto ses_res = kestrel::SamplerSession::create(m, bank);
    require(ses_res.ok(), "SamplerSession::create");
    return std::move(ses_res.session);
}

void test_startup_shutdown_and_restart_lifecycle() {
    TempDir dir("kse007c_ctrl_test");
    auto session = make_test_session(dir);
    kestrel::LiveMidiEventQueue queue;

    std::vector<std::string> log;
    MockAudio audio;
    MockMidi midi;
    audio.log = &log;
    midi.log = &log;

    kestrel::LiveSessionController ctrl(audio, midi, *session, queue);
    kestrel::LiveHostConfig cfg;
    cfg.midi_port_id = "0";

    // 1. Normal startup ordering: audio before MIDI, enqueues enabled last.
    require(ctrl.start(cfg).ok(), "Normal start must succeed");
    require(ctrl.is_running() && audio.running && midi.running && midi.enqueues,
            "All subsystems must be active");
    require(log.size() == 6U &&
                log[0] == "midi_disable" &&
                log[1] == "audio_open" &&
                log[2] == "audio_start" &&
                log[3] == "midi_open" &&
                log[4] == "midi_start" &&
                log[5] == "midi_enable",
            "Startup ordering mismatch");

    // 2. Simulate UINT64_MAX exhaustion + active voice + preserved pitch bend, then restart.
    require(queue.reset_after_quiescence(true, true, std::numeric_limits<std::uint64_t>::max()),
            "Seed UINT64_MAX");
    for (std::size_t i = 0U; i < queue.capacity(); ++i) {
        (void)queue.push(kestrel::LiveMidiEvent{0U, 1U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U});
    }
    require(queue.push(kestrel::LiveMidiEvent{0U, 1U, kestrel::LiveMidiEventType::NoteOff, 0U, 60U, 0U}) ==
                kestrel::SpscPushStatus::GenerationExhausted,
            "Must hit GenerationExhausted");
    require(queue.is_source_disabled(), "Source must be disabled");

    log.clear();
    require(ctrl.restart_midi_source(cfg).ok(), "Quiescence-verified restart must succeed");
    require(!queue.is_source_disabled(), "Queue must re-enable after verified restart");
    require(queue.producer_generation() == 1U && queue.consumer_generation() == 1U,
            "Generations must reset to 1");
    require(queue.empty_approx(), "Queue must be empty after reset");
    require(log.size() == 7U &&
                log[0] == "midi_disable" &&
                log[1] == "midi_stop" &&
                log[2] == "audio_stop" &&
                log[3] == "audio_start" &&
                log[4] == "midi_open" &&
                log[5] == "midi_start" &&
                log[6] == "midi_enable",
            "Restart 12-step ordering mismatch");

    // 3. Unconfirmed quiescence must abort reset and keep source disabled.
    require(queue.reset_after_quiescence(true, true, std::numeric_limits<std::uint64_t>::max()),
            "Seed UINT64_MAX again");
    midi.quiesce_ok = false;
    const auto q_err = ctrl.restart_midi_source(cfg);
    require(q_err.code == kestrel::LiveControllerErrorCode::QuiescenceFailed,
            "Unconfirmed quiescence must fail");
    require(queue.is_source_disabled(), "Source must remain disabled when quiescence fails");
    require(queue.producer_generation() == std::numeric_limits<std::uint64_t>::max(),
            "Generation must NOT be reset when quiescence fails");
    require(!ctrl.is_running(), "Controller must not claim running after quiescence failure");

    // 4. Failed restart rollback leaves source disabled and audio/MIDI stopped.
    midi.quiesce_ok = true;
    midi.fail_start = true;
    const auto r_err = ctrl.restart_midi_source(cfg);
    require(r_err.code == kestrel::LiveControllerErrorCode::MidiStartFailed,
            "Failed MIDI start must report MidiStartFailed");
    require(!midi.enqueues && !audio.running && !midi.running,
            "Rollback must leave audio, MIDI, and enqueues stopped");

    // 5. Normal shutdown ordering & truthful stop/quiescence checks.
    require(ctrl.stop().ok(), "Clean stop() must succeed");
    require(!ctrl.is_running(), "Controller stopped");

    // 6. stop() when audio Stop() fails (thread joined, but Stop() HRESULT failed).
    audio.stop_hr_ok = false;
    const auto stop_err = ctrl.stop();
    require(stop_err.code == kestrel::LiveControllerErrorCode::AudioStopFailed,
            "stop() must report AudioStopFailed when device Stop() fails");
    audio.stop_hr_ok = true;

    // 7. stop() when audio consumer fails to quiesce: must NOT call audio.close().
    log.clear();
    audio.quiesce_ok = false;
    const auto qstop_err = ctrl.stop();
    require(qstop_err.code == kestrel::LiveControllerErrorCode::QuiescenceFailed,
            "stop() must report QuiescenceFailed when consumer is not quiescent");
    for (const auto& entry : log) {
        require(entry != "audio_close",
                "audio.close() must NOT be called while consumer is not quiescent");
    }
    audio.quiesce_ok = true;

    // 8. restart_midi_source() when audio consumer fails to quiesce: must NOT reset queue.
    require(queue.reset_after_quiescence(true, true, std::numeric_limits<std::uint64_t>::max()),
            "Seed UINT64_MAX");
    audio.quiesce_ok = false;
    const auto aq_err = ctrl.restart_midi_source(cfg);
    require(aq_err.code == kestrel::LiveControllerErrorCode::QuiescenceFailed,
            "restart must fail when audio consumer quiescence fails");
    require(queue.producer_generation() == std::numeric_limits<std::uint64_t>::max() &&
                queue.is_source_disabled(),
            "Queue must NOT be reset without confirmed audio quiescence");
    audio.quiesce_ok = true;

    // 9. start() rollback when midi.open fails AND audio quiescence fails.
    midi.fail_open = true;
    audio.quiesce_ok = false;
    log.clear();
    const auto rb_err = ctrl.start(cfg);
    require(rb_err.code == kestrel::LiveControllerErrorCode::RollbackFailed,
            "start() must report RollbackFailed if cleanup quiescence fails");
    for (const auto& entry : log) {
        require(entry != "audio_close",
                "Rollback must NOT close audio while consumer is not quiescent");
    }
    midi.fail_open = false;
    midi.fail_start = false;
    audio.quiesce_ok = true;

    // 10. Post-reset restart_midi_source() failure matrix:
    //     ensure clean rollback vs RollbackFailed when cleanup fails.
    {
        // (a) Audio restart fails (clean rollback).
        require(ctrl.start(cfg).code == kestrel::LiveControllerErrorCode::None, "Start for matrix");
        audio.fail_start = true;
        const auto e1 = ctrl.restart_midi_source(cfg);
        require(e1.code == kestrel::LiveControllerErrorCode::AudioStartFailed &&
                    !ctrl.is_running() && !midi.enqueues,
                "AudioStartFailed on restart audio failure with clean rollback");

        // (b) Audio restart fails AND audio cleanup fails -> RollbackFailed.
        audio.fail_quiesce_countdown = 1;
        const auto e2 = ctrl.restart_midi_source(cfg);
        require(e2.code == kestrel::LiveControllerErrorCode::RollbackFailed &&
                    !ctrl.is_running() && !midi.enqueues,
                "RollbackFailed when audio restart and audio cleanup both fail");
        audio.fail_quiesce_countdown = -1;
        audio.fail_start = false;

        // (c) MIDI open fails after audio restart (clean rollback).
        midi.fail_open = true;
        const auto e3 = ctrl.restart_midi_source(cfg);
        require(e3.code == kestrel::LiveControllerErrorCode::MidiOpenFailed &&
                    !ctrl.is_running() && !midi.enqueues,
                "MidiOpenFailed on restart MIDI open failure with clean rollback");

        // (d) MIDI open fails AND MIDI cleanup fails -> RollbackFailed.
        midi.fail_quiesce_countdown = 1;
        const auto e4 = ctrl.restart_midi_source(cfg);
        require(e4.code == kestrel::LiveControllerErrorCode::RollbackFailed &&
                    !ctrl.is_running() && !midi.enqueues,
                "RollbackFailed when MIDI open and MIDI cleanup fail");
        midi.fail_quiesce_countdown = -1;

        // (e) MIDI open fails AND audio cleanup fails -> RollbackFailed.
        audio.fail_quiesce_countdown = 1;
        const auto e5 = ctrl.restart_midi_source(cfg);
        require(e5.code == kestrel::LiveControllerErrorCode::RollbackFailed &&
                    !ctrl.is_running() && !midi.enqueues,
                "RollbackFailed when MIDI open and audio cleanup fail");
        audio.fail_quiesce_countdown = -1;
        midi.fail_open = false;

        // (f) MIDI start fails after MIDI open (clean rollback).
        midi.fail_start = true;
        const auto e6 = ctrl.restart_midi_source(cfg);
        require(e6.code == kestrel::LiveControllerErrorCode::MidiStartFailed &&
                    !ctrl.is_running() && !midi.enqueues,
                "MidiStartFailed on restart MIDI start failure with clean rollback");

        // (g) MIDI start fails AND MIDI cleanup fails -> RollbackFailed.
        midi.fail_quiesce_countdown = 1;
        const auto e7 = ctrl.restart_midi_source(cfg);
        require(e7.code == kestrel::LiveControllerErrorCode::RollbackFailed &&
                    !ctrl.is_running() && !midi.enqueues,
                "RollbackFailed when MIDI start and MIDI cleanup fail");
        midi.fail_quiesce_countdown = -1;

        // (h) MIDI start fails AND audio cleanup fails -> RollbackFailed.
        audio.fail_quiesce_countdown = 1;
        const auto e8 = ctrl.restart_midi_source(cfg);
        require(e8.code == kestrel::LiveControllerErrorCode::RollbackFailed &&
                    !ctrl.is_running() && !midi.enqueues,
                "RollbackFailed when MIDI start and audio cleanup fail");

        // (i) MIDI start fails AND BOTH MIDI and audio cleanups fail -> RollbackFailed.
        midi.fail_quiesce_countdown = 1;
        audio.fail_quiesce_countdown = 1;
        const auto e9 = ctrl.restart_midi_source(cfg);
        require(e9.code == kestrel::LiveControllerErrorCode::RollbackFailed &&
                    !ctrl.is_running() && !midi.enqueues,
                "RollbackFailed when MIDI start and both cleanups fail");
        midi.fail_quiesce_countdown = -1;
        audio.fail_quiesce_countdown = -1;
        midi.fail_start = false;
        require(ctrl.stop().code == kestrel::LiveControllerErrorCode::None, "Final stop");

        // (j) Audio open failure preserves platform_code in LiveControllerError.
        audio.fail_open = true;
        audio.open_platform_code = static_cast<std::int32_t>(0x88890008U);
        const auto open_err = ctrl.start(cfg);
        require(open_err.code == kestrel::LiveControllerErrorCode::AudioOpenFailed &&
                    open_err.platform_code == static_cast<std::int32_t>(0x88890008U),
                "LiveControllerError must preserve audio open platform_code");
        audio.fail_open = false;
    }
}

} // namespace

int main() {
    try {
        test_startup_shutdown_and_restart_lifecycle();
        std::cout << "kestrel_live_session_controller_tests: PASS\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_live_session_controller_tests FAIL: " << ex.what() << "\n";
        return 1;
    }
}

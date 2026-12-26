#include "kestrel/platform_windows/wasapi_audio_device.hpp"
#include "kestrel/platform_windows/winmm_midi_device.hpp"

#include "kestrel/instrument_manifest.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sampler_session.hpp"

#include <atomic>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <queue>
#include <stdexcept>
#include <string>
#include <thread>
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

void* operator new(const std::size_t size) {
    if (g_track_allocations.load(std::memory_order_relaxed)) {
        g_allocation_count.fetch_add(1U, std::memory_order_relaxed);
    }
    void* ptr = std::malloc(size == 0U ? 1U : size);
    if (ptr == nullptr) {
        throw std::bad_alloc();
    }
    return ptr;
}

void* operator new[](const std::size_t size) {
    return ::operator new(size);
}

void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete[](void* ptr) noexcept { std::free(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { std::free(ptr); }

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

std::unique_ptr<kestrel::SamplerSession> make_test_session(
    TempDir& dir,
    const std::size_t max_block_size = 128U) {
    std::vector<float> pcm(48000U, 0.0F);
    for (std::size_t i = 0U; i < pcm.size(); ++i) {
        pcm[i] = static_cast<float>(0.4 * std::sin(2.0 * 3.14159265358979323846 * 220.0 * i / 48000.0));
    }
    write_float32_wav(dir.path / "tone.wav", 48000U, 1U, pcm);

    kestrel::InstrumentManifest m;
    m.schema_version = 1U;
    m.instrument.id = "win_test_inst";
    m.groups.push_back({"g0", "g0", kestrel::ArticulationType::Normal, 0.0F, 0.0F, "bus_1"});
    kestrel::ZoneDefinition z;
    z.id = "z0";
    z.group_id = "g0";
    z.key_low = 0U;
    z.key_high = 127U;
    z.root_key = 60U;
    z.velocity_low = 1U;
    z.velocity_high = 127U;
    z.sample_path = "tone.wav";
    z.sample_rate = 48000U;
    z.channel_count = static_cast<std::uint16_t>(1U);
    z.frame_count = 48000U;
    z.sample_start = 0U;
    z.sample_end = 48000U;
    m.zones.push_back(z);

    auto bank_res = kestrel::load_sample_bank(m, dir.path);
    require(bank_res.ok(), "load_sample_bank");
    auto bank = std::make_shared<kestrel::SampleBank>(std::move(*bank_res.bank));
    kestrel::SamplerSessionConfig scfg;
    scfg.max_block_size = max_block_size;
    auto ses_res = kestrel::SamplerSession::create(m, bank, scfg);
    require(ses_res.ok(), "SamplerSession::create");
    return std::move(ses_res.session);
}

struct MockWasapiState final {
    std::uint32_t buffer_frames{512U};
    bool pro_audio_ok{true};
    bool audio_fallback_ok{true};
    std::uint32_t mmcss_err_code{1314U};

    int co_init_count{0};
    int co_uninit_count{0};
    int mmcss_revert_count{0};
    bool client_started{false};
    bool client_released{false};
    bool prefill_silent_seen{false};
    std::uint32_t prefill_frames{0U};

    kestrel::platform_windows::IWasapiNotificationSink* notif_sink{nullptr};

    struct PacketAction final {
        std::uint32_t padding{0U};
        std::int32_t pad_hr{0};
        std::int32_t get_buf_hr{0};
        std::int32_t rel_buf_hr{0};
    };

    std::mutex mtx;
    std::condition_variable cv;
    std::queue<PacketAction> packets;
    bool stop_signaled{false};
    std::size_t completed_packets{0U};

    std::vector<float> staging_interleaved;
    std::vector<std::uint32_t> rendered_packet_sizes;
    std::vector<float> captured_audio;

    void push_packet(const PacketAction act) {
        std::lock_guard<std::mutex> lk(mtx);
        packets.push(act);
        cv.notify_all();
    }

    void wait_packets_done(const std::size_t expected) {
        std::unique_lock<std::mutex> lk(mtx);
        cv.wait(lk, [&]() { return completed_packets >= expected; });
    }
};

class MockWasapiBackend final : public kestrel::platform_windows::IWasapiBackend {
public:
    explicit MockWasapiBackend(std::shared_ptr<MockWasapiState> state)
        : state_(std::move(state)) {}

    std::int32_t co_initialize_mta() noexcept override {
        ++state_->co_init_count;
        return kestrel::platform_windows::kHresultOk;
    }
    void co_uninitialize() noexcept override {
        ++state_->co_uninit_count;
    }
    std::vector<kestrel::AudioDeviceInfo> enumerate_devices() override {
        return {{"dev0", "Mock WASAPI Device", true}};
    }
    std::int32_t open_shared_event_client(
        const std::string&,
        kestrel::platform_windows::IWasapiNotificationSink* sink,
        std::uint32_t& out_buffer_frames) override {
        state_->notif_sink = sink;
        state_->client_released = false;
        state_->stop_signaled = false;
        out_buffer_frames = state_->buffer_frames;
        state_->staging_interleaved.assign(static_cast<std::size_t>(state_->buffer_frames) * 2U, 0.0F);
        return kestrel::platform_windows::kHresultOk;
    }
    std::int32_t get_current_padding(std::uint32_t& out_padding) noexcept override {
        out_padding = current_.padding;
        return current_.pad_hr;
    }
    std::int32_t get_buffer(
        const std::uint32_t num_frames,
        float*& out_interleaved_stereo) noexcept override {
        if (!state_->client_started) {
            out_interleaved_stereo = state_->staging_interleaved.data();
            return kestrel::platform_windows::kHresultOk;
        }
        if (current_.get_buf_hr != kestrel::platform_windows::kHresultOk) {
            out_interleaved_stereo = nullptr;
            return current_.get_buf_hr;
        }
        last_buf_frames_ = num_frames;
        out_interleaved_stereo = state_->staging_interleaved.data();
        return kestrel::platform_windows::kHresultOk;
    }
    std::int32_t release_buffer(
        const std::uint32_t num_frames,
        const std::uint32_t flags) noexcept override {
        if (!state_->client_started) {
            if ((flags & kestrel::platform_windows::kBufferFlagsSilent) != 0U) {
                state_->prefill_silent_seen = true;
                state_->prefill_frames = num_frames;
            }
            return kestrel::platform_windows::kHresultOk;
        }
        if (current_.rel_buf_hr != kestrel::platform_windows::kHresultOk) {
            return current_.rel_buf_hr;
        }
        state_->rendered_packet_sizes.push_back(num_frames);
        state_->captured_audio.insert(
            state_->captured_audio.end(),
            state_->staging_interleaved.begin(),
            state_->staging_interleaved.begin() + static_cast<std::ptrdiff_t>(num_frames * 2U));
        {
            std::lock_guard<std::mutex> lk(state_->mtx);
            ++state_->completed_packets;
            state_->cv.notify_all();
        }
        return kestrel::platform_windows::kHresultOk;
    }
    std::int32_t start_client() noexcept override {
        {
            std::lock_guard<std::mutex> lk(state_->mtx);
            state_->stop_signaled = false;
            state_->client_started = true;
            state_->cv.notify_all();
        }
        return kestrel::platform_windows::kHresultOk;
    }
    void stop_client() noexcept override {
        state_->client_started = false;
    }
    void release_client_and_events() noexcept override {
        state_->client_released = true;
    }
    kestrel::platform_windows::WasapiEventWaitResult wait_audio_event(
        const std::uint32_t) noexcept override {
        std::unique_lock<std::mutex> lk(state_->mtx);
        state_->cv.wait(lk, [&]() {
            return state_->stop_signaled ||
                (state_->client_started && !state_->packets.empty());
        });
        if (state_->stop_signaled) {
            return kestrel::platform_windows::WasapiEventWaitResult::StopRequested;
        }
        current_ = state_->packets.front();
        state_->packets.pop();
        return kestrel::platform_windows::WasapiEventWaitResult::Signaled;
    }
    void signal_stop_event() noexcept override {
        std::lock_guard<std::mutex> lk(state_->mtx);
        state_->stop_signaled = true;
        state_->cv.notify_all();
    }
    bool mmcss_register(
        const wchar_t* task_name,
        void*& out_handle,
        std::uint32_t& out_last_error) noexcept override {
        if (std::wstring(task_name) == L"Pro Audio") {
            if (state_->pro_audio_ok) {
                out_handle = reinterpret_cast<void*>(0x1);
                out_last_error = 0U;
                return true;
            }
            out_handle = nullptr;
            out_last_error = state_->mmcss_err_code;
            return false;
        }
        if (std::wstring(task_name) == L"Audio") {
            if (state_->audio_fallback_ok) {
                out_handle = reinterpret_cast<void*>(0x2);
                out_last_error = 0U;
                return true;
            }
            out_handle = nullptr;
            out_last_error = state_->mmcss_err_code;
            return false;
        }
        return false;
    }
    void mmcss_revert(void*) noexcept override {
        ++state_->mmcss_revert_count;
    }

private:
    std::shared_ptr<MockWasapiState> state_;
    MockWasapiState::PacketAction current_{};
    std::uint32_t last_buf_frames_{0U};
};

void test_wasapi_variable_packets_errors_and_mmcss() {
    TempDir dir("kse007c_wasapi_test");
    auto session = make_test_session(dir, 128U);
    kestrel::LiveMidiEventQueue queue;

    // 1. Variable packet sizes (64, 300 > max_block_size=128, 512), silent prefill,
    //    interleaved output, notifications, and clean shutdown.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->buffer_frames = 512U;
        kestrel::platform_windows::WasapiAudioDevice dev(
            std::make_unique<MockWasapiBackend>(st));

        kestrel::LiveHostConfig cfg;
        cfg.max_block_size = 128U;
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None,
                "WASAPI open must succeed");
        require(dev.negotiated_buffer_frames() == 512U, "Negotiated buffer frames must be 512");

        // Trigger a NoteOn before starting so audio output is non-zero.
        require(queue.push(kestrel::LiveMidiEvent{0U, 1U, kestrel::LiveMidiEventType::NoteOn, 0U, 60U, 100U}) ==
                    kestrel::SpscPushStatus::Ok,
                "Push NoteOn");

        require(dev.start().code == kestrel::AudioDeviceErrorCode::None, "WASAPI start must succeed");
        require(st->prefill_silent_seen && st->prefill_frames == 512U,
                "Silent prefill of full buffer must occur before Start()");

        // Send variable packets: available = 64 (pad 448), 300 (pad 212), 512 (pad 0).
        st->push_packet({448U, 0, 0, 0});
        st->push_packet({212U, 0, 0, 0});
        st->push_packet({0U, 0, 0, 0});
        st->wait_packets_done(3U);

        // Simulate IMMNotificationClient callbacks.
        st->notif_sink->on_device_state_changed();
        st->notif_sink->on_default_device_changed();

        require(dev.stop_and_quiesce(), "stop_and_quiesce must succeed");
        dev.close();

        require(st->rendered_packet_sizes == std::vector<std::uint32_t>({64U, 300U, 512U}),
                "Variable packet sizes must match available frames");
        require(st->captured_audio.size() == (64U + 300U + 512U) * 2U,
                "Interleaved stereo capture size mismatch");
        double sum_sq = 0.0;
        for (const float s : st->captured_audio) {
            sum_sq += static_cast<double>(s) * static_cast<double>(s);
        }
        require(sum_sq > 0.01, "Interleaved output must contain active rendered audio");

        const auto tel = dev.telemetry_snapshot();
        require(tel.mmcss_status == kestrel::MmcssStatus::ProAudio, "Expected Pro Audio MMCSS");
        require(tel.callback_count == 3U && tel.rendered_frames == 876U, "Telemetry count mismatch");
        require(tel.default_device_changed && tel.device_notification_count == 2U,
                "Notification telemetry mismatch");
        require(st->mmcss_revert_count == 1, "MMCSS must revert on thread exit");
        require(st->co_init_count == st->co_uninit_count && st->co_init_count == 2,
                "COM MTA init/uninit must balance across control and audio threads");
        require(st->client_released, "Client must be released after thread join");
    }

    // 2. MMCSS Audio fallback.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->pro_audio_ok = false;
        st->audio_fallback_ok = true;
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None, "Open");
        require(dev.start().code == kestrel::AudioDeviceErrorCode::None, "Start fallback");
        require(dev.telemetry_snapshot().mmcss_status == kestrel::MmcssStatus::AudioFallback,
                "Expected AudioFallback");
        (void)dev.stop_and_quiesce();
        dev.close();
        require(st->mmcss_revert_count == 1, "Fallback MMCSS must revert");
    }

    // 3. MMCSS both fail + allow_degraded_scheduling == false (default) -> reject cleanly.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->pro_audio_ok = false;
        st->audio_fallback_ok = false;
        st->mmcss_err_code = 5U;
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        require(!cfg.allow_degraded_scheduling, "Default allow_degraded_scheduling must be false");
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None, "Open");
        const auto err = dev.start();
        require(err.code == kestrel::AudioDeviceErrorCode::MmcssRegistrationFailed,
                "Degraded scheduling must fail by default");
        require(dev.telemetry_snapshot().mmcss_status == kestrel::MmcssStatus::Degraded &&
                    dev.telemetry_snapshot().mmcss_last_error == 5U,
                "Degraded status and GetLastError must be preserved");
        dev.close();
    }

    // 4. MMCSS both fail + allow_degraded_scheduling == true -> succeed as Degraded.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->pro_audio_ok = false;
        st->audio_fallback_ok = false;
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        cfg.allow_degraded_scheduling = true;
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None, "Open");
        require(dev.start().code == kestrel::AudioDeviceErrorCode::None, "Opt-in degraded must succeed");
        require(dev.telemetry_snapshot().mmcss_status == kestrel::MmcssStatus::Degraded,
                "Expected Degraded status");
        (void)dev.stop_and_quiesce();
        dev.close();
    }

    // 5. AUDCLNT_E_BUFFER_TOO_LARGE underrun + AUDCLNT_E_DEVICE_INVALIDATED exit.
    {
        auto st = std::make_shared<MockWasapiState>();
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None, "Open");
        require(dev.start().code == kestrel::AudioDeviceErrorCode::None, "Start");

        st->push_packet({0U, 0, kestrel::platform_windows::kHresultAudclntEBufferTooLarge, 0});
        st->push_packet({0U, kestrel::platform_windows::kHresultAudclntEDeviceInvalidated, 0, 0});

        while (!dev.telemetry_snapshot().device_invalidated) {
            std::this_thread::yield();
        }
        (void)dev.stop_and_quiesce();
        dev.close();

        const auto tel = dev.telemetry_snapshot();
        require(tel.audio_underrun_count == 1U, "BUFFER_TOO_LARGE must increment underrun count");
        require(tel.device_invalidated &&
                    tel.last_error_code == kestrel::AudioDeviceErrorCode::DeviceInvalidated,
                "DEVICE_INVALIDATED must be recorded atomically");
    }
}

class MockWinMmBackend final : public kestrel::platform_windows::IWinMmBackend {
public:
    bool open_fail{false};
    bool start_fail{false};
    std::uint64_t qpc_freq{10000000ULL};
    std::uint64_t qpc_counter{1000ULL};
    bool stopped_closed{false};
    kestrel::platform_windows::WinMmCallbackFn cb{nullptr};
    void* ud{nullptr};

    std::vector<kestrel::MidiPortInfo> enumerate_ports() override {
        return {{0U, "0", "Mock WinMM Port"}};
    }
    std::uint32_t open_port(
        const std::uint32_t,
        const kestrel::platform_windows::WinMmCallbackFn callback,
        void* const user_data) override {
        if (open_fail) return 1U;
        cb = callback;
        ud = user_data;
        stopped_closed = false;
        return 0U;
    }
    std::uint32_t start_port() override {
        return start_fail ? 1U : 0U;
    }
    void stop_reset_close_port() noexcept override {
        stopped_closed = true;
    }
    std::uint64_t query_qpc_frequency() noexcept override { return qpc_freq; }
    std::uint64_t query_qpc_counter() noexcept override { return qpc_counter; }
};

void test_winmm_decoding_moredata_wraparound_and_rt() {
    auto backend = std::make_unique<MockWinMmBackend>();
    auto* raw_backend = backend.get();
    kestrel::platform_windows::WinMmMidiInputDevice midi(std::move(backend));
    kestrel::LiveMidiEventQueue queue;

    require(midi.open("0", queue).code == kestrel::MidiDeviceErrorCode::None, "WinMM open");
    require(midi.start().code == kestrel::MidiDeviceErrorCode::None, "WinMM start");
    midi.set_enqueues_enabled(true);

    auto pack = [](const std::uint8_t s, const std::uint8_t d1, const std::uint8_t d2) {
        return static_cast<std::uintptr_t>(
            static_cast<std::uint32_t>(s) |
            (static_cast<std::uint32_t>(d1) << 8U) |
            (static_cast<std::uint32_t>(d2) << 16U));
    };

    {
        ScopedNoAllocations guard;
        // 1. MIM_DATA NoteOn, NoteOn vel=0 (NoteOff), CC64, PitchBend, CC120, CC123.
        raw_backend->cb(kestrel::platform_windows::kMimData, pack(0x90U, 60U, 100U), 10U, raw_backend->ud);
        raw_backend->cb(kestrel::platform_windows::kMimData, pack(0x90U, 60U, 0U), 20U, raw_backend->ud);
        raw_backend->cb(kestrel::platform_windows::kMimMoreData, pack(0xB0U, 64U, 127U), 30U, raw_backend->ud);
        raw_backend->cb(kestrel::platform_windows::kMimMoreData, pack(0xE0U, 0x00U, 0x40U), 40U, raw_backend->ud);
        raw_backend->cb(kestrel::platform_windows::kMimData, pack(0xB0U, 120U, 0U), 50U, raw_backend->ud);
        raw_backend->cb(kestrel::platform_windows::kMimData, pack(0xB0U, 123U, 0U), 60U, raw_backend->ud);

        // 2. Invalid data byte (>0x7F) & driver error.
        raw_backend->cb(kestrel::platform_windows::kMimData, pack(0x90U, 0x80U, 100U), 70U, raw_backend->ud);
        raw_backend->cb(kestrel::platform_windows::kMimError, 0U, 70U, raw_backend->ud);
        raw_backend->cb(kestrel::platform_windows::kMimLongError, 0U, 70U, raw_backend->ud);

        // 3. DWORD 32-bit timestamp wraparound: 0xFFFFFFF0 -> 0x00000010 (+32 ms = +1536 frames).
        raw_backend->cb(kestrel::platform_windows::kMimData, pack(0x90U, 64U, 90U), 0xFFFFFFF0U, raw_backend->ud);
        raw_backend->cb(kestrel::platform_windows::kMimData, pack(0x80U, 64U, 0U), 0x00000010U, raw_backend->ud);

        require(guard.count() == 0U, "WinMM callback must perform ZERO heap allocations");
    }

    const auto tel = midi.telemetry_snapshot();
    require(tel.messages_decoded == 8U && tel.messages_enqueued == 8U, "Decoded/enqueued count");
    require(tel.winmm_moredata_count == 2U, "MIM_MOREDATA counter must be 2");
    require(tel.spsc_overflow_count == 0U, "SPSC overflow counter must be 0");
    require(tel.midi_driver_error_count == 2U, "Driver error counter must be 2");
    require(tel.invalid_message_count == 1U, "Invalid data byte counter must be 1");

    kestrel::LiveMidiEvent ev{};
    require(queue.try_pop(ev) && ev.type == kestrel::LiveMidiEventType::NoteOn && ev.target_frame == 480U,
            "NoteOn at 10ms = 480 frames");
    require(queue.try_pop(ev) && ev.type == kestrel::LiveMidiEventType::NoteOff && ev.target_frame == 960U,
            "NoteOn vel=0 decoded as NoteOff at 20ms");
    require(queue.try_pop(ev) && ev.type == kestrel::LiveMidiEventType::SustainPedal && ev.target_frame == 1440U,
            "MIM_MOREDATA CC64 at 30ms");
    require(queue.try_pop(ev) && ev.type == kestrel::LiveMidiEventType::PitchBend && ev.target_frame == 1920U,
            "MIM_MOREDATA PitchBend at 40ms");
    require(queue.try_pop(ev) && ev.type == kestrel::LiveMidiEventType::AllSoundOff && ev.target_frame == 2400U,
            "CC120 at 50ms");
    require(queue.try_pop(ev) && ev.type == kestrel::LiveMidiEventType::AllNotesOff && ev.target_frame == 2880U,
            "CC123 at 60ms");
    kestrel::LiveMidiEvent wrap1{};
    kestrel::LiveMidiEvent wrap2{};
    require(queue.try_pop(wrap1) && queue.try_pop(wrap2), "Pop wraparound events");
    require(wrap2.target_frame == wrap1.target_frame + 1536U,
            "DWORD 32-bit wraparound delta must equal +32ms (+1536 frames)");

    raw_backend->cb(kestrel::platform_windows::kMimClose, 0U, 0U, raw_backend->ud);
    require(midi.telemetry_snapshot().device_closed, "MIM_CLOSE must set device_closed");
    require(midi.stop_and_quiesce(), "stop_and_quiesce must succeed");
    require(raw_backend->stopped_closed, "stop_reset_close_port must be called off-callback");
}

} // namespace

int main() {
    try {
        test_wasapi_variable_packets_errors_and_mmcss();
        test_winmm_decoding_moredata_wraparound_and_rt();
        std::cout << "kestrel_platform_windows_tests: PASS\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_platform_windows_tests FAIL: " << ex.what() << "\n";
        return 1;
    }
}

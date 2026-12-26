#include "kestrel/platform_windows/host_diagnostics.hpp"
#include "kestrel/platform_windows/wasapi_audio_device.hpp"
#include "kestrel/platform_windows/winmm_midi_device.hpp"

#include "kestrel/instrument_manifest.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sampler_session.hpp"

#include <atomic>
#include <bit>
#include <chrono>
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
    std::int32_t co_init_hr{0};
    bool co_init_fail_control_thread{false};
    std::int32_t open_client_hr{0};
    std::string open_failure_detail;
    std::int32_t stop_client_hr{0};
    bool fail_wait_event{false};
    std::atomic<int> inject_timeouts{0};

    int co_init_count{0};
    int co_uninit_count{0};
    int open_client_count{0};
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
        const int call_idx = state_->co_init_count++;
        if (state_->co_init_fail_control_thread && call_idx == 0) {
            return state_->co_init_hr;
        }
        if (!state_->co_init_fail_control_thread && call_idx >= 1) {
            return state_->co_init_hr;
        }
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
        ++state_->open_client_count;
        if (state_->open_client_hr < 0) {
            return state_->open_client_hr;
        }
        state_->notif_sink = sink;
        state_->client_released = false;
        state_->stop_signaled = false;
        out_buffer_frames = state_->buffer_frames;
        state_->staging_interleaved.assign(static_cast<std::size_t>(state_->buffer_frames) * 2U, 0.0F);
        return kestrel::platform_windows::kHresultOk;
    }
    std::string last_open_failure_detail() const override {
        return state_->open_failure_detail;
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
    std::int32_t stop_client() noexcept override {
        state_->client_started = false;
        return state_->stop_client_hr;
    }
    void release_client_and_events() noexcept override {
        state_->client_released = true;
    }
    kestrel::platform_windows::WasapiEventWaitResult wait_audio_event(
        const std::uint32_t) noexcept override {
        if (state_->fail_wait_event) {
            return kestrel::platform_windows::WasapiEventWaitResult::Failed;
        }
        int prev_to = state_->inject_timeouts.load(std::memory_order_acquire);
        while (prev_to > 0 &&
               !state_->inject_timeouts.compare_exchange_weak(
                   prev_to, prev_to - 1, std::memory_order_acq_rel)) {}
        if (prev_to > 0) {
            return kestrel::platform_windows::WasapiEventWaitResult::Timeout;
        }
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

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!dev.telemetry_snapshot().device_invalidated &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(dev.telemetry_snapshot().device_invalidated,
                "Device invalidation must be observed within bounded wait");
        (void)dev.stop_and_quiesce();
        dev.close();

        const auto tel = dev.telemetry_snapshot();
        require(tel.buffer_too_large_count == 1U,
                "BUFFER_TOO_LARGE must increment its own error counter, not a hardware-underrun counter");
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
    bool delay_mim_close{false};
    bool dispatch_during_stop_reset{false};
    std::uint32_t stop_reset_close_err{0U};
    std::shared_ptr<kestrel::platform_windows::WinMmCallbackContext> ctx;

    std::vector<kestrel::MidiPortInfo> enumerate_ports() override {
        return {{0U, "0", "Mock WinMM Port"}};
    }
    std::uint32_t open_port(
        const std::uint32_t,
        std::shared_ptr<kestrel::platform_windows::WinMmCallbackContext> context) override {
        if (open_fail) return 1U;
        ctx = std::move(context);
        stopped_closed = false;
        return 0U;
    }
    std::uint32_t start_port() override {
        return start_fail ? 1U : 0U;
    }
    std::uint32_t stop_reset_close_port() noexcept override {
        if (stop_reset_close_err != 0U) {
            return stop_reset_close_err;
        }
        stopped_closed = true;
        if (dispatch_during_stop_reset && ctx) {
            kestrel::platform_windows::dispatch_winmm_callback(
                ctx.get(),
                kestrel::platform_windows::kMimData,
                static_cast<std::uintptr_t>(0x90U | (60U << 8U) | (100U << 16U)),
                123U);
        }
        if (!delay_mim_close && ctx) {
            kestrel::platform_windows::dispatch_winmm_callback(
                ctx.get(), kestrel::platform_windows::kMimClose, 0U, 0U);
            ctx.reset();
        }
        return 0U;
    }
    std::uint64_t query_qpc_frequency() noexcept override { return qpc_freq; }
    std::uint64_t query_qpc_counter() noexcept override { return qpc_counter; }
};

std::uintptr_t pack_short_midi(
    const std::uint8_t s,
    const std::uint8_t d1,
    const std::uint8_t d2) noexcept {
    return static_cast<std::uintptr_t>(
        static_cast<std::uint32_t>(s) |
        (static_cast<std::uint32_t>(d1) << 8U) |
        (static_cast<std::uint32_t>(d2) << 16U));
}

void test_winmm_decoding_moredata_wraparound_and_rt() {
    auto backend = std::make_unique<MockWinMmBackend>();
    auto* raw_backend = backend.get();
    kestrel::platform_windows::WinMmMidiInputDevice midi(std::move(backend));
    kestrel::LiveMidiEventQueue queue;

    require(midi.open("0", queue).code == kestrel::MidiDeviceErrorCode::None, "WinMM open");
    require(midi.start().code == kestrel::MidiDeviceErrorCode::None, "WinMM start");
    midi.set_enqueues_enabled(true);

    {
        ScopedNoAllocations guard;
        // 1. MIM_DATA NoteOn, NoteOn vel=0 (NoteOff), CC64, PitchBend, CC120, CC123.
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimData, pack_short_midi(0x90U, 60U, 100U), 10U);
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimData, pack_short_midi(0x90U, 60U, 0U), 20U);
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimMoreData, pack_short_midi(0xB0U, 64U, 127U), 30U);
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimMoreData, pack_short_midi(0xE0U, 0x00U, 0x40U), 40U);
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimData, pack_short_midi(0xB0U, 120U, 0U), 50U);
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimData, pack_short_midi(0xB0U, 123U, 0U), 60U);

        // 2. Invalid data byte (>0x7F) & driver error.
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimData, pack_short_midi(0x90U, 0x80U, 100U), 70U);
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimError, 0U, 70U);
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimLongError, 0U, 70U);

        // 3. DWORD 32-bit timestamp wraparound: 0xFFFFFFF0 -> 0x00000010 (+32 ms = +1536 frames).
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimData, pack_short_midi(0x90U, 64U, 90U), 0xFFFFFFF0U);
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_backend->ctx.get(), kestrel::platform_windows::kMimData, pack_short_midi(0x80U, 64U, 0U), 0x00000010U);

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

    kestrel::platform_windows::dispatch_winmm_callback(
        raw_backend->ctx.get(), kestrel::platform_windows::kMimClose, 0U, 0U);
    require(midi.telemetry_snapshot().device_closed, "MIM_CLOSE must set device_closed");
    require(midi.stop_and_quiesce(), "stop_and_quiesce must succeed");
    require(raw_backend->stopped_closed, "stop_reset_close_port must be called off-callback");
}

void test_winmm_callback_lifetime_and_quiescence() {
    auto backend = std::make_unique<MockWinMmBackend>();
    auto* raw_backend = backend.get();
    std::shared_ptr<kestrel::platform_windows::WinMmCallbackContext> retained_ctx;

    {
        kestrel::platform_windows::WinMmMidiInputDevice midi(std::move(backend));
        kestrel::LiveMidiEventQueue queue;
        require(midi.open("0", queue).code == kestrel::MidiDeviceErrorCode::None, "Open for lifetime test");
        require(midi.start().code == kestrel::MidiDeviceErrorCode::None, "Start for lifetime test");
        midi.set_enqueues_enabled(true);
        retained_ctx = raw_backend->ctx;
        require(retained_ctx != nullptr, "Callback context must be allocated");

        require(midi.stop_and_quiesce(), "Quiescence succeeds when no callback is in-flight");
    }

    // Late WinMM callback arriving AFTER device destruction must be safely ignored (no UAF).
    kestrel::platform_windows::dispatch_winmm_callback(
        retained_ctx.get(),
        kestrel::platform_windows::kMimData,
        pack_short_midi(0x90U, 60U, 100U),
        100U);

    // Deterministic barrier through the ACTUAL dispatch_winmm_callback() path:
    // pause inside dispatch, destroy WinMmMidiInputDevice, then release callback.
    {
        struct BarrierState final {
            std::atomic<bool> entered{false};
            std::atomic<bool> release{false};
        } barrier;

        auto backend2 = std::make_unique<MockWinMmBackend>();
        auto* raw_backend2 = backend2.get();
        raw_backend2->delay_mim_close = true;
        std::shared_ptr<kestrel::platform_windows::WinMmCallbackContext> stuck_ctx;
        std::thread cb_thread;
        kestrel::LiveMidiEventQueue queue2;

        {
            kestrel::platform_windows::WinMmMidiInputDevice midi2(std::move(backend2));
            require(midi2.open("0", queue2).code == kestrel::MidiDeviceErrorCode::None, "Open2");
            require(midi2.start().code == kestrel::MidiDeviceErrorCode::None, "Start2");
            midi2.set_enqueues_enabled(true);
            stuck_ctx = raw_backend2->ctx;

            stuck_ctx->hook_user_data = &barrier;
            stuck_ctx->on_before_dispatch = [](void* const ud) noexcept {
                auto* b = static_cast<BarrierState*>(ud);
                b->entered.store(true, std::memory_order_release);
                while (!b->release.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
            };

            cb_thread = std::thread([stuck_ctx]() {
                kestrel::platform_windows::dispatch_winmm_callback(
                    stuck_ctx.get(),
                    kestrel::platform_windows::kMimData,
                    pack_short_midi(0x90U, 62U, 100U),
                    200U);
            });

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!barrier.entered.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            require(barrier.entered.load(std::memory_order_acquire), "Real callback entered barrier");

            midi2.set_quiesce_timeout_ms_for_test(5U);
            require(!midi2.stop_and_quiesce(), "stop_and_quiesce must fail closed while real callback is paused");
            require(!midi2.is_producer_quiesced(), "is_producer_quiesced must be false on timeout");
            // Destroy midi2 while real callback is still paused at the barrier.
        }

        barrier.release.store(true, std::memory_order_release);
        cb_thread.join();

        kestrel::LiveMidiEvent dropped{};
        require(!queue2.try_pop(dropped),
                "Paused callback released after teardown must not enqueue into queue");

        // Dispatch after destruction on unquiesced-retained context must also remain safe.
        kestrel::platform_windows::dispatch_winmm_callback(
            stuck_ctx.get(),
            kestrel::platform_windows::kMimData,
            pack_short_midi(0x90U, 64U, 100U),
            210U);
    }

    // Independent stop/reset/close failures: never discard handle/context or claim quiescence.
    for (const std::uint32_t err_code : {1U, 2U, 3U}) {
        auto backend3 = std::make_unique<MockWinMmBackend>();
        auto* raw_backend3 = backend3.get();
        kestrel::platform_windows::WinMmMidiInputDevice midi3(std::move(backend3));
        kestrel::LiveMidiEventQueue queue3;

        require(midi3.open("0", queue3).code == kestrel::MidiDeviceErrorCode::None, "Open3");
        require(midi3.start().code == kestrel::MidiDeviceErrorCode::None, "Start3");

        raw_backend3->stop_reset_close_err = err_code;
        require(!midi3.stop_and_quiesce(), "stop_and_quiesce must fail when stop/reset/close fails");
        require(!midi3.is_producer_quiesced(), "is_producer_quiesced must remain false on close error");
        require(!raw_backend3->stopped_closed && raw_backend3->ctx != nullptr,
                "Context/handle must be preserved when close fails");
        require((raw_backend3->ctx->admission_state.load(std::memory_order_acquire) &
                 kestrel::platform_windows::WinMmCallbackContext::kAdmissionClosedBit) != 0ULL,
                "Admission gate must remain closed on close error");
        require(raw_backend3->ctx->queue == &queue3,
                "Queue pointer must be preserved on close error");
        require(midi3.start().code == kestrel::MidiDeviceErrorCode::InvalidConfig,
                "start() must NOT reopen a failed/partially closed source");
        require(midi3.open("0", queue3).code == kestrel::MidiDeviceErrorCode::QuiescenceFailed,
                "open() must NOT reopen while close has failed");

        raw_backend3->stop_reset_close_err = 0U;
        require(midi3.stop_and_quiesce(), "Retry stop_and_quiesce succeeds once close succeeds");
        require(midi3.is_producer_quiesced(), "is_producer_quiesced becomes true after clean close");
        require(raw_backend3->stopped_closed && raw_backend3->ctx == nullptr,
                "Backend resources released only after clean close");
    }

    // Admission-closure exclusion test:
    // 1. Callback #1 acquires admission and pauses.
    // 2. Shutdown closes admission while Callback #1 is active (must not clear queue yet).
    // 3. Callback #2 attempts admission after closure -> rejected, cannot access queue.
    // 4. Release Callback #1 -> shutdown completes and clears queue.
    {
        struct AdmissionBarrier final {
            std::atomic<bool> entered{false};
            std::atomic<bool> release{false};
        } adm_barrier;

        auto backend5 = std::make_unique<MockWinMmBackend>();
        auto* raw_backend5 = backend5.get();
        raw_backend5->delay_mim_close = true;
        kestrel::platform_windows::WinMmMidiInputDevice midi5(std::move(backend5));
        kestrel::LiveMidiEventQueue queue5;

        require(midi5.open("0", queue5).code == kestrel::MidiDeviceErrorCode::None, "Open5");
        require(midi5.start().code == kestrel::MidiDeviceErrorCode::None, "Start5");
        midi5.set_enqueues_enabled(true);
        auto ctx5 = midi5.callback_context_for_test();
        require(ctx5 != nullptr, "Context5 active");

        ctx5->hook_user_data = &adm_barrier;
        ctx5->on_before_dispatch = [](void* const ud) noexcept {
            auto* b = static_cast<AdmissionBarrier*>(ud);
            b->entered.store(true, std::memory_order_release);
            while (!b->release.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
        };

        std::thread cb1([ctx5]() {
            kestrel::platform_windows::dispatch_winmm_callback(
                ctx5.get(),
                kestrel::platform_windows::kMimData,
                pack_short_midi(0x90U, 60U, 100U),
                100U);
        });

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!adm_barrier.entered.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(adm_barrier.entered.load(std::memory_order_acquire), "Callback #1 admitted and paused");

        std::atomic<bool> stop_done{false};
        bool stop_result = false;
        std::thread stopper([&midi5, &stop_done, &stop_result]() {
            stop_result = midi5.stop_and_quiesce();
            stop_done.store(true, std::memory_order_release);
        });

        while ((ctx5->admission_state.load(std::memory_order_acquire) &
                kestrel::platform_windows::WinMmCallbackContext::kAdmissionClosedBit) == 0ULL &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require((ctx5->admission_state.load(std::memory_order_acquire) &
                 kestrel::platform_windows::WinMmCallbackContext::kAdmissionClosedBit) != 0ULL,
                "Shutdown closed admission bit while Callback #1 active");
        require(!stop_done.load(std::memory_order_acquire) && ctx5->queue == &queue5,
                "Shutdown must NOT complete or clear queue while Callback #1 is admitted");

        // Callback #2 attempts admission after closure -> must be rejected immediately.
        kestrel::platform_windows::dispatch_winmm_callback(
            ctx5.get(),
            kestrel::platform_windows::kMimData,
            pack_short_midi(0x90U, 62U, 100U),
            120U);
        require(ctx5->messages_decoded.load(std::memory_order_acquire) == 0U,
                "Rejected Callback #2 must not decode or access queue");

        // Release Callback #1 -> shutdown completes and clears queue.
        adm_barrier.release.store(true, std::memory_order_release);
        cb1.join();
        stopper.join();
        require(stop_result && midi5.is_producer_quiesced(),
                "Shutdown completes cleanly after Callback #1 exits");
        require(ctx5->queue == nullptr && midi5.callback_context_for_test() == nullptr,
                "Queue pointer detached only after all admitted callbacks exit");

        kestrel::LiveMidiEvent ev{};
        require(!queue5.try_pop(ev), "No events enqueued after enqueues_enabled=false");
    }

    // Callback during stop/reset + MIM_CLOSE delivered after close returns + late callback safety.
    {
        auto backend4 = std::make_unique<MockWinMmBackend>();
        auto* raw_backend4 = backend4.get();
        raw_backend4->dispatch_during_stop_reset = true;
        raw_backend4->delay_mim_close = true;
        kestrel::platform_windows::WinMmCallbackContext* raw_ctx4 = nullptr;
        kestrel::LiveMidiEventQueue queue4;

        {
            kestrel::platform_windows::WinMmMidiInputDevice midi4(std::move(backend4));
            require(midi4.open("0", queue4).code == kestrel::MidiDeviceErrorCode::None, "Open4");
            require(midi4.start().code == kestrel::MidiDeviceErrorCode::None, "Start4");
            midi4.set_enqueues_enabled(true);
            raw_ctx4 = midi4.callback_context_for_test().get();
            require(raw_ctx4 != nullptr, "Context4 active");

            // stop_reset_close_port() succeeds (0U) while dispatching kMimData during stop/reset
            // and NOT delivering MIM_CLOSE yet: stop_and_quiesce() must succeed without forcing MIM_CLOSE.
            require(midi4.stop_and_quiesce(),
                    "stop_and_quiesce succeeds when close succeeds and active_dispatches == 0");
            require(midi4.is_producer_quiesced(), "is_producer_quiesced is true");
            require(midi4.callback_context_for_test() == nullptr && raw_ctx4->queue == nullptr,
                    "Device detached ctx and cleared queue pointer");

            kestrel::LiveMidiEvent dropped{};
            require(!queue4.try_pop(dropped),
                    "Callback during stop/reset must not enqueue while disabled");
        }

        // Late MIM_CLOSE and late MIM_DATA arriving AFTER close and device destruction
        // must remain 100% safe because WinMmCallbackContext is retained.
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_ctx4, kestrel::platform_windows::kMimClose, 0U, 0U);
        kestrel::platform_windows::dispatch_winmm_callback(
            raw_ctx4, kestrel::platform_windows::kMimData, pack_short_midi(0x90U, 64U, 100U), 300U);
        require(raw_ctx4->device_closed_seen.load(std::memory_order_acquire),
                "Late MIM_CLOSE safely observed on retained context");
        kestrel::LiveMidiEvent dropped{};
        require(!queue4.try_pop(dropped), "Late callback must not touch queue");
    }
}

void test_winmm_qpc_and_absolute_engine_frame_timestamps() {
    TempDir dir("kse_win_qpc");
    auto session = make_test_session(dir, 512U);
    auto backend = std::make_unique<MockWinMmBackend>();
    auto* raw_backend = backend.get();
    raw_backend->qpc_freq = 10000000ULL;
    raw_backend->qpc_counter = 50000000ULL;

    kestrel::platform_windows::WinMmMidiInputDevice midi(std::move(backend));
    kestrel::LiveMidiEventQueue queue;
    midi.set_engine_frame_source(session.get());

    // Advance engine published_frame by 1024 frames before MIDI starts.
    std::vector<float> left(512U, 0.0F);
    std::vector<float> right(512U, 0.0F);
    kestrel::RenderBlockTelemetry rbt{};
    require(session->render_block(std::span<const kestrel::LiveMidiEvent>{}, left, right, rbt),
            "First 512-frame render block succeeds");
    require(session->render_block(std::span<const kestrel::LiveMidiEvent>{}, left, right, rbt),
            "Second 512-frame render block succeeds");
    require(session->published_frame() == 1024ULL, "Published engine frame must advance to 1024");

    require(midi.open("0", queue).code == kestrel::MidiDeviceErrorCode::None, "Open QPC test");
    require(midi.start().code == kestrel::MidiDeviceErrorCode::None, "Start QPC test");
    midi.set_enqueues_enabled(true);

    // Advance QPC by 0.5 seconds (5,000,000 ticks = 24,000 frames) and send callback at +500 ms.
    raw_backend->qpc_counter += 5000000ULL;
    kestrel::platform_windows::dispatch_winmm_callback(
        raw_backend->ctx.get(),
        kestrel::platform_windows::kMimData,
        pack_short_midi(0x90U, 60U, 100U),
        500U);

    // Verify large delta_qpc * 48000 does not overflow 64-bit arithmetic (10^15 * 48000 > UINT64_MAX).
    raw_backend->qpc_counter += 1000000000000000ULL;
    kestrel::platform_windows::dispatch_winmm_callback(
        raw_backend->ctx.get(),
        kestrel::platform_windows::kMimData,
        pack_short_midi(0x80U, 60U, 0U),
        600U);

    kestrel::LiveMidiEvent ev1{};
    kestrel::LiveMidiEvent ev2{};
    require(queue.try_pop(ev1) && ev1.target_frame == 1024ULL + 24000ULL,
            "Timestamp must include engine_frame_origin (1024) + QPC delta (24000)");
    require(queue.try_pop(ev2) && ev2.target_frame > ev1.target_frame,
            "Large QPC delta must not overflow 64-bit mul_div and remains monotonic");

    require(midi.stop_and_quiesce(), "Quiesce QPC test");
}

void test_wasapi_com_failure_stop_failure_and_bounded_waits() {
    TempDir dir("kse_win_wasapi_err");
    auto session = make_test_session(dir, 512U);

    // 1. Audio-thread CoInitializeEx failure must report InitializationFailed (not MmcssRegistrationFailed).
    {
        auto st = std::make_shared<MockWasapiState>();
        st->co_init_hr = -2147467259; // E_FAIL
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        kestrel::LiveMidiEventQueue queue;
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None, "Open COM fail");
        const auto start_err = dev.start();
        require(start_err.code == kestrel::AudioDeviceErrorCode::InitializationFailed,
                "COM failure must report InitializationFailed");
        require(dev.stop_and_quiesce(), "Stopped thread on COM failure must quiesce");
        dev.close();
    }

    // 2. stop_client failure must cause stop_and_quiesce() to return false and close() to preserve resources.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->stop_client_hr = -2147467259; // E_FAIL
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        kestrel::LiveMidiEventQueue queue;
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None, "Open stop fail");
        require(dev.start().code == kestrel::AudioDeviceErrorCode::None, "Start stop fail");
        require(!dev.stop_and_quiesce(), "stop_and_quiesce must return false when stop_client fails");
        require(dev.is_consumer_quiesced(), "Thread itself still quiesced");
        dev.close();
        require(!st->client_released, "close() must not release when stop_and_quiesce failed");
        st->stop_client_hr = 0;
        require(dev.stop_and_quiesce(), "Retry stop_and_quiesce succeeds once stop_client succeeds");
        dev.close();
        require(st->client_released, "close() releases after clean quiescence");
    }

    // 3. WaitFailed exits audio thread cleanly and bounded.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->fail_wait_event = true;
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        kestrel::LiveMidiEventQueue queue;
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None, "Open wait fail");
        require(dev.start().code == kestrel::AudioDeviceErrorCode::None, "Start wait fail");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (dev.telemetry_snapshot().last_error_code == kestrel::AudioDeviceErrorCode::None &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(dev.telemetry_snapshot().last_error_code == kestrel::AudioDeviceErrorCode::BufferError &&
                    dev.telemetry_snapshot().last_platform_error == -2147467259,
                "WaitFailed must record BufferError with E_FAIL");
        require(dev.stop_and_quiesce(), "WaitFailed thread quiesces");
        dev.close();
    }

    // 4. stop_client returning S_FALSE (1) must succeed stop_and_quiesce() without BufferError.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->stop_client_hr = 1; // S_FALSE
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        kestrel::LiveMidiEventQueue queue;
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None, "Open S_FALSE stop");
        require(dev.start().code == kestrel::AudioDeviceErrorCode::None, "Start S_FALSE stop");
        require(dev.stop_and_quiesce(), "stop_and_quiesce must treat S_FALSE as success");
        const auto tel = dev.telemetry_snapshot();
        require(tel.last_error_code == kestrel::AudioDeviceErrorCode::None &&
                    tel.last_platform_error == 0,
                "S_FALSE on stop_client must not record BufferError");
        dev.close();
        require(st->client_released, "close() releases after S_FALSE stop_client");
    }

    // 5. open_shared_event_client failure preserves HRESULT and backend diagnostic detail.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->open_client_hr = kestrel::platform_windows::kHresultAudclntEUnsupportedFormat;
        st->open_failure_detail =
            "WASAPI stage=IsFormatSupported(SHARED) hr=0x88890008 (support_hr=0x00000001); "
            "closest_match=[44100 Hz 2ch 32bit IEEE_FLOAT]";
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        kestrel::LiveMidiEventQueue queue;
        const auto err = dev.open(cfg, *session, queue);
        require(err.code == kestrel::AudioDeviceErrorCode::UnsupportedFormat &&
                    err.platform_code == kestrel::platform_windows::kHresultAudclntEUnsupportedFormat &&
                    err.message.find("hr=0x88890008") != std::string::npos &&
                    err.message.find("IsFormatSupported(SHARED") != std::string::npos &&
                    err.message.find("44100 Hz") != std::string::npos,
                "open() failure must preserve HRESULT and backend detail");
    }
}

void test_wasapi_format_negotiation_branches() {
    struct MockFmtOps final : kestrel::platform_windows::IWasapiFormatNegotiationOps {
        std::int32_t support_hr{0};
        bool provide_closest{false};
        std::int32_t init_hr{0};
        int freed_count{0};
        int init_count{0};
        int dummy_closest{42};

        std::int32_t is_format_supported_shared(void** out_closest_match) noexcept override {
            *out_closest_match = provide_closest ? &dummy_closest : nullptr;
            return support_hr;
        }
        void co_task_mem_free(void* const closest_match) noexcept override {
            if (closest_match != nullptr) {
                ++freed_count;
            }
        }
        std::int32_t initialize_shared_48k_event_client() noexcept override {
            ++init_count;
            return init_hr;
        }
    };

    // Exact S_OK without closest_match.
    {
        MockFmtOps ops;
        require(kestrel::platform_windows::negotiate_and_initialize_48k_shared(ops) == 0,
                "Exact S_OK format negotiation succeeds");
        require(ops.init_count == 1 && ops.freed_count == 0, "Initialize called once, nothing to free");
    }
    // S_FALSE with closest_match: must free closest_match and NOT call Initialize.
    {
        MockFmtOps ops;
        ops.support_hr = 1; // S_FALSE
        ops.provide_closest = true;
        require(kestrel::platform_windows::negotiate_and_initialize_48k_shared(ops) ==
                    kestrel::platform_windows::kHresultAudclntEUnsupportedFormat,
                "S_FALSE must be rejected as AUDCLNT_E_UNSUPPORTED_FORMAT");
        require(ops.freed_count == 1 && ops.init_count == 0,
                "S_FALSE must free closest_match and skip Initialize");
    }
    // AUDCLNT_E_UNSUPPORTED_FORMAT with closest_match.
    {
        MockFmtOps ops;
        ops.support_hr = kestrel::platform_windows::kHresultAudclntEUnsupportedFormat;
        ops.provide_closest = true;
        require(kestrel::platform_windows::negotiate_and_initialize_48k_shared(ops) ==
                    kestrel::platform_windows::kHresultAudclntEUnsupportedFormat,
                "AUDCLNT_E_UNSUPPORTED_FORMAT propagated");
        require(ops.freed_count == 1 && ops.init_count == 0,
                "Unsupported format frees closest_match and skips Initialize");
    }
    // Other failing HRESULT (E_FAIL).
    {
        MockFmtOps ops;
        ops.support_hr = -2147467259;
        require(kestrel::platform_windows::negotiate_and_initialize_48k_shared(ops) == -2147467259,
                "Failing HRESULT propagated");
        require(ops.init_count == 0, "Initialize skipped on failing IsFormatSupported");
    }
}

void test_winmm_open_start_failure_rollback_and_retry() {
    auto backend = std::make_unique<MockWinMmBackend>();
    auto* raw_backend = backend.get();
    raw_backend->start_fail = true;
    kestrel::platform_windows::WinMmMidiInputDevice midi(std::move(backend));
    kestrel::LiveMidiEventQueue queue;

    require(midi.open("0", queue).code == kestrel::MidiDeviceErrorCode::None, "Open succeeds");
    require(midi.start().code == kestrel::MidiDeviceErrorCode::StartFailed, "start_port failure fails start()");
    require(raw_backend->stopped_closed, "Failed start() must roll back WinMM handle");
    require(midi.is_producer_quiesced(), "Rolled-back WinMM device is quiesced");

    // Subsequent retry open/start must succeed cleanly.
    raw_backend->start_fail = false;
    require(midi.open("0", queue).code == kestrel::MidiDeviceErrorCode::None, "Re-open succeeds");
    require(midi.start().code == kestrel::MidiDeviceErrorCode::None, "Retry start succeeds");
    require(midi.stop_and_quiesce(), "Quiesce after retry");
}

void test_wasapi_rpc_e_changed_mode_and_early_worker_exit() {
    TempDir dir("kse_win_wasapi_r2");
    auto session = make_test_session(dir, 512U);

    // 1. Control-thread RPC_E_CHANGED_MODE must fail closed without activating endpoint/client.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->co_init_fail_control_thread = true;
        st->co_init_hr = kestrel::platform_windows::kHresultRpcEChangedMode;
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        kestrel::LiveMidiEventQueue queue;

        const auto open_err = dev.open(cfg, *session, queue);
        require(open_err.code == kestrel::AudioDeviceErrorCode::InitializationFailed &&
                    open_err.platform_code == kestrel::platform_windows::kHresultRpcEChangedMode,
                "RPC_E_CHANGED_MODE must fail open() with InitializationFailed");
        require(st->open_client_count == 0,
                "open_shared_event_client must NOT be called on RPC_E_CHANGED_MODE");
        require(st->co_uninit_count == 0,
                "co_uninitialize must NOT be called when CoInitializeEx failed");
        require(!dev.is_running() && dev.is_consumer_quiesced(),
                "Failed open() must not publish running or non-quiesced state");
    }

    // 2. Early worker exit between startup readiness and Running publication must NOT publish running.
    {
        auto st = std::make_shared<MockWasapiState>();
        st->fail_wait_event = true;
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        kestrel::LiveMidiEventQueue queue;
        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None,
                "Open for early worker exit");

        dev.set_before_running_publish_hook_for_test(
            [](void* const ud) noexcept {
                auto* d = static_cast<kestrel::platform_windows::WasapiAudioDevice*>(ud);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (!d->is_consumer_quiesced() &&
                       std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::yield();
                }
            },
            &dev);

        const auto start_err = dev.start();
        require(start_err.code != kestrel::AudioDeviceErrorCode::None,
                "start() must fail when worker already exited before Running publication");
        require(!dev.is_running(),
                "is_running() must NEVER become true after terminal worker exit");
        require(dev.is_consumer_quiesced(),
                "Consumer quiescence must be true after worker exit");
        require(dev.telemetry_snapshot().last_error_code == kestrel::AudioDeviceErrorCode::BufferError,
                "Worker error telemetry must be preserved");
        dev.close();
    }
}

void test_kestrel_win_host_cli_selection_and_diagnostics() {
    // 1. CLI parsing: help, list, valid playback, and invalid/missing/conflicting args.
    {
        const char* argv_help[] = {"kestrel_win_host", "--help"};
        const auto r = kestrel::platform_windows::parse_host_cli_args(2, argv_help);
        require(r.ok && r.options.show_help, "--help must parse");
        require(kestrel::platform_windows::format_host_cli_help("kestrel_win_host").find("--list-audio") !=
                    std::string::npos,
                "Help text must document --list-audio");
    }
    {
        const char* argv_list[] = {"kestrel_win_host", "--list-audio", "--list-midi"};
        const auto r = kestrel::platform_windows::parse_host_cli_args(3, argv_list);
        require(r.ok && r.options.list_audio && r.options.list_midi, "--list-audio/--list-midi must parse");
    }
    {
        const char* argv_missing_manifest[] = {"kestrel_win_host", "--audio-default", "--no-midi"};
        require(!kestrel::platform_windows::parse_host_cli_args(3, argv_missing_manifest).ok,
                "Missing --manifest must fail");
    }
    {
        const char* argv_missing_audio[] = {"kestrel_win_host", "--manifest", "m.json", "--no-midi"};
        require(!kestrel::platform_windows::parse_host_cli_args(4, argv_missing_audio).ok,
                "Missing explicit audio device selection must fail");
    }
    {
        const char* argv_conflict_audio[] = {
            "kestrel_win_host", "--manifest", "m.json", "--audio-default", "--audio-device", "d0", "--no-midi"};
        require(!kestrel::platform_windows::parse_host_cli_args(7, argv_conflict_audio).ok,
                "Conflicting audio flags must fail");
    }
    {
        const char* argv_conflict_midi[] = {
            "kestrel_win_host", "--manifest", "m.json", "--audio-default", "--no-midi", "--midi-port", "0"};
        require(!kestrel::platform_windows::parse_host_cli_args(7, argv_conflict_midi).ok,
                "Conflicting MIDI flags must fail");
    }
    {
        const char* argv_bad_block[] = {
            "kestrel_win_host", "--manifest", "m.json", "--audio-default", "--no-midi", "--block-size", "99999"};
        require(!kestrel::platform_windows::parse_host_cli_args(7, argv_bad_block).ok,
                "Out-of-range --block-size must fail");
    }
    {
        const char* argv_bad_flag[] = {"kestrel_win_host", "--unknown-flag"};
        require(!kestrel::platform_windows::parse_host_cli_args(2, argv_bad_flag).ok,
                "Unknown CLI flag must fail");
    }
    {
        const char* argv_valid[] = {
            "kestrel_win_host", "--manifest", "m.json", "--audio-device", "dev0",
            "--midi-port", "0", "--block-size", "256", "--allow-degraded",
            "--diag-interval-ms", "500", "--duration-sec", "10", "--csv", "diag.csv"};
        const auto r = kestrel::platform_windows::parse_host_cli_args(
            static_cast<int>(std::size(argv_valid)), argv_valid);
        require(r.ok && r.options.manifest_path == "m.json" &&
                    r.options.audio_device_id == "dev0" && r.options.midi_port_id == "0" &&
                    r.options.max_block_size == 256U && r.options.allow_degraded_scheduling &&
                    r.options.diag_interval_ms == 500U && r.options.duration_sec == 10U &&
                    r.options.csv_path == "diag.csv",
                "Valid full playback CLI args must parse");
    }

    // 2. Audio & MIDI selection validation (unique, default, missing, ambiguous).
    {
        const std::vector<kestrel::AudioDeviceInfo> devs = {
            {"id0", "Speakers", true},
            {"id1", "Headphones", false},
        };
        require(kestrel::platform_windows::select_audio_device(devs, "id1", false).ok,
                "Explicit audio ID selection succeeds");
        require(kestrel::platform_windows::select_audio_device(devs, "", true).selected.id == "id0",
                "Default audio selection succeeds");
        require(!kestrel::platform_windows::select_audio_device(devs, "missing", false).ok,
                "Missing audio ID must fail");
        const std::vector<kestrel::AudioDeviceInfo> dup_devs = {
            {"dup", "A", true},
            {"dup", "B", true},
        };
        require(!kestrel::platform_windows::select_audio_device(dup_devs, "dup", false).ok,
                "Ambiguous audio ID must fail");
        require(!kestrel::platform_windows::select_audio_device(dup_devs, "", true).ok,
                "Ambiguous default audio must fail");
    }
    {
        const std::vector<kestrel::MidiPortInfo> ports = {
            {0U, "0", "USB Keyboard"},
            {1U, "1", "Loopback"},
        };
        require(kestrel::platform_windows::select_midi_port(ports, "1").selected.port_index == 1U,
                "MIDI selection by ID succeeds");
        require(kestrel::platform_windows::select_midi_port(ports, "USB Keyboard").selected.port_index == 0U,
                "MIDI selection by unique name succeeds");
        require(!kestrel::platform_windows::select_midi_port(ports, "missing").ok,
                "Missing MIDI port must fail");
        const std::vector<kestrel::MidiPortInfo> dup_ports = {
            {0U, "0", "SameName"},
            {1U, "1", "SameName"},
        };
        require(!kestrel::platform_windows::select_midi_port(dup_ports, "SameName").ok,
                "Ambiguous MIDI port name must fail");
    }

    // 3. Real WASAPI timing telemetry & diagnostics formatting.
    {
        TempDir dir("kse_win_host_diag");
        auto session = make_test_session(dir, 512U);
        auto st = std::make_shared<MockWasapiState>();
        kestrel::platform_windows::WasapiAudioDevice dev(std::make_unique<MockWasapiBackend>(st));
        kestrel::LiveHostConfig cfg;
        kestrel::LiveMidiEventQueue queue;

        require(dev.open(cfg, *session, queue).code == kestrel::AudioDeviceErrorCode::None, "Open diag");
        require(dev.start().code == kestrel::AudioDeviceErrorCode::None, "Start diag");
        st->inject_timeouts.store(2, std::memory_order_release);
        st->push_packet({0U, 0, 0, 0});
        st->push_packet({256U, 0, 0, 0});
        st->wait_packets_done(2U);
        require(dev.stop_and_quiesce(), "Stop diag");

        const auto audio_tel = dev.telemetry_snapshot();
        const auto timing_tel = dev.timing_telemetry_snapshot();
        require(audio_tel.callback_count == 2U && timing_tel.sample_count == 2U,
                "Timing telemetry sample_count must match callback_count");
        require(timing_tel.wait_timeout_count == 2U && audio_tel.deadline_miss_count == 0U,
                "WAIT_TIMEOUT must increment wait_timeout_count without classifying as deadline miss");
        require(timing_tel.last_estimated_packet_duration_ns > 0U,
                "Last packet duration must be exposed as an estimate separate from measured callback duration");
        require(timing_tel.min_duration_ns <= timing_tel.max_duration_ns &&
                    timing_tel.total_duration_ns >= timing_tel.max_duration_ns,
                "Timing min/max/total invariants must hold");
        std::uint64_t hist_sum = 0U;
        for (const auto c : timing_tel.histogram_buckets) {
            hist_sum += c;
        }
        require(hist_sum == 2U, "Histogram bucket sum must equal sample_count");

        kestrel::MidiInputTelemetry midi_tel{};
        midi_tel.messages_decoded = 4U;
        midi_tel.messages_enqueued = 4U;
        midi_tel.winmm_moredata_count = 1U;
        const auto snap = kestrel::platform_windows::collect_host_diagnostics_snapshot(
            1250ULL, dev.negotiated_buffer_frames(), audio_tel, timing_tel, midi_tel, 0U);
        const std::string line = kestrel::platform_windows::format_diagnostics_line(snap);
        const std::string summary = kestrel::platform_windows::format_diagnostics_summary(
            snap, "dev0", "Mock Audio", "0", "Mock MIDI", "m.json",
            kestrel::platform_windows::HostExitReason::DurationElapsed);
        const std::string csv_hdr = kestrel::platform_windows::diagnostics_csv_header();
        const std::string csv_row = kestrel::platform_windows::format_diagnostics_csv_row(snap);

        require(line.find("cb=2") != std::string::npos &&
                    line.find("wait_timeout=2") != std::string::npos &&
                    line.find("est_pkt_us(last)=") != std::string::npos &&
                    line.find("midi(dec/enq/more/ovf/err)=4/4/1/0/0") != std::string::npos,
                "Formatted diagnostics line must include audio, wait_timeout, and MIDI counters");
        require(summary.find("estimated buffer span:") != std::string::npos &&
                    summary.find("not a confirmed HW DAC underrun") != std::string::npos &&
                    summary.find("not classified as deadline miss") != std::string::npos &&
                    summary.find("DurationElapsed") != std::string::npos,
                "Summary must distinguish measured values, estimates, buffer-too-large errors, and SW timeouts");
        require(csv_hdr.find("last_estimated_packet_duration_ns,over_estimated_packet_budget_count,buffer_too_large_count,wait_timeout_count") !=
                    std::string::npos &&
                    !csv_row.empty(),
                "CSV header must use corrected column names");
        dev.close();
    }

    // 4. Exit codes and separate default-endpoint-change vs active-endpoint-invalidation reporting.
    {
        require(kestrel::platform_windows::host_exit_code(
                    kestrel::platform_windows::HostExitReason::ManualCtrlC) == 0 &&
                kestrel::platform_windows::host_exit_code(
                    kestrel::platform_windows::HostExitReason::DurationElapsed) == 0,
                "Normal shutdown reasons return exit code 0");
        require(kestrel::platform_windows::host_exit_code(
                    kestrel::platform_windows::HostExitReason::EndpointInvalidated) != 0 &&
                kestrel::platform_windows::host_exit_code(
                    kestrel::platform_windows::HostExitReason::UnexpectedAudioTermination) != 0 &&
                kestrel::platform_windows::host_exit_code(
                    kestrel::platform_windows::HostExitReason::MidiRestartFailed) != 0 &&
                kestrel::platform_windows::host_exit_code(
                    kestrel::platform_windows::HostExitReason::ShutdownQuiescenceFailed) != 0,
                "Error/unexpected/cleanup-failure shutdown reasons return nonzero exit codes");

        kestrel::AudioOutputTelemetry def_only{};
        def_only.default_device_changed = true;
        def_only.device_invalidated = false;
        const auto snap_def = kestrel::platform_windows::collect_host_diagnostics_snapshot(
            100ULL, 480U, def_only, {}, {}, 0U);
        const std::string line_def = kestrel::platform_windows::format_diagnostics_line(snap_def);
        require(line_def.find("[DEFAULT_ENDPOINT_CHANGED]") != std::string::npos &&
                    line_def.find("[ACTIVE_ENDPOINT_INVALIDATED]") == std::string::npos,
                "Default endpoint change must be reported separately from active invalidation");

        kestrel::AudioOutputTelemetry inv_only{};
        inv_only.device_invalidated = true;
        inv_only.default_device_changed = false;
        const auto snap_inv = kestrel::platform_windows::collect_host_diagnostics_snapshot(
            200ULL, 480U, inv_only, {}, {}, 0U);
        const std::string sum_inv = kestrel::platform_windows::format_diagnostics_summary(
            snap_inv, "dev0", "Mock", "", "", "m.json",
            kestrel::platform_windows::HostExitReason::EndpointInvalidated);
        require(sum_inv.find("manual restart/reselection required") != std::string::npos &&
                    sum_inv.find("Default Endpoint Changed: false") != std::string::npos,
                "Endpoint invalidation must report manual restart/reselection without claiming auto-recovery");
    }
}

} // namespace

int main() {
    try {
        test_wasapi_variable_packets_errors_and_mmcss();
        test_winmm_decoding_moredata_wraparound_and_rt();
        test_winmm_callback_lifetime_and_quiescence();
        test_winmm_qpc_and_absolute_engine_frame_timestamps();
        test_wasapi_com_failure_stop_failure_and_bounded_waits();
        test_wasapi_format_negotiation_branches();
        test_winmm_open_start_failure_rollback_and_retry();
        test_wasapi_rpc_e_changed_mode_and_early_worker_exit();
        test_kestrel_win_host_cli_selection_and_diagnostics();
        std::cout << "kestrel_platform_windows_tests: PASS\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_platform_windows_tests FAIL: " << ex.what() << "\n";
        return 1;
    }
}

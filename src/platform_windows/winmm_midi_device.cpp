#include "kestrel/platform_windows/winmm_midi_device.hpp"

#include "kestrel/midi_scheduler.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <chrono>
#include <limits>
#include <mutex>
#include <thread>

namespace kestrel::platform_windows {

namespace {

[[nodiscard]] std::string wide_to_utf8_midi(const wchar_t* wstr) {
    if (wstr == nullptr || wstr[0] == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    (void)WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

/// Retains any callback context whose in-flight dispatches failed to quiesce
/// before device destruction, preventing use-after-free off the audio/MIDI paths.
void retain_unquiesced_context(std::shared_ptr<WinMmCallbackContext> ctx) noexcept {
    if (!ctx) {
        return;
    }
    try {
        static std::mutex g_retained_mtx;
        static std::vector<std::shared_ptr<WinMmCallbackContext>> g_retained;
        std::lock_guard<std::mutex> lk(g_retained_mtx);
        g_retained.push_back(std::move(ctx));
    } catch (...) {
        // Best-effort fail-closed retention.
    }
}

/// Overflow-safe 128-bit integer multiply-add-divide with round-to-nearest-half-up:
/// returns ((a * b) + (denom / 2)) / denom, saturating at UINT64_MAX on overflow.
[[nodiscard]] std::uint64_t mul_div_round_u64(
    const std::uint64_t a,
    const std::uint64_t b,
    const std::uint64_t denom) noexcept {
    if (denom == 0ULL) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    const UInt128 prod = mul_u64(a, b);
    const UInt128 rounded = add_u64(prod, denom / 2ULL);
    if (rounded.hi >= denom) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return divmod_u128_u64(rounded, denom).quotient;
}

class RealWinMmBackend final : public IWinMmBackend {
public:
    ~RealWinMmBackend() override {
        stop_reset_close_port();
    }

    std::vector<MidiPortInfo> enumerate_ports() override {
        std::vector<MidiPortInfo> out;
        const UINT count = midiInGetNumDevs();
        for (UINT i = 0U; i < count; ++i) {
            MIDIINCAPSW caps{};
            if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
                MidiPortInfo info;
                info.port_index = static_cast<std::uint32_t>(i);
                info.id = std::to_string(i);
                info.name = wide_to_utf8_midi(caps.szPname);
                out.push_back(std::move(info));
            }
        }
        return out;
    }

    std::uint32_t open_port(
        const std::uint32_t port_index,
        std::shared_ptr<WinMmCallbackContext> context) override {
        stop_reset_close_port();
        context_ = std::move(context);

        HMIDIIN h = nullptr;
        const MMRESULT res = midiInOpen(
            &h,
            static_cast<UINT>(port_index),
            reinterpret_cast<DWORD_PTR>(&RealWinMmBackend::winmm_proc),
            reinterpret_cast<DWORD_PTR>(context_.get()),
            CALLBACK_FUNCTION | MIDI_IO_STATUS);
        if (res != MMSYSERR_NOERROR) {
            context_.reset();
            return static_cast<std::uint32_t>(res);
        }
        handle_ = h;
        return 0U;
    }

    std::uint32_t start_port() override {
        if (handle_ == nullptr) {
            return MMSYSERR_INVALHANDLE;
        }
        return static_cast<std::uint32_t>(midiInStart(handle_));
    }

    void stop_reset_close_port() noexcept override {
        if (handle_ != nullptr) {
            (void)midiInStop(handle_);
            (void)midiInReset(handle_);
            (void)midiInClose(handle_);
            handle_ = nullptr;
        }
        context_.reset();
    }

    std::uint64_t query_qpc_frequency() noexcept override {
        LARGE_INTEGER freq{};
        if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) {
            return 10000000ULL;
        }
        return static_cast<std::uint64_t>(freq.QuadPart);
    }

    std::uint64_t query_qpc_counter() noexcept override {
        LARGE_INTEGER ctr{};
        if (!QueryPerformanceCounter(&ctr) || ctr.QuadPart < 0) {
            return 0ULL;
        }
        return static_cast<std::uint64_t>(ctr.QuadPart);
    }

private:
    static void CALLBACK winmm_proc(
        HMIDIIN,
        const UINT wMsg,
        const DWORD_PTR dwInstance,
        const DWORD_PTR dwParam1,
        const DWORD_PTR dwParam2) noexcept {
        auto* ctx = reinterpret_cast<WinMmCallbackContext*>(dwInstance);
        dispatch_winmm_callback(
            ctx,
            static_cast<std::uint32_t>(wMsg),
            static_cast<std::uintptr_t>(dwParam1),
            static_cast<std::uintptr_t>(dwParam2));
    }

    HMIDIIN handle_{nullptr};
    std::shared_ptr<WinMmCallbackContext> context_;
};

struct DispatchActiveGuard final {
    std::atomic<std::uint32_t>& counter;
    explicit DispatchActiveGuard(std::atomic<std::uint32_t>& c) noexcept
        : counter(c) {
        counter.fetch_add(1U, std::memory_order_acq_rel);
    }
    ~DispatchActiveGuard() noexcept {
        counter.fetch_sub(1U, std::memory_order_acq_rel);
    }
};

} // namespace

void dispatch_winmm_callback(
    WinMmCallbackContext* const ctx,
    const std::uint32_t msg,
    const std::uintptr_t dwParam1,
    const std::uintptr_t dwParam2) noexcept {
    if (ctx == nullptr) {
        return;
    }

    DispatchActiveGuard guard(ctx->active_dispatches);

    if (ctx->on_before_dispatch != nullptr) {
        ctx->on_before_dispatch(ctx->hook_user_data);
    }

    if (msg == kMimClose) {
        ctx->device_closed_seen.store(true, std::memory_order_release);
    }

    if (!ctx->dispatch_enabled.load(std::memory_order_acquire)) {
        return;
    }

    WinMmMidiInputDevice* const dev = ctx->target.load(std::memory_order_acquire);
    if (dev != nullptr) {
        dev->on_winmm_message(msg, dwParam1, dwParam2);
    }
}

WinMmMidiInputDevice::WinMmMidiInputDevice()
    : backend_(std::make_unique<RealWinMmBackend>()) {}

WinMmMidiInputDevice::WinMmMidiInputDevice(std::unique_ptr<IWinMmBackend> backend)
    : backend_(std::move(backend)) {}

WinMmMidiInputDevice::~WinMmMidiInputDevice() {
    if (!stop_and_quiesce() && ctx_) {
        ctx_->dispatch_enabled.store(false, std::memory_order_release);
        ctx_->target.store(nullptr, std::memory_order_release);
        retain_unquiesced_context(std::move(ctx_));
    }
}

std::vector<MidiPortInfo> WinMmMidiInputDevice::enumerate_ports() {
    if (!backend_) {
        return {};
    }
    return backend_->enumerate_ports();
}

MidiDeviceError WinMmMidiInputDevice::open(
    const std::string& port_id,
    LiveMidiEventQueue& event_queue) {
    if (!stop_and_quiesce()) {
        return MidiDeviceError{
            MidiDeviceErrorCode::QuiescenceFailed,
            0U,
            "Cannot reopen WinMM port while prior callbacks have not quiesced"};
    }

    if (!backend_ || port_id.empty()) {
        return MidiDeviceError{
            MidiDeviceErrorCode::InvalidConfig,
            0U,
            "Invalid WinMM backend or empty port_id"};
    }

    const std::vector<MidiPortInfo> ports = backend_->enumerate_ports();
    std::uint32_t target_index = 0U;
    bool found = false;
    for (const MidiPortInfo& p : ports) {
        if (p.id == port_id || p.name == port_id) {
            target_index = p.port_index;
            found = true;
            break;
        }
    }
    if (!found) {
        return MidiDeviceError{
            MidiDeviceErrorCode::PortNotFound,
            0U,
            "Requested WinMM MIDI input port not found"};
    }

    auto new_ctx = std::make_shared<WinMmCallbackContext>();
    new_ctx->target.store(this, std::memory_order_release);
    new_ctx->dispatch_enabled.store(true, std::memory_order_release);

    queue_ = &event_queue;
    device_closed_.store(false, std::memory_order_relaxed);
    enqueues_enabled_.store(false, std::memory_order_release);

    const std::uint32_t res = backend_->open_port(target_index, new_ctx);
    if (res != 0U) {
        new_ctx->dispatch_enabled.store(false, std::memory_order_release);
        new_ctx->target.store(nullptr, std::memory_order_release);
        queue_ = nullptr;
        return MidiDeviceError{
            MidiDeviceErrorCode::OpenFailed,
            res,
            "midiInOpen(CALLBACK_FUNCTION | MIDI_IO_STATUS) failed"};
    }

    ctx_ = std::move(new_ctx);
    is_open_ = true;
    producer_quiesced_.store(true, std::memory_order_release);
    return MidiDeviceError{};
}

MidiDeviceError WinMmMidiInputDevice::start() {
    if (!is_open_ || !backend_ || !ctx_ || queue_ == nullptr) {
        return MidiDeviceError{
            MidiDeviceErrorCode::InvalidConfig,
            0U,
            "WinMmMidiInputDevice must be opened before start()"};
    }

    qpc_freq_ = backend_->query_qpc_frequency();
    if (qpc_freq_ == 0U) {
        qpc_freq_ = 10000000ULL;
    }
    qpc_origin_ = backend_->query_qpc_counter();
    winmm_ms_origin_ = backend_->query_winmm_ms_origin();
    last_dw_timestamp_ = winmm_ms_origin_;
    monotonic_ms_ = 0U;
    engine_frame_origin_ = (session_ != nullptr) ? session_->published_frame() : 0U;
    last_port_frame_ = engine_frame_origin_;
    last_target_frame_.store(last_port_frame_, std::memory_order_relaxed);

    ctx_->dispatch_enabled.store(true, std::memory_order_release);
    producer_quiesced_.store(false, std::memory_order_release);

    const std::uint32_t res = backend_->start_port();
    if (res != 0U) {
        // Roll back deterministically: disable enqueues and close opened handle cleanly
        // so retry, close, and destruction remain safe with no stale state.
        (void)stop_and_quiesce();
        return MidiDeviceError{
            MidiDeviceErrorCode::StartFailed,
            res,
            "midiInStart() failed"};
    }

    is_running_ = true;
    return MidiDeviceError{};
}

bool WinMmMidiInputDevice::stop_and_quiesce() noexcept {
    // 1. Disable new MIDI event enqueues.
    enqueues_enabled_.store(false, std::memory_order_release);

    // 2. Prevent new callback dispatch from accessing the device.
    if (ctx_) {
        ctx_->dispatch_enabled.store(false, std::memory_order_release);
    }

    // 3-4. Stop, reset, and close the WinMM input device off the callback thread.
    if (backend_) {
        backend_->stop_reset_close_port();
    }
    is_running_ = false;
    is_open_ = false;

    // 5. Establish that all previously dispatched and in-flight callbacks completed.
    if (ctx_) {
        const auto deadline =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(quiesce_timeout_ms_);
        while (ctx_->active_dispatches.load(std::memory_order_acquire) != 0U) {
            if (std::chrono::steady_clock::now() >= deadline) {
                // Fail closed: keep callback context alive, keep production disabled,
                // and do not detach/destroy state an outstanding callback may touch.
                producer_quiesced_.store(false, std::memory_order_release);
                return false;
            }
            std::this_thread::yield();
        }

        // 6-7. Safe to detach target and release callback context storage.
        ctx_->target.store(nullptr, std::memory_order_release);
        ctx_.reset();
    }

    queue_ = nullptr;
    producer_quiesced_.store(true, std::memory_order_release);
    return true;
}

void WinMmMidiInputDevice::set_enqueues_enabled(const bool enabled) noexcept {
    enqueues_enabled_.store(enabled, std::memory_order_release);
}

void WinMmMidiInputDevice::set_engine_frame_source(const SamplerSession* const session) noexcept {
    session_ = session;
}

bool WinMmMidiInputDevice::is_open() const noexcept {
    return is_open_;
}

bool WinMmMidiInputDevice::is_running() const noexcept {
    return is_running_;
}

bool WinMmMidiInputDevice::is_producer_quiesced() const noexcept {
    if (!producer_quiesced_.load(std::memory_order_acquire)) {
        return false;
    }
    if (ctx_ && ctx_->active_dispatches.load(std::memory_order_acquire) != 0U) {
        return false;
    }
    return true;
}

MidiInputTelemetry WinMmMidiInputDevice::telemetry_snapshot() const noexcept {
    MidiInputTelemetry t;
    t.messages_decoded = messages_decoded_.load(std::memory_order_relaxed);
    t.messages_enqueued = messages_enqueued_.load(std::memory_order_relaxed);
    t.winmm_moredata_count = winmm_moredata_count_.load(std::memory_order_relaxed);
    t.spsc_overflow_count = spsc_overflow_count_.load(std::memory_order_relaxed);
    t.midi_driver_error_count = midi_driver_error_count_.load(std::memory_order_relaxed);
    t.invalid_message_count = invalid_message_count_.load(std::memory_order_relaxed);
    t.last_target_frame = last_target_frame_.load(std::memory_order_relaxed);
    t.device_closed =
        device_closed_.load(std::memory_order_acquire) ||
        (ctx_ && ctx_->device_closed_seen.load(std::memory_order_acquire));
    return t;
}

void WinMmMidiInputDevice::on_winmm_message(
    const std::uint32_t msg,
    const std::uintptr_t dwParam1,
    const std::uintptr_t dwParam2) noexcept {
    switch (msg) {
        case kMimData:
            handle_packed_midi_message(dwParam1, dwParam2, false);
            break;
        case kMimMoreData:
            handle_packed_midi_message(dwParam1, dwParam2, true);
            break;
        case kMimError:
        case kMimLongError:
            midi_driver_error_count_.fetch_add(1U, std::memory_order_relaxed);
            break;
        case kMimClose:
            device_closed_.store(true, std::memory_order_release);
            break;
        case kMimOpen:
        default:
            break;
    }
}

std::uint64_t WinMmMidiInputDevice::convert_timestamp_to_frame(
    const std::uint32_t dwTimestamp) noexcept {
    // 1. Accumulate monotonic ms across 32-bit DWORD wraparound using unsigned delta.
    const std::uint32_t delta_ms = dwTimestamp - last_dw_timestamp_;
    last_dw_timestamp_ = dwTimestamp;
    monotonic_ms_ += static_cast<std::uint64_t>(delta_ms);

    // 2. Map monotonic ms into QPC-domain relative to calibrated qpc_origin_,
    //    then compute QPC delta relative to qpc_origin_.
    const std::uint64_t delta_qpc_from_ms = mul_div_round_u64(monotonic_ms_, qpc_freq_, 1000ULL);
    const std::uint64_t qpc_event = qpc_origin_ + delta_qpc_from_ms;
    const std::uint64_t delta_qpc = qpc_event - qpc_origin_;

    // 3. Convert delta_qpc to 48 kHz frames via ((delta_qpc * 48000) + (qpc_freq / 2)) / qpc_freq.
    const std::uint64_t delta_frames = mul_div_round_u64(delta_qpc, 48000ULL, qpc_freq_);

    // 4. Add calibrated engine-frame origin (saturating on uint64_t overflow).
    const std::uint64_t abs_frame =
        (delta_frames > (std::numeric_limits<std::uint64_t>::max() - engine_frame_origin_))
            ? std::numeric_limits<std::uint64_t>::max()
            : (engine_frame_origin_ + delta_frames);

    // 5. Enforce per-port monotonicity.
    last_port_frame_ = std::max(abs_frame, last_port_frame_);
    last_target_frame_.store(last_port_frame_, std::memory_order_relaxed);
    return last_port_frame_;
}

void WinMmMidiInputDevice::handle_packed_midi_message(
    const std::uintptr_t dwParam1,
    const std::uintptr_t dwParam2,
    const bool is_moredata) noexcept {
    if (is_moredata) {
        winmm_moredata_count_.fetch_add(1U, std::memory_order_relaxed);
    }

    const std::uint32_t packed = static_cast<std::uint32_t>(dwParam1 & 0xFFFFFFFFU);
    const std::uint8_t status = static_cast<std::uint8_t>(packed & 0xFFU);
    const std::uint8_t raw_d1 = static_cast<std::uint8_t>((packed >> 8U) & 0xFFU);
    const std::uint8_t raw_d2 = static_cast<std::uint8_t>((packed >> 16U) & 0xFFU);

    if (status < 0x80U || status >= 0xF0U) {
        if (status < 0x80U) {
            invalid_message_count_.fetch_add(1U, std::memory_order_relaxed);
        }
        return;
    }

    const std::uint8_t kind = static_cast<std::uint8_t>(status & 0xF0U);
    const std::uint8_t channel = static_cast<std::uint8_t>(status & 0x0FU);

    if (raw_d1 > 0x7FU) {
        invalid_message_count_.fetch_add(1U, std::memory_order_relaxed);
        return;
    }

    if (kind == 0xC0U || kind == 0xD0U) {
        return;
    }

    if (raw_d2 > 0x7FU) {
        invalid_message_count_.fetch_add(1U, std::memory_order_relaxed);
        return;
    }

    LiveMidiEvent ev;
    bool supported = true;
    switch (kind) {
        case 0x80U:
            ev.type = LiveMidiEventType::NoteOff;
            ev.channel = channel;
            ev.data1 = raw_d1;
            ev.data2 = raw_d2;
            break;
        case 0x90U:
            ev.type = (raw_d2 == 0U)
                ? LiveMidiEventType::NoteOff
                : LiveMidiEventType::NoteOn;
            ev.channel = channel;
            ev.data1 = raw_d1;
            ev.data2 = raw_d2;
            break;
        case 0xB0U:
            if (raw_d1 == 64U) {
                ev.type = LiveMidiEventType::SustainPedal;
            } else if (raw_d1 == 120U) {
                ev.type = LiveMidiEventType::AllSoundOff;
            } else if (raw_d1 == 123U) {
                ev.type = LiveMidiEventType::AllNotesOff;
            } else {
                supported = false;
            }
            ev.channel = channel;
            ev.data1 = raw_d1;
            ev.data2 = raw_d2;
            break;
        case 0xE0U:
            ev.type = LiveMidiEventType::PitchBend;
            ev.channel = channel;
            ev.data1 = raw_d1;
            ev.data2 = raw_d2;
            break;
        default:
            supported = false;
            break;
    }

    if (!supported) {
        return;
    }

    ev.target_frame = convert_timestamp_to_frame(static_cast<std::uint32_t>(dwParam2));
    messages_decoded_.fetch_add(1U, std::memory_order_relaxed);

    if (!enqueues_enabled_.load(std::memory_order_acquire) || queue_ == nullptr) {
        return;
    }

    const SpscPushStatus push_res = queue_->push(ev);
    if (push_res == SpscPushStatus::Ok) {
        messages_enqueued_.fetch_add(1U, std::memory_order_relaxed);
    } else if (push_res == SpscPushStatus::Overflowed ||
               push_res == SpscPushStatus::GenerationExhausted) {
        spsc_overflow_count_.fetch_add(1U, std::memory_order_relaxed);
    }
}

} // namespace kestrel::platform_windows

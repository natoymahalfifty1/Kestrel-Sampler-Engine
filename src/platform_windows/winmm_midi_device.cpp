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

/// Retains any callback context whose in-flight dispatches or WinMM close
/// failed to quiesce before device destruction. Uses an intrusive link inside
/// WinMmCallbackContext so retention is 100% noexcept and allocation-free.
void retain_unquiesced_context(std::shared_ptr<WinMmCallbackContext> ctx) noexcept {
    if (!ctx) {
        return;
    }
    static std::mutex g_retained_mtx;
    static std::shared_ptr<WinMmCallbackContext> g_retained_head;
    std::lock_guard<std::mutex> lk(g_retained_mtx);
    ctx->next_retained = std::move(g_retained_head);
    g_retained_head = std::move(ctx);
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
        if (stop_reset_close_port() != 0U && context_) {
            context_->enqueues_enabled.store(false, std::memory_order_release);
            context_->admission_state.fetch_or(
                WinMmCallbackContext::kAdmissionClosedBit,
                std::memory_order_acq_rel);
            retain_unquiesced_context(std::move(context_));
        }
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
        const std::uint32_t prev_err = stop_reset_close_port();
        if (prev_err != 0U) {
            return prev_err;
        }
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

    std::uint32_t stop_reset_close_port() noexcept override {
        if (handle_ == nullptr) {
            context_.reset();
            return 0U;
        }
        const MMRESULT stop_res = midiInStop(handle_);
        const MMRESULT reset_res = midiInReset(handle_);
        const MMRESULT close_res = midiInClose(handle_);
        if (close_res == MMSYSERR_NOERROR) {
            handle_ = nullptr;
        }
        if (stop_res == MMSYSERR_NOERROR &&
            reset_res == MMSYSERR_NOERROR &&
            close_res == MMSYSERR_NOERROR) {
            context_.reset();
            return 0U;
        }
        // Fail closed: preserve context_ (and handle_ if midiInClose failed) so
        // any future or in-flight OS callback remains completely safe.
        const MMRESULT first_err =
            (stop_res != MMSYSERR_NOERROR) ? stop_res
            : ((reset_res != MMSYSERR_NOERROR) ? reset_res : close_res);
        return static_cast<std::uint32_t>(first_err);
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

class AdmittedCallbackGuard final {
public:
    explicit AdmittedCallbackGuard(WinMmCallbackContext* const ctx) noexcept
        : ctx_(try_admit(ctx)) {}

    ~AdmittedCallbackGuard() noexcept {
        if (ctx_ != nullptr) {
            ctx_->admission_state.fetch_sub(1ULL, std::memory_order_release);
        }
    }

    AdmittedCallbackGuard(const AdmittedCallbackGuard&) = delete;
    AdmittedCallbackGuard& operator=(const AdmittedCallbackGuard&) = delete;

    [[nodiscard]] bool admitted() const noexcept {
        return ctx_ != nullptr;
    }

private:
    [[nodiscard]] static WinMmCallbackContext* try_admit(WinMmCallbackContext* const ctx) noexcept {
        if (ctx == nullptr) {
            return nullptr;
        }
        std::uint64_t expected = ctx->admission_state.load(std::memory_order_acquire);
        for (;;) {
            if ((expected & WinMmCallbackContext::kAdmissionClosedBit) != 0ULL) {
                return nullptr;
            }
            const std::uint64_t count = expected & WinMmCallbackContext::kAdmittedCountMask;
            if (count >= WinMmCallbackContext::kMaxAdmittedCallbacks) {
                return nullptr;
            }
            const std::uint64_t desired = expected + 1ULL;
            if (ctx->admission_state.compare_exchange_weak(
                    expected,
                    desired,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                return ctx;
            }
        }
    }

    WinMmCallbackContext* ctx_{nullptr};
};

} // namespace

void dispatch_winmm_callback(
    WinMmCallbackContext* const ctx,
    const std::uint32_t msg,
    const std::uintptr_t dwParam1,
    const std::uintptr_t dwParam2) noexcept {
    AdmittedCallbackGuard guard(ctx);
    if (!guard.admitted()) {
        if (ctx != nullptr && msg == kMimClose) {
            ctx->device_closed_seen.store(true, std::memory_order_release);
        }
        return;
    }

    if (ctx->on_before_dispatch != nullptr) {
        ctx->on_before_dispatch(ctx->hook_user_data);
    }

    if (msg == kMimClose) {
        ctx->device_closed_seen.store(true, std::memory_order_release);
    }

    ctx->on_winmm_message(msg, dwParam1, dwParam2);
}

WinMmMidiInputDevice::WinMmMidiInputDevice()
    : backend_(std::make_unique<RealWinMmBackend>()) {}

WinMmMidiInputDevice::WinMmMidiInputDevice(std::unique_ptr<IWinMmBackend> backend)
    : backend_(std::move(backend)) {}

WinMmMidiInputDevice::~WinMmMidiInputDevice() {
    if (!stop_and_quiesce() && ctx_) {
        ctx_->enqueues_enabled.store(false, std::memory_order_release);
        ctx_->admission_state.fetch_or(
            WinMmCallbackContext::kAdmissionClosedBit,
            std::memory_order_acq_rel);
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
    new_ctx->admission_state.store(0ULL, std::memory_order_release);
    new_ctx->enqueues_enabled.store(false, std::memory_order_release);
    new_ctx->queue = &event_queue;

    queue_ = &event_queue;

    const std::uint32_t res = backend_->open_port(target_index, new_ctx);
    if (res != 0U) {
        new_ctx->admission_state.fetch_or(
            WinMmCallbackContext::kAdmissionClosedBit,
            std::memory_order_acq_rel);
        new_ctx->enqueues_enabled.store(false, std::memory_order_release);
        new_ctx->queue = nullptr;
        queue_ = nullptr;
        return MidiDeviceError{
            MidiDeviceErrorCode::OpenFailed,
            res,
            "midiInOpen(CALLBACK_FUNCTION | MIDI_IO_STATUS) failed"};
    }

    ctx_ = std::move(new_ctx);
    last_telemetry_ = MidiInputTelemetry{};
    is_open_ = true;
    producer_quiesced_.store(true, std::memory_order_release);
    return MidiDeviceError{};
}

MidiDeviceError WinMmMidiInputDevice::start() {
    if (!is_open_ || !backend_ || !ctx_ || queue_ == nullptr ||
        (ctx_->admission_state.load(std::memory_order_acquire) &
         WinMmCallbackContext::kAdmissionClosedBit) != 0ULL) {
        return MidiDeviceError{
            MidiDeviceErrorCode::InvalidConfig,
            0U,
            "WinMmMidiInputDevice must be opened with open admission before start()"};
    }

    ctx_->qpc_freq = backend_->query_qpc_frequency();
    if (ctx_->qpc_freq == 0U) {
        ctx_->qpc_freq = 10000000ULL;
    }
    ctx_->qpc_origin = backend_->query_qpc_counter();
    ctx_->winmm_ms_origin = backend_->query_winmm_ms_origin();
    ctx_->last_dw_timestamp = ctx_->winmm_ms_origin;
    ctx_->monotonic_ms = 0U;
    ctx_->engine_frame_origin = (session_ != nullptr) ? session_->published_frame() : 0U;
    ctx_->last_port_frame = ctx_->engine_frame_origin;
    ctx_->last_target_frame.store(ctx_->last_port_frame, std::memory_order_relaxed);
    ctx_->queue = queue_;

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
    // 1. Disable event enqueues and atomically close callback admission (never reopened).
    if (ctx_) {
        ctx_->enqueues_enabled.store(false, std::memory_order_release);
        std::uint64_t expected = ctx_->admission_state.load(std::memory_order_acquire);
        while ((expected & WinMmCallbackContext::kAdmissionClosedBit) == 0ULL) {
            const std::uint64_t desired = expected | WinMmCallbackContext::kAdmissionClosedBit;
            if (ctx_->admission_state.compare_exchange_weak(
                    expected,
                    desired,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                break;
            }
        }
    }

    // 2. Stop, reset, and close the WinMM input device off the callback thread.
    std::uint32_t close_res = 0U;
    if (backend_) {
        close_res = backend_->stop_reset_close_port();
    }
    is_running_ = false;
    is_open_ = false;

    // 3. Wait (bounded) until every callback admitted before closure has exited.
    if (ctx_) {
        const auto deadline =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(quiesce_timeout_ms_);
        while ((ctx_->admission_state.load(std::memory_order_acquire) &
                WinMmCallbackContext::kAdmittedCountMask) != 0ULL) {
            if (std::chrono::steady_clock::now() >= deadline) {
                producer_quiesced_.store(false, std::memory_order_release);
                return false;
            }
            std::this_thread::yield();
        }
    }

    // 4. Never report quiesced or detach queue if midiInStop/Reset/Close failed.
    if (close_res != 0U) {
        producer_quiesced_.store(false, std::memory_order_release);
        return false;
    }

    if (ctx_) {
        last_telemetry_ = ctx_->snapshot_telemetry();
        // 5. Clear queue only after close succeeded AND admitted count == 0 with
        //    admission closed; retain ctx_ permanently against late OS prologues.
        ctx_->queue = nullptr;
        retain_unquiesced_context(std::move(ctx_));
    }

    queue_ = nullptr;
    producer_quiesced_.store(true, std::memory_order_release);
    return true;
}

void WinMmMidiInputDevice::set_enqueues_enabled(const bool enabled) noexcept {
    if (ctx_) {
        ctx_->enqueues_enabled.store(enabled, std::memory_order_release);
    }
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
    if (ctx_) {
        const std::uint64_t state = ctx_->admission_state.load(std::memory_order_acquire);
        if ((state & WinMmCallbackContext::kAdmissionClosedBit) == 0ULL ||
            (state & WinMmCallbackContext::kAdmittedCountMask) != 0ULL) {
            return false;
        }
    }
    return true;
}

MidiInputTelemetry WinMmCallbackContext::snapshot_telemetry() const noexcept {
    MidiInputTelemetry t;
    t.messages_decoded = messages_decoded.load(std::memory_order_relaxed);
    t.messages_enqueued = messages_enqueued.load(std::memory_order_relaxed);
    t.winmm_moredata_count = winmm_moredata_count.load(std::memory_order_relaxed);
    t.spsc_overflow_count = spsc_overflow_count.load(std::memory_order_relaxed);
    t.midi_driver_error_count = midi_driver_error_count.load(std::memory_order_relaxed);
    t.invalid_message_count = invalid_message_count.load(std::memory_order_relaxed);
    t.last_target_frame = last_target_frame.load(std::memory_order_relaxed);
    t.device_closed = device_closed_seen.load(std::memory_order_acquire);
    return t;
}

MidiInputTelemetry WinMmMidiInputDevice::telemetry_snapshot() const noexcept {
    if (ctx_) {
        return ctx_->snapshot_telemetry();
    }
    return last_telemetry_;
}

void WinMmCallbackContext::on_winmm_message(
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
            midi_driver_error_count.fetch_add(1U, std::memory_order_relaxed);
            break;
        case kMimClose:
            device_closed_seen.store(true, std::memory_order_release);
            break;
        case kMimOpen:
        default:
            break;
    }
}

std::uint64_t WinMmCallbackContext::convert_timestamp_to_frame(
    const std::uint32_t dwTimestamp) noexcept {
    // 1. Accumulate monotonic ms across 32-bit DWORD wraparound using unsigned delta.
    const std::uint32_t delta_ms = dwTimestamp - last_dw_timestamp;
    last_dw_timestamp = dwTimestamp;
    monotonic_ms += static_cast<std::uint64_t>(delta_ms);

    // 2. Map monotonic ms into QPC-domain relative to calibrated qpc_origin,
    //    then compute QPC delta relative to qpc_origin.
    const std::uint64_t delta_qpc_from_ms = mul_div_round_u64(monotonic_ms, qpc_freq, 1000ULL);
    const std::uint64_t qpc_event = qpc_origin + delta_qpc_from_ms;
    const std::uint64_t delta_qpc = qpc_event - qpc_origin;

    // 3. Convert delta_qpc to 48 kHz frames via ((delta_qpc * 48000) + (qpc_freq / 2)) / qpc_freq.
    const std::uint64_t delta_frames = mul_div_round_u64(delta_qpc, 48000ULL, qpc_freq);

    // 4. Add calibrated engine-frame origin (saturating on uint64_t overflow).
    const std::uint64_t abs_frame =
        (delta_frames > (std::numeric_limits<std::uint64_t>::max() - engine_frame_origin))
            ? std::numeric_limits<std::uint64_t>::max()
            : (engine_frame_origin + delta_frames);

    // 5. Enforce per-port monotonicity.
    last_port_frame = std::max(abs_frame, last_port_frame);
    last_target_frame.store(last_port_frame, std::memory_order_relaxed);
    return last_port_frame;
}

void WinMmCallbackContext::handle_packed_midi_message(
    const std::uintptr_t dwParam1,
    const std::uintptr_t dwParam2,
    const bool is_moredata) noexcept {
    if (is_moredata) {
        winmm_moredata_count.fetch_add(1U, std::memory_order_relaxed);
    }

    const std::uint32_t packed = static_cast<std::uint32_t>(dwParam1 & 0xFFFFFFFFU);
    const std::uint8_t status = static_cast<std::uint8_t>(packed & 0xFFU);
    const std::uint8_t raw_d1 = static_cast<std::uint8_t>((packed >> 8U) & 0xFFU);
    const std::uint8_t raw_d2 = static_cast<std::uint8_t>((packed >> 16U) & 0xFFU);

    if (status < 0x80U || status >= 0xF0U) {
        if (status < 0x80U) {
            invalid_message_count.fetch_add(1U, std::memory_order_relaxed);
        }
        return;
    }

    const std::uint8_t kind = static_cast<std::uint8_t>(status & 0xF0U);
    const std::uint8_t channel = static_cast<std::uint8_t>(status & 0x0FU);

    if (raw_d1 > 0x7FU) {
        invalid_message_count.fetch_add(1U, std::memory_order_relaxed);
        return;
    }

    if (kind == 0xC0U || kind == 0xD0U) {
        return;
    }

    if (raw_d2 > 0x7FU) {
        invalid_message_count.fetch_add(1U, std::memory_order_relaxed);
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
    messages_decoded.fetch_add(1U, std::memory_order_relaxed);

    if (!enqueues_enabled.load(std::memory_order_acquire) || queue == nullptr) {
        return;
    }

    const SpscPushStatus push_res = queue->push(ev);
    if (push_res == SpscPushStatus::Ok) {
        messages_enqueued.fetch_add(1U, std::memory_order_relaxed);
    } else if (push_res == SpscPushStatus::Overflowed ||
               push_res == SpscPushStatus::GenerationExhausted) {
        spsc_overflow_count.fetch_add(1U, std::memory_order_relaxed);
    }
}

} // namespace kestrel::platform_windows

#include "kestrel/platform_windows/winmm_midi_device.hpp"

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
#include <cstdlib>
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
        const WinMmCallbackFn callback,
        void* const user_data) override {
        stop_reset_close_port();
        callback_ = callback;
        user_data_ = user_data;

        HMIDIIN h = nullptr;
        const MMRESULT res = midiInOpen(
            &h,
            static_cast<UINT>(port_index),
            reinterpret_cast<DWORD_PTR>(&RealWinMmBackend::winmm_proc),
            reinterpret_cast<DWORD_PTR>(this),
            CALLBACK_FUNCTION | MIDI_IO_STATUS);
        if (res != MMSYSERR_NOERROR) {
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
        auto* self = reinterpret_cast<RealWinMmBackend*>(dwInstance);
        if (self != nullptr && self->callback_ != nullptr) {
            self->callback_(
                static_cast<std::uint32_t>(wMsg),
                static_cast<std::uintptr_t>(dwParam1),
                static_cast<std::uintptr_t>(dwParam2),
                self->user_data_);
        }
    }

    HMIDIIN handle_{nullptr};
    WinMmCallbackFn callback_{nullptr};
    void* user_data_{nullptr};
};

struct InFlightCallbackGuard final {
    std::atomic<std::uint32_t>& counter;
    explicit InFlightCallbackGuard(std::atomic<std::uint32_t>& c) noexcept
        : counter(c) {
        counter.fetch_add(1U, std::memory_order_acq_rel);
    }
    ~InFlightCallbackGuard() noexcept {
        counter.fetch_sub(1U, std::memory_order_acq_rel);
    }
};

} // namespace

WinMmMidiInputDevice::WinMmMidiInputDevice()
    : backend_(std::make_unique<RealWinMmBackend>()) {}

WinMmMidiInputDevice::WinMmMidiInputDevice(std::unique_ptr<IWinMmBackend> backend)
    : backend_(std::move(backend)) {}

WinMmMidiInputDevice::~WinMmMidiInputDevice() {
    (void)stop_and_quiesce();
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
    (void)stop_and_quiesce();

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

    queue_ = &event_queue;
    device_closed_.store(false, std::memory_order_relaxed);
    enqueues_enabled_.store(false, std::memory_order_release);

    const std::uint32_t res = backend_->open_port(
        target_index, &WinMmMidiInputDevice::callback_trampoline, this);
    if (res != 0U) {
        queue_ = nullptr;
        return MidiDeviceError{
            MidiDeviceErrorCode::OpenFailed,
            res,
            "midiInOpen(CALLBACK_FUNCTION | MIDI_IO_STATUS) failed"};
    }

    is_open_ = true;
    producer_quiesced_.store(true, std::memory_order_release);
    return MidiDeviceError{};
}

MidiDeviceError WinMmMidiInputDevice::start() {
    if (!is_open_ || !backend_ || queue_ == nullptr) {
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
    last_dw_timestamp_ = 0U;
    have_first_timestamp_ = false;
    monotonic_ms_ = 0U;
    last_port_frame_ = 0U;
    producer_quiesced_.store(false, std::memory_order_release);

    const std::uint32_t res = backend_->start_port();
    if (res != 0U) {
        producer_quiesced_.store(true, std::memory_order_release);
        return MidiDeviceError{
            MidiDeviceErrorCode::StartFailed,
            res,
            "midiInStart() failed"};
    }

    is_running_ = true;
    return MidiDeviceError{};
}

bool WinMmMidiInputDevice::stop_and_quiesce() noexcept {
    enqueues_enabled_.store(false, std::memory_order_release);
    if (backend_) {
        backend_->stop_reset_close_port();
    }
    is_running_ = false;
    is_open_ = false;

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (in_flight_callbacks_.load(std::memory_order_acquire) != 0U) {
        if (std::chrono::steady_clock::now() >= deadline) {
            producer_quiesced_.store(false, std::memory_order_release);
            return false;
        }
        std::this_thread::yield();
    }

    queue_ = nullptr;
    producer_quiesced_.store(true, std::memory_order_release);
    return true;
}

void WinMmMidiInputDevice::set_enqueues_enabled(const bool enabled) noexcept {
    enqueues_enabled_.store(enabled, std::memory_order_release);
}

bool WinMmMidiInputDevice::is_open() const noexcept {
    return is_open_;
}

bool WinMmMidiInputDevice::is_running() const noexcept {
    return is_running_;
}

bool WinMmMidiInputDevice::is_producer_quiesced() const noexcept {
    return producer_quiesced_.load(std::memory_order_acquire) &&
        (in_flight_callbacks_.load(std::memory_order_acquire) == 0U);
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
    t.device_closed = device_closed_.load(std::memory_order_acquire);
    return t;
}

void WinMmMidiInputDevice::callback_trampoline(
    const std::uint32_t msg,
    const std::uintptr_t dwParam1,
    const std::uintptr_t dwParam2,
    void* const user_data) noexcept {
    auto* self = static_cast<WinMmMidiInputDevice*>(user_data);
    if (self != nullptr) {
        self->on_winmm_message(msg, dwParam1, dwParam2);
    }
}

void WinMmMidiInputDevice::on_winmm_message(
    const std::uint32_t msg,
    const std::uintptr_t dwParam1,
    const std::uintptr_t dwParam2) noexcept {
    InFlightCallbackGuard guard(in_flight_callbacks_);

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
    if (!have_first_timestamp_) {
        have_first_timestamp_ = true;
        // First delta relative to midiInStart() (0 ms).
        const std::uint32_t delta_ms = dwTimestamp - last_dw_timestamp_;
        monotonic_ms_ += static_cast<std::uint64_t>(delta_ms);
        last_dw_timestamp_ = dwTimestamp;
    } else {
        const std::uint32_t delta_ms = dwTimestamp - last_dw_timestamp_;
        monotonic_ms_ += static_cast<std::uint64_t>(delta_ms);
        last_dw_timestamp_ = dwTimestamp;
    }

    const std::uint64_t delta_qpc = (monotonic_ms_ * qpc_freq_) / 1000ULL;
    const std::uint64_t frame =
        ((delta_qpc * 48000ULL) + (qpc_freq_ / 2ULL)) / qpc_freq_;
    last_port_frame_ = std::max(frame, last_port_frame_);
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

    // 2-byte channel messages (Program Change 0xC0, Channel Pressure 0xD0) are ignored in Phase 1.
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
        case 0x80U: // NoteOff
            ev.type = LiveMidiEventType::NoteOff;
            ev.channel = channel;
            ev.data1 = raw_d1;
            ev.data2 = raw_d2;
            break;
        case 0x90U: // NoteOn (velocity 0 -> NoteOff)
            ev.type = (raw_d2 == 0U)
                ? LiveMidiEventType::NoteOff
                : LiveMidiEventType::NoteOn;
            ev.channel = channel;
            ev.data1 = raw_d1;
            ev.data2 = raw_d2;
            break;
        case 0xB0U: // Control Change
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
        case 0xE0U: // Pitch Bend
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

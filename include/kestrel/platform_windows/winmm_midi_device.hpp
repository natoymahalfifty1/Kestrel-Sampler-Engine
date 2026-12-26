#pragma once

#include "kestrel/platform_midi.hpp"
#include "kestrel/sampler_session.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kestrel::platform_windows {

/// Well-known WinMM callback message constants (matching mmsystem.h).
inline constexpr std::uint32_t kMimOpen = 0x3C1U;
inline constexpr std::uint32_t kMimClose = 0x3C2U;
inline constexpr std::uint32_t kMimData = 0x3C3U;
inline constexpr std::uint32_t kMimError = 0x3C5U;
inline constexpr std::uint32_t kMimLongError = 0x3C6U;
inline constexpr std::uint32_t kMimMoreData = 0x3CCU;

class WinMmMidiInputDevice;

/// Stable heap-allocated callback dispatch context whose lifetime is independent
/// of WinMmMidiInputDevice. Kept alive on fail-closed quiescence timeout so an
/// in-flight or paused OS callback can never trigger a use-after-free.
struct WinMmCallbackContext final {
    std::atomic<WinMmMidiInputDevice*> target{nullptr};
    std::atomic<bool> dispatch_enabled{false};
    std::atomic<std::uint32_t> active_dispatches{0U};
    std::atomic<bool> device_closed_seen{false};

    // Optional deterministic test hook invoked after active_dispatches is incremented
    // and before dispatch_enabled / target are read (nullptr in production).
    void (*on_before_dispatch)(void* user_data) noexcept{nullptr};
    void* hook_user_data{nullptr};
};

/// Shared callback entry point used by RealWinMmBackend::winmm_proc and tests.
/// Strictly allocation-free, lock-free, bounded, and noexcept.
void dispatch_winmm_callback(
    WinMmCallbackContext* ctx,
    std::uint32_t msg,
    std::uintptr_t dwParam1,
    std::uintptr_t dwParam2) noexcept;

/// Internal backend seam isolating WinMM and QPC calls so WinMmMidiInputDevice
/// can be tested deterministically with mocks as well as real WinMM hardware.
class IWinMmBackend {
public:
    virtual ~IWinMmBackend() = default;

    [[nodiscard]] virtual std::vector<MidiPortInfo> enumerate_ports() = 0;

    [[nodiscard]] virtual std::uint32_t open_port(
        std::uint32_t port_index,
        std::shared_ptr<WinMmCallbackContext> context) = 0;

    [[nodiscard]] virtual std::uint32_t start_port() = 0;
    virtual void stop_reset_close_port() noexcept = 0;

    [[nodiscard]] virtual std::uint64_t query_qpc_frequency() noexcept = 0;
    [[nodiscard]] virtual std::uint64_t query_qpc_counter() noexcept = 0;
    [[nodiscard]] virtual std::uint32_t query_winmm_ms_origin() noexcept {
        return 0U;
    }
};

/// WinMM MIDI input adapter implementing IMidiInputDevice (Phase 1: single port).
/// Note: WinMM provides ~1 ms (~48-frame) timestamp resolution plus USB/driver jitter
/// and does not provide sample-accurate timestamps.
class WinMmMidiInputDevice final : public IMidiInputDevice {
public:
    WinMmMidiInputDevice();
    explicit WinMmMidiInputDevice(std::unique_ptr<IWinMmBackend> backend);
    ~WinMmMidiInputDevice() override;

    WinMmMidiInputDevice(const WinMmMidiInputDevice&) = delete;
    WinMmMidiInputDevice& operator=(const WinMmMidiInputDevice&) = delete;
    WinMmMidiInputDevice(WinMmMidiInputDevice&&) = delete;
    WinMmMidiInputDevice& operator=(WinMmMidiInputDevice&&) = delete;

    [[nodiscard]] std::vector<MidiPortInfo> enumerate_ports() override;

    [[nodiscard]] MidiDeviceError open(
        const std::string& port_id,
        LiveMidiEventQueue& event_queue) override;

    [[nodiscard]] MidiDeviceError start() override;

    [[nodiscard]] bool stop_and_quiesce() noexcept override;

    void set_enqueues_enabled(bool enabled) noexcept override;
    void set_engine_frame_source(const SamplerSession* session) noexcept override;

    [[nodiscard]] bool is_open() const noexcept override;
    [[nodiscard]] bool is_running() const noexcept override;
    [[nodiscard]] bool is_producer_quiesced() const noexcept override;
    [[nodiscard]] MidiInputTelemetry telemetry_snapshot() const noexcept override;

    void set_quiesce_timeout_ms_for_test(const std::uint32_t timeout_ms) noexcept {
        quiesce_timeout_ms_ = timeout_ms;
    }

    [[nodiscard]] std::shared_ptr<WinMmCallbackContext> callback_context_for_test() const noexcept {
        return ctx_;
    }

    /// Direct callback entry point (invoked via dispatch_winmm_callback or tests).
    /// Strictly allocation-free, lock-free, bounded, and noexcept.
    void on_winmm_message(
        std::uint32_t msg,
        std::uintptr_t dwParam1,
        std::uintptr_t dwParam2) noexcept;

private:
    void handle_packed_midi_message(
        std::uintptr_t dwParam1,
        std::uintptr_t dwParam2,
        bool is_moredata) noexcept;

    [[nodiscard]] std::uint64_t convert_timestamp_to_frame(std::uint32_t dwTimestamp) noexcept;

    std::unique_ptr<IWinMmBackend> backend_;
    std::shared_ptr<WinMmCallbackContext> ctx_;
    LiveMidiEventQueue* queue_{nullptr};
    const SamplerSession* session_{nullptr};

    bool is_open_{false};
    bool is_running_{false};
    std::uint32_t quiesce_timeout_ms_{2000U};

    std::uint64_t qpc_freq_{10000000ULL};
    std::uint64_t qpc_origin_{0U};
    std::uint32_t winmm_ms_origin_{0U};
    std::uint32_t last_dw_timestamp_{0U};
    std::uint64_t monotonic_ms_{0U};
    std::uint64_t engine_frame_origin_{0U};
    std::uint64_t last_port_frame_{0U};

    std::atomic<bool> enqueues_enabled_{false};
    std::atomic<bool> producer_quiesced_{true};

    std::atomic<std::uint64_t> messages_decoded_{0U};
    std::atomic<std::uint64_t> messages_enqueued_{0U};
    std::atomic<std::uint64_t> winmm_moredata_count_{0U};
    std::atomic<std::uint64_t> spsc_overflow_count_{0U};
    std::atomic<std::uint64_t> midi_driver_error_count_{0U};
    std::atomic<std::uint64_t> invalid_message_count_{0U};
    std::atomic<std::uint64_t> last_target_frame_{0U};
    std::atomic<bool> device_closed_{false};
};

} // namespace kestrel::platform_windows

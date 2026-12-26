#pragma once

#include "kestrel/platform_audio.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace kestrel::platform_windows {

/// Well-known Win32 / WASAPI HRESULT constants (stored as int32_t to keep
/// windows.h out of public headers).
inline constexpr std::int32_t kHresultOk = 0;
inline constexpr std::int32_t kHresultFalse = 1;
inline constexpr std::int32_t kHresultRpcEChangedMode = static_cast<std::int32_t>(0x80010106L);
inline constexpr std::int32_t kHresultAudclntEDeviceInvalidated = static_cast<std::int32_t>(0x88890004L);
inline constexpr std::int32_t kHresultAudclntEBufferTooLarge = static_cast<std::int32_t>(0x88890006L);
inline constexpr std::int32_t kHresultAudclntEUnsupportedFormat = static_cast<std::int32_t>(0x88890008L);
inline constexpr std::int32_t kHresultAudclntEServiceNotRunning = static_cast<std::int32_t>(0x88890010L);
inline constexpr std::uint32_t kBufferFlagsSilent = 0x2U;

/// Abstract seam for WASAPI shared-mode format negotiation & initialization,
/// allowing deterministic unit testing of every IsFormatSupported() branch
/// and CoTaskMemFree() cleanup contract.
struct IWasapiFormatNegotiationOps {
    virtual ~IWasapiFormatNegotiationOps() = default;
    [[nodiscard]] virtual std::int32_t is_format_supported_shared(void** out_closest_match) noexcept = 0;
    virtual void co_task_mem_free(void* ptr) noexcept = 0;
    [[nodiscard]] virtual std::int32_t initialize_shared_48k_event_client() noexcept = 0;
};

/// Enforces KSE-007c shared-mode format policy: requires exact S_OK for the
/// 48 kHz Float32 stereo client format, frees any closest-match structure via
/// co_task_mem_free() on every path, and never calls initialize() on S_FALSE,
/// AUDCLNT_E_UNSUPPORTED_FORMAT, or any other non-S_OK result.
[[nodiscard]] std::int32_t negotiate_and_initialize_48k_shared(
    IWasapiFormatNegotiationOps& ops) noexcept;

enum class WasapiEventWaitResult : std::uint8_t {
    Signaled = 0,
    Timeout,
    StopRequested,
    Failed,
};

struct IWasapiNotificationSink {
    virtual ~IWasapiNotificationSink() = default;
    virtual void on_default_device_changed() noexcept = 0;
    virtual void on_device_state_changed() noexcept = 0;
};

/// Internal backend seam isolating Win32 COM / WASAPI / MMCSS calls so
/// WasapiAudioDevice can be tested deterministically with mocks as well as
/// executed against real Windows WASAPI hardware.
class IWasapiBackend {
public:
    virtual ~IWasapiBackend() = default;

    [[nodiscard]] virtual std::int32_t co_initialize_mta() noexcept = 0;
    virtual void co_uninitialize() noexcept = 0;

    [[nodiscard]] virtual std::vector<AudioDeviceInfo> enumerate_devices() = 0;

    [[nodiscard]] virtual std::int32_t open_shared_event_client(
        const std::string& device_id,
        IWasapiNotificationSink* notification_sink,
        std::uint32_t& out_buffer_frames) = 0;

    [[nodiscard]] virtual std::int32_t get_current_padding(std::uint32_t& out_padding) noexcept = 0;
    [[nodiscard]] virtual std::int32_t get_buffer(
        std::uint32_t num_frames,
        float*& out_interleaved_stereo) noexcept = 0;
    [[nodiscard]] virtual std::int32_t release_buffer(
        std::uint32_t num_frames,
        std::uint32_t flags) noexcept = 0;

    [[nodiscard]] virtual std::int32_t start_client() noexcept = 0;
    [[nodiscard]] virtual std::int32_t stop_client() noexcept = 0;
    virtual void release_client_and_events() noexcept = 0;

    [[nodiscard]] virtual WasapiEventWaitResult wait_audio_event(std::uint32_t timeout_ms) noexcept = 0;
    virtual void signal_stop_event() noexcept = 0;

    [[nodiscard]] virtual bool mmcss_register(
        const wchar_t* task_name,
        void*& out_handle,
        std::uint32_t& out_last_error) noexcept = 0;
    virtual void mmcss_revert(void* handle) noexcept = 0;
};

/// Event-driven Shared-Mode WASAPI audio output device (48 kHz Float32 Stereo).
class WasapiAudioDevice final : public IAudioOutputDevice, private IWasapiNotificationSink {
public:
    WasapiAudioDevice();
    explicit WasapiAudioDevice(std::unique_ptr<IWasapiBackend> backend);
    ~WasapiAudioDevice() override;

    WasapiAudioDevice(const WasapiAudioDevice&) = delete;
    WasapiAudioDevice& operator=(const WasapiAudioDevice&) = delete;
    WasapiAudioDevice(WasapiAudioDevice&&) = delete;
    WasapiAudioDevice& operator=(WasapiAudioDevice&&) = delete;

    [[nodiscard]] std::vector<AudioDeviceInfo> enumerate_devices() override;

    [[nodiscard]] AudioDeviceError open(
        const LiveHostConfig& config,
        SamplerSession& session,
        LiveMidiEventQueue& event_queue) override;

    [[nodiscard]] AudioDeviceError start() override;

    [[nodiscard]] bool stop_and_quiesce() noexcept override;

    void close() noexcept override;

    [[nodiscard]] bool is_running() const noexcept override;
    [[nodiscard]] bool is_consumer_quiesced() const noexcept override;

    void set_before_running_publish_hook_for_test(
        void (*hook)(void*) noexcept,
        void* user_data) noexcept {
        on_before_running_publish_for_test_ = hook;
        before_running_hook_ud_ = user_data;
    }
    [[nodiscard]] std::uint32_t negotiated_buffer_frames() const noexcept override;
    [[nodiscard]] AudioOutputTelemetry telemetry_snapshot() const noexcept override;

private:
    void on_default_device_changed() noexcept override;
    void on_device_state_changed() noexcept override;

    void audio_thread_main() noexcept;
    void record_platform_error(std::int32_t hr) noexcept;

    std::unique_ptr<IWasapiBackend> backend_;
    bool control_com_initialized_{false};
    bool is_open_{false};
    std::uint32_t buffer_frames_{0U};
    LiveHostConfig config_{};

    SamplerSession* session_{nullptr};
    LiveMidiEventQueue* queue_{nullptr};

    // Preallocated render scratch (allocated off-RT in open()).
    std::vector<float> planar_left_;
    std::vector<float> planar_right_;

    enum class WorkerState : std::uint8_t {
        Idle = 0,
        Starting,
        ReadyWaitActivate,
        Running,
        Exited,
    };

    std::thread audio_thread_;
    std::atomic<bool> stop_requested_{false};
    std::atomic<WorkerState> worker_state_{WorkerState::Idle};
    std::atomic<bool> activate_granted_{false};
    std::atomic<bool> activate_aborted_{false};
    std::atomic<bool> consumer_quiesced_{true};

    void (*on_before_running_publish_for_test_)(void*) noexcept{nullptr};
    void* before_running_hook_ud_{nullptr};

    // Startup synchronization from audio thread for MMCSS registration.
    std::atomic<bool> startup_ready_{false};
    std::atomic<bool> startup_succeeded_{false};
    std::atomic<std::uint8_t> mmcss_status_{static_cast<std::uint8_t>(MmcssStatus::NotAttempted)};
    std::atomic<std::uint32_t> mmcss_last_error_{0U};

    // Atomic RT telemetry (read off-RT via telemetry_snapshot()).
    std::atomic<std::uint64_t> callback_count_{0U};
    std::atomic<std::uint64_t> rendered_frames_{0U};
    std::atomic<std::uint64_t> audio_underrun_count_{0U};
    std::atomic<std::uint64_t> deadline_miss_count_{0U};
    std::atomic<std::uint64_t> device_notification_count_{0U};
    std::atomic<std::int32_t> last_platform_error_{0};
    std::atomic<std::uint8_t> last_error_code_{static_cast<std::uint8_t>(AudioDeviceErrorCode::None)};
    std::atomic<bool> device_invalidated_{false};
    std::atomic<bool> default_device_changed_{false};
};

} // namespace kestrel::platform_windows

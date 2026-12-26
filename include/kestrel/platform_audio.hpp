#pragma once

#include "kestrel/sampler_session.hpp"
#include "kestrel/spsc_ring_buffer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kestrel {

enum class MmcssStatus : std::uint8_t {
    NotAttempted = 0,
    ProAudio,
    AudioFallback,
    Degraded,
};

enum class AudioDeviceErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    InitializationFailed,
    UnsupportedFormat,
    MmcssRegistrationFailed,
    DeviceInvalidated,
    ServiceNotRunning,
    BufferError,
    ThreadStartFailed,
};

struct AudioDeviceError final {
    AudioDeviceErrorCode code{AudioDeviceErrorCode::None};
    std::int32_t platform_code{0};
    std::string message;
};

struct AudioDeviceInfo final {
    std::string id;
    std::string name;
    bool is_default{false};
};

struct LiveHostConfig final {
    std::string audio_device_id;
    std::string midi_port_id;
    std::size_t max_block_size{kDefaultRenderBlockSize};
    bool allow_degraded_scheduling{false};
};

struct AudioOutputTelemetry final {
    std::uint64_t callback_count{0U};
    std::uint64_t rendered_frames{0U};
    std::uint64_t buffer_too_large_count{0U};
    std::uint64_t deadline_miss_count{0U};
    std::uint64_t device_notification_count{0U};
    MmcssStatus mmcss_status{MmcssStatus::NotAttempted};
    std::uint32_t mmcss_last_error{0U};
    std::int32_t last_platform_error{0};
    AudioDeviceErrorCode last_error_code{AudioDeviceErrorCode::None};
    bool device_invalidated{false};
    bool default_device_changed{false};
};

/// Portable C++20 audio output device abstraction.
/// All device enumeration, open, start, stop, close, and telemetry queries
/// occur strictly off the real-time audio thread.
class IAudioOutputDevice {
public:
    virtual ~IAudioOutputDevice() = default;

    [[nodiscard]] virtual std::vector<AudioDeviceInfo> enumerate_devices() = 0;

    [[nodiscard]] virtual AudioDeviceError open(
        const LiveHostConfig& config,
        SamplerSession& session,
        LiveMidiEventQueue& event_queue) = 0;

    [[nodiscard]] virtual AudioDeviceError start() = 0;

    /// Stops audio output, joins the audio render thread, and confirms consumer quiescence.
    /// Returns true if the audio consumer is confirmed quiesced.
    [[nodiscard]] virtual bool stop_and_quiesce() noexcept = 0;

    virtual void close() noexcept = 0;

    [[nodiscard]] virtual bool is_running() const noexcept = 0;
    [[nodiscard]] virtual bool is_consumer_quiesced() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t negotiated_buffer_frames() const noexcept = 0;
    [[nodiscard]] virtual AudioOutputTelemetry telemetry_snapshot() const noexcept = 0;
};

} // namespace kestrel

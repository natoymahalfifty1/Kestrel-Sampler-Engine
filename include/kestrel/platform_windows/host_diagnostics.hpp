#pragma once

#include "kestrel/platform_audio.hpp"
#include "kestrel/platform_midi.hpp"
#include "kestrel/platform_windows/wasapi_audio_device.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kestrel::platform_windows {

struct HostCliOptions final {
    bool show_help{false};
    bool list_audio{false};
    bool list_midi{false};
    bool use_default_audio{false};
    bool no_midi{false};
    std::string audio_device_id;
    std::string midi_port_id;
    std::string manifest_path;
    std::string csv_path;
    std::size_t max_block_size{512U};
    bool allow_degraded_scheduling{false};
    std::uint32_t diag_interval_ms{1000U};
    std::uint32_t duration_sec{0U};
};

struct HostCliParseResult final {
    bool ok{false};
    HostCliOptions options;
    std::string error;
};

[[nodiscard]] HostCliParseResult parse_host_cli_args(
    int argc,
    const char* const* argv);

[[nodiscard]] std::string format_host_cli_help(const char* exe_name);

struct AudioDeviceSelectionResult final {
    bool ok{false};
    AudioDeviceInfo selected;
    std::string error;
};

[[nodiscard]] AudioDeviceSelectionResult select_audio_device(
    const std::vector<AudioDeviceInfo>& devices,
    const std::string& requested_id,
    bool use_default);

struct MidiPortSelectionResult final {
    bool ok{false};
    MidiPortInfo selected;
    std::string error;
};

[[nodiscard]] MidiPortSelectionResult select_midi_port(
    const std::vector<MidiPortInfo>& ports,
    const std::string& requested_id);

struct HostDiagnosticsSnapshot final {
    std::uint64_t elapsed_ms{0U};
    std::uint32_t negotiated_buffer_frames{0U};
    double estimated_buffer_duration_ms{0.0};
    AudioOutputTelemetry audio;
    WasapiCallbackTimingTelemetry timing;
    MidiInputTelemetry midi;
    std::uint64_t spsc_overflow_recoveries{0U};
};

[[nodiscard]] HostDiagnosticsSnapshot collect_host_diagnostics_snapshot(
    std::uint64_t elapsed_ms,
    std::uint32_t negotiated_buffer_frames,
    const AudioOutputTelemetry& audio,
    const WasapiCallbackTimingTelemetry& timing,
    const MidiInputTelemetry& midi,
    std::uint64_t spsc_overflow_recoveries = 0U) noexcept;

[[nodiscard]] const char* mmcss_status_name(MmcssStatus status) noexcept;
[[nodiscard]] const char* audio_error_code_name(AudioDeviceErrorCode code) noexcept;

enum class HostExitReason : std::uint8_t {
    ManualCtrlC = 0,
    DurationElapsed,
    EndpointInvalidated,
    UnexpectedAudioTermination,
    MidiRestartFailed,
    ShutdownQuiescenceFailed,
};

[[nodiscard]] int host_exit_code(HostExitReason reason) noexcept;
[[nodiscard]] const char* host_exit_reason_name(HostExitReason reason) noexcept;

[[nodiscard]] std::string format_diagnostics_line(const HostDiagnosticsSnapshot& snap);

[[nodiscard]] std::string format_diagnostics_summary(
    const HostDiagnosticsSnapshot& snap,
    const std::string& audio_id,
    const std::string& audio_name,
    const std::string& midi_id,
    const std::string& midi_name,
    const std::string& manifest_path,
    HostExitReason exit_reason = HostExitReason::ManualCtrlC);

[[nodiscard]] std::string diagnostics_csv_header();
[[nodiscard]] std::string format_diagnostics_csv_row(const HostDiagnosticsSnapshot& snap);

} // namespace kestrel::platform_windows

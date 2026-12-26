#include "kestrel/platform_windows/host_diagnostics.hpp"

#include <charconv>
#include <iomanip>
#include <sstream>
#include <system_error>

namespace kestrel::platform_windows {

namespace {

[[nodiscard]] bool parse_u64_arg(const char* text, std::uint64_t& out) noexcept {
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    const char* end = text;
    while (*end != '\0') {
        ++end;
    }
    const auto res = std::from_chars(text, end, out, 10);
    return res.ec == std::errc{} && res.ptr == end;
}

} // namespace

HostCliParseResult parse_host_cli_args(
    const int argc,
    const char* const* const argv) {
    HostCliParseResult result;
    if (argc < 1 || argv == nullptr) {
        result.error = "Invalid argument vector";
        return result;
    }

    HostCliOptions opts;
    bool saw_block_size = false;
    bool saw_diag_interval = false;
    bool saw_duration = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = (argv[i] != nullptr) ? argv[i] : "";
        auto require_value = [&](const char* flag) -> const char* {
            if (i + 1 >= argc || argv[i + 1] == nullptr) {
                result.error = std::string("Missing value for ") + flag;
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "--help" || arg == "-h") {
            opts.show_help = true;
        } else if (arg == "--list-audio") {
            opts.list_audio = true;
        } else if (arg == "--list-midi") {
            opts.list_midi = true;
        } else if (arg == "--audio-default") {
            opts.use_default_audio = true;
        } else if (arg == "--no-midi") {
            opts.no_midi = true;
        } else if (arg == "--allow-degraded") {
            opts.allow_degraded_scheduling = true;
        } else if (arg == "--audio-device") {
            const char* val = require_value("--audio-device");
            if (val == nullptr) {
                return result;
            }
            opts.audio_device_id = val;
        } else if (arg == "--midi-port") {
            const char* val = require_value("--midi-port");
            if (val == nullptr) {
                return result;
            }
            opts.midi_port_id = val;
        } else if (arg == "--manifest") {
            const char* val = require_value("--manifest");
            if (val == nullptr) {
                return result;
            }
            opts.manifest_path = val;
        } else if (arg == "--csv") {
            const char* val = require_value("--csv");
            if (val == nullptr) {
                return result;
            }
            opts.csv_path = val;
        } else if (arg == "--block-size") {
            const char* val = require_value("--block-size");
            if (val == nullptr) {
                return result;
            }
            std::uint64_t parsed = 0U;
            if (!parse_u64_arg(val, parsed) || parsed == 0U || parsed > kMaxRenderBlockSize) {
                result.error = "Invalid --block-size (expected 1..4096)";
                return result;
            }
            opts.max_block_size = static_cast<std::size_t>(parsed);
            saw_block_size = true;
        } else if (arg == "--diag-interval-ms") {
            const char* val = require_value("--diag-interval-ms");
            if (val == nullptr) {
                return result;
            }
            std::uint64_t parsed = 0U;
            if (!parse_u64_arg(val, parsed) || parsed < 50U || parsed > 60000U) {
                result.error = "Invalid --diag-interval-ms (expected 50..60000)";
                return result;
            }
            opts.diag_interval_ms = static_cast<std::uint32_t>(parsed);
            saw_diag_interval = true;
        } else if (arg == "--duration-sec") {
            const char* val = require_value("--duration-sec");
            if (val == nullptr) {
                return result;
            }
            std::uint64_t parsed = 0U;
            if (!parse_u64_arg(val, parsed) || parsed > 86400U) {
                result.error = "Invalid --duration-sec (expected 0..86400)";
                return result;
            }
            opts.duration_sec = static_cast<std::uint32_t>(parsed);
            saw_duration = true;
        } else {
            result.error = "Unknown argument: " + arg;
            return result;
        }
    }

    (void)saw_block_size;
    (void)saw_diag_interval;
    (void)saw_duration;

    if (opts.show_help || opts.list_audio || opts.list_midi) {
        result.ok = true;
        result.options = std::move(opts);
        return result;
    }

    if (opts.manifest_path.empty()) {
        result.error = "Playback requires --manifest <path>";
        return result;
    }
    if (opts.use_default_audio && !opts.audio_device_id.empty()) {
        result.error = "Specify either --audio-device <id> or --audio-default, not both";
        return result;
    }
    if (!opts.use_default_audio && opts.audio_device_id.empty()) {
        result.error = "Playback requires explicit --audio-device <id> or --audio-default";
        return result;
    }
    if (opts.no_midi && !opts.midi_port_id.empty()) {
        result.error = "Specify either --midi-port <id> or --no-midi, not both";
        return result;
    }
    if (!opts.no_midi && opts.midi_port_id.empty()) {
        result.error = "Playback requires explicit --midi-port <id> or --no-midi";
        return result;
    }

    result.ok = true;
    result.options = std::move(opts);
    return result;
}

std::string format_host_cli_help(const char* const exe_name) {
    const std::string name = (exe_name != nullptr && exe_name[0] != '\0')
        ? exe_name
        : "kestrel_win_host";
    std::ostringstream oss;
    oss << "Usage:\n"
        << "  " << name << " --help\n"
        << "  " << name << " --list-audio [--list-midi]\n"
        << "  " << name << " --manifest <path> (--audio-device <id> | --audio-default)\n"
        << "      (--midi-port <id> | --no-midi) [options]\n\n"
        << "Options:\n"
        << "  --help                   Show this help text\n"
        << "  --list-audio             Enumerate WASAPI audio output endpoints\n"
        << "  --list-midi              Enumerate WinMM MIDI input ports\n"
        << "  --manifest <path>        Path to Kestrel instrument manifest JSON\n"
        << "  --audio-device <id>      Explicit WASAPI endpoint ID\n"
        << "  --audio-default          Use the system default WASAPI endpoint\n"
        << "  --midi-port <id>         Explicit WinMM MIDI input port ID or unique name\n"
        << "  --no-midi                Start audio output without MIDI input\n"
        << "  --block-size <frames>    Max render block size 1..4096 (default: 512)\n"
        << "  --allow-degraded         Allow degraded scheduling if MMCSS fails\n"
        << "  --diag-interval-ms <ms>  Diagnostics print interval 50..60000 (default: 1000)\n"
        << "  --duration-sec <sec>     Auto-stop after N seconds, 0=manual (default: 0)\n"
        << "  --csv <path>             Write periodic off-RT diagnostics to CSV\n";
    return oss.str();
}

AudioDeviceSelectionResult select_audio_device(
    const std::vector<AudioDeviceInfo>& devices,
    const std::string& requested_id,
    const bool use_default) {
    AudioDeviceSelectionResult res;
    if (devices.empty()) {
        res.error = "No WASAPI audio output endpoints available";
        return res;
    }

    std::vector<AudioDeviceInfo> matches;
    if (use_default) {
        for (const auto& d : devices) {
            if (d.is_default) {
                matches.push_back(d);
            }
        }
        if (matches.empty()) {
            res.error = "No default WASAPI audio output endpoint found";
            return res;
        }
        if (matches.size() > 1U) {
            res.error = "Ambiguous default WASAPI audio output endpoints";
            return res;
        }
        res.ok = true;
        res.selected = matches.front();
        return res;
    }

    if (requested_id.empty()) {
        res.error = "Empty audio device ID";
        return res;
    }
    for (const auto& d : devices) {
        if (d.id == requested_id) {
            matches.push_back(d);
        }
    }
    if (matches.empty()) {
        res.error = "Requested audio device ID not found: " + requested_id;
        return res;
    }
    if (matches.size() > 1U) {
        res.error = "Ambiguous audio device ID: " + requested_id;
        return res;
    }
    res.ok = true;
    res.selected = matches.front();
    return res;
}

MidiPortSelectionResult select_midi_port(
    const std::vector<MidiPortInfo>& ports,
    const std::string& requested_id) {
    MidiPortSelectionResult res;
    if (ports.empty()) {
        res.error = "No WinMM MIDI input ports available";
        return res;
    }
    if (requested_id.empty()) {
        res.error = "Empty MIDI port ID";
        return res;
    }

    std::vector<MidiPortInfo> id_matches;
    for (const auto& p : ports) {
        if (p.id == requested_id) {
            id_matches.push_back(p);
        }
    }
    if (id_matches.size() == 1U) {
        res.ok = true;
        res.selected = id_matches.front();
        return res;
    }
    if (id_matches.size() > 1U) {
        res.error = "Ambiguous MIDI port ID: " + requested_id;
        return res;
    }

    std::vector<MidiPortInfo> name_matches;
    for (const auto& p : ports) {
        if (p.name == requested_id) {
            name_matches.push_back(p);
        }
    }
    if (name_matches.size() == 1U) {
        res.ok = true;
        res.selected = name_matches.front();
        return res;
    }
    if (name_matches.size() > 1U) {
        res.error = "Ambiguous MIDI port name: " + requested_id;
        return res;
    }

    res.error = "Requested MIDI port not found: " + requested_id;
    return res;
}

HostDiagnosticsSnapshot collect_host_diagnostics_snapshot(
    const std::uint64_t elapsed_ms,
    const std::uint32_t negotiated_buffer_frames,
    const AudioOutputTelemetry& audio,
    const WasapiCallbackTimingTelemetry& timing,
    const MidiInputTelemetry& midi,
    const std::uint64_t spsc_overflow_recoveries) noexcept {
    HostDiagnosticsSnapshot snap;
    snap.elapsed_ms = elapsed_ms;
    snap.negotiated_buffer_frames = negotiated_buffer_frames;
    snap.estimated_buffer_duration_ms =
        (static_cast<double>(negotiated_buffer_frames) * 1000.0) / 48000.0;
    snap.audio = audio;
    snap.timing = timing;
    snap.midi = midi;
    snap.spsc_overflow_recoveries = spsc_overflow_recoveries;
    return snap;
}

const char* mmcss_status_name(const MmcssStatus status) noexcept {
    switch (status) {
        case MmcssStatus::NotAttempted: return "NotAttempted";
        case MmcssStatus::ProAudio: return "ProAudio";
        case MmcssStatus::AudioFallback: return "AudioFallback";
        case MmcssStatus::Degraded: return "Degraded";
        default: return "Unknown";
    }
}

const char* audio_error_code_name(const AudioDeviceErrorCode code) noexcept {
    switch (code) {
        case AudioDeviceErrorCode::None: return "None";
        case AudioDeviceErrorCode::InvalidConfig: return "InvalidConfig";
        case AudioDeviceErrorCode::InitializationFailed: return "InitializationFailed";
        case AudioDeviceErrorCode::UnsupportedFormat: return "UnsupportedFormat";
        case AudioDeviceErrorCode::MmcssRegistrationFailed: return "MmcssRegistrationFailed";
        case AudioDeviceErrorCode::DeviceInvalidated: return "DeviceInvalidated";
        case AudioDeviceErrorCode::ServiceNotRunning: return "ServiceNotRunning";
        case AudioDeviceErrorCode::BufferError: return "BufferError";
        case AudioDeviceErrorCode::ThreadStartFailed: return "ThreadStartFailed";
        default: return "Unknown";
    }
}

int host_exit_code(const HostExitReason reason) noexcept {
    switch (reason) {
        case HostExitReason::ManualCtrlC:
        case HostExitReason::DurationElapsed:
            return 0;
        case HostExitReason::ShutdownQuiescenceFailed:
            return 7;
        case HostExitReason::EndpointInvalidated:
            return 8;
        case HostExitReason::UnexpectedAudioTermination:
            return 9;
        case HostExitReason::MidiRestartFailed:
            return 10;
        default:
            return 1;
    }
}

const char* host_exit_reason_name(const HostExitReason reason) noexcept {
    switch (reason) {
        case HostExitReason::ManualCtrlC: return "ManualCtrlC";
        case HostExitReason::DurationElapsed: return "DurationElapsed";
        case HostExitReason::EndpointInvalidated: return "EndpointInvalidated (manual restart/reselection required)";
        case HostExitReason::UnexpectedAudioTermination: return "UnexpectedAudioTermination";
        case HostExitReason::MidiRestartFailed: return "MidiRestartFailed";
        case HostExitReason::ShutdownQuiescenceFailed: return "ShutdownQuiescenceFailed";
        default: return "Unknown";
    }
}

std::string format_diagnostics_line(const HostDiagnosticsSnapshot& snap) {
    const double avg_us = (snap.timing.sample_count > 0U)
        ? (static_cast<double>(snap.timing.total_duration_ns) /
           (static_cast<double>(snap.timing.sample_count) * 1000.0))
        : 0.0;
    const double max_us = static_cast<double>(snap.timing.max_duration_ns) / 1000.0;
    const double last_us = static_cast<double>(snap.timing.last_duration_ns) / 1000.0;

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1)
        << "[t=" << snap.elapsed_ms << "ms]"
        << " cb=" << snap.audio.callback_count
        << " frames=" << snap.audio.rendered_frames
        << " cb_us(last/avg/max)=" << last_us << "/" << avg_us << "/" << max_us
        << " est_pkt_us(last)=" << (static_cast<double>(snap.timing.last_estimated_packet_duration_ns) / 1000.0)
        << " over_est_pkt_budget=" << snap.timing.over_estimated_packet_budget_count
        << " buffer_too_large=" << snap.audio.buffer_too_large_count
        << " wait_timeout=" << snap.timing.wait_timeout_count
        << " mmcss=" << mmcss_status_name(snap.audio.mmcss_status)
        << " midi(dec/enq/more/ovf/err)="
        << snap.midi.messages_decoded << "/"
        << snap.midi.messages_enqueued << "/"
        << snap.midi.winmm_moredata_count << "/"
        << snap.midi.spsc_overflow_count << "/"
        << snap.midi.midi_driver_error_count;
    if (snap.audio.device_invalidated) {
        oss << " [ACTIVE_ENDPOINT_INVALIDATED]";
    }
    if (snap.audio.default_device_changed) {
        oss << " [DEFAULT_ENDPOINT_CHANGED]";
    }
    return oss.str();
}

std::string format_diagnostics_summary(
    const HostDiagnosticsSnapshot& snap,
    const std::string& audio_id,
    const std::string& audio_name,
    const std::string& midi_id,
    const std::string& midi_name,
    const std::string& manifest_path,
    const HostExitReason exit_reason) {
    const double min_us = static_cast<double>(snap.timing.min_duration_ns) / 1000.0;
    const double avg_us = (snap.timing.sample_count > 0U)
        ? (static_cast<double>(snap.timing.total_duration_ns) /
           (static_cast<double>(snap.timing.sample_count) * 1000.0))
        : 0.0;
    const double max_us = static_cast<double>(snap.timing.max_duration_ns) / 1000.0;
    const double last_us = static_cast<double>(snap.timing.last_duration_ns) / 1000.0;

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2)
        << "=== Kestrel Windows Host Diagnostics Summary ===\n"
        << "Exit Reason:              " << host_exit_reason_name(exit_reason)
        << " (exit_code=" << host_exit_code(exit_reason) << ")\n"
        << "Manifest:                 " << manifest_path << "\n"
        << "Audio Endpoint:           " << audio_name << " (id=" << audio_id << ")\n"
        << "MIDI Input Port:          "
        << (midi_id.empty() ? "<disabled>" : (midi_name + " (id=" + midi_id + ")")) << "\n"
        << "Elapsed Time (measured):  " << snap.elapsed_ms << " ms\n"
        << "Negotiated Buffer:        " << snap.negotiated_buffer_frames
        << " frames @ 48000 Hz (estimated buffer span: " << snap.estimated_buffer_duration_ms << " ms)\n"
        << "MMCSS Status:             " << mmcss_status_name(snap.audio.mmcss_status)
        << " (last_win32_err=" << snap.audio.mmcss_last_error << ")\n"
        << "WASAPI Callbacks:         " << snap.audio.callback_count
        << " (rendered_frames=" << snap.audio.rendered_frames << ")\n"
        << "Callback Duration (us):   min=" << min_us
        << " avg=" << avg_us << " max=" << max_us << " last=" << last_us << "\n"
        << "Last Est. Packet (us):    "
        << (static_cast<double>(snap.timing.last_estimated_packet_duration_ns) / 1000.0)
        << " (available frames / 48 kHz; estimate only)\n"
        << "Latency Histogram (us):   <250=" << snap.timing.histogram_buckets[0]
        << " 250-500=" << snap.timing.histogram_buckets[1]
        << " 500-1000=" << snap.timing.histogram_buckets[2]
        << " 1000-2000=" << snap.timing.histogram_buckets[3]
        << " 2000-5000=" << snap.timing.histogram_buckets[4]
        << " >=5000=" << snap.timing.histogram_buckets[5] << "\n"
        << "Over Est. Packet Budget:  " << snap.timing.over_estimated_packet_budget_count
        << " (estimated: measured callback duration > packet audio duration)\n"
        << "Buffer-Too-Large Errors:  " << snap.audio.buffer_too_large_count
        << " (AUDCLNT_E_BUFFER_TOO_LARGE; GetBuffer space error, not a confirmed HW DAC underrun)\n"
        << "Wait Timeouts (SW):       " << snap.timing.wait_timeout_count
        << " (WAIT_TIMEOUT on audio event wait; not classified as deadline miss)\n"
        << "Active Endpoint Invalid:  " << (snap.audio.device_invalidated ? "true (manual restart/reselection required)" : "false") << "\n"
        << "Default Endpoint Changed: " << (snap.audio.default_device_changed ? "true (notification only; active stream unchanged)" : "false")
        << " (total_notifications=" << snap.audio.device_notification_count << ")\n"
        << "Audio Error:              " << audio_error_code_name(snap.audio.last_error_code)
        << " (hresult=0x" << std::hex << static_cast<std::uint32_t>(snap.audio.last_platform_error)
        << std::dec << ")\n"
        << "MIDI Messages:            decoded=" << snap.midi.messages_decoded
        << " enqueued=" << snap.midi.messages_enqueued
        << " moredata=" << snap.midi.winmm_moredata_count
        << " invalid=" << snap.midi.invalid_message_count << "\n"
        << "MIDI Errors / Overflows:  driver_err=" << snap.midi.midi_driver_error_count
        << " spsc_overflow=" << snap.midi.spsc_overflow_count
        << " overflow_recoveries=" << snap.spsc_overflow_recoveries
        << " device_closed=" << (snap.midi.device_closed ? "true" : "false") << "\n";
    return oss.str();
}

std::string diagnostics_csv_header() {
    return "elapsed_ms,negotiated_buffer_frames,estimated_buffer_duration_ms,"
           "callback_count,rendered_frames,last_cb_ns,min_cb_ns,max_cb_ns,total_cb_ns,last_estimated_packet_duration_ns,"
           "over_estimated_packet_budget_count,buffer_too_large_count,wait_timeout_count,"
           "deadline_miss_count,device_notification_count,device_invalidated,default_device_changed,"
           "mmcss_status,mmcss_last_error,last_error_code,last_platform_error,"
           "midi_decoded,midi_enqueued,winmm_moredata,spsc_overflow,midi_driver_error,"
           "invalid_midi,spsc_overflow_recoveries";
}

std::string format_diagnostics_csv_row(const HostDiagnosticsSnapshot& snap) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3)
        << snap.elapsed_ms << ","
        << snap.negotiated_buffer_frames << ","
        << snap.estimated_buffer_duration_ms << ","
        << snap.audio.callback_count << ","
        << snap.audio.rendered_frames << ","
        << snap.timing.last_duration_ns << ","
        << snap.timing.min_duration_ns << ","
        << snap.timing.max_duration_ns << ","
        << snap.timing.total_duration_ns << ","
        << snap.timing.last_estimated_packet_duration_ns << ","
        << snap.timing.over_estimated_packet_budget_count << ","
        << snap.audio.buffer_too_large_count << ","
        << snap.timing.wait_timeout_count << ","
        << snap.audio.deadline_miss_count << ","
        << snap.audio.device_notification_count << ","
        << (snap.audio.device_invalidated ? 1 : 0) << ","
        << (snap.audio.default_device_changed ? 1 : 0) << ","
        << mmcss_status_name(snap.audio.mmcss_status) << ","
        << snap.audio.mmcss_last_error << ","
        << audio_error_code_name(snap.audio.last_error_code) << ","
        << snap.audio.last_platform_error << ","
        << snap.midi.messages_decoded << ","
        << snap.midi.messages_enqueued << ","
        << snap.midi.winmm_moredata_count << ","
        << snap.midi.spsc_overflow_count << ","
        << snap.midi.midi_driver_error_count << ","
        << snap.midi.invalid_message_count << ","
        << snap.spsc_overflow_recoveries;
    return oss.str();
}

} // namespace kestrel::platform_windows

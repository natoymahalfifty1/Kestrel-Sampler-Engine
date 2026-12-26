#include "kestrel/instrument_manifest.hpp"
#include "kestrel/live_session_controller.hpp"
#include "kestrel/platform_windows/host_diagnostics.hpp"
#include "kestrel/platform_windows/wasapi_audio_device.hpp"
#include "kestrel/platform_windows/winmm_midi_device.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sampler_session.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace {

std::atomic<bool> g_stop_requested{false};

BOOL WINAPI console_ctrl_handler(const DWORD ctrl_type) noexcept {
    switch (ctrl_type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            g_stop_requested.store(true, std::memory_order_release);
            return TRUE;
        default:
            return FALSE;
    }
}

void print_audio_devices(kestrel::platform_windows::WasapiAudioDevice& audio) {
    const auto devices = audio.enumerate_devices();
    std::cout << "WASAPI Audio Output Endpoints (" << devices.size() << "):\n";
    if (devices.empty()) {
        std::cout << "  (none found)\n";
        return;
    }
    for (const auto& d : devices) {
        std::cout << "  id=\"" << d.id << "\" name=\"" << d.name << "\""
                  << (d.is_default ? " [DEFAULT]" : "") << "\n";
    }
}

void print_midi_ports(kestrel::platform_windows::WinMmMidiInputDevice& midi) {
    const auto ports = midi.enumerate_ports();
    std::cout << "WinMM MIDI Input Ports (" << ports.size() << "):\n";
    if (ports.empty()) {
        std::cout << "  (none found)\n";
        return;
    }
    for (const auto& p : ports) {
        std::cout << "  id=\"" << p.id << "\" index=" << p.port_index
                  << " name=\"" << p.name << "\"\n";
    }
}

} // namespace

int main(const int argc, char** argv) {
    const auto parsed = kestrel::platform_windows::parse_host_cli_args(argc, argv);
    if (!parsed.ok) {
        std::cerr << "Error: " << parsed.error << "\n\n"
                  << kestrel::platform_windows::format_host_cli_help(argc > 0 ? argv[0] : nullptr);
        return 2;
    }

    const auto& opts = parsed.options;
    if (opts.show_help) {
        std::cout << kestrel::platform_windows::format_host_cli_help(argc > 0 ? argv[0] : nullptr);
        return 0;
    }

    kestrel::platform_windows::WasapiAudioDevice audio;
    kestrel::platform_windows::WinMmMidiInputDevice midi;

    if (opts.list_audio || opts.list_midi) {
        if (opts.list_audio) {
            print_audio_devices(audio);
        }
        if (opts.list_midi) {
            print_midi_ports(midi);
        }
        return 0;
    }

    // 1. Validate explicit audio & MIDI selections before loading samples.
    const auto audio_sel = kestrel::platform_windows::select_audio_device(
        audio.enumerate_devices(), opts.audio_device_id, opts.use_default_audio);
    if (!audio_sel.ok) {
        std::cerr << "Audio endpoint selection error: " << audio_sel.error << "\n";
        return 3;
    }

    kestrel::MidiPortInfo selected_midi{};
    if (!opts.no_midi) {
        const auto midi_sel = kestrel::platform_windows::select_midi_port(
            midi.enumerate_ports(), opts.midi_port_id);
        if (!midi_sel.ok) {
            std::cerr << "MIDI port selection error: " << midi_sel.error << "\n";
            return 3;
        }
        selected_midi = midi_sel.selected;
    }

    // 2. Load manifest and sample bank using existing Kestrel core pipeline.
    const std::filesystem::path manifest_path(opts.manifest_path);
    const auto manifest_res = kestrel::load_instrument_manifest_file(manifest_path);
    if (!manifest_res.ok()) {
        std::cerr << "Manifest load failed (" << opts.manifest_path << "): "
                  << manifest_res.error.message << "\n";
        return 4;
    }

    auto bank_res = kestrel::load_sample_bank(
        *manifest_res.manifest, manifest_path.parent_path());
    if (!bank_res.ok()) {
        std::cerr << "Sample bank load failed: " << bank_res.error.message << "\n";
        return 4;
    }

    auto bank = std::make_shared<kestrel::SampleBank>(std::move(*bank_res.bank));
    kestrel::SamplerSessionConfig session_cfg;
    session_cfg.max_block_size = opts.max_block_size;
    auto session_res = kestrel::SamplerSession::create(
        *manifest_res.manifest, bank, session_cfg);
    if (!session_res.ok()) {
        std::cerr << "SamplerSession::create failed: " << session_res.error.message << "\n";
        return 4;
    }

    // 3. Open optional off-RT CSV log before starting RT playback.
    std::ofstream csv_file;
    if (!opts.csv_path.empty()) {
        csv_file.open(opts.csv_path, std::ios::out | std::ios::trunc);
        if (!csv_file.good()) {
            std::cerr << "Failed to open diagnostics CSV file: " << opts.csv_path << "\n";
            return 5;
        }
        csv_file << kestrel::platform_windows::diagnostics_csv_header() << "\n";
        csv_file.flush();
    }

    kestrel::LiveMidiEventQueue queue;
    kestrel::LiveSessionController controller(audio, midi, *session_res.session, queue);

    kestrel::LiveHostConfig host_cfg;
    host_cfg.audio_device_id = audio_sel.selected.id;
    host_cfg.midi_port_id = opts.no_midi ? std::string{} : selected_midi.id;
    host_cfg.max_block_size = opts.max_block_size;
    host_cfg.allow_degraded_scheduling = opts.allow_degraded_scheduling;

    g_stop_requested.store(false, std::memory_order_release);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    const auto start_err = controller.start(host_cfg);
    if (!start_err.ok()) {
        std::cerr << "Live session startup failed: " << start_err.message;
        if (start_err.platform_code != 0) {
            std::cerr << " [platform_code=0x" << std::hex << std::uppercase
                      << static_cast<std::uint32_t>(start_err.platform_code)
                      << std::dec << "]";
        }
        std::cerr << "\n";
        SetConsoleCtrlHandler(console_ctrl_handler, FALSE);
        return 6;
    }

    const auto start_tel = audio.telemetry_snapshot();
    std::cout << "Live host started.\n"
              << "  Manifest: " << opts.manifest_path << "\n"
              << "  Audio:    " << audio_sel.selected.name
              << " (id=" << audio_sel.selected.id
              << ", negotiated_buffer_frames=" << audio.negotiated_buffer_frames()
              << ", mmcss=" << kestrel::platform_windows::mmcss_status_name(start_tel.mmcss_status)
              << ", mmcss_err=" << start_tel.mmcss_last_error << ")\n"
              << "  MIDI:     "
              << (opts.no_midi ? "<disabled>" : (selected_midi.name + " (id=" + selected_midi.id + ")"))
              << "\n"
              << (opts.duration_sec > 0U
                      ? ("Running for " + std::to_string(opts.duration_sec) + " s (Ctrl+C to stop early)...\n")
                      : "Press Ctrl+C to stop...\n");

    const auto session_start = std::chrono::steady_clock::now();
    auto next_report = session_start + std::chrono::milliseconds(opts.diag_interval_ms);
    std::uint64_t overflow_recoveries = 0U;
    bool reported_default_change = false;
    auto exit_reason = kestrel::platform_windows::HostExitReason::ManualCtrlC;

    while (true) {
        if (g_stop_requested.load(std::memory_order_acquire)) {
            exit_reason = kestrel::platform_windows::HostExitReason::ManualCtrlC;
            break;
        }

        const auto now = std::chrono::steady_clock::now();
        const auto elapsed_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - session_start).count());

        if (opts.duration_sec > 0U &&
            elapsed_ms >= static_cast<std::uint64_t>(opts.duration_sec) * 1000ULL) {
            exit_reason = kestrel::platform_windows::HostExitReason::DurationElapsed;
            break;
        }

        const auto audio_tel = audio.telemetry_snapshot();
        if (audio_tel.default_device_changed && !reported_default_change) {
            reported_default_change = true;
            std::cout << "[control] Default Windows audio endpoint changed "
                         "(active endpoint stream remains unchanged).\n";
        }
        if (audio_tel.device_invalidated) {
            exit_reason = kestrel::platform_windows::HostExitReason::EndpointInvalidated;
            std::cerr << "Active audio endpoint invalidated (error="
                      << kestrel::platform_windows::audio_error_code_name(audio_tel.last_error_code)
                      << ", hresult=0x" << std::hex
                      << static_cast<std::uint32_t>(audio_tel.last_platform_error)
                      << std::dec << "); manual restart/reselection required.\n";
            break;
        }
        if (!audio.is_running()) {
            exit_reason = kestrel::platform_windows::HostExitReason::UnexpectedAudioTermination;
            std::cerr << "Audio worker terminated unexpectedly (error="
                      << kestrel::platform_windows::audio_error_code_name(audio_tel.last_error_code)
                      << ", hresult=0x" << std::hex
                      << static_cast<std::uint32_t>(audio_tel.last_platform_error)
                      << std::dec << "); shutting down.\n";
            break;
        }

        if (!opts.no_midi && queue.is_source_disabled()) {
            const auto restart_err = controller.restart_midi_source(host_cfg);
            if (restart_err.ok()) {
                ++overflow_recoveries;
                std::cout << "[control] Recovered MIDI source after SPSC generation exhaustion.\n";
            } else {
                exit_reason = kestrel::platform_windows::HostExitReason::MidiRestartFailed;
                std::cerr << "[control] MIDI source restart failed: " << restart_err.message << "\n";
                break;
            }
        }

        if (now >= next_report) {
            const auto snap = kestrel::platform_windows::collect_host_diagnostics_snapshot(
                elapsed_ms,
                audio.negotiated_buffer_frames(),
                audio_tel,
                audio.timing_telemetry_snapshot(),
                midi.telemetry_snapshot(),
                overflow_recoveries);
            std::cout << kestrel::platform_windows::format_diagnostics_line(snap) << "\n";
            if (csv_file.is_open()) {
                csv_file << kestrel::platform_windows::format_diagnostics_csv_row(snap) << "\n";
                csv_file.flush();
            }
            next_report = now + std::chrono::milliseconds(opts.diag_interval_ms);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    const auto final_elapsed_ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - session_start).count());
    const std::uint32_t final_buf_frames = audio.negotiated_buffer_frames();

    const auto stop_err = controller.stop();
    SetConsoleCtrlHandler(console_ctrl_handler, FALSE);

    if (!stop_err.ok()) {
        exit_reason = kestrel::platform_windows::HostExitReason::ShutdownQuiescenceFailed;
    }

    const auto final_snap = kestrel::platform_windows::collect_host_diagnostics_snapshot(
        final_elapsed_ms,
        final_buf_frames,
        audio.telemetry_snapshot(),
        audio.timing_telemetry_snapshot(),
        midi.telemetry_snapshot(),
        overflow_recoveries);

    if (csv_file.is_open()) {
        csv_file << kestrel::platform_windows::format_diagnostics_csv_row(final_snap) << "\n";
        csv_file.flush();
        csv_file.close();
    }

    std::cout << "\n"
              << kestrel::platform_windows::format_diagnostics_summary(
                     final_snap,
                     audio_sel.selected.id,
                     audio_sel.selected.name,
                     opts.no_midi ? std::string{} : selected_midi.id,
                     opts.no_midi ? std::string{} : selected_midi.name,
                     opts.manifest_path,
                     exit_reason);

    if (!stop_err.ok()) {
        std::cerr << "Warning: clean shutdown reported error: " << stop_err.message << "\n";
    }
    return kestrel::platform_windows::host_exit_code(exit_reason);
}

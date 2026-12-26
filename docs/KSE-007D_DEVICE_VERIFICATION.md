# KSE-007d — Windows Live Device Verification Procedure

## 1. Prerequisites
- Windows 10/11 x64 workstation with at least one active WASAPI audio output endpoint (48 kHz Float32 Stereo shared-mode supported).
- Optional physical or virtual WinMM MIDI input port (USB MIDI keyboard/controller or loopback MIDI port).
- Built `kestrel_win_host.exe` (Release configuration recommended).
- Valid Kestrel instrument manifest JSON and referenced WAV samples.

## 2. Build Instructions
```powershell
cmake -S . -B build-win-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-win-release --config Release --parallel
ctest --test-dir build-win-release -C Release --output-on-failure
```

The CLI binary is located at:
`build-win-release\Release\kestrel_win_host.exe`

## 3. Device Enumeration
Enumerate available WASAPI audio output endpoints and WinMM MIDI input ports:

```powershell
.\build-win-release\Release\kestrel_win_host.exe --help
.\build-win-release\Release\kestrel_win_host.exe --list-audio
.\build-win-release\Release\kestrel_win_host.exe --list-midi
```

Record the exact endpoint `id` and MIDI port `id` before launching playback. `kestrel_win_host` requires explicit `--audio-device <id>` (or `--audio-default`) and `--midi-port <id>` (or `--no-midi`) and never silently selects an unintended device.

## 4. Playback and MIDI Test Procedure
Launch live playback with periodic diagnostics and optional CSV logging:

```powershell
.\build-win-release\Release\kestrel_win_host.exe `
  --manifest path\to\instrument_manifest.json `
  --audio-device "<WASAPI_ENDPOINT_ID>" `
  --midi-port "<WINMM_PORT_ID>" `
  --block-size 512 `
  --diag-interval-ms 1000 `
  --csv kse007d_live_diag.csv
```

If MMCSS (`Pro Audio` / `Audio`) thread registration fails due to system policy and degraded scheduling is acceptable for testing, pass `--allow-degraded` explicitly.

Perform the following checks during the live session:
1. **Audio & MIDI Startup:** Confirm `Live host started` prints `negotiated_buffer_frames`, the actual `mmcss` status (`ProAudio`, `AudioFallback`, or `Degraded`), and `mmcss_err`.
2. **NoteOn / NoteOff:** Play single notes and chords; confirm audible notes and increasing `midi(dec/enq/...)` counters.
3. **Velocity-Zero NoteOn:** Send `NoteOn` with velocity `0` (if supported by controller) and confirm voice release (`NoteOff`).
4. **Sustain (CC64) & Pitch Bend:** Hold sustain pedal while releasing keys, then release pedal; sweep pitch-bend wheel up/down and confirm smooth pitch shift without clicks.
5. **Sustained Playback Stability:** Play continuously for >= 60 seconds; observe measured `cb_us(last/avg/max)`, estimated `est_pkt_us(last)` and `over_est_pkt_budget`, `buffer_too_large`, software `wait_timeout`, and `spsc_overflow`.
6. **Orderly Shutdown:** Press `Ctrl+C` (or wait for `--duration-sec`); inspect the final `Kestrel Windows Host Diagnostics Summary` and CSV output.
7. **Device Invalidation / Removal (Optional):** Unplug or disable the active audio endpoint during playback and confirm `device_invalidated=true` and clean host exit.
8. **MIDI Source Restart / Quiescence:** Verify `LiveSessionController::restart_midi_source()` behavior (automated in `kestrel_live_session_controller_tests`, or under high-rate MIDI stress if triggered).

## 5. Diagnostics Interpretation (Measured vs. Estimated)
- **Measured values:**
  - `cb` / `rendered_frames`: Exact WASAPI callback count and total rendered frames.
  - `cb_us(min/avg/max/last)` and `Latency Histogram`: Measured wall-clock duration from immediately after a signaled audio event through `GetCurrentPadding`, `GetBuffer`, render/copy, and `ReleaseBuffer`. The event wait itself is excluded. Average is `total_cb_ns / callback_count`.
  - `Wait Timeouts (SW)` (`wait_timeout_count`): Exact count of `WAIT_TIMEOUT` returns from `WaitForMultipleObjects()` on the audio event handle; tracked separately and **not** automatically classified as a deadline miss.
  - `Buffer-Too-Large Errors` (`buffer_too_large_count`): Exact count of `AUDCLNT_E_BUFFER_TOO_LARGE` returns from `IAudioClient::GetBuffer()`. This is a WASAPI buffer-space error, **not** by itself a confirmed hardware DAC underrun.
  - `Confirmed Hardware Underruns`: WASAPI shared mode does not expose a direct hardware DAC underrun counter; hardware underruns are only claimed when genuinely observable from hardware/driver evidence.
  - `Active Endpoint Invalid` (`device_invalidated`) vs `Default Endpoint Changed` (`default_device_changed`): Reported separately. `default_device_changed` is informational only; `device_invalidated` exits with a nonzero status and **requires manual restart/reselection** (automatic endpoint recovery is not implemented).
  - `midi(dec/enq/more/ovf/err)`: Decoded messages, SPSC-enqueued messages, `MIM_MOREDATA` burst notifications, SPSC overflows, and WinMM driver errors.
- **Estimated values & deadline indicators:**
  - `estimated_buffer_duration_ms`: Estimated total negotiated buffer span `(negotiated_buffer_frames * 1000.0) / 48000.0` ms. It is not the render time remaining at an event callback and must never be treated as a definitive callback deadline.
  - `last_estimated_packet_duration_ns` / `est_pkt_us(last)`: Estimated audio duration represented by the most recently rendered packet, calculated as `(available_frames * 1e9) / 48000`. It is a packet-span estimate, not a measurement of time remaining until the next engine deadline.
  - `Over Est. Packet Budget` (`over_estimated_packet_budget_count`): Counts callbacks whose measured execution duration exceeded that packet-span estimate. This is a software deadline-pressure indicator only; it is **not** a confirmed hardware underrun or a measured WASAPI deadline miss.

## 6. Physical Device Verification Results
> **Note:** Leave hardware fields blank/pending until actually executed on physical Windows hardware.

| Check | Status | Measured Evidence / Notes |
| --- | --- | --- |
| 1. Enumerate WASAPI audio endpoints (`--list-audio`) | Pending hardware run | — |
| 2. Enumerate WinMM MIDI ports (`--list-midi`) | Pending hardware run | — |
| 3. Open & start live session | Pending hardware run | — |
| 4. MIDI NoteOn / NoteOff | Pending hardware run | — |
| 5. Velocity-zero NoteOn -> NoteOff | Pending hardware run | — |
| 6. Sustain (CC64) & Pitch Bend | Pending hardware run | — |
| 7. Sustained playback stability (>= 60 s) | Pending hardware run | — |
| 8. Callback timing & xrun telemetry | Pending hardware run | — |
| 9. Orderly Ctrl+C / duration shutdown | Pending hardware run | — |
| 10. Device invalidation / removal | Pending hardware run | — |
| 11. Human listening acceptance | Pending user listening | — |

## 7. Known Limitations
- WinMM MIDI timestamps have ~1 ms (~48-frame) resolution plus USB/driver jitter and are not sample-accurate.
- Initial WASAPI shared-mode negotiation currently enforces a strict `48000 Hz` Float32 stereo client format (`IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, ...)` must return `S_OK`). Endpoints whose shared mix format is not 48 kHz (for example, `44100 Hz` Float32 stereo on `Headphones (Realtek(R) Audio)`) return `S_FALSE` with a valid `closest_match` and are rejected by the current policy with `AUDCLNT_E_UNSUPPORTED_FORMAT` (`0x88890008`).
- Independent host diagnostics verified that `IAudioClient::Initialize()` with `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY` can succeed on such a `44100 Hz` endpoint, but automatic sample-rate conversion / `S_FALSE` acceptance has **not** been adopted in KSE-007 R4.
- Windows MIDI Services (`Windows.Devices.Midi2`) is deferred until the official in-box API transition.
- Live convolution reverb remains disabled in `SamplerSession::create()` per KSE-007 R4 scope.

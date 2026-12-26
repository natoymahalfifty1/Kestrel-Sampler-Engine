# KSE-007 — Live Windows Host and MIDI Design & Architecture Plan (Revision R4)

**Status:** R4 ACCEPTED — KSE-007a Implemented (Pending Independent Review); KSE-007b–d Unauthorized  
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`  
**Verified Baseline:** `main` @ `a7faee2a7aec354921f3ebbb4005d4093fe6a4ca`  
**Milestone:** KSE-007 — Live Windows Host and MIDI (`docs/ROADMAP.md`)

---

## 1. Executive Summary

KSE-007 connects Kestrel's portable C++20 sampler engine (`kestrel_core`) to live Windows audio devices (WASAPI) and Windows MIDI input devices while preserving every real-time safety and portability guarantee in `AGENTS.md` and `ADR-0001-portable-core.md`.

Key Revision R4 architectural decisions:
1. **Shared `SamplerSession` in `kestrel_core`:** Extracts a preallocated, `noexcept` `SamplerSession::render_block()` so offline rendering and live playback share one deterministic DSP/render path. Bit-exact (`0-ULP`) parity holds strictly under identical binary/build/FP settings, ordered MIDI events, absolute event frames, and block partitioning.
2. **Event-Driven Shared-Mode WASAPI (`48 kHz` Float32 Stereo):** Uses `GetMixFormat()`, `IsFormatSupported()`, and `IAudioClient::Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 0, 0, &fmt48kStereoFloat32, nullptr)` with `SetEventHandle()` before `Start()`, `GetBufferSize()`, `GetCurrentPadding()`-driven variable packet rendering, bounded chunking, and `IMMNotificationClient` + `AUDCLNT_E_DEVICE_INVALIDATED` recovery.
3. **Hardened Generation-Based SPSC MIDI Overflow Recovery & Controlled Restart:** Uses strict 1-producer / 1-consumer `SpscRingBuffer` (one port in Phase 1; one queue per port for future multi-port) with monotonic `producer_generation_` / `consumer_generation_` tracking, non-wrapping `UINT64_MAX` fail-closed source disablement, dual drain/pre-render generation checks, bounded 1-buffer-period recovery latency, and a quiescence-verified off-RT source restart lifecycle.
4. **Windows MIDI Backend Policy (`WinMM` Exclusive Initial, Future `Windows.Devices.Midi2`):** Initial KSE-007 Windows MIDI implementation uses **`WinMM`** (`CALLBACK_FUNCTION | MIDI_IO_STATUS`, handling `MIM_DATA` and `MIM_MOREDATA` through one shared decode/enqueue path) behind the stable `IMidiInputDevice` interface. No preview SDK or NuGet dependency is introduced. While Windows MIDI Services infrastructure and transports are available on **Windows 11 25H2 and later**, the public `Windows.Devices.Midi2` API remains subject to Microsoft's shipping/API availability status; Preview 17 does not establish general production API availability, and any future adapter requires official in-box production support and a separate implementation decision.
5. **Decoupled Pitch Bend Ownership (`VoiceEngine` -> `SamplerSession` -> `SampleCursor`):** `VoiceEngine` owns per-channel pitch-bend state without coupling to `SampleCursor`; `SamplerSession` owns a preallocated slot-indexed `base_phase_increment` sidecar preserving `SampleCursor`'s 48-byte layout and KSE-005 v14 contract, computing `phase_increment = base_phase_increment * channel_pitch_ratio` without resetting `position_frames`.
6. **MMCSS Policy & Live Convolution Restriction:** Uses `AvSetMmThreadCharacteristicsW(L"Pro Audio")` -> fallback `L"Audio"` -> explicit degraded status (never `THREAD_PRIORITY_TIME_CRITICAL`). Live convolution is **rejected during `SamplerSession::create()` preflight** in initial KSE-007 phases (no unrestricted boolean override), while offline convolution remains unchanged.

---

## 2. Current Architecture Assessment

- **Existing RT-Safe Core Primitives:** `VoiceEngine` (`note_on`, `note_off`, `set_sustain`, `channel_all_notes_off`, `all_notes_off`, `panic`, `advance`, `slot_voice_id`, `advance_slot_envelope`), `SampleCursor` (`render_active_voices_block`, `render_active_voices_routed`), `BusMixer` (`build_bus_routing_plan`, `allocate_bus_mixer_state`, `mix_and_process_buses`, `has_pending_mixer_tail`, `max_pending_convolution_tail_frames`), and `SampleBank` (`BoundedArena` up to `512 MiB`).
- **Architectural Gaps:**
  1. `src/offline_renderer.cpp` (`run_render_loop()`) owns all render state locally; no reusable `SamplerSession` exists.
  2. `kestrel_core` hardcodes `48,000 Hz` across `VoiceEngine`, `SampleCursor`, `filter_svf`, `dsp_eq`, `dsp_compressor`, and `convolution_ir`.
  3. `VoiceEngine` lacks per-channel Pitch Bend (`0xEn`) state and `CC120` (All Sound Off, immediate channel stop without release articulation) vs `CC123` (All Notes Off, normal release).
  4. `SampleBank` preloads entire instruments (`<= 512 MiB`); bounded disk streaming is deferred.
  5. No portable `IAudioOutputDevice`, `IMidiInputDevice`, or generation-tagged `SpscRingBuffer` exists yet.

---

## 3. Proposed Component Boundaries

- **`kestrel_core` (Portable C++20):** Zero Windows headers. Owns `SamplerSession`, `SpscRingBuffer`, `LiveMidiEvent`, `RenderBlockTelemetry`, and pure C++20 `IAudioOutputDevice` / `IMidiInputDevice` interfaces.
- **`kestrel_platform_windows`:** Implements `WasapiAudioDevice` and `WinMmMidiInputDevice` in initial KSE-007 (with `IMidiInputDevice` designed to host a future in-box `Midi2InputDevice` adapter once available for shipping), linking `ole32`, `avrt`, and `winmm` strictly outside `kestrel_core`.
- **`kestrel_win_host`:** CLI/validation host for device selection, live playback, and off-RT diagnostic/xrun reporting.

---

## 4. WASAPI Initialization & Packet Processing

### 4.1 COM, Format Negotiation & Client-to-Engine Conversion
- **COM Threading:** Both control and audio threads join the **Multi-Threaded Apartment** (`CoInitializeEx(nullptr, COINIT_MULTITHREADED)` on entry, `CoUninitialize()` on exit), enabling direct `IAudioClient` / `IAudioRenderClient` access without cross-apartment marshaling. All `IMMDeviceEnumerator` / `IAudioClient` creation and destruction occur strictly off the audio thread.
- **Format Negotiation:**
  1. Call `IAudioClient::GetMixFormat(&mix_format)` (freeing with `CoTaskMemFree`) to inspect the Windows Audio Engine's native shared mix format.
  2. Construct `fmt48kStereoFloat32` (`48,000 Hz`, `2` channels, `WAVE_FORMAT_EXTENSIBLE` with `KSDATAFORMAT_SUBTYPE_IEEE_FLOAT`).
  3. Query `IAudioClient::IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, &fmt48kStereoFloat32, &closest_match)`. If unsupported even with `AUTOCONVERTPCM` (or if `Initialize()` fails), fail startup cleanly and surface the `HRESULT` off-RT.
  4. **Conversion Boundary:** `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY` performs **client-to-audio-engine format/rate conversion** (between Kestrel's `48 kHz` Float32 stereo stream and the Windows Audio Engine's mix format), which is distinct from any **physical device format conversion** performed downstream by the audio endpoint/driver.
- **Event-Driven Initialization & Lifecycle:**
  1. `IAudioClient::Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 0, 0, &fmt48kStereoFloat32, nullptr)` (`hnsBufferDuration = 0`, `hnsPeriodicity = 0`).
  2. Query `IAudioClient::GetBufferSize(&buffer_frame_count)` to size staging buffers and `SamplerSession::max_block_size` (`min(buffer_frame_count, kMaxRenderBlockSize)`).
  3. Create Win32 event `audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr)` and call `IAudioClient::SetEventHandle(audio_event)` **before** `IAudioClient::Start()`. Close `audio_event` only after the audio thread joins and `IAudioClient` is stopped/released.
  4. Pre-fill `buffer_frame_count` silent frames via `GetBuffer()`/`ReleaseBuffer(..., AUDCLNT_BUFFERFLAGS_SILENT)` before `Start()`.
  5. **`IAudioClient3`:** Evaluated as an optional low-latency enhancement (`InitializeSharedAudioStream` when supported), not a mandatory dependency.

### 4.2 Variable Packet Processing & Error Recovery
- Never assume fixed `128`- or `512`-frame packets. On each `audio_event` wake-up:
  1. Call `IAudioClient::GetCurrentPadding(&padding_frames)`. Compute `available_frames = buffer_frame_count - padding_frames`.
  2. Acquire `IAudioRenderClient::GetBuffer(available_frames, &pData)`.
  3. Render `available_frames` in bounded chunks `chunk = std::min(remaining, session.max_block_size())` via `SamplerSession::render_block()`, interleaving planar `block_left`/`block_right` into `pData`.
  4. Call `IAudioRenderClient::ReleaseBuffer(available_frames, flags)`.
  5. **Errors & Invalidation:** If `GetCurrentPadding`, `GetBuffer`, or `ReleaseBuffer` returns `AUDCLNT_E_DEVICE_INVALIDATED` or `AUDCLNT_E_SERVICE_NOT_RUNNING`, store the `HRESULT` atomically, exit the audio loop cleanly, and signal the control thread. Register `IMMNotificationClient` (`OnDeviceStateChanged`, `OnDefaultDeviceChanged`) on the control thread to detect endpoint removal/changes off-RT. On `AUDCLNT_E_BUFFER_TOO_LARGE` or missed period, increment `audio_underrun_count` / `deadline_miss_count` atomically without blocking or allocating.

---

## 5. MMCSS Scheduling Policy

Automatic `THREAD_PRIORITY_TIME_CRITICAL` escalation is **removed**. Audio thread scheduling follows this exact sequence:
1. Call `AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index)`.
2. If `nullptr`, fall back to `AvSetMmThreadCharacteristicsW(L"Audio", &task_index)`.
3. If both return `nullptr`, record `MmcssStatus::Degraded` + `GetLastError()` in atomic telemetry (surfaced off-RT by the control thread); do **not** silently escalate to `THREAD_PRIORITY_TIME_CRITICAL`.
4. **Degraded Startup Policy:** `LiveHostConfig::allow_degraded_scheduling` defaults to `false` (startup fails cleanly with diagnostic status if neither `"Pro Audio"` nor `"Audio"` MMCSS registration succeeds; callers may opt into `true` explicitly for restricted environments).
5. All logging and diagnostics occur strictly outside the audio thread. On thread exit, call `AvRevertMmThreadCharacteristics()` for whichever handle succeeded.

---

## 6. MIDI Backend Strategy, WinMM Callbacks, Queue Safety & Semantics

### 6.1 Backend Policy (`IMidiInputDevice`)
- `IMidiInputDevice` in `include/kestrel/platform_midi.hpp` is the stable platform abstraction isolating `kestrel_core` from Windows MIDI APIs.
- **Initial KSE-007 Implementation (`WinMM`):** Initial KSE-007 Windows MIDI support uses **`WinMmMidiInputDevice`** (`winmm.lib`) exclusively.
- **Future Windows MIDI Services Adapter (`Windows.Devices.Midi2`):**
  - Do **not** introduce any preview SDK or NuGet dependency in initial KSE-007.
  - Windows MIDI Services infrastructure and transports are available on **Windows 11 25H2 and later**.
  - However, the public `Windows.Devices.Midi2` API remains subject to Microsoft's shipping/API availability status; **Preview 17 does not establish general production API availability**, and no firm general API release date is assumed.
  - Any future `Midi2InputDevice` adapter behind `IMidiInputDevice` requires **official in-box production support** and a **separate implementation decision**. Until then, `WinMM` remains the exclusive production Windows MIDI backend.
- Phase 1 opens **one selected MIDI input port**; multi-port support will assign one dedicated SPSC queue per port, drained in deterministic port order by the audio thread.

### 6.2 WinMM Callback Details (`MIM_DATA` & `MIM_MOREDATA`)
- Open via `midiInOpen(..., CALLBACK_FUNCTION | MIDI_IO_STATUS)` so `MIM_MOREDATA` is delivered under driver burst load.
- **Shared Decode/Enqueue Path:** Both `MIM_DATA` and `MIM_MOREDATA` carry a packed MIDI message in `dwParam1` and a driver millisecond timestamp in `dwParam2`. Both messages are routed through the **exact same decode and SPSC enqueue helper**:
  1. Decode channel voice message from `dwParam1` and convert `dwParam2` to an absolute engine frame.
  2. Attempt non-blocking `SpscRingBuffer::push()`.
  3. On `MIM_MOREDATA`, increment `winmm_moredata_count` **separately** from `spsc_overflow_count` and `midi_driver_error_count`.
  4. If the callback cannot enqueue (ring full on either `MIM_DATA` or `MIM_MOREDATA`), it triggers the exact same overflow recovery protocol (`producer_generation_` increment or `UINT64_MAX` fail-closed disablement, plus `spsc_overflow_count` increment).
- **Separate Telemetry Counters:**
  - `winmm_moredata_count`: driver callback backlog notifications (`MIM_MOREDATA`).
  - `spsc_overflow_count`: application SPSC ring full events (covering both `MIM_DATA` and `MIM_MOREDATA` drops).
  - `midi_driver_error_count`: `MIM_ERROR` / `MIM_LONGERROR` events (SysEx ignored in Phase 1).
- On `MIM_CLOSE` or shutdown, control thread runs `midiInStop()` -> `midiInReset()` -> `midiInClose()` (never calling `midiIn*` inside the callback). Callbacks are strictly allocation-free and non-blocking.

### 6.3 Hardened Generation-Based SPSC Overflow Recovery
- **Strict SPSC Ownership:** `SpscRingBuffer<LiveMidiEvent, 2048>` (`alignas(64)` `head_` owned exclusively by audio consumer; `tail_` owned exclusively by MIDI producer). Neither thread ever resets the other thread's ring-buffer indices.
- **Non-Wrapping Generation Protocol & `UINT64_MAX` Exhaustion:**
  - `std::atomic<std::uint64_t> producer_generation_{1U}` (producer-owned); `std::uint64_t consumer_generation_{1U}` (consumer-local); `std::atomic<bool> midi_source_disabled_{false}` (fail-closed latch).
  - **Producer (`push`):**
    1. If `midi_source_disabled_.load(std::memory_order_relaxed)` is `true`, return immediately without writing to the ring.
    2. Read `g = producer_generation_.load(std::memory_order_relaxed)`.
    3. Check ring space (`head_.load(std::memory_order_acquire)` vs `tail_`).
       - **If full:** Increment `spsc_overflow_count`. If `g == UINT64_MAX`, **do not wrap**: set `midi_source_disabled_.store(true, std::memory_order_release)` and return (fail-closed). Otherwise, publish `producer_generation_.store(g + 1U, std::memory_order_release)` and drop the incoming event (no blocking, no allocation).
       - **If space available:** Write `event.generation = g` into slot `tail_` and publish `tail_.store(next_tail, std::memory_order_release)`.
  - **Off-RT SPSC Source Restart Lifecycle (on `UINT64_MAX` Exhaustion):**
    **Never reset producer-owned or consumer-owned indices while either side is active.** When the control thread observes `midi_source_disabled_ == true`, it surfaces the fault off-RT and executes this strict restart sequence:
    1. **Disable MIDI source enqueues:** Confirm `midi_source_disabled_.store(true, std::memory_order_release)`.
    2. **Stop MIDI device input:** Call `midiInStop()` and `midiInReset()` on the control thread.
    3. **Wait for all MIDI callbacks to quiesce:** Close the device (`midiInClose()`) and wait until any in-flight `midiInProc` callback has exited and no further producer callbacks can execute.
    4. **Stop or quiesce the audio consumer:** Stop the WASAPI audio client (`IAudioClient::Stop()`) and join/quiesce the audio render thread (or confirm the consumer has exited queue access).
    5. **Verify mutual quiescence:** Confirm neither producer nor consumer can access the SPSC ring before mutating queue internals.
    6. **Reset SPSC storage and indices off-RT:** Reset `head_ = 0`, `tail_ = 0`, and zero/clear the ring buffer storage.
    7. **Reset generations:** Set `producer_generation_ = 1U` and `consumer_generation_ = 1U`.
    8. **Reinitialize and restart in controlled order:** Reset session voice/sustain state (`VoiceEngine::panic()`, clear sustain), keep `midi_source_disabled_ = false` only after reset is complete, start the audio consumer first, then reopen and start MIDI device input (`midiInOpen` -> `midiInStart`).
    - **Startup / Shutdown Ordering:** Normal startup always starts the audio consumer before enabling MIDI input; normal shutdown always stops/quiesces MIDI input before stopping/joining the audio consumer.
    - **Failure Rollback:** If any step during restart fails (e.g., `midiInOpen`/`midiInStart` or audio restart fails), keep `midi_source_disabled_ = true`, close/release any partially opened MIDI handle, leave the queue inactive, and surface the failure off-RT.
    - **Unconfirmed Quiescence:** If producer or consumer quiescence cannot be confirmed (e.g., driver callback hang or audio thread timeout), **abort the reset**: do **not** reset SPSC indices/storage or re-enable the source, keep `midi_source_disabled_ = true`, isolate/close the MIDI port handle if safe, and surface an unrecoverable port-restart error off-RT.
  - **Consumer (Audio Thread) — Dual Drain & Pre-Render Recheck:**
    1. **Entry & During Bounded Drain:** Read `latest_gen = producer_generation_.load(std::memory_order_acquire)` and `disabled = midi_source_disabled_.load(std::memory_order_acquire)`. If `disabled` or `latest_gen != consumer_generation_`, execute a **source-wide voice and sustain reset** (`VoiceEngine::all_notes_off()` / `panic()` + `set_sustain(ch, 0)` for all 16 channels) and set `consumer_generation_ = latest_gen`.
    2. **Per-Event Drain Validation:** While draining/peeking up to `kMaxEventsPerRenderBlock`:
       - Any event with `ev.generation < consumer_generation_` is **strictly discarded** (`head_` advances) so stale pre-overflow events can never replay after recovery.
       - If an event with `ev.generation > consumer_generation_` is observed (concurrent overflow mid-drain), reset voices/sustain again, update `consumer_generation_ = ev.generation`, and continue discarding obsolete events.
       - Re-read `producer_generation_` / `midi_source_disabled_` during the drain loop; if a newer generation or disablement is observed, reset voices/sustain and discard obsolete events.
       - Only events with `ev.generation == consumer_generation_` (when not disabled) are dispatched.
    3. **Immediate Pre-Render Recheck:** Immediately after event draining and **before** `VoiceEngine` / `SampleCursor` audio rendering for the block, re-read `producer_generation_.load(std::memory_order_acquire)` and `midi_source_disabled_.load(std::memory_order_acquire)`. If a generation advance or disablement occurred between drain and render, perform a source-wide voice and sustain reset and advance `consumer_generation_` before rendering audio.
  - **Maximum Recovery Latency:** When an overflow occurs while the audio thread is already inside active rendering for the current block, the pre-render check on that block may have already passed; recovery completes at the start of the **next audio callback / 1 render buffer period** (`<= buffer_frame_count / 48000` seconds).

### 6.4 Absolute Engine-Frame MIDI Timestamping
- `LiveMidiEvent` stores `std::uint64_t target_frame` (absolute engine frame timeline).
- On `midiInStart()`, calibrate `(qpc_origin, winmm_ms_origin)`. Handle 32-bit `DWORD` `dwTimestamp` wraparound (`~49.7` days) via unsigned 32-bit delta `uint32_t delta_ms = dwTimestamp - last_dw_timestamp`, accumulating `uint64_t monotonic_ms`, and converting to integer frames via `((delta_qpc * 48000ULL) + (qpc_freq / 2ULL)) / qpc_freq`, enforcing per-port monotonicity (`target_frame = std::max(target_frame, last_port_frame)`).
- **Late Events (`target_frame < block_start_frame`):** Clamped to `block_start_frame` (executed at offset `0` of current block).
- **Future Events (`target_frame >= block_start_frame + block_frames`):** **Kept queued in the SPSC ring** (consumer peeks `head_` without advancing `head_`) until their target block arrives—never clamped into the current block.
- **Precision Disclosure:** `WinMM` provides `1 ms` (`~48`-frame) resolution plus USB/driver jitter and **does not provide sample-accurate timestamps**.

### 6.5 MIDI Event Semantics & Pitch Bend Ownership
- **`NoteOn` (`0x9n`) / `NoteOff` (`0x8n`):**
  - `NoteOn` with velocity `1..127` triggers voice allocation.
  - **`NoteOn` with velocity `0` is explicitly treated as `NoteOff`** (identical release/sustain-deferral semantics to `0x8n`).
- **`CC64` Sustain Pedal:** `>= 64` down; `< 64` up, releasing all `sustain_deferred` notes on that channel and spawning release articulations if configured.
- **`PitchBend` (`0xEn`, 14-bit `0..16383`, center `8192`):**
  - **Asymmetric 14-bit Normalization & Exponential Mapping:**
    - For `raw < 8192`: `norm = (static_cast<double>(raw) - 8192.0) / 8192.0` (`[-1.0, 0.0)`).
    - For `raw >= 8192`: `norm = (static_cast<double>(raw) - 8192.0) / 8191.0` (`[0.0, +1.0]`).
    - Pitch ratio: `pitch_ratio = std::exp2((norm * bend_semitones) / 12.0)` (`2^((norm * bend_semitones) / 12.0)`). Initial `bend_semitones = 2.0` (`±2.0` semitones, configurable); **RPN `0,0`** is deferred.
  - **Responsibility Boundary (`VoiceEngine` -> `SamplerSession` -> `SampleCursor`):**
    1. **Preserve `SampleCursor` 48-byte Layout & KSE-005 v14 Contract:** `SampleCursor` keeps its exact `48`-byte layout (`No` structure-size changes).
    2. **`VoiceEngine` Channel State:** `VoiceEngine` owns per-channel pitch-bend state (`std::array<double, 16> channel_pitch_ratio_` initialized to `1.0`) and exposes `channel_pitch_ratio(channel)` and `VoiceSnapshot::pitch_ratio` **without coupling `VoiceEngine` to `SampleCursor`**.
    3. **`SamplerSession` `base_phase_increment` Sidecar:** `SamplerSession` owns a preallocated slot-indexed `base_phase_increment` sidecar (`std::vector<double> base_phase_increment_` sized to `max_voices`, allocated during `SamplerSession::create()`, never inside `render_block()`).
    4. **Baseline Initialization & Voice Stealing:** When a voice is newly allocated or when a slot's `VoiceId` changes (including voice stealing), `SamplerSession` clears and recalculates `base_phase_increment_[slot]` using the existing sample-rate, semitone-offset, and tuning-cents formula (from `initialize_sample_cursor()`), and initializes `cursor.phase_increment = base_phase_increment_[slot] * snapshot.pitch_ratio` so newly allocated voices inherit the current channel bend state.
    5. **Pitch Bend Updates:** When `SamplerSession` processes a Pitch Bend event, `VoiceEngine::set_pitch_bend(channel, pitch_ratio)` updates `channel_pitch_ratio_[channel]`, and `SamplerSession` updates active voices on `channel` using:
       `cursor.phase_increment = base_phase_increment_[slot] * channel_pitch_ratio`
       **Never** repeatedly multiply the current `cursor.phase_increment` by a new bend ratio, and **preserve `cursor.position_frames`** during all Pitch Bend changes.
    6. **Offline Compatibility:** Existing `offline_renderer.cpp` behavior remains preserved (`channel_pitch_ratio_` defaults to `1.0`, yielding identical `phase_increment` when no Pitch Bend event is present).
- **`CC120` All Sound Off:** **Immediately stops** all voices on the affected channel (`panic` scoped to `channel`), **clears pending sustain state** (`sustain_down_[ch] = false` and deferred flags), and **does not trigger release articulation**.
- **`CC123` All Notes Off:** Applies **normal note-off** on all active voices of the affected channel and **respects sustain semantics** (`CC64` down defers release until `CC64` up).

---

## 7. `SamplerSession` Contract & Live Convolution Restriction

- **`SamplerSession` (`kestrel_core`):**
  - Off-RT `SamplerSession::create(manifest, samples, config)` preallocates `BoundedZoneSelector`, `VoiceEngine`, `BusRoutingPlan`, `BusMixerState`, `cursors`, `base_phase_increment_` sidecar, `filter_states`, `env_scratch`, `block_left`, `block_right`, and `ResamplerTable` once.
  - **Live Convolution Restriction:** In initial KSE-007 phases, **`SamplerSession::create()` rejects any configuration with enabled auxiliary convolution during preflight** (`InvalidConfig`). There is **no unrestricted boolean override** allowing unvalidated real-time convolution. Offline convolution (`offline_renderer.cpp`) remains 100% supported. Any future live convolution requires a separate admission gate backed by measured live performance and bounded workloads.
  - RT-safe `render_block(events, out_left, out_right, telemetry) noexcept`: bounded by `kMaxEventsPerRenderBlock = 256`, zero allocations/locks/I-O/logging, fixed-size `RenderBlockTelemetry` output.

---

## 8. Parity, Verification & Implementation Phases

- **Offline/Live Parity Definition:** Bit-exact (`0-ULP`) parity is defined strictly for: same binary/build & floating-point settings, same ordered MIDI events, same absolute event frames, and same block partitioning. Cross-compiler comparisons use explicitly justified numerical tolerances.
- **Required Test Suites:**
  1. `SpscRingBuffer` memory-order (`acquire`/`release`) and concurrency stress tests.
  2. **Complete Overflow Recovery Suite (all 6 required scenarios + exhaustion):**
     - (a) Dropped `NoteOff` recovery.
     - (b) Dropped `CC64` release recovery.
     - (c) Repeated overflow recovery.
     - (d) Overflow during dense chords.
     - (e) Recovery followed by new `NoteOn`.
     - (f) Zero stale `NoteOn` replay (plus `UINT64_MAX` non-wrapping fail-closed boundary test).
  3. `ScopedNoAllocations` zero-alloc and no-lock checks on `SamplerSession::render_block()`.
  4. Variable-size WASAPI packet tests using a mock `IAudioOutputDevice` adapter.
  5. Audio deadline-miss and underrun telemetry tests.
  6. Device invalidation, shutdown, and recovery lifecycle tests.

| Phase | Scope | Acceptance Gate |
|---|---|---|
| **KSE-007a** | `SpscRingBuffer`, non-wrapping generation protocol, `LiveMidiEvent`, `SamplerSession` (rejecting live convolution), `offline_renderer.cpp` delegation | `0-ULP` same-build parity, all 6+ overflow & memory-order tests, `0` RT allocs, MSVC/GCC/Clang CTest |
| **KSE-007b** | `VoiceEngine` channel pitch-bend state + `SamplerSession` `base_phase_increment` sidecar preserving 48-byte `SampleCursor` (`phase_increment = base_phase_increment * channel_pitch_ratio`, no position reset, asymmetric 14-bit normalization, `±2` st default), `NoteOn` vel `0` -> `NoteOff`, `CC120` (immediate stop + clear sustain, no release trigger), `CC123` (normal release respecting `CC64`) | Pitch-bend accuracy, inheritance & `SampleCursor` `sizeof == 48` static_assert, `CC120` vs `CC123` vs `CC64` tests, `0` RT allocs |
| **KSE-007c** | `kestrel_platform_windows`: WASAPI Shared Mode (`GetMixFormat`, `IsFormatSupported`, `0, 0`, `SetEventHandle`, `GetCurrentPadding`, MMCSS `Pro Audio`->`Audio`->degraded), `IMidiInputDevice` (`WinMM` `MIDI_IO_STATUS`/`MIM_DATA`/`MIM_MOREDATA` shared decode/enqueue path, no Preview NuGet) | Mock variable-packet tests, deadline/underrun tests, `MIM_MOREDATA` & device disconnect/shutdown tests, Windows build + CI |
| **KSE-007d** | `kestrel_win_host` CLI host + live callback latency/xrun measurement + `docs/ROADMAP.md` update + user device listening | Live Windows device audio/MIDI verification & formal user acceptance |

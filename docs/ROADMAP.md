# Kestrel Roadmap

## KSE-001 — Portable Core Foundation (verified)
- [x] GitHub repository created and verified.
- [x] C++20 CMake baseline.
- [x] Minimal AudioBuffer abstraction and unit-test executable.
- [x] Reference findings and architecture captured.
- [x] Local configure/build/CTest verified on the user's Windows workstation.
- [x] Add manifest and WAV metadata model.

**Exit gate:** Clean Windows build, passing tests, no platform-specific code in the core.

## KSE-002 — WAV Reader and Instrument Manifest (accepted)
- [x] Versioned JSON manifest (with float-narrowing overflow checks).
- [x] Safe WAV RIFF parser and decoder (word-pad enforcement, bounded `cbSize`).
- [x] PCM16/24/32, IEEE float32, and `WAVE_FORMAT_EXTENSIBLE` (`valid_bits == bits_per_sample`) coverage.
- [x] Header, truncation, endian, overflow and malformed-file tests.
- [x] Sample provenance and local asset path policy.

## KSE-003 — Zone Selector and Velocity Layers (accepted)
- [x] 88-key map and 9 velocity-layer test fixture.
- [x] Exact inclusive boundary rules documented.
- [x] Root key (`0..127`) and tuning (`±1200` cents) validation.
- [x] Separate normal and damper articulations.
- [x] Full MIDI key-range bucket construction (`0..127`) without counter wraparound.
- [x] Invalid articulation enum values explicitly rejected during selector construction and lookup.
- [x] Windows Release CTest (4/4) and Linux GitHub Actions CI verified.

## KSE-004 — Polyphonic Voice Engine (implemented; pending review)
- [x] Note-on/off, per-voice IDs (`1..UINT64_MAX`), ADSR envelopes and sustain CC64.
- [x] Deterministic voice stealing, repeated notes, panic/all-notes-off.
- [x] Damper selection policy and finite one-shot Release-trigger behavior.
- [x] Zero-allocation real-time verification and 5/5 CTest suites passing.

## KSE-005 — Offline Renderer and Golden References
- [x] Accepted KSE-005 v14 design specification (`docs/KSE-005_OFFLINE_RENDERER_SPEC.md`, commit `c42a8c706f482c008f0dffccc9b14433e9cd1f27`).
- [x] IMP-001 — `BoundedArena` and `StringRef` foundation (PR #6 merged).
- [x] IMP-002A — `decode_wav_into()` direct planar WAV decoder (PR #7 merged).
- [x] IMP-002B — `SampleBank` bounded metadata and decoded-sample store (PR #8 merged).
- [x] IMP-003 — Deterministic Standard MIDI File parser (PR #9 merged).
- [x] IMP-004 — Portable tick-to-48kHz-frame scheduler (PR #10 merged).
- [x] IMP-005 — Sample-exact `VoiceEngine::slot_voice_id()` and `advance_slot_envelope()` (PR #11 merged).
- [x] IMP-006 — Arena-backed `BoundedZoneSelector` and `VoiceEngine` overload (PR #12 merged).
- [x] IMP-007 — `SampleCursor` and sample playback core (accepted; PR #13 merged to `main`, merge commit `229069a2fe7dbc17b9f74103959b76a1d39a8349`).
- [x] IMP-008 — Bounded-block float32 WAV stream writer (accepted; PR #16 merged to `main`, merge commit `955a577dbde62ddc8a15380ed1ab499651434826`).
- [x] IMP-009 — Integrated offline MIDI-to-WAV renderer (accepted; PR #18 merged to `main`, merge commit `4775fdbc42345276485b8734891dfc077e074753`).
- [x] IMP-010 — Deterministic audio analysis and FFT report (accepted; PR #20 merged to `main`, merge commit `c890aa417c2905eed9a17a2ca6bc8d5abb787854`).
- [ ] IMP-011 — Controlled golden reference renders and matched-loudness listening tests (implemented; pending independent review and user listening).

## KSE-006 — Playback Quality and DSP
- [x] DSP-001a / DSP-001b — Linear, CubicHermite4, and WindowedSinc32 resampling (merged).
- [x] DSP-002 — Velocity-to-amplitude curves (merged).
- [x] DSP-003 — Per-voice State-Variable Filter & modulation (merged).
- [x] DSP-004 — Group/bus routing and per-group/per-bus SVF (merged).
- [x] DSP-005a — Per-bus and master 4-band Parametric EQ (merged via PR #28).
- [x] DSP-005b — Per-bus and master peak-only Dynamics Compressor (merged and accepted via PR #29).
- [x] DSP-006 IMP-001 — Auxiliary routing API, resolved plan representation, and off-RT validation (accepted as part of DSP-006 formal acceptance on 2026-12-25).
- [x] DSP-006 IMP-002 — Auxiliary scratch/state allocation, 16 MiB accounting, candidate-state commit, and RT preflight (accepted as part of DSP-006 formal acceptance on 2026-12-25).
- [x] DSP-006 IMP-003 — Deterministic pre/post-fader send accumulation, auxiliary return DSP, master integration, and aux tail handling (accepted as part of DSP-006 formal acceptance on 2026-12-25; no convolution/reverb or live plan publication).
- [x] LST-001 — DSP-006 auxiliary sends listening evidence pack (accepted via user-authorized objective signal-quality review on 2026-12-25; GCC/Clang/MSVC and CI verified).
- [x] DSP-007 — Partitioned Convolution Reverb (accepted 2026-12-25 after implementation across PR #32/#33/#34/#35/#36; DSP-007e benchmark evidence, 15-file reproducible listening pack, 26/26 Release CTest on MSVC/GCC/Clang, CI #169, independent PCM signal-quality checks, and the user's explicit acceptance of delegated objective signal-quality review. Human playback audition was not performed or claimed; the user explicitly accepted this alternative basis for this milestone).

## KSE-007 — Live Windows Host and MIDI
- [x] **KSE-007a** — Portable `SpscRingBuffer` (non-wrapping generation recovery & `UINT64_MAX` fail-closed disablement), `LiveMidiEvent`, `SamplerSession` (rejecting live convolution, `base_phase_increment_` sidecar preserving 48-byte `SampleCursor`), and shared live/offline `offline_renderer` path (accepted and merged via PR #37, commit `54137c54cdd53c0bd0e0e050220ff19f37ad1ad6`).
- [x] **KSE-007b** — `VoiceEngine` channel pitch-bend state + `SamplerSession` coordination (`±2` st default, asymmetric 14-bit normalization), `NoteOn` vel `0` -> `NoteOff`, `CC120` All Sound Off, `CC123` All Notes Off (accepted and merged via PR #38, commit `c38f14fb9bdf864e68588d6a54d81f98e928fb43`).
- [x] **KSE-007c** — `kestrel_platform_windows`: WASAPI Shared Mode + MMCSS (`Pro Audio` -> `Audio` -> degraded) + `IMidiInputDevice` (`WinMM` initial backend) + `LiveSessionController` (accepted and merged via PR #39, merge commit `2af1b44c06b7631106643826488b469ffbde28e5`).
- [ ] **KSE-007d** — `kestrel_win_host` CLI host, live device latency/xrun diagnostics, and user device listening acceptance (implementation in progress).

## KSE-008 — Instrument Browser and Mixer UI
- Grouped instrument browser.
- Per-instrument faders and bus routing.
- Presets and saved state.
- UI remains separate from the real-time core.

## KSE-009 — Android Backend
- Oboe/AAudio integration as a platform adapter.
- Android MIDI support and device tests.
- Reuse the same sampler core; no Inpraise APK dependency.

## Milestone policy
No milestone is accepted solely because code compiles. Every milestone must include tests, exact build evidence, known limitations and a user listening/device test when audio behavior is involved.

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
- Standard MIDI file input.
- Deterministic 48 kHz stereo float render.
- Peak/RMS/crest factor and spectral report.
- Controlled reference renders and matched-loudness listening tests.

## KSE-006 — Playback Quality and DSP
- Interpolation and resampling evaluation.
- Velocity response and filter modulation.
- Group/bus/instrument routing.
- Compressor, EQ and convolution implementation with isolated tests.

## KSE-007 — Live Windows Host and MIDI
- WASAPI audio adapter.
- Windows MIDI input adapter.
- Device selection, buffer configuration, diagnostics and logging outside callback.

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

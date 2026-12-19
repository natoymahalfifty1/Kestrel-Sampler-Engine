# Agent Instructions — Kestrel Sampler Engine

## Mission
Build a new standalone multisample instrument and portable C++ sampler engine. This repository is independent of Inpraise.

## Non-negotiable rules
1. Do not inspect, patch, rebuild or depend on Inpraise APK/Smali/Kotlin/Java code in this project.
2. Do not ask for or assume the existence of original Inpraise native source.
3. Do not commit Synthage WAV/NCW files, NKI files, Kontakt binaries, extracted library archives or the full proprietary KSP source.
4. Use the forensic findings in `docs/` as behavioral observations, not as permission to copy third-party implementation code.
5. Never claim a build, test, device run or sound-quality result passed without actual command output/evidence.
6. Keep each milestone small, independently testable and documented.
7. Do not make DSP or mapping changes solely by ear without preserving a reference render and test case.

## Architecture constraints
- C++20 portable core; no platform API calls in the core.
- Real-time audio callback must not allocate, block on a mutex, access files, or perform unbounded work.
- Disk streaming, decoding, resampling preparation and cache eviction belong on worker threads.
- Publish immutable sample/zone data to the audio thread using bounded, explicitly owned structures.
- Expose platform audio and MIDI through interfaces. Windows desktop is the first live-device target; Android is a later backend.
- Use the same render path for live playback and offline rendering.
- Keep sample-rate conversion, interpolation and DSP stages explicit and unit-tested.
- No claim of exact Kontakt parity until controlled A/B renders and listening tests support it.

## Required workflow
- Read the relevant design docs before modifying code.
- State assumptions and unresolved questions.
- Add or update tests with each behavior change.
- Run CMake configure, build and CTest; report exact commands and results.
- Record performance measurements separately from correctness tests.
- Update `docs/ROADMAP.md` and a short milestone report for completed work.

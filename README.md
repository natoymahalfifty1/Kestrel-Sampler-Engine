# Kestrel Sampler Engine

A new, independent, multisample instrument application and portable C++ sampler engine.

Kestrel is being designed from first principles. It is **not** an Inpraise APK patch and does not depend on Inpraise Java/Kotlin/Smali internals. The first development target is a deterministic desktop/offline engine so sample mapping and sound quality can be verified before a full live application UI is built.

## Project goals

- Load multisampled WAV instruments through a documented instrument manifest.
- Map notes and velocity layers accurately, including separate release/damper samples.
- Provide stable polyphonic playback, sustain/damper behavior, pitch tracking and release envelopes.
- Stream large sample libraries from disk with bounded memory use.
- Provide a portable C++ engine with replaceable Windows, Android and later iOS audio/MIDI backends.
- Implement an explicit group → bus → instrument → master signal path.
- Support an offline renderer so every DSP or mapping change can be compared reproducibly.
- Build an instrument browser and mixer only after the audio core is reliable.

## Important sound-quality constraint

The inspected Synthage CFX Premium source WAVs are stereo 16-bit PCM at 11,025 Hz, with nine velocity layers across 88 mapped notes. This is useful source material, but its 5,512.5 Hz Nyquist limit means higher-frequency harmonics are not present in those files. Resampling can change playback rate; it cannot restore information that was never recorded. Kestrel will focus first on correct zone selection, velocity response, playback, envelopes, interpolation, stereo handling and well-tested DSP. We will not promise exact Kontakt parity before controlled listening and measurements prove it.

## Repository rules

- Keep this repository independent of the Inpraise APK project.
- Do not commit Synthage WAV/NCW files, NKI files, extracted sample archives, proprietary Kontakt binaries, or the full third-party KSP script.
- Commit our independently written analysis, schemas, code, tests and implementation notes.
- Preserve source-file provenance and hashes locally; do not publish copyrighted library assets.
- Never claim a sound-quality milestone passed without a rendered comparison and listening test.

## Current status

**KSE-001 — Portable Core Foundation** is in progress. The initial commit establishes the C++ build/test baseline and the technical reference architecture.

See:
- [Architecture](docs/ARCHITECTURE.md)
- [Forensic findings](docs/FORENSIC_FINDINGS.md)
- [Engine requirements](docs/ENGINE_REQUIREMENTS.md)
- [Roadmap](docs/ROADMAP.md)
- [Test plan](docs/TEST_PLAN.md)
- [KSP behavior map](docs/KSP_BEHAVIOR_MAP.md)

## Build

Requirements: CMake 3.20+ and a C++20 compiler.

```powershell
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The first target is intentionally small and dependency-free. Audio device, UI and platform integration are separate milestones.

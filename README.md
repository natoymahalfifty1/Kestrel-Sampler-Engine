# Kestrel Sampler Engine

Kestrel is an independent, reusable **multisample virtual-instrument platform and application** built around a portable C++ sampler and DSP engine. Its product direction is Synthage-like: users browse instrument categories, choose an instrument, and play it through a shared engine with per-instrument sample mappings, articulations, modulation, effects and routing.

The application is not limited to the CFX Premium piano. The extracted Synthage library is the intended initial instrument source collection, subject to complete asset reconciliation, provenance review and confirmation of applicable usage/distribution rights. The current Kontakt mapping export reports 20,074 unique sample references overall; the actual on-disk asset set and each instrument's completeness still need to be verified.

## Product goals

- Provide category-based browsing and selection across a multi-instrument sample library.
- Represent instruments through versioned manifests/configuration: zones, key and velocity ranges, articulations, tuning, gain, envelopes, modulation and processing.
- Provide stable polyphonic playback, velocity response, pitch behavior, sustain/damper/release behavior and stereo handling.
- Stream large sample libraries from disk with bounded memory use.
- Provide reusable per-voice, per-group, bus, send and master processing, including filtering, EQ, dynamics, convolution/reverb, delay and limiting as required by each instrument.
- Maintain an explicit group → bus → instrument → master signal path.
- Keep a portable C++ audio core with replaceable desktop and mobile audio/MIDI backends.
- Provide reproducible offline rendering and controlled reference comparisons.
- Add an instrument browser, mixer and application integration without coupling UI code to the real-time core.

## Sound-quality target and constraints

The first deep reference instrument is Synthage CFX Premium. Its inspected source samples include stereo 16-bit PCM at 11,025 Hz and nine velocity layers across 88 keys. A low sample rate limits recorded high-frequency content; resampling changes playback rate but cannot restore information absent from the recording. DSP can improve perceived balance, dynamics, transients, spatial character and playback quality, but cannot recreate every missing detail.

The target is to approach Synthage's sound and behavior as closely as controlled evidence and engineering constraints allow. Do not claim exact parity without matching-condition reference renders, objective analysis and appropriate listening evidence.

## Repository and asset rules

- Keep this repository independent of the Inpraise APK reconstruction project.
- Keep original Synthage NKI, WAV/NCW files, extracted sample archives, proprietary Kontakt binaries and third-party KSP source out of Git.
- Commit independently written analysis, schemas, code, tests and implementation notes.
- Preserve sample provenance and hashes locally.
- Verify usage and distribution rights before packaging or redistributing extracted sample assets.
- Never claim a sound-quality milestone passed without relevant rendered comparisons and listening evidence.

## Current direction (2026-12-27)

- The portable sampler/DSP foundation through KSE-006 is substantially advanced.
- KSE-007a, 007b and 007c are recorded as merged; KSE-007d is still open in Draft PR #40 and must retain its separate acceptance gate.
- The canonical Project Ledger Revision 1.3 and agent/session continuity documents were merged into `main` via PR #41 on 2026-12-27 (CI run #199 passed).
- The next product task after documentation alignment is a full sample-library and instrument inventory, followed by universal instrument-model and architecture work.

## Project continuity for every agent

Before any KSE task, read:
1. `AGENTS.md`
2. `docs/KSE_PROJECT_LEDGER.md`
3. `docs/KSE_SESSION_HANDOFF.md`

The Ledger is the durable decision/evidence record. The Session Handoff is the current operational snapshot. Verify live GitHub state before acting; do not rely on old chat context alone.

See [Project Ledger](docs/KSE_PROJECT_LEDGER.md), [Session Handoff](docs/KSE_SESSION_HANDOFF.md), and [Roadmap](docs/ROADMAP.md).

# Kestrel Sampler Engine

Kestrel is an independent, reusable **multisample virtual-instrument platform and application** built around a portable C++ sampler and DSP engine. Its product direction is Synthage-like: users browse instrument categories, choose an instrument, and play it through a shared engine with per-instrument sample mappings, articulations, modulation, effects and routing.

The application is not limited to the CFX Premium piano. The Phase 1 inventory (2026-12-27) reconciled the Kontakt mapping export for Synthage_Test_Extract against the local extracted WAV directory: 20,074 unique sample references matched 20,074 physical WAV files (20.982 GiB), with zero missing references, orphaned files, ambiguous references, duplicate basenames, or structurally invalid WAV headers. The export represents one Kontakt instrument containing 356 groups and 38,274 zones; the 278 non-empty groups are not 278 proven standalone instruments. Per-instrument Kontakt/KSP behavior remains partly UNKNOWN, and usage/distribution rights must be confirmed before packaging or redistribution.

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
- KSE-007a, 007b and 007c are recorded as merged; KSE-007d remains open in Draft PR #40 with its own verification and formal acceptance gate.
- PR #41 established the project-vision and agent-continuity documents on `main`; squash merge: `f3f53b2c6e94e684a772a14655c3a74b2db60b8e`.
- Phase 1 full sample-library inventory and strict audit are complete. The corrected R4 audit was rerun on 2026-12-27 over all 20,074 WAVs and again returned zero missing, orphaned, ambiguous, duplicate-basename or structurally invalid files. See `docs/KSE_PHASE1_SAMPLE_LIBRARY_INVENTORY.md` and `tools/phase1_audit/` for the report and reproducible audit procedure.
- Phase 2 DFD streaming and universal manifest architecture Revision R4 is formally accepted, with production implementation authorized on 2026-12-27. Implementation proceeds in a separate feature branch/PR; sample-asset redistribution remains gated on usage-rights verification.

## Project continuity for every agent

Before any KSE task, read:
1. `AGENTS.md`
2. `docs/KSE_PROJECT_LEDGER.md`
3. `docs/KSE_SESSION_HANDOFF.md`

The Ledger is the durable decision/evidence record. The Session Handoff is the current operational snapshot. Verify live GitHub state before acting; do not rely on old chat context alone.

See [Project Ledger](docs/KSE_PROJECT_LEDGER.md), [Session Handoff](docs/KSE_SESSION_HANDOFF.md), and [Roadmap](docs/ROADMAP.md).

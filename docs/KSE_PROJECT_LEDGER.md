# Kestrel Sampler Engine — Canonical Project Ledger

**Revision:** 1.2  
**Updated:** 2026-12-26 (Asia/Manila)  
**Status:** Active — canonical continuity and decision record  
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`

> Read this ledger before every KSE task. Update it after every meaningful change. This is the project source of truth; conversational summaries are secondary. Preserve the distinction between evidence, proposals, design acceptance, implementation authorization, technical completion, and formal milestone acceptance.

## 1. North-star purpose

Reconstruct the audible behavior and playback quality of the **Synthage CFX Premium piano instrument** in Kestrel, using the original Kontakt instrument configuration, sample mapping, KSP behavior, processing chain, and controlled reference renders as evidence.

The goal is not merely to load or play Synthage WAV files. The goal is to reproduce correct note response and the complete audible signal path as closely as evidence and engineering constraints permit.

### Success criteria

A parity claim requires evidence for:
1. Correct key/velocity sample selection across 88 keys and nine velocity layers.
2. Correct normal, damper, release, sustain and KSP group-gating behavior.
3. Correct group/zone gain staging and velocity response.
4. Matching amplifier envelope, release, filter and modulation behavior.
5. Matching group EQ, bus processing, sends, convolution/reverb, delay and limiting where active in the reference preset.
6. Correct resampling, stereo handling, polyphony and bounded-memory sample access.
7. Matched-loudness, matched-condition Kontakt/Kestrel renders and human listening comparisons.
8. Real-time safety plus measured CPU, latency and underrun evidence.

A passing unit test, non-zero render, or successful GUI startup is not proof of sound-quality parity.

## 2. Governance and safeguards

- Consult this ledger before proposing or performing KSE work.
- Keep it current; never rely on conversation memory alone.
- Design acceptance is not implementation authorization. Technical completion is not formal milestone acceptance.
- Never claim human listening or physical hardware verification unless actually performed.
- Mark inaccessible/unsupported values `UNKNOWN`; do not invent settings.
- Keep original Synthage NKI and WAV files untouched. Use isolated copies/worktrees.
- Preserve unrelated work. Never force-push, reset, clean, discard, or overwrite unrelated changes.
- Before Git operations, verify repository, branch, base, diff, tests, CI and mergeability.
- Routine Git operations are authorized where appropriate; milestone PRs must not be merged until user formally accepts the milestone.
- Do not let isolated harness work accidentally change production architecture.
- Provide a ready-to-paste Antigravity prompt whenever local Antigravity work is needed.

## 3. Repository and worktree map

### Main repository
- `natoymahalfifty1/Kestrel-Sampler-Engine`, development base `main`.
- Protect original checkout: `D:\projects\Kestrel-Sampler-Engine`.
- Previously observed checkout: branch `feature/kse-006-dsp-005b-dynamics-compressor`, commit `4c171b70a120cb7d49de7c479c7c5dd3f6783121`; untracked `build-win-release/` and `docs/KSE-006_DSP-006_AUXILIARY_SENDS_DESIGN_PLAN.md`. Re-inspect before touching; do not switch/clean/reset it.

### KSE-007d physical-test worktree
- `D:\Projects\KSE-007d-physical-test`; build `build-physical-test`; preserve untracked build/test assets.
- Originally based on PR #40 head `7b2921e2cd9ead38bac8075177be07ea3cb1b5c5`.

### Isolated onscreen-piano harness worktree
- `D:\Projects\KSE-007d-onscreen-piano-test`
- Branch `test/kse-007d-onscreen-piano-harness`; base established from PR #40 corrected head `b0e68b6660b68cc3f027b2e2de4a23f9930c1133`.
- Build `build-win-release`; executable `build-win-release\Release\kestrel_win_onscreen_piano.exe`.
- Assets in `test_assets\cfx_physical_test\`.
- Test-only files: `audio_endpoint_selector.hpp`, `ui_midi_adapter.hpp`, `win_piano_main.cpp`, `win_piano_harness_tests.cpp`.
- Preserve separation from PR #40 and original checkout. Re-check `git status --short` before edits.

## 4. Historical DSP / KSE milestones

| Workstream | Recorded status | Boundary |
|---|---|---|
| DSP-001a Linear + CubicHermite4 | Blueprint committed/pushed | Blueprint record. |
| DSP-001b WindowedSinc32 | Blueprint accepted | Design acceptance recorded. |
| DSP-002 velocity response | Plan revised | Discrete sample-layer selection differs from amplitude velocity curve. |
| DSP-003 SVF filters | Implemented and formally accepted 2026-12-21 | 21 SVF tests across MSVC/GCC/Clang; 18 CTest suites at milestone; exact golden regression; 144-row benchmark. Known LP performance limit at 512 active stereo voices. |
| DSP-004 group/bus routing | Implemented and merged via PR #26 on 2026-12-21 | Schema v1, optional buses, API precedence; 8 buses, 256 groups, 16 MiB logical scratch; per-group/per-bus SVF. |
| DSP-005a parametric EQ | Implementation authorized after R6 acceptance | Bus/master EQ. |
| DSP-005b compressor | Implemented and merged via PR #29 on 2026-12-22 | Peak-only Bus + Master dynamics compressor per accepted DSP-005 R6 design. |
| DSP-006 auxiliary sends | Design R2.1 accepted and implementation authorized 2026-12-22 | Reviewable phases and regression tests. |
| DSP-007 convolution | PR #36 merged 2026-12-25; DSP-007e accepted | Objective QA passed; user explicitly said no human listening audition occurred. |

## 5. KSE-007 milestone and PR state

### KSE-005 IMP-011
- PR #21 `KSE-005 IMP-011: Controlled Golden Reference Renders and Listening Package` is confirmed merged on 2026-12-20. The PR body contains a stale status sentence saying pending formal acceptance/merge; use the actual merged GitHub state and completion evidence, not that stale sentence.

### 007a / 007b / 007c
Recorded accepted and merged:
- 007a PR #37 head `84d48a2e73f1c47841c7aa1b6077b88b0e1a7a16`; merge `54137c54cdd53c0bd0e0e050220ff19f37ad1ad6`.
- 007b PR #38 head `ca65204357c0346b486cd5661949b083b33408a6`; merge `c38f14fb9bdf864e68588d6a54d81f98e928fb43`.
- 007c PR #39 head `3a373f97ce8f9ba2089d54996798879cfaf4f1f9`; merge `2af1b44c06b7631106643826488b469ffbde28e5` (merged 2026-12-26).

### 007d
- Authorized scope: Windows Host CLI, WASAPI live audio, WinMM MIDI input, callback diagnostics/telemetry, documentation and physical Windows verification.
- Out of scope: KSE-008, Windows MIDI Services/MIDI 2, live convolution, unrelated DSP.
- PR #40: https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/pull/40
- Branch `feature/kse-007d-windows-host-diagnostics`, base `main`.
- Last recorded head `b0e68b6660b68cc3f027b2e2de4a23f9930c1133`; Actions run #193 `51953995714` passed Windows, Linux GCC, Linux Clang and main Linux build/test/artifact jobs.
- Reported MSVC Release 30/30 CTests; Linux GCC/Clang 29/29 each; CLI smoke tests passed.
- Last verified PR state: OPEN, DRAFT, UNMERGED. Re-query before relying on this.
- **Do not merge PR #40 until user formally accepts KSE-007d.**
- Physical Windows: WASAPI succeeded on Realtek Speakers and VB-Audio. Headphones initially exposed 44.1 kHz mix format and strict 48 kHz policy rejected it (`S_FALSE`, returned `0x88890008`). User changed Windows headphone format; user subsequently confirmed harness audio works through earphones.
- Windows test laptop had no WinMM MIDI input ports; physical MIDI keyboard test not performed.
- User's human listening report: Kestrel CFX sound was very far from Synthage, sounded like raw Kontakt samples / synthesized rather than the full piano. This is a listening observation; diagnosis still requires controlled A/B renders.

Strict format policy: preserve exact 48 kHz requirement. Do not silently enable WASAPI `AUTOCONVERTPCM` or alter conversion policy without explicit user acceptance.

### Current live GitHub snapshot (verified 2026-12-26)
- PR #40 KSE-007d remains OPEN and DRAFT; do not merge until remaining verification and formal user acceptance.
- PR #41 adds this Ledger and remains OPEN pending review/merge. The Ledger is currently on branch `docs/kse-project-ledger`, not yet part of `main`.
- Confirmed merged history includes PR #21 (KSE-005 IMP-011), #26 (DSP-004), #28 (DSP-005a), #29 (DSP-005b), #36 (DSP-007e), and #37–#39 (KSE-007a–c).
- The repository `docs/ROADMAP.md` is stale in several places: it still marks IMP-011 pending, KSE-007c pending, and omits or misstates later merged DSP work. Do not use its unchecked boxes as current truth without reconciling against merged PRs.

## 6. Synthage evidence set

Primary evidence:
- `Synthage_Mapping_Export.json` — Kontakt 8.15.2 full mapping export.
- `Kontakt_API_Probe.txt`, `Synthage_Kontakt_API_Probe.lua` — read-only Kontakt API probe.
- `Synthage_Full_Mapping_Exporter.lua` — read-only mapping exporter.
- `Synthage_CFX_Premium_Prototype_Manifest.json` — initial CFX manifest.
- `FORENSIC_FINDINGS.md` — Kontakt forensic observations.
- `KSP_BEHAVIOR_MAP.md` — KSP event/controller behavior.
- Antigravity report supplied 2026-12-26 — corrected mapping, observed settings, parity matrix, gaps and phased recommendations.
- User-provided Kontakt Edit Mode screenshots from Dec 16–17, 2026. These are primary visual evidence and must be revisited; screenshot audit is not complete until every relevant view/value is transcribed.

### Mapping inventory
- Kontakt 8.15.2; edited instrument `Synthage_Test_Extract`.
- 356 groups, 38,274 zones, 20,074 unique sample references overall.
- Group index 4 `CFX Premium`: 792 zones / 792 unique WAVs.
- Group index 8 `CFX Premium Damper`: 792 zones / 792 unique WAVs.
- Each CFX group covers MIDI keys 21–108 (88 keys), nine velocity layers per key, continuous velocity 1–127.
- Velocity bands: 1–24, 25–48, 49–61, 62–72, 73–83, 84–94, 95–105, 106–116, 117–127.
- Keep normal and damper groups distinct until KSP activation is verified.

### Corrected MIDI 60 mapping
| Group | Sample | Velocity | Group gain | Zone gain | Format |
|---|---|---:|---:|---:|---|
| CFX Premium | `CFX_Premium_060_025.wav` | 1–24 | -6 dB | -2 dB | 11025 Hz stereo PCM16, 529199 frames |
| CFX Premium | `CFX_Premium_060_035.wav` | 25–48 | -6 dB | -2 dB | 11025 Hz stereo PCM16, 529199 frames |
| CFX Premium Damper | `CFX_Premium_060_025_Damper.wav` | 1–24 | -6 dB | -11 dB | 22050 Hz stereo PCM16, 264600 frames |
| CFX Premium Damper | `CFX_Premium_060_035_Damper.wav` | 25–48 | -6 dB | -11 dB | 22050 Hz stereo PCM16, 264600 frames |

All four zones: key 60 only, root key 60, tune 0, key/velocity fades 0, sample start 0, sample end 0 (full file), no loops.

Previous isolated fixture incorrectly mapped `_060_025` to velocity 25 and used 0 dB zone gain. Antigravity corrected isolated manifest/harness and retained group and zone gain as separate stages. Original WAVs were not modified.

Corrected copied asset hashes:
- `CFX_Premium_060_035.wav`: `8e4c763b4debbd5919382b5596069d7b085dd0e6e095051d5329907200ff1547`
- `CFX_Premium_060_035_Damper.wav`: `d1a42f5ab8ef3d31673f5b1d6e712151271905bf6c8a164b1dac520c6772d254`

### Corrected harness evidence
Antigravity reports MSVC Release build passed and 31/31 CTests passed.
- CFX NoteOn: peak 0.310511, RMS 0.0994128, nonzero 8190, clipped 0.
- CFX Damper: peak 0.310511, RMS 0.0972252, nonzero 6144, clipped 0.
This proves reported automated fixture/signal-path behavior only. Physical GUI re-audition after correction is still pending. It does not prove Synthage parity.

## 7. Observed Synthage CFX Premium settings

Evidence is from Kontakt Edit Mode screenshots and Antigravity forensic report. Verify against the actual screenshot set; do not assume this transcription is exhaustive.

### Instrument/global
- Instrument insert FX: Limiter — Input Gain 0.0 dB, Release 10.0 ms, Output 0.0 dB.
- Instrument Main FX visible slots: empty.
- Instrument global volume, tune, transpose and DFD preload size: UNKNOWN.

### Both CFX groups
- Source mode: DFD.
- Group amplifier: -6.0 dB.
- Pan center.
- Output: Bus 1.
- Group tune: 0 semitones.

### Group insert FX (reported on both CFX groups)
- EQ2: 20 Hz / 2.6 oct / +4.6 dB; 20 kHz / 3.0 oct / +2.7 dB.
- EQ3: 250 Hz / 0.50 oct / 0.0 dB; 2.0 kHz / 0.33 oct / -1.8 dB; 7.5 kHz / 0.50 oct / 0.0 dB.
- Legacy LP2 #1: base cutoff 500 Hz, resonance 0%; Velocity -> Cutoff modulation; exact curve/depth UNKNOWN.
- Legacy LP2 #2: base cutoff 5 kHz; AHDSR -> Cutoff modulation; exact envelope/depth UNKNOWN.

### Bus / send / effects chain (reported)
- Bus 1 Compressor Pro: threshold -6 dB, ratio 2.3:1, attack 30 ms, release 123.3 ms.
- Bus 1 Solid 6-EQ.
- Bus 1 Convolution reverb using `dru.NCW`.
- Instrument sends: Delay (333.3 ms, 49% feedback) and Convolution using `HD Plate Medium.NCW` (reported IR 6.55 s).
- Exact send levels, wet/dry, routing details and bypass states: verify from screenshots/report; UNKNOWN if not explicit.
- KSP uses CC64/controller logic, group lookup/gating, event marks and per-note arrays, with `on note`, `on release`, `on controller`. Do not reduce this to a simple note-off sample assumption.

## 8. Kestrel parity matrix (last reported; re-verify source before changing)

| Subsystem | Status | Notes |
|---|---|---|
| Multisample selection | Implemented | Corrected fixture mapping still needs broad all-key/all-velocity verification. |
| Sample playback/resampling | Implemented | A/B quality parity not established. |
| Group/zone gain | Implemented | Exact A/B parity unverified; preserve separate stages. |
| Amplifier envelope | Partial | Exact Synthage AHDSR values unresolved. |
| Filter modulation | Partial | Velocity and AHDSR cutoff behavior not fully matched. |
| Group EQ | Partial | Compare exact filter topology/curve and processing order. |
| Bus compressor/EQ | Implemented with limitations | Verify parameter and signal-flow parity. |
| Convolution reverb | Offline only | Disabled in live path; do not claim live parity. |
| Stereo delay | Missing | Synthage send behavior not reconstructed. |
| Master limiter | Missing | Synthage instrument insert limiter not reconstructed in live chain. |
| Damper/KSP group logic | Partial | Exact activation and note/controller behavior unresolved. |
| DFD disk streaming | Missing | Memory/performance architecture gap. |

## 9. Known gaps and unresolved questions

1. Exact amplifier AHDSR parameters.
2. Exact velocity-to-filter-cutoff curve/depth and KSP velocity adjustment formulas.
3. Exact AHDSR-to-cutoff modulation depth/curve.
4. Exact CFX Premium Damper group activation and release/sustain behavior.
5. Effects bypass/activation state and full signal routing/order.
6. Exact send levels, wet/dry and convolution routing.
7. Exact instrument/global volume, tune, transpose and DFD preload settings.
8. Full 88-key × 9-velocity sample-selection tests, including normal/damper pairing.
9. Controlled Kontakt reference renders and matched-loudness A/B measurements/listening.
10. Live convolution/delay/limiter implementation and RT-safe resource strategy, subject to separate design/authorization.
11. Current dirty/clean Git state of all local worktrees.
12. Re-verify current PR #40 status before future actions.

## 10. Next plan — ordered gates, not blanket implementation authorization

### Gate A — Corrected physical re-listening
- User re-tests corrected harness through earphones using the correct velocity mapping and gains.
- Record note, velocity, normal/damper/sustain conditions and listening observations.
- Do not call this parity acceptance.

### Gate B — Complete evidence audit
- Revisit every supplied Kontakt Edit Mode screenshot and transcribe exact visible values.
- Cross-check mapping JSON, Kontakt API probe, KSP behavior map and Antigravity report.
- Mark each field with evidence source and confidence; UNKNOWN where unreadable/unavailable.
- Produce a complete settings inventory and signal-flow diagram.

### Gate C — Controlled reference renders
- Produce identical note/velocity/event renders from Kontakt and Kestrel.
- Isolate dry sample path, group EQ/filter, envelopes, bus FX, sends, convolution, delay and limiter.
- Match sample selection, gain, output sample rate, channel format and loudness.
- Use objective metrics and human listening separately.

### Gate D — Finalize parity specification and implementation sequence
- Update the parity matrix based on source inspection and reference renders.
- Prioritize missing behavior by measured audible impact.
- Write a design plan for each implementation phase.
- Obtain explicit user authorization before implementation beyond already authorized scopes.
- Each phase requires tests, performance/RT-safety evidence and A/B renders.

**Current immediate next action:** Complete Gate A using the corrected fixture, then Gate B screenshot/settings audit. Do not start a new DSP feature merely because it exists in the parity gap list.

## 11. Current overall project assessment

- **Sampler/DSP core:** mature foundation; KSE-001 through KSE-006 implementation work is substantially complete, including offline rendering and advanced DSP modules.
- **Live Windows host:** in progress at KSE-007d; 007a–007c are merged. PR #40 remains Draft and unmerged.
- **Synthage CFX Premium parity:** not near completion. The current corrected physical harness fixture still covers only a small MIDI-60 test subset; full 88-key/9-layer playback, exact KSP/damper behavior, amplifier and modulation parity, and the full effects/sends chain have not been demonstrated. Live convolution is disabled in the KSE-007 path; delay and master limiter parity remain gaps; full-bank DFD streaming is missing.
- **Product UI and Android backend:** KSE-008 and KSE-009 remain future roadmap phases, not completed deliverables.
- Therefore, engineering foundation is strong, but end-to-end product completion and the primary audible Synthage parity goal remain materially unfinished.

## 12. Repository documentation reconciliation backlog

- Reconcile `docs/ROADMAP.md` against actual merged PR history. In particular, update IMP-011, DSP-004, DSP-005a/b, DSP-006, DSP-007 and KSE-007a/b/c status rows.
- Update stale README.md current-status language that still describes KSE-001 as in progress.
- Keep this Ledger canonical; after reconciliation, the roadmap should be a navigational summary rather than a competing source of truth.

## 13. Ledger update protocol

Every meaningful KSE task must end with a ledger update containing:
- Revision and date.
- Task/milestone and exact scope.
- Files changed and worktree/branch.
- Commit SHA and PR status, if applicable.
- Tests, CI and physical/human verification (separately labelled).
- Accepted decisions and newly granted/withheld authorizations.
- Remaining blockers, UNKNOWN values and risks.
- Next authorized action.

At the start of each KSE session, report the current project objective, exact current state, and next authorized action from this ledger. Never silently promote a proposal into authorized work.

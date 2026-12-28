# Kestrel Sampler Engine — Canonical Project Ledger

**Revision:** 2.13
**Updated:** 2026-12-28 (Asia/Manila)
**Status:** Active — canonical continuity and decision record  
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`

> Read this ledger before every KSE task. Update it after every meaningful change. This is the project source of truth; conversational summaries are secondary. Preserve the distinction between evidence, proposals, design acceptance, implementation authorization, technical completion, and formal milestone acceptance.

## 1. North-star purpose

Build a **reusable, Synthage-like multisample virtual-instrument platform and application**. The product is not limited to reconstructing the CFX Premium piano. Users should be able to browse instrument categories, choose an instrument, and play it through a common sampler/DSP engine using the available extracted multisample library.

The Synthage evidence export for `Synthage_Test_Extract` reports 356 groups, 38,274 zones, and 20,074 unique sample references overall. Phase 1 inventory and reconciliation (2026-12-27) verified all 20,074 referenced WAV files are physically present (`20.982 GiB`, `0` missing, `0` orphaned, `0` invalid headers, `115` duplicate two-file pairs); usage/distribution rights remain unverified and must be resolved before packaging or redistribution.

**CFX Premium is the first deep reference instrument, not the product boundary.** Its Kontakt mapping, KSP behavior, processing chain and controlled renders remain valuable for validating the platform's sound engine. The longer-term target is a broad instrument library with category-based selection and per-instrument configurations.

The sound-quality target is to get as close to Synthage's sound and behavior as technically and evidentially possible. Do not promise exact replication. DSP can improve perceived balance, dynamics, space and playback quality, but cannot recreate detail or frequency content that is absent from a source recording.

### Product success criteria

1. **Library integrity:** inventory the available sample assets; reconcile files, hashes, formats, sizes, sample references and zone mappings; preserve provenance; verify applicable usage/distribution rights before shipping assets.
2. **Instrument model:** represent instrument identity, category, articulations, key/velocity zones, sample references, tuning, gain staging, envelopes, modulation and effects in validated, versioned instrument definitions.
3. **Instrument selection:** provide category-based browsing and reliable instrument loading, with reusable presets/state and a clear separation between UI and real-time audio core.
4. **Playback engine:** provide accurate multisample selection, expressive velocity response, pitch behavior, sustain/damper/release behavior, stereo playback, resampling and stable polyphony.
5. **Sound processing:** support reusable per-voice, per-group, bus, send and master processing, including filters, modulation, EQ, dynamics, convolution/reverb, delay and limiting where required by an instrument.
6. **Large-library operation:** provide bounded-memory disk/sample streaming, efficient loading/unloading, predictable resource accounting and real-time-safe processing.
7. **Platform/application:** maintain a portable C++ engine with replaceable desktop and mobile audio/MIDI backends and an instrument-browser/mixer application.
8. **Sound-quality evidence:** use controlled reference renders, matched conditions/loudness, objective analysis and human listening at major integration gates. Automated tests remain required throughout development; a successful build or non-zero render is not proof of sound parity.
9. **Reusable architecture:** new instruments should be added primarily through data/configuration and assets, not bespoke engine rewrites for each instrument.

### First reference instrument: Synthage CFX Premium

For CFX-specific parity, retain the existing criteria: validate the 88-key, nine-layer mapping; normal/damper and KSP behavior; separate group/zone gain; envelopes and modulation; group/bus/send/master processing; resampling and bounded-memory access; matched Kontakt/Kestrel renders; and real-time performance. Record unknown values as `UNKNOWN` until evidence resolves them.

## 2. Governance and safeguards

- **Agent startup is mandatory:** read root `AGENTS.md`, this Ledger, and `docs/KSE_SESSION_HANDOFF.md` before any KSE task; verify their claims against the live repository/GitHub state.
- Treat the Ledger as the authoritative long-term decision record and the Session Handoff as the concise current-session snapshot. Conversation memory and old chat summaries are secondary.
- A new chat or agent must not assume it has inherited previous conversation context. Use the repository startup protocol and the copyable prompt in `docs/KSE_NEW_SESSION_START_PROMPT.md`.
- Consult this ledger before proposing or performing KSE work.
- Keep it current; never rely on conversation memory alone.
- Design acceptance is not implementation authorization. Technical completion is not formal milestone acceptance.
- Never claim human listening or physical hardware verification unless actually performed.
- Mark inaccessible/unsupported values `UNKNOWN`; do not invent settings.
- Keep original Synthage NKI and WAV files untouched. Use isolated copies/worktrees.
- Preserve unrelated work. Never force-push, reset, clean, discard, or overwrite unrelated changes.
- Before Git operations, verify repository, branch, base, diff, tests, CI and mergeability.
- Routine Git operations are authorized where appropriate; milestone PRs must not be merged until user formally accepts the milestone. The user formally accepted 2A-001 on 2026-12-27 and granted standing authorization for subsequent KSE implementation increments within accepted project architecture/design constraints. This does not waive design review for genuinely new architectural decisions or authorize redistribution of assets without rights clearance.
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

### Current live GitHub snapshot (verified 2026-12-27)
- PR #40 KSE-007d remains OPEN and DRAFT on its separate branch; do not merge until its remaining physical verification and formal user acceptance.
- PR #43 (`feature/kse-phase2-production-implementation`) was **squash-merged on 2026-12-27** after the user's formal acceptance of 2A-001. Merge commit: `f1298cc9ccc0f6d5b04433a4268a0c5810dadd8f`; final PR head: `34e734ee6e30dc15a0472d0bbe674e30ffacd2c4` (7 commits ahead / 0 behind the pre-merge `main` base `105f778725c9db14657423168cec51fc13f07f07`). Exact-head CI run #238 (`52110802293`) passed on Windows and Linux. Production-code verification at `8372436d2a8fcd71a25d954cd8e839d05cfabca3`: CI #235 (`52105374727`) plus local MSVC 31/31, GCC 30/30, Clang 30/30, header self-containment, and clean `git diff --check`. Documentation-only verification: `0e4928bc79da97c4bf970ca085c00e073fde8ae5` / CI #236, `29848e5d539405fc34040c9188592db84ebf6f61` / CI #237, and `34e734ee6e30dc15a0472d0bbe674e30ffacd2c4` / CI #238; all passed on Windows and Linux. **2A-001 is formally accepted and merged.**
- PR #42 (`docs/kse-phase1-closeout-phase2-design`) was marked ready and squash-merged on 2026-12-27 as `105f778725c9db14657423168cec51fc13f07f07`. Final pre-acceptance documentation-sync CI run `52090025876` and final acceptance-record CI run `52091130486` both passed Windows and Ubuntu.
- PR #41 `docs: define KSE product vision and agent continuity` was merged on 2026-12-27 after Kestrel CI run #199 succeeded. Squash merge commit: `f3f53b2c6e94e684a772a14655c3a74b2db60b8e`. Always re-query the live PR branch head, ahead/behind count and CI for the exact current commit.
- PR #41 merged six files: `AGENTS.md`, `README.md`, `docs/KSE_NEW_SESSION_START_PROMPT.md`, `docs/KSE_PROJECT_LEDGER.md`, `docs/KSE_SESSION_HANDOFF.md`, and `docs/ROADMAP.md`.
- Confirmed merged history includes PR #21 (KSE-005 IMP-011), #26 (DSP-004), #28 (DSP-005a), #29 (DSP-005b), #36 (DSP-007e), and #37–#39 (KSE-007a–c). Re-query GitHub before relying on this snapshot.
- Phase 0 product-vision alignment and Phase 1 sample-library inventory are complete. Phase 2 R4 design was formally accepted and production implementation authorized on 2026-12-27. **2A-001** (`GlobalAudioMemoryBudget` foundation) was formally accepted by the user and merged via PR #43 on 2026-12-27. The post-merge `main` base is `f1298cc9ccc0f6d5b04433a4268a0c5810dadd8f`. **2A-002** (`SampleBank` integration & runtime enforcement of the 256 MiB per-instrument preload limit) was formally accepted by the user and merged via PR #45 on 2026-12-28 (squash merge `1449c6e00be30c61c3b4348ae109c96c895f3ee6`). Schema v2, DFD streaming, and runtime-package reclamation remain subsequent Phase 2 work.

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

## 10. Product-scale plan — revised direction

The prior CFX-only Gate A/B/C/D sequence is superseded as the overall product roadmap. Its evidence requirements remain valid for CFX reference parity, but the next project priority is to establish the complete multisample-instrument platform and library picture before scheduling repeated full listening sessions.

### Phase 0 — Project continuity and product-vision alignment <complete 2026-12-27>
- [x] Updated this Ledger to the reusable Synthage-like multi-instrument platform vision (Revision 1.3).
- [x] Synchronized README, roadmap, root `AGENTS.md`, session handoff and copyable new-session startup prompt.
- [x] Reviewed and merged documentation-only PR #41 after GitHub CI run #199 succeeded.
- [x] Preserved PR #40 and its existing KSE-007d scope; no DSP or production-code scope was added.
- [ ] Continue keeping the Ledger and Session Handoff current after future meaningful changes.

### Phase 1 — Complete sample-library and instrument inventory <complete 2026-12-27>
- [x] Phase 1 inventory is complete: the `20,074` file/reference reconciliation was executed against `D:\Synthage WAV Test\Synthage_Mapping_Export.json` (`356` groups, `38,274` zones) and `D:\Synthage WAV Test\Synthage_Test_Extract Samples` (`20,074` `.wav` files, `22,528,828,106` bytes / `20.982 GiB`, `148.55` audio hours).
- [x] **Fresh R4 strict full-library audit confirmed 2026-12-27** using the corrected `tools/phase1_audit/audit_library.ps1 -FailOnDuplicateBasename -FailOnInvalidWav` against the user's local mapping export and WAV directory. Windows PowerShell 5.1 (PowerShell 7 `pwsh` unavailable on that workstation) exited `0`; `20,074` unique references matched `20,074` physical WAVs (`22,528,828,106` bytes / `20.982 GiB`), with `0` duplicate basenames, `0` ambiguous references, `0` missing references, `0` orphaned files and `0` structurally invalid WAV headers. SHA-256 recheck found `115` duplicate two-file pairs (`115` extra files / `52,808,922` bytes) among `7,628` size-matched candidates. Aggregate: `6,193,773,522` frames, `148.55` hours, `356` groups, `38,274` zones, `7,246` shared samples, `5,736` single-loop zones (`0` multi-loop), and `26` fade zones. The structural header audit does not decode every PCM frame.
- [x] Verified WAV format breakdown (all `AudioFormat=1` PCM): `3,811` mono 11,025 Hz/16-bit, `13,504` stereo 11,025 Hz/16-bit, `448` stereo 11,025 Hz/24-bit, `2,310` stereo 22,050 Hz/16-bit, `1` stereo 48,000 Hz/16-bit.
- [x] Built 12-category / 278-non-empty-group catalog (`[ PIANO ]`, `[ DX ]`, `[ ORGAN ]`, `[ ELECTRIC ]`, `[ ACOUSTIC ]`, `[ STRINGS ]`, `[ BRASS ]`, `[ SYNTH ]`, `[ LEAD ]`, `[ PADS ]`, `[ OTHER ]`, `[ DRUM ]`).
- [x] Preserved original assets and provenance; recorded `UNKNOWN` Kontakt/KSP settings and distribution-rights gate in `docs/KSE_PHASE1_SAMPLE_LIBRARY_INVENTORY.md`.

### Phase 2 — Universal instrument model, memory governance and disk-streaming engine <R4 accepted; production implementation authorized 2026-12-27>
- [x] Formally accepted all four R4 decisions: 492 MiB global hard cap and five pool caps; one RT audio thread plus one DFD worker; maximum phase increment 8.0 with 16,384 default preload frames; explicit `UNKNOWN` states retained with unresolved Kontakt/KSP behavior deferred to Phase 3.
- [ ] Implement schema v2 manifest types/parser/validation and explicit `Configured`, `Disabled`, `Absent`, `Unsupported`, and `Unknown` states while preserving schema v1 compatibility.
- [x] Implement and formally accept the shared `GlobalAudioMemoryBudget` (`include/kestrel/global_audio_memory_budget.hpp`, `src/global_audio_memory_budget.cpp`, `tests/global_audio_memory_budget_tests.cpp` — **2A-001**; accepted by the user on 2026-12-27 and merged via PR #43, merge commit `f1298cc9ccc0f6d5b04433a4268a0c5810dadd8f`). Scope includes reserve-before-allocation primitives, five-pool 492 MiB accounting, `BudgetReservationGuard` RAII rollback, `dismiss()` removal, test-only `Threads::Threads` linkage, `std::atomic<std::size_t>::is_always_lock_free` assertion, and concurrency/boundary tests. Production-code verification: `8372436d2a8fcd71a25d954cd8e839d05cfabca3` — CI #235 (`52105374727`) passed; local MSVC 31/31, GCC 30/30, Clang 30/30, header self-containment, and clean `git diff --check`. Final PR head `34e734ee6e30dc15a0472d0bbe674e30ffacd2c4` — CI #238 (`52110802293`) passed on Windows and Linux.
- [x] **2A-002 — `SampleBank` memory-budget integration; formally accepted and merged 2026-12-28 via PR #45** (implementation branch `feature/kse-phase2-2a002-samplebank-memory-budget`, base `c876a366ce25c0bcb4e01bf8f24820c228fbea0a`; final code HEAD `6ff4abcdcb4275c570250693a7217f7079313b77`; final documentation/handoff correction HEAD `b936544e6052b273ef3e5998c66471d22523522f`; squash merge to `main`: `1449c6e00be30c61c3b4348ae109c96c895f3ee6`). Integrated `GlobalAudioMemoryBudget` and `BudgetReservationGuard` into `SampleBank` and `load_sample_bank()`; reserved temporary `MetadataAndSelector` + `DecoderScratch` before preflight allocations and full retained `MetadataAndSelector` + `SampleRamAndPreload` before retained allocations; implemented canonical `PhysicalAssetKey` deduplication (normalized `/` separators, UTF-8 validation, Windows `CompareStringOrdinal` UTF-8-to-UTF-16 case-insensitive identity with explicit API-failure handling and checked allocation-free heapsort abort, POSIX case-sensitive identity, alias-aware `matches_manifest()`, and preserved per-zone `zone_sample_path()` provenance); added deterministic Windows comparison API-failure regression; enforced the `256 MiB` decoded per-instrument cap; implemented bounded streaming WAV parsing/decoding with public metadata validation and mutation detection; verified move ownership and failure rollback.
  - **Exact final PR-head CI #247** ([52234660193](https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/52234660193)): Windows CTest `31/31` and Linux CTest `30/30` passed. Documentation-only synchronization CI #246 ([52233889467](https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/52233889467)) also passed on Windows and Linux.
  - **Local verification (separate from GitHub CI):** MSVC `31/31`, GCC `30/30`, Clang `30/30`; GCC/Clang public-header self-containment checks passed; `git diff --check` clean.
  - **Independent review:** passed, including Windows Unicode path identity, comparison API failure propagation, checked sorting/grouping, and deterministic rollback regression.
  - **Merge status:** PR #45 merged; `main` is at `1449c6e00be30c61c3b4348ae109c96c895f3ee6`. CI #248 for the merge commit was running at the time of this Ledger update; see current live GitHub state before relying on its result.
- [ ] Implement fixed-capacity DFD rings, worker-only file/decode/cache operations, cancellation/retirement handshake, exact preload-to-stream/loop frame continuity and bounded starvation behavior.
- [ ] Implement immutable runtime-package publication and off-RT epoch reclamation for consecutive instrument switches.
- [ ] Add deterministic offline/streaming reference-parity tests, memory and performance measurements, and cross-compiler/CI coverage.

### Phase 3 — Complete reusable sampler and Synthage-like processing capabilities
- Close measured gaps in per-voice envelopes/modulation, filter behavior, group processing, EQ, dynamics, sends, convolution/reverb, stereo delay, master processing and instrument-specific event behavior.
- Separate common engine capabilities from per-instrument configuration and special behavior.
- Keep implementation reviewable in phases, with tests, performance evidence and explicit implementation authorization for newly scoped work.

### Phase 4 — Library and application integration
- Integrate the catalog, category browser, instrument selection, loading, presets/state and mixer with the reusable engine.
- Validate representative instruments from different categories, not only CFX.
- Keep UI/application code separated from the real-time audio core.

### Phase 5 — Consolidated quality and parity evaluation
- Run broad mapping, velocity, articulation, sample-streaming, DSP, routing, stability, CPU, memory and latency tests.
- Produce controlled reference renders for selected representative instruments, including the CFX Premium reference.
- Schedule comprehensive human listening at major integration gates rather than after every small implementation task.
- Use results to prioritize the next correction cycle; do not claim exact Synthage parity without evidence.

### Continuous engineering checks (all phases)
- Run relevant unit, integration, regression, cross-compiler and CI tests during implementation.
- Keep automated verification separate from physical-device verification and human listening.
- A failed automated check blocks the affected change; a passing automated check does not establish sound-quality parity.

**Current immediate next action:** Begin the next accepted Phase 2 increment: schema v2 manifest types, parser/validation, five-state parameter semantics (`Configured`, `Disabled`, `Absent`, `Unsupported`, `Unknown`), and schema v1 compatibility, following the accepted R4 design. 2A-002 (`SampleBank` memory-budget integration) was formally accepted and merged via PR #45; squash merge `1449c6e00be30c61c3b4348ae109c96c895f3ee6` is now on `main`. The user granted standing authorization on 2026-12-27 for subsequent KSE implementation increments within accepted architecture/design constraints, without repeated per-increment authorization. New architectural decisions or material scope expansions still require documented review. DFD streaming and runtime-package reclamation remain later Phase 2 increments. PR #40 (`KSE-007d`) remains separate, open, and untouched.

## 11. Current overall project assessment

- **Portable sampler/DSP foundation:** mature and substantially advanced through KSE-001–KSE-006, including offline rendering, resampling, voice processing, filters, group/bus routing, EQ, dynamics, auxiliary sends and offline convolution.
- **Live Windows host:** KSE-007a–007c are recorded as merged; KSE-007d remains in progress in PR #40, open/draft/unmerged at the last live GitHub check. Do not merge before its own verification and formal milestone acceptance.
- **Synthage CFX Premium reference parity:** materially unfinished. Full mapping and configuration evidence is incomplete; corrected test fixture covers only a small MIDI-60 subset; exact KSP/damper behavior, amplifier/modulation parity, full effects/sends behavior and controlled A/B evidence remain gaps.
- **Full multisample library:** Phase 1 inventory is complete (`20,074` referenced WAV files reconciled `1:1` on disk, `20.982 GiB`, `0` missing/orphaned/invalid headers, `278` non-empty groups across `12` categories), while Kontakt/KSP internals (`UNKNOWN`) and usage/distribution-rights clearance remain open before packaging. Phase 2 R4 architecture is accepted and production implementation is authorized; usage/distribution-rights clearance remains a separate release/redistribution gate.
- **Product UI and mobile backends:** category-based instrument browser/mixer and Android backend remain future product work. The revised product goal requires the UI to browse a multi-instrument library rather than a CFX-only preset.
- **Overall conclusion:** Kestrel has a strong audio-engine foundation, but the reusable Synthage-like instrument platform, complete library integration and close sound-quality target remain materially unfinished. Do not assign an arbitrary completion percentage without an explicit weighted metric.

## 12. Documentation and continuity status

- Phase 0 product-vision/documentation reconciliation was merged via PR #41 on 2026-12-27 (squash merge `f3f53b2c6e94e684a772a14655c3a74b2db60b8e`).
- The default-branch versions of Ledger Revision 1.3, README, ROADMAP, root `AGENTS.md`, session handoff and new-session startup prompt were fetched and verified after merge.
- The Ledger remains the canonical decision/evidence record; the handoff remains the operational snapshot; README and roadmap are navigational summaries.

## 13. Agent continuity protocol

- At session start, read `AGENTS.md`, `docs/KSE_PROJECT_LEDGER.md`, and `docs/KSE_SESSION_HANDOFF.md`; then inspect the actual repository state, branches, PRs, CI and relevant worktrees.
- State the product objective, verified current state, unresolved blockers and next authorized task before making changes.
- Do not assume a new chat has inherited prior context. If the handoff is stale or conflicts with GitHub, verify and update it before proceeding.
- At task end, update the Ledger for durable decisions/evidence and update the Session Handoff for the latest operational state. Keep the copyable startup prompt aligned.
- Keep the root `AGENTS.md` short and stable; put evolving project facts in the Ledger and Handoff.

## 14. Ledger update protocol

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

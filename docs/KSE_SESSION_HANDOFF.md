# Kestrel-Sampler-Engine — Session Handoff

**Updated:** 2026-12-27 (Asia/Manila)  
**Purpose:** concise startup snapshot for a new agent/session. This file is operational context, not a replacement for the canonical Ledger.

## Read first

1. `AGENTS.md` — mandatory agent rules.
2. `docs/KSE_PROJECT_LEDGER.md` — canonical purpose, evidence, decisions, milestone state and authorization record.
3. This file — current handoff.
4. `docs/ROADMAP.md` — high-level roadmap.

Then verify live GitHub state and relevant local worktrees before acting.

## Product objective

Build a reusable, Synthage-like multisample virtual-instrument platform and application. Users should browse instrument categories, select instruments from a large sample library and play them through a common sampler/DSP engine with instrument-specific mappings, articulations, modulation, effects and routing.

The Kontakt mapping export for `Synthage_Test_Extract` reports 356 groups, 38,274 zones and 20,074 unique sample references overall. Phase 1 inventory and reconciliation (2026-12-27) confirmed all 20,074 referenced WAV files are physically present (`20.982 GiB`, `0` missing, `0` orphaned, `0` ambiguous references, `0` duplicate basenames, `0` structurally invalid WAV headers); complete per-instrument Kontakt/KSP configuration (`UNKNOWN` fields) and usage/distribution-rights review remain open. CFX Premium is the first deep reference instrument, not the product boundary. The sound goal is to approach Synthage as closely as evidence and engineering constraints allow, not to promise exact copying.

## Verified repository/PR snapshot at handoff

- Repository: `natoymahalfifty1/Kestrel-Sampler-Engine`; default branch: `main` (`105f778725c9db14657423168cec51fc13f07f07`, via PR #42 squash merge).
- PR #40: KSE-007d Windows host/diagnostics; OPEN, Draft, unmerged at the last live check. Do not merge before its own verification and formal user acceptance.
- PR #41 (`f3f53b2c6e94e684a772a14655c3a74b2db60b8e`) and PR #42 (`105f778725c9db14657423168cec51fc13f07f07`) are merged on `main`.
- Active Phase 2 implementation branch `feature/kse-phase2-production-implementation` (`6` ahead / `0` behind `main`), PR #43 (Open, Draft, Unmerged, HEAD `29848e5d539405fc34040c9188592db84ebf6f61`): **2A-001 GlobalAudioMemoryBudget Foundation** implemented (pending formal user acceptance). Latest exact-head CI run #237 (`52109066501`) on documentation-only commit `29848e5d539405fc34040c9188592db84ebf6f61` passed on Windows & Linux (`build-and-test`, `windows-build-and-test`); prior documentation sync `0e4928bc79da97c4bf970ca085c00e073fde8ae5` passed CI run #236 (`52107383165`). Production-code commit `8372436d2a8fcd71a25d954cd8e839d05cfabca3` passed CI run #235 (`52105374727`) plus local MSVC 31/31, GCC 30/30, Clang 30/30, header self-containment checks, and `git diff --check`. Independent review corrections applied: (1) removed `BudgetReservationGuard::dismiss()` in favor of move-based ownership transfer, (2) scoped `find_package(Threads REQUIRED)` / `Threads::Threads` to `kestrel_global_audio_memory_budget_tests`, and (3) added `static_assert(std::atomic<std::size_t>::is_always_lock_free)`.
- KSE-007a/#37, KSE-007b/#38 and KSE-007c/#39 are recorded as merged. Verify latest GitHub state before relying on this snapshot.

## Existing technical context

- Portable sampler/DSP foundation through KSE-006 is substantially advanced.
- DSP-003 SVF, DSP-004 routing, DSP-005 EQ/compressor, DSP-006 auxiliary sends and DSP-007 convolution have completed/accepted work; consult the Ledger for precise boundaries and evidence.
- KSE-007d has physical Windows audio startup confirmation through earphones, but some physical MIDI/device and human listening checks remain outstanding.
- The corrected CFX MIDI-60 harness fixture covers only two normal velocity layers and two damper layers for one key. It is not full 88-key × nine-layer verification and does not demonstrate Synthage parity.
- The user previously reported the Kestrel CFX sound was far from Synthage; this is a user listening observation, not a full controlled A/B diagnosis.

## Current active task

**Phase 1 — Full Sample-Library and Instrument Inventory: COMPLETE (2026-12-27).**

**Phase 2 — Universal instrument model, memory governance and DFD streaming: DESIGN ACCEPTED; PRODUCTION IMPLEMENTATION AUTHORIZED (2026-12-27).**

- The `20,074` file/reference reconciliation was executed against `D:\Synthage WAV Test\Synthage_Mapping_Export.json` (`356` groups, `278` non-empty, `38,274` zones) and `D:\Synthage WAV Test\Synthage_Test_Extract Samples` (`20,074` `.wav` files, `20.982 GiB`, `148.55` hours, `115` SHA-256 duplicate two-file pairs / `50.36 MiB`).
- **Fresh R4 strict full-library audit (2026-12-27):** the corrected `audit_library.ps1 -FailOnDuplicateBasename -FailOnInvalidWav` was run against the local mapping export and all `20,074` physical WAVs using Windows PowerShell 5.1 (PowerShell 7 `pwsh` unavailable on the workstation); exit code `0`. Results: `20,074` unique references, `20,074` physical WAV files, `0` duplicate basenames, `0` ambiguous references, `0` missing references, `0` orphaned files, `0` structurally invalid WAV headers, `115` duplicate SHA-256 pairs / `115` extra files, `22,528,828,106` bytes (`20.982 GiB`), `6,193,773,522` frames, `148.55` audio hours, `356` groups, `38,274` zones, `7,246` shared samples, `5,736` looped zones, `0` multi-loop zones and `26` fade zones. See `docs/KSE_PHASE1_SAMPLE_LIBRARY_INVENTORY.md` §8. WAV validation is structural/header validation, not full PCM-frame decoding.
- Phase 2 Revision R4 adds `tools/phase2_design/test_dfd_design_contracts.ps1`, a specification-level synthetic model for Open-request cancellation and exact preload/stream/ring/loop frame-index continuity. Windows CI reports `PASS (6 specification-level synthetic checks)`. It does not execute or verify a production C++ DFD implementation.
- Full report: `docs/KSE_PHASE1_SAMPLE_LIBRARY_INVENTORY.md`.
- **Implemented in 2A-001 (pending formal user acceptance):** Standalone five-pool `GlobalAudioMemoryBudget` (`492 MiB` ceiling, `kSingleInstrumentPreloadMaxBytes = 256 MiB` defined, `std::atomic<std::size_t>::is_always_lock_free`) and `BudgetReservationGuard` move-only RAII rollback (ownership transferred by move; no `dismiss()`).
- **Next proposed implementation increment:** **2A-002 `SampleBank` memory-budget integration** (including runtime enforcement of the 256 MiB per-instrument preload limit). Schema v2 manifest parser/validation and DFD worker/stream-ring/cancellation/epoch-reclamation implementation remain pending. PR #40 (`KSE-007d`) and PR #43 (`2A-001`) remain open/draft/unmerged.

## Workflow rules

- Run automated tests and regression checks continuously as relevant.
- Schedule full human listening and matched-loudness A/B comparisons at major integration gates, not after every small task.
- Keep technical tests, device checks and human listening distinct.
- No blanket authorization beyond the accepted Phase 2 R4 scope is implied; separately scoped DSP/platform work remains subject to design and authorization gates.
- Obtain explicit authorization for newly scoped implementation after requirements/design review.
- Preserve all unrelated work and local assets.

## End-of-session closeout

Update the Ledger for durable facts and decisions. Update this handoff with the verified branch/PR/commit, tests, current blockers and next authorized task. Keep this file short enough to serve as a quick startup document.

# Agent Instructions — Kestrel Sampler Engine

These instructions apply to every AI coding agent or assistant working in this repository.

## Product mission

Build a reusable, Synthage-like multisample virtual-instrument platform and application. Users should browse instrument categories, choose instruments from a large multisample library, and play them through a common sampler/DSP engine with per-instrument mappings, articulations, modulation, effects and routing.

The project is not limited to CFX Premium. Phase 1 inventory (2026-12-27) reconciled the Synthage_Test_Extract mapping export against the configured local WAV collection: 20,074 unique sample references matched 20,074 physical WAV files. The strict audit reported zero duplicate basenames, ambiguous references, missing references, orphaned files and structurally invalid WAV headers. This is structural container/header validation, not a claim that every PCM frame was decoded or every Kontakt/KSP behavior was reconstructed. The export represents one Kontakt instrument with 356 groups and 38,274 zones; 278 non-empty groups must not be treated as 278 verified standalone instruments. Provenance and usage/distribution rights must be resolved before packaging or redistribution. CFX Premium is the first deep reference instrument, not the product boundary.

The sound target is to approach Synthage's sound and behavior as closely as evidence, source assets and engineering constraints permit. Do not promise exact replication or claim parity without controlled evidence.

## Mandatory startup sequence

Before making recommendations, edits, commits or tool actions for KSE:

1. Read `docs/KSE_PROJECT_LEDGER.md` for the durable purpose, decisions, evidence, status and authorization record.
2. Read `docs/KSE_SESSION_HANDOFF.md` for the current operational snapshot.
3. Read `docs/ROADMAP.md` for the high-level work sequence.
4. Inspect the live GitHub repository, open PRs, branch heads, CI and relevant local worktrees. Do not assume documented statuses remain current.
5. State the product objective, verified current state, unresolved blockers and next authorized action before implementation.

If a required document is missing, stale or contradictory, reconcile facts and update the documentation before unrelated implementation. For a new ChatGPT conversation, use `docs/KSE_NEW_SESSION_START_PROMPT.md`; do not assume ChatGPT automatically inherits repository or prior-session context.

## Non-negotiable safeguards

1. Do not inspect, patch, rebuild or depend on the Inpraise APK/Smali/Kotlin/Java code in this project.
2. Do not ask for or assume the existence of original Inpraise native source.
3. Do not commit Synthage WAV/NCW files, NKI files, Kontakt binaries, extracted library archives or the full proprietary KSP source.
4. Use forensic findings as behavioral observations, not as permission to copy third-party implementation code.
5. Never claim a build, test, device run or sound-quality result passed without actual command output/evidence.
6. Keep each milestone small, independently testable and documented.
7. Do not make DSP or mapping changes solely by ear without preserving a reference render and test case.
8. Preserve unrelated worktrees, build outputs and user-created assets. Never force-push, reset, clean or discard unrelated changes.
9. Verify applicable usage/distribution rights before packaging or redistributing extracted sample assets.
10. Distinguish proposals, design acceptance, implementation authorization, technical completion and formal milestone acceptance.
11. Do not merge milestone PRs until the user formally accepts the milestone. Routine documentation PRs may be merged only after their diff and checks are verified.

## Architecture constraints

- C++20 portable core; no platform API calls in the core.
- Real-time audio callback must not allocate, block on a mutex, access files, or perform unbounded work.
- Disk streaming, decoding, resampling preparation and cache eviction belong on worker threads.
- Publish immutable sample/zone data to the audio thread using bounded, explicitly owned structures.
- Expose platform audio and MIDI through interfaces. Windows desktop is the first live-device target; Android is a later backend.
- Use the same render path for live playback and offline rendering.
- Keep sample-rate conversion, interpolation and DSP stages explicit and unit-tested.
- Keep UI/application code separate from the real-time audio core.
- Do not claim exact Synthage/Kontakt parity until controlled comparisons and appropriate listening evidence support the claim.

## Work and testing policy

- Continue relevant unit, integration, regression, cross-compiler and CI tests during every implementation task.
- Avoid repeating full human listening tests after every small task. Reserve comprehensive matched-condition A/B listening for major integration gates.
- Keep automated tests, physical-device verification and human listening separately labelled.
- A passing build, test suite or non-zero audio render is not proof of sound-quality parity.
- Do not implement a subsystem merely because it appears in a gap list. Confirm requirements, dependencies, architecture and authorization.
- Do not silently expand an existing milestone's scope.

## Required implementation workflow

- Read the relevant design documents before modifying code.
- State assumptions and unresolved questions.
- Add or update tests with each behavior change.
- Run CMake configure, build and CTest as applicable; report exact commands and results.
- Record performance measurements separately from correctness tests.
- Before Git operations, verify repository, branch, base, diff, tests, CI and mergeability.

## Required closeout

After every meaningful task:
- Update `docs/KSE_PROJECT_LEDGER.md` with durable decisions, evidence, test results, authorizations, limitations and the next authorized action.
- Update `docs/KSE_SESSION_HANDOFF.md` with the latest operational state, exact branch/PR/commit, tests, blockers and next task.
- Keep `README.md` and `docs/ROADMAP.md` as concise navigational summaries, not competing sources of truth.
- Report exactly what was and was not verified.

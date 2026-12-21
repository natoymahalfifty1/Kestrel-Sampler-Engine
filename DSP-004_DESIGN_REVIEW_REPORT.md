# KSE-006 DSP-004 — Group/Bus Routing & Per-Group/Per-Bus SVF Design Review Report

**Status:** `FORMALLY ACCEPTED — Revision R10 (R10 Independent Review PASS; User Accepted All Five Architecture Decisions on 2026-12-21; DSP-004 Implementation Authorized)`
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`
**Verified remote `origin/main` SHA:** `5fe81ced6c09d11d82db05d6703ed6b4a1a56a92` (merged PR #25, `DSP-003`)
**Local checkout:** `feature/kse-006-dsp-003-svf` @ `3cfc48efbf76270b31694a133cc0837081cc72ab` (merged into `origin/main` at `5fe81ce`; only untracked `build-win-release/` present before this report).
**Design-only workflow gate (historical):** Revisions R0–R10 were strictly design-only prior to formal acceptance. On 2026-12-21, R10 passed independent design review, the user formally accepted all five architecture decisions, and DSP-004 implementation was explicitly authorized on branch `feature/kse-006-dsp-004-group-bus-routing` (PR #26).

---

## Revision History

| Revision | Date | Findings Addressed | Sections Modified | Status |
|---|---|---|---|---|
| **R0 (Initial)** | 2026-12-21 | Initial architecture audit, routing topology, memory analysis, `BUS-01`–`BUS-21` test matrix. | All | Superseded by R1 |
| **R1** | 2026-12-21 | `R1-01`–`R1-12` (group filter config, `VoiceRoutingState`, group/bus filter tails, muted-bus policy, `LB-5`, golden rigor, `BusDefinition` ownership, deterministic order, memory budget, SVF perf, schema-v1 rules, `BUS-01`–`BUS-28`). | §1–§11 | Superseded by R2 |
| **R2** | 2026-12-21 | **`R1-13`** (complete API/type/ownership/thread/validation contracts & exact function signatures); **`R1-14`** (exact bus gain & stereo balance pan math, order, table, silent-channel isolation); **`R1-15`** (expanded test matrix `BUS-29`–`BUS-33` for manifest, precedence, static filter validation, gain/pan, leakage proof); **`R1-16`** (reconciled lazy bus filter state allocation: `16,384` / `40,960` / `270,336 B` all-disabled; logical payload vs. heap clarification; separate `BusRoutingPlan` off-RT memory accounting). | §4–§9, §10 | Superseded by R3 |
| **R3** | 2026-12-21 | **`R2-17`** (complete RT-safe `render_active_voices_routed()` contract, exact buffer addressing, clearing ownership, 6 routing cases incl. stealing & release articulation); **`R2-18`** (reconciled `BusRoutingPlan` memory to `256 + 3,072 + 224 = 3,552 B` everywhere + `static_assert`s for `StaticFilterConfig`/`ResolvedBusConfig`); **`R2-19`** (exact `use_legacy_fast_path` boolean predicate distinguishing Cases A, B, and C for `0`-ULP guarantee). | Rev History, §5.D, §5.E, §5.G, §5.H, §9 | Superseded by R4 |
| **R4** | 2026-12-21 | **`R3-20`** (reconciled `config.enabled` inside `build_bus_routing_plan()` vs. `config.bus_config.enabled` at `OfflineRenderConfig` caller); **`R3-21`** (complete runtime buffer/state/plan-consistency validation contract before any mutation + `BUS-34` test). | Rev History, §5.E, §5.G, §5.H, §7 | Superseded by R5 |
| **R5** | 2026-12-21 | **`R5-22`** (complete `BusRoutingPlan` content validation + safe `has_pending_mixer_tail()` contract on malformed plan/state); **`R5-23`** (explicit two-pass voice-routing preflight with zero mutation before all slots pass); **`R5-24`** (complete 14-value `PlaybackErrorCode → RenderErrorCode` mapping table + separate `BusMixerErrorCode → RenderErrorCode` table); **`R5-25`** (canonical `has_pending_mixer_tail(plan, state)` argument order everywhere); expanded `BUS-34`, updated all `BUS-01`–`BUS-34` refs, fixed `VoiceRoutingState` comment (`bus_mixer.hpp`). | Rev History, §4.3, §5.G, §5.H, §7, §9, §11 | Superseded by R6 |
| **R6** | 2026-12-21 | **`R6-26`** (paired `SampleCursor` / `VoiceRoutingState` identity invariant across States A–D, explicit snapshot activity/slot/VoiceId validation, unified Pass 2 replacement predicate, single-thread snapshot stability contract); **`R6-27`** (exact `ResolvedBusConfig` domain validation: `linear_gain ∈ [kMinBusLinearGain, kMaxBusLinearGain]`, `pan_gain_l/r ∈ [0, 1]`, `max(pan_gain_l, pan_gain_r) == 1.0F`, zero RT `pow()`); added **`BUS-35`**; updated all refs to `BUS-01`–`BUS-35`. | Rev History, §4.2, §5.F, §5.G, §5.H, §7, §9, §11 | Superseded by R7 |
| **R7** | 2026-12-21 | **`R7-28`** (canonical off-RT `double → float` bus gain conversion `static_cast<float>(std::pow(10.0, static_cast<double>(gain_db) / 20.0))` with exact verified IEEE-754 bounds `1.58489311e-5F` / `0x3784F352` and `15.8489323F` / `0x417D953A`); **`R7-29`** (expanded Pass 1 preflight to cover candidate `initialize_sample_cursor()`, existing-voice cursor/binding validation, active/enabled filter-state finiteness, `VoiceEngine`+`SampleBank`+plan immutability contract, and explicit non-transactional runtime sample-data fault policy); added **`BUS-36`**; updated all refs to `BUS-01`–`BUS-36`. | Rev History, §5.F, §5.G, §5.H, §6, §7, §9, §11 | Superseded by R8 |
| **R8** | 2026-12-21 | **`R8-30`** (explicit `VoiceFilterState` identity & lifecycle matching DSP-003 `src/sample_cursor.cpp`, stale filter state reset without rejecting stale NaN/Inf); **`R8-31`** (shared non-mutating `validate_enabled_mixer_filter_states()` preflight across `render_active_voices_routed()`, `mix_and_process_buses()`, and `has_pending_mixer_tail()`); **`R8-32`** (strengthened State B `SampleCursor` numeric domains: `linear_gain >= 0.0F`, `pan ∈ [-1.0F, +1.0F]`); fixed Pass 1 "reads only, zero mutations" wording; added **`BUS-37`–`BUS-39`**; updated all refs to `BUS-01`–`BUS-39`. | Rev History, §4.2, §5.G, §5.H, §6, §7, §9, §11 | Superseded by R9 |
| **R9** | 2026-12-21 | **`R9-33`** (replaced ambiguous `BUS-37(C)` integrator persistence claim with deterministic continuous-vs-segmented rendering equivalence, bit-for-bit output & final integrator parity, and retained `voice_id` across block boundaries); **`R9-34`** (selected **Option A**: self-contained bounds-safe public `validate_enabled_mixer_filter_states()` checking counts, vector sizes, and flags before dereferencing any integrator, returning exact `BusMixerErrorCode` with zero mutation and muted-bus exclusion); clarified Pass 1 zero persistent/shared mutation vs. stack-local `SampleCursor candidate{}` writes; added **`BUS-40`**; updated all refs to `BUS-01`–`BUS-40`. | Rev History, §5.G, §5.H, §6, §7, §9, §11 | Superseded by R10 |
| **R10** | 2026-12-21 | **`R9-35`** (strengthened `BUS-37(C)` to explicitly require `filter_config.enabled == true`, `filter_states.size() == engine.max_voices()`, non-zero sample-bank input, unchanged `voice_id` at every block boundary, `0`-ULP continuous-vs-segmented parity, and proof that at least one relevant integrator changed from its initial seeded value). | Rev History, §7 (`BUS-37`) | **R10 Independent Review PASS; Formally Accepted (2026-12-21); Implementation Authorized** |

### R10 Finding-Resolution Table (`R9-35`)

| Finding | Sections Modified | Exact Resolution | Remaining Unresolved |
|---|---|---|---|
| **R9-35** — `BUS-37(C)` must explicitly exercise an enabled voice filter | §7 (`BUS-37`) | Strengthened `BUS-37(C)` to require `filter_config.enabled == true` (valid config), `filter_states.size() == engine.max_voices()`, matching active `VoiceId` on `SampleCursor` and `VoiceFilterState`, finite non-zero seeded integrators, valid `SampleBank` binding with deterministic non-zero input, continuous vs. multi-block segmented runs with identical rendering parameters, `0`-ULP output and final integrator parity, retained `VoiceFilterState.voice_id` at every boundary, zero inter-block reset, and explicit assertion that at least one relevant integrator changed from its seeded initial value. | None |

### R9 Finding-Resolution Table (`R9-33`–`R9-34`)

| Finding | Sections Modified | Exact Resolution | Remaining Unresolved |
|---|---|---|---|
| **R9-33** — `BUS-37(C)` existing filter-state continuity criterion | §7 (`BUS-37`) | Replaced ambiguous "persists integrators bit-for-bit across blocks" with deterministic continuous-vs-segmented reference comparison: two identical seeded `VoiceEngine`/`SampleCursor`/`VoiceFilterState`/bank setups, one rendered continuously and one over multiple consecutive blocks, asserting bit-for-bit equal output frames, bit-for-bit equal final `VoiceFilterState` integrators, unchanged `voice_id` at every block boundary, and zero reset between blocks. | None |
| **R9-34** — Public shared validator safety contract | §5.G, §5.H, §6, §7 (`BUS-40`) | Selected **Option A (Self-contained bounds-safe public validator)** for `validate_enabled_mixer_filter_states(plan, state)`: validates `group_count`/`bus_count`, `group_filters.size()`, `buses.size()`, `any_group_filter_enabled`/`any_bus_filter_enabled` consistency, `group_states.size()` when enabled, and `bus_states.size()` when enabled **before** dereferencing any integrator; excludes muted bus states; returns exact `BusMixerErrorCode` (`InvalidBufferSize` / `NonFiniteOutput`) with zero state/output mutation, zero allocations, and bounded `O(group_count + bus_count)` loops. Added **`BUS-40`**. | None |

### R8 Finding-Resolution Table (`R8-30`–`R8-32`)

| Finding | Sections Modified | Exact Resolution | Remaining Unresolved |
|---|---|---|---|
| **R8-30** — `VoiceFilterState` identity & lifecycle | §4.2, §5.H, §7 | Explicitly matched DSP-003 `src/sample_cursor.cpp`: Pass 1 validates integrators only when `filter_states[slot].voice_id == current_id` (reusable state); stale `voice_id != current_id` is scheduled for reset in Pass 2 (old non-finite values ignored); States A/C always reset and assign `voice_id = current_id`; State B with stale filter ID resets and assigns `current_id`; inactive clears to `VoiceFilterState{}`; disabled never accesses `filter_states`. Added **`BUS-37`**. | None |
| **R8-31** — Group/bus filter-state preflight on every RT entry point | §5.G, §5.H, §6, §7 | Defined shared bounded, allocation-free, `noexcept` helper `validate_enabled_mixer_filter_states(plan, state)` invoked by `render_active_voices_routed()`, `mix_and_process_buses()`, and `has_pending_mixer_tail()`. Checks all enabled group filters and all non-muted enabled bus filters (muted bus filters skipped/uninspected) before any buffer clear or state mutation. `has_pending_mixer_tail()` treats non-finite required state as invalid and returns `false` immediately. Added **`BUS-38`**. | None |
| **R8-32** — Existing `SampleCursor` numeric domain | §5.H, §7 | Strengthened State B validation to require finite non-negative `position_frames`, `phase_increment`, and `linear_gain`, and finite `pan ∈ [-1.0F, +1.0F]`. No unsupported upper bound imposed on `linear_gain` or `position_frames`. Added **`BUS-39`**. | None |

### R7 Finding-Resolution Table (`R7-28`–`R7-29`)

| Finding | Sections Modified | Exact Resolution | Remaining Unresolved |
|---|---|---|---|
| **R7-28** — Float32 gain conversion & boundary inconsistency | §5.F, §5.G, §5.H, §7 | Switched canonical off-RT conversion to `static_cast<float>(std::pow(10.0, static_cast<double>(gain_db) / 20.0))` and empirically verified exact endpoint bits on GCC `15.2.0` & Clang `21.1.8`: `kMinBusLinearGain = 1.58489311e-5F` (`0x3784F352`) and `kMaxBusLinearGain = 15.8489323F` (`0x417D953A`). Zero RT `pow()`. MSVC endpoint parity check included in **`BUS-36`**. | MSVC runtime endpoint check deferred to implementation (`BUS-36`) |
| **R7-29** — Complete voice initialization preflight | §5.H, §6, §7 | Expanded Pass 1 to run `initialize_sample_cursor(candidate, snapshot, bank, velocity_config)` on a **temporary local** `SampleCursor candidate{}` for States A/C (never mutating real `cursors[slot]`), validate existing-voice cursor numerics/bindings for State B, validate finite integrator state in reused active `VoiceFilterState` and enabled group/bus `StereoFilterState` entries, document `VoiceEngine`+`SampleBank`+plan immutability, and distinguish deterministic Pass 1 failures from fatal non-transactional runtime sample-data faults (`NonFiniteSample`/`NonFiniteOutput`). Added **`BUS-36`**. | None |

### R6 Finding-Resolution Table (`R6-26`–`R6-27`)

| Finding | Sections Modified | Exact Resolution | Remaining Unresolved |
|---|---|---|---|
| **R6-26** — `VoiceRoutingState` / `SampleCursor` identity consistency | §4.2, §5.H, §7 | Defined exact Pass 1 per-slot identity invariant (`snapshot->active`, `snapshot->slot_index == slot_index`, `snapshot->voice_id == current_id`, `cursors[slot].voice_id == voice_routing[slot].voice_id`) covering States **A** (first activation `0/0`), **B** (existing voice matching `group_index`), **C** (legitimate hard-cut steal with matching old ID), and **D** (mismatch → `InvalidCursorState`). Unified Pass 2 replacement predicate refreshes both `SampleCursor` and `VoiceRoutingState`. Documented single-thread `VoiceEngine` stability between Pass 1 and Pass 2. | None |
| **R6-27** — `ResolvedBusConfig` gain & pan domain validation | §5.F, §5.G, §5.H, §7 | Expanded `validate_plan_and_state()` (shared by `render_active_voices_routed()`, `mix_and_process_buses()`, and `has_pending_mixer_tail()`) to check `linear_gain ∈ [kMinBusLinearGain, kMaxBusLinearGain]` (`10^(-96/20)`..`10^(+24/20)` precomputed `constexpr` float constants, zero RT `pow()`), `pan_gain_l/r ∈ [0.0F, 1.0F]`, and `max(pan_gain_l, pan_gain_r) == 1.0F`. Added **`BUS-35`**. | None |

### R5 Finding-Resolution Table (`R5-22`–`R5-25`)

| Finding | Sections Modified | Exact Resolution | Remaining Unresolved |
|---|---|---|---|
| **R5-22** — Complete `BusRoutingPlan` content validation | §5.G, §5.H, §7 | Required content validation of every `group_to_bus[g] < bus_count`, exact match of `any_group_filter_enabled`/`any_bus_filter_enabled` against array flags, exact array dimensions, overflow-checked multiplication, and filter/resolved-bus state consistency across `render_active_voices_routed()`, `mix_and_process_buses()`, and `has_pending_mixer_tail()`. Defined safe `false` (no-access) behavior for `has_pending_mixer_tail()` on malformed plan/state and documented plan immutability note. | None |
| **R5-23** — Two-pass voice-routing preflight | §5.H, §4.2, §7 | Replaced per-slot mid-render `group_index`/`bus_index` validation with **Pass 1 (Preflight — zero mutation)** across all `max_voices` slots and **Pass 2 (Rendering — mutation permitted only after Pass 1 succeeds)**. Defined exact `PlaybackErrorCode::InvalidCursorState` return for invalid snapshot, `VoiceId` mismatch, stale sidecar, or out-of-range route. | None |
| **R5-24** — Complete `PlaybackErrorCode → RenderErrorCode` mapping | §5.H | Added explicit mapping table covering all **14** values of `PlaybackErrorCode` (`None` + 13 errors, verified against `sample_cursor.hpp:23-38`) using only existing `RenderErrorCode` values (`offline_renderer.hpp:25-37`), with rationale. Kept separate complete `BusMixerErrorCode → RenderErrorCode` table and removed duplicate block. | None |
| **R5-25** — `has_pending_mixer_tail()` argument order | §4.3 | Corrected both call examples in §4.3 to canonical **`has_pending_mixer_tail(plan, state)`** matching §5.G declaration. | None |

### R4 Finding-Resolution Table (`R3-20`–`R3-21`)

| Finding | Sections Modified | Exact Resolution | Remaining Unresolved |
|---|---|---|---|
| **R3-20** — Fast-path configuration reference | §5.E | Separated contexts explicitly: inside `build_bus_routing_plan(manifest, config)` the field is **`config.enabled`** (`BusMixerConfig::enabled`); at the `OfflineRenderConfig` caller the field is **`config.bus_config.enabled`**. Preserved Cases A, B, C and exact `0`-ULP legacy behavior. | None |
| **R3-21** — Complete runtime buffer & state validation | §5.G, §5.H, §7 | Added full pre-mutation validation contract covering `filter_states`, `voice_routing`, `group_left`/`group_right`, `bus_left`/`bus_right`, `group_states`/`bus_states`, `frame_count <= block_size`, `out_left`/`out_right` equality, and `BusRoutingPlan`/`BusMixerState` consistency with overflow-checked multiplication and exact `PlaybackErrorCode`/`RenderErrorCode` mappings. Added **`BUS-34`**. | None |

### R3 Finding-Resolution Table (`R2-17`–`R2-19`)

| Finding | Sections Modified | Exact Resolution | Remaining Unresolved |
|---|---|---|---|
| **R2-17** — Voice-to-mixer rendering contract | §5.H, §5.G, §9 | Added complete RT-safe `render_active_voices_routed()` signature (declared in `bus_mixer.hpp`, keeping `sample_cursor.hpp` untouched & DAG acyclic), flat buffer addressing (`group_index * block_size + frame_index`, `bus_index * block_size + frame_index`), per-block clearing ownership, `group_index`/`bus_index` bounds checks, `VoiceId` steal reset, release-articulation routing, and all 6 mode behaviors. Legacy `render_active_voices_block()` remains unchanged verbatim. | None |
| **R2-18** — Memory accounting reconciliation | Rev History, §5.D, §5.G | Corrected stale `≤ 4,352 B` reference in R2 table to exact **`256 + 3,072 + 224 = 3,552 B`** everywhere; added `sizeof` formulas and `static_assert`s for `StaticFilterConfig` (`12 B`), `ResolvedBusConfig` (`28 B`), `VoiceRoutingState` (`16 B`), and `StereoFilterState` (`32 B`). | None |
| **R2-19** — Exact legacy fast-path predicate | §5.E | Defined the complete 8-condition `use_legacy_fast_path` boolean predicate and explicitly separated Cases **A** (`bus_config.enabled == false`), **B** (mixer enabled, neutral config qualifies for fast path), and **C** (mixer enabled, genuine processing required). | None |

### R2 Finding-Resolution Table (`R1-13`–`R1-16`)

| Finding | Sections Modified | Exact Resolution | Remaining Unresolved |
|---|---|---|---|
| **R1-13** — Complete API & type contracts | §5.G, §5.A, §9 | Added complete C++20 declarations with fields, defaults, ownership, lifetime, thread access, mutability, allocation, and validation rules for all 9+ types (`StaticFilterConfig`, `StereoFilterState`, `BusDefinition`, `GroupFilterSetting`, `BusMixerConfig`, `VoiceRoutingState`, `ResolvedBusConfig`, `BusRoutingPlan`, `BusMixerState`, `BusMixerErrorCode`/`BusMixerError`) plus exact signatures and error mappings for `validate_static_filter_config()`, `build_bus_routing_plan()`, `mix_and_process_buses()`, and `has_pending_mixer_tail()`. | None |
| **R1-14** — Bus gain & pan mathematics | §5.F, §4.1 | Locked `Static Bus SVF → Bus Gain → Bus Pan → Master Summation`, `[-96.0F, +24.0F]` dB gain with `pow(10.0F, dB / 20.0F)`, `[-1.0F, +1.0F]` stereo balance pan (`left = min(1, 1 - pan)`, `right = min(1, 1 + pan)` matching `sample_cursor.cpp:512-513`), unconditional validation even when muted, exact values at `-1.0, -0.5, 0.0, +0.5, +1.0`, and silent-channel non-cross-mixing guarantee. | None |
| **R1-15** — Expanded config test coverage | §7 | Preserved `BUS-01`–`BUS-28` and added `BUS-29`–`BUS-33` covering manifest parsing/errors, API precedence/fallback/synthesis/legacy mode, static filter validation (incl. disabled), gain/pan table & silent-channel isolation, and deterministic reference-render leakage proofs. | None |
| **R1-16** — Corrected scratch memory accounting | §5.D | Reconciled lazy bus `StereoFilterState` allocation (`0 B` when all bus filters disabled): corrected all-disabled totals to **`16,384 B`** (`128`), **`40,960 B`** (`512`), **`270,336 B`** (`4096`); kept worst-case **`8,667,392 B` (`8.27 MiB`)**; clarified `16 MiB` caps **logical scratch payload bytes**; separated off-RT `BusRoutingPlan` auxiliary arrays (**`≤ 3,552 B`**, reconciled in R3 `R2-18`). | None |

---

## 1. Verified Baseline & Reconciliation Against Stale `KSE-006` Plan

- **Actual `origin/main` HEAD:** `5fe81ced6c09d11d82db05d6703ed6b4a1a56a92` (matches expected base SHA exactly).
- **Merged milestone status:** `DSP-001a` (PR #22), `DSP-001b` `WindowedSinc32` (PR #23), `DSP-002` `VelocityCurve` (PR #24), `DSP-003` per-voice TPT/ZDF SVF with `B-01` tail preservation (PR #25, `5fe81ce`).
- **Golden baseline:** `24` WAVs (`69,712` frames, `559,040` bytes), `golden_manifest.json` SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`.
- **Current CTest count:** `18/18` suites registered (through `kestrel_filter_svf_tests`).
- **Reconciled items from older [KSE-006_PLAYBACK_QUALITY_DSP_PLAN.md](file:///d:/projects/Kestrel-Sampler-Engine/docs/KSE-006_PLAYBACK_QUALITY_DSP_PLAN.md):** `15/15` → `18/18` baseline; `DSP-003` SVF is **before** gain & ADSR envelope; `WindowedSinc16` → `WindowedSinc32`; API-level config on `OfflineRenderConfig` is the established pattern.

---

## 2. Current Routing Architecture Audit (Verified Source Facts)

| # | Verified Fact | Source Location | Implication for `DSP-004` |
|---:|---|---|---|
| 1 | `GroupDefinition::output_bus` already exists and defaults to `"bus_1"`. | [instrument_manifest.hpp:65](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/instrument_manifest.hpp#L65) | Existing manifest model carries group-to-bus intent. |
| 2 | Manifest parser accepts optional `"output_bus"` string; does not validate against a bus table. | [instrument_manifest.cpp:195-199](file:///d:/projects/Kestrel-Sampler-Engine/src/instrument_manifest.cpp#L195-L199) | Existing tests (e.g., [zone_selector_tests.cpp:423](file:///d:/projects/Kestrel-Sampler-Engine/tests/zone_selector_tests.cpp#L423)) already use `"bus_2"` without a top-level `buses` array. |
| 3 | `BoundedGroup` does **not** retain `output_bus`. | [zone_selector.hpp:62-67](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/zone_selector.hpp#L62-L67), [zone_selector.cpp:335-343](file:///d:/projects/Kestrel-Sampler-Engine/src/zone_selector.cpp#L335-L343) | Resolve `output_bus` strings **off-RT** into integer `bus_index` during `build_bus_routing_plan()`. |
| 4 | `BoundedZoneSelector` uses `BoundedArena` (`24 MiB` default metadata limit). | [zone_selector.hpp:18](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/zone_selector.hpp#L18) | Mixer scratch memory uses a **separate** `16 MiB` limit (`kMaxMixerScratchBytes`). |
| 5 | `VoiceZoneSnapshot` carries `std::size_t group_index`. | [voice_engine.hpp:85](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/voice_engine.hpp#L85), [voice_engine.cpp:42,77](file:///d:/projects/Kestrel-Sampler-Engine/src/voice_engine.cpp#L42) | Populates `VoiceRoutingState::group_index` with zero string fields. |
| 6 | Current voice rendering sums directly into one stereo pair (`out_left`, `out_right`). | [sample_cursor.cpp:355-393](file:///d:/projects/Kestrel-Sampler-Engine/src/sample_cursor.cpp#L355-L393) | Multi-group/multi-bus rendering routes each voice slot into its pre-allocated target buffer. |
| 7 | `OfflineRenderConfig` owns `interpolation_mode`, `velocity_config`, `filter_config`. | [offline_renderer.hpp:43-55](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/offline_renderer.hpp#L43-L55) | Consistent place to append `BusMixerConfig bus_config{}`. |
| 8 | `SampleCursor` is locked at `48` bytes; `VoiceFilterState` is `40` bytes. | [sample_cursor.hpp:68-80](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/sample_cursor.hpp#L68-L80), [filter_svf.hpp:45-58](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/filter_svf.hpp#L45-L58) | Neither struct is modified by `DSP-004`. |
| 9 | Group `gain_db` and `pan` are already baked into `cursor.linear_gain` and `cursor.pan`. | [sample_cursor.cpp:320-352](file:///d:/projects/Kestrel-Sampler-Engine/src/sample_cursor.cpp#L320-L352) | **Do not** re-apply group `gain_db` or `pan` during group-to-bus summing. |

---

## 3. DSP-004 Scope & Exclusions

- **In scope:** Group→Bus→Master routing, off-RT bus & group-filter table validation, `kMaxBuses = 8`, `kMaxMixerGroups = 256`, `VoiceRoutingState` sidecar, static per-group and per-bus stereo SVF (reusing `process_svf_sample()`), zero-input group/bus tail continuation, bus gain/pan/mute, single-default-bus `0`-ULP legacy fast path, zero-RT-allocation mixer.
- **Out of scope / deferred:** Auxiliary sends (`DSP-006`), EQ/compressor (`DSP-005`), convolution reverb (`DSP-006`), click-free runtime parameter switching / live-host automation smoothing, live-host unmute state-continuity policy, changes to `DSP-003` per-voice SVF or `48`-byte `SampleCursor`.

---

## 4. Target Topology, `VoiceRoutingState` & Tail Lifecycle

### 4.1 Deterministic Summation Order

1. **Clear** active group buffers (when ≥1 group filter enabled) and bus buffers to `0.0F`.
2. **Voices (ascending `slot_index` `0 .. max_voices - 1`):**
   - Each active voice runs `Interpolation → DSP-003 Per-Voice SVF → Zone+Group+Velocity Gain → ADSR Envelope → Voice Pan`.
   - If any group filter is enabled: accumulate into `group_buf[routing_state.group_index]`.
   - If no group filter is enabled: accumulate directly into `bus_buf[plan.group_to_bus[routing_state.group_index]]`.
3. **Groups (ascending `group_index` `0 .. group_count - 1`, only when ≥1 group filter enabled):**
   - If `plan.group_filters[g].enabled`: run `process_svf_sample()` on `group_buf[g]` (L on `ch[0]`, R on `ch[1]`) across all `frame_count` frames (zero-input continuation when no voices wrote to `group_buf[g]`).
   - Accumulate `group_buf[g]` into `bus_buf[plan.group_to_bus[g]]` in ascending `group_index` order.
4. **Buses (ascending `bus_index` `0 .. bus_count - 1`):**
   - If `bus.muted == true`: skip processing and contribute `0.0F` (immutable offline session; see §5.F).
   - Otherwise: **`Static Bus SVF` (if enabled; clocks zero input when idle) → `Bus Gain` → `Bus Stereo Balance Pan` → `Master Summation`** (`out_left` / `out_right`).
5. **Finite check:** Any non-finite intermediate/output sample returns `NonFiniteOutput`.
6. **Legacy fast path:** Neutral single-default-bus renders skip steps 1–4 completely and execute the exact existing `DSP-003` loop straight into `out_left` / `out_right`.

### 4.2 `VoiceRoutingState` & `VoiceFilterState` Lifecycle (`R6-26`, `R8-30`)

- `VoiceRoutingState` is pre-allocated once off-RT (`std::vector<VoiceRoutingState>(engine.max_voices())`) **only when mixer path is active** (`0 B` on legacy fast path).
- At render-block entry (Pass 2), inactive slots (`engine.slot_voice_id(slot_index) == 0U`) clear `cursor = SampleCursor{}`, `voice_routing[slot_index] = VoiceRoutingState{0U, 0U}`, and `filter_states[slot_index] = VoiceFilterState{}` (when `filter_config.enabled == true`).
- Paired identity invariant enforced in Pass 1: `cursors[slot_index].voice_id == mixer_state.voice_routing[slot_index].voice_id` for every active slot.
- Replaced together in Pass 2 whenever `cursors[slot_index].voice_id != current_id` (equivalently `voice_routing[slot_index].voice_id != current_id`, guaranteed equal by Pass 1).
- `VoiceFilterState` matches merged DSP-003 `src/sample_cursor.cpp` semantics exactly: reset + `voice_id = current_id` on new activation/hard-cut replacement **or** on State B when `filter_states[slot].voice_id != current_id`; preserved when `filter_states[slot].voice_id == current_id`; cleared on inactive slot; never accessed when `filter_config.enabled == false`.
- Zero string lookups, hashing, or allocations inside the render callback.

### 4.3 Group & Bus Filter Tail Continuation

- Group and bus `StereoFilterState` arrays persist continuously across render blocks for the entire render session.
- Enabled filters run unconditionally over all `frame_count` frames even when zero voices wrote to that group/bus, preventing tail truncation.
- `has_pending_mixer_tail(plan, state)` validates plan/state consistency first (never accesses malformed or undersized arrays; returns `false` safely if invalid) and otherwise returns `true` iff any enabled group filter state has non-zero integrator state (and its destination bus is **not** muted) OR any non-muted enabled bus filter state has non-zero integrator state.
- EOT termination rule in `offline_renderer.cpp`:
  `((engine.active_voice_count() == 0U && !has_pending_mixer_tail(routing_plan, mixer_state)) || tail_done >= tail_budget)`
  where `tail_budget = std::min(config.max_tail_frames, config.max_render_frames - eot_frame)`.
- Muted buses are excluded from tail detection because they remain muted for the entire immutable offline session.

---

## 5. Major Architecture Decisions & Complete Contracts

### A. Manifest Schema, Ownership & Acyclic Header DAG

- Keep **`kCurrentManifestSchemaVersion = 1U`**.
- `BusDefinition` is defined in `include/kestrel/instrument_manifest.hpp` (which `#include "kestrel/filter_svf.hpp"`). `InstrumentManifest` adds `std::vector<BusDefinition> buses;` (parsed optionally when `"buses"` JSON array is present).
- **Acyclic include DAG:**
  ```text
  filter_svf.hpp ──┬──► instrument_manifest.hpp ──► bus_mixer.hpp ──┐
                   ├──► sample_cursor.hpp ──────────────────────────┼──► offline_renderer.hpp
                   └────────────────────────────────────────────────┘
  ```
- **Precedence & compatibility rules:**
  1. `bus_config.enabled == false` (default): legacy `DSP-003` fast path; ignores `manifest.buses` and `output_bus` for routing. Existing v1 manifests (incl. `zone_selector_tests.cpp:423` with `"bus_2"` and no `"buses"` array) load and render identically.
  2. Mixer enabled + `!bus_config.buses.empty()`: uses `bus_config.buses` (overrides `manifest.buses`).
  3. Mixer enabled + `bus_config.buses.empty() && !manifest.buses.empty()`: falls back to `manifest.buses`.
  4. Mixer enabled + both empty: synthesizes single neutral default bus `{"bus_1", 0.0F, 0.0F, false, StaticFilterConfig{}}`.
  5. Strict validation when mixer enabled: rejects duplicate bus IDs (`DuplicateIdentifier`), `bus_count > 8` (`BusLimitExceeded`), `group_count > 256` (`GroupLimitExceeded`), and missing `output_bus` (`UnknownBusReference`).

### B. Capacity Limits

- `kMaxBuses = 8U`, `kMaxMixerGroups = 256U`, `kMaxMixerScratchBytes = 16ULL * 1024ULL * 1024ULL` (`16 MiB` **logical scratch payload bytes**, separate from `kDefaultMaxSelectorBytes = 24 MiB`).
- Overflow-safe checked multiplication on all allocations; reject cleanly if exceeded.

### C. Lazy Off-RT Filter State & Group Buffer Allocation

- Group stereo buffers + group `StereoFilterState` array are allocated **only when ≥1 group filter is enabled** (`0 B` otherwise).
- Bus `StereoFilterState` array is allocated **only when ≥1 bus filter is enabled** (`0 B` otherwise).
- Bus stereo buffers + `VoiceRoutingState` sidecar are allocated **only when mixer path is active** (`0 B` on legacy fast path).

### D. Corrected Scratch-Memory Budget & Separate Off-RT Plan Memory (`R1-16`)

Stereo `float32` scratch = `8 B / frame / buffer`. `VoiceRoutingState` = `16 B / voice`. `StereoFilterState` = `32 B / state`.
All totals below represent **logical scratch payload bytes** (excluding OS allocator metadata/page rounding).

| Category | Component | Count | `block = 128` | `block = 512` | `block = 4096` |
|---|---|---:|---:|---:|---:|
| **Existing (not new)** | Master block buffers (`block_left`/`block_right`) | `1` | `1,024 B` | `4,096 B` | `32,768 B` |
| **New mixer scratch** | Bus stereo buffers (`kMaxBuses`) | `8` | `8,192 B` | `32,768 B` | `262,144 B` |
| **New mixer scratch** | `VoiceRoutingState` sidecar (`max_voices = 512`) | `512` | `8,192 B` | `8,192 B` | `8,192 B` |
| **New (lazy: ≥1 bus filter)** | Bus `StereoFilterState` | `8` | `256 B` | `256 B` | `256 B` |
| **New (lazy: ≥1 grp filter)** | Group stereo buffers (`kMaxMixerGroups`) | `256` | `262,144 B` | `1,048,576 B` | `8,388,608 B` |
| **New (lazy: ≥1 grp filter)** | Group `StereoFilterState` | `256` | `8,192 B` | `8,192 B` | `8,192 B` |
| **Total NEW mixer scratch** | **All filters disabled (`max_voices = 512`, `0` bus/grp states, `0` grp bufs)** | — | **`16,384 B` (`16.00 KiB`)** | **`40,960 B` (`40.00 KiB`)** | **`270,336 B` (`264.00 KiB`)** |
| **Total NEW mixer scratch** | **Worst case: `256` filtered groups + `8` filtered buses + `512` voices** | — | **`286,976 B` (`280.25 KiB`)** | **`1,097,984 B` (`1.05 MiB`)** | **`8,667,392 B` (`8.27 MiB`)** |

*Budget check:* `8,667,392 B` (`8.27 MiB`) < `kMaxMixerScratchBytes` (`16,777,216 B` / `16 MiB`).

**Separate Off-RT `BusRoutingPlan` Auxiliary Memory (outside `16 MiB` audio scratch budget, `R2-18`):**
- `group_to_bus`: `kMaxMixerGroups * sizeof(std::uint8_t) = 256 * 1 = 256 B`.
- `group_filters`: `kMaxMixerGroups * sizeof(StaticFilterConfig) = 256 * 12 = 3,072 B`.
- `buses`: `kMaxBuses * sizeof(ResolvedBusConfig) = 8 * 28 = 224 B`.
- **Authoritative total:** `256 + 3,072 + 224 =` **`3,552 B` (`~3.47 KiB`)** (immutable during render, freed at session end; overflow-checked multiplication).

### E. Exact Legacy Fast-Path Predicate & `0`-ULP Compatibility (`R2-19`, `R3-20`)

**Two distinct configuration contexts:**
- Inside `build_bus_routing_plan(const InstrumentManifest& manifest, const BusMixerConfig& config)`, the enable flag is **`config.enabled`** (`BusMixerConfig` has fields `enabled`, `buses`, `group_filters` — it does **not** have a `bus_config` member).
- At the `OfflineRenderConfig` caller (e.g., `offline_renderer.cpp`), the enable flag is **`config.bus_config.enabled`**, passed via `build_bus_routing_plan(manifest, config.bus_config)`.

`plan.use_legacy_fast_path` is computed strictly off-RT inside `build_bus_routing_plan()` and is `true` if and only if:

- **Case A:** `config.enabled == false` (caller: `config.bus_config.enabled == false`), **OR**
- **Case B:** `config.enabled == true` (caller: `config.bus_config.enabled == true`) **AND all 8 neutral conditions hold simultaneously:**
  1. `bus_count == 1U`
  2. `effective_buses[0].id == "bus_1"`
  3. For every `g ∈ [0, group_count)`: `group_to_bus[g] == 0U`
  4. `!any_group_filter_enabled`
  5. `effective_buses[0].gain_db == 0.0F`
  6. `effective_buses[0].pan == 0.0F`
  7. `effective_buses[0].muted == false`
  8. `!effective_buses[0].filter.enabled`

| Case | `BusMixerConfig` (`build_bus_routing_plan`) | `OfflineRenderConfig` Caller | Path Executed | `0`-ULP vs. `DSP-003`? |
|---|---|---|---|---|
| **A** | `config.enabled == false` | `config.bus_config.enabled == false` | Existing `render_active_voices_block()` directly into `out_left` / `out_right` | **Yes (`0` ULP)** — zero intermediate buffers |
| **B** | `config.enabled == true`, all 8 conditions true | `config.bus_config.enabled == true`, neutral config | Same existing `render_active_voices_block()` directly into `out_left` / `out_right` | **Yes (`0` ULP)** — zero intermediate buffers |
| **C** | `config.enabled == true`, ≥1 condition false | `config.bus_config.enabled == true`, real processing | `render_active_voices_routed()` → `mix_and_process_buses()` | No (genuine routing/filter/gain/pan/mute applied) |

Verification requires **both** passing `kestrel_golden_reference_tests` **and** matching `golden_manifest.json` SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`.

### F. Bus Gain, Stereo Balance Pan & Muted-Bus Mathematics (`R1-14`)

- **Processing order:** `Static Bus SVF → Bus Gain → Bus Stereo Balance Pan → Master Summation`.
- **Bus gain:**
  - Accepted range: `[-96.0F, +24.0F]` dB (`kMinBusGainDb = -96.0F`, `kMaxBusGainDb = 24.0F`), finite. Reject `NaN`, `±Inf`, or out-of-range values **unconditionally even when `muted == true`**.
  - Conversion (canonical off-RT formula, `R7-28`):
    ```cpp
    const float linear_gain = static_cast<float>(
        std::pow(10.0, static_cast<double>(gain_db) / 20.0));
    ```
    *Verified empirically on WSL2 `GCC 15.2.0` and `Clang 21.1.8` (`-O2`):*
    - `gain_db = -96.0F` → `1.584893107e-05F` (`0x3784F352`)
    - `gain_db = nextafter(-96.0F, 0.0F)` → `1.584894562e-05F` (`0x3784F35A`)
    - `gain_db = +24.0F` → `15.84893227F` (`0x417D953A`)
    - `gain_db = nextafter(24.0F, 0.0F)` → `15.84892845F` (`0x417D9536`)
    *(Previous single-precision `std::pow(10.0F, gain_db / 20.0F)` produced `1.584892561e-05F` and `15.84893322F`, which fell outside R6 bounds. Double-precision exponent/power with a single narrowing conversion eliminates that mismatch; MSVC parity is verified in `BUS-36`.)*
- **Bus stereo balance pan** (matches existing `sample_cursor.cpp:512-513` exactly — **no** equal-power pan law):
  - Accepted range: `[-1.0F, +1.0F]`, finite. Reject `NaN`, `±Inf`, or out-of-range values **unconditionally even when `muted == true`**.
  - Formulas (precomputed off-RT):
    ```cpp
    const float left_gain  = std::min(1.0F, 1.0F - pan);
    const float right_gain = std::min(1.0F, 1.0F + pan);
    ```
  - Exact gain table:

    | `pan` | `left_gain` | `right_gain` |
    |---:|---:|---:|
    | `-1.0` | `1.0F` | `0.0F` |
    | `-0.5` | `1.0F` | `0.5F` |
    | ` 0.0` | `1.0F` | `1.0F` |
    | `+0.5` | `0.5F` | `1.0F` |
    | `+1.0` | `0.0F` | `1.0F` |

  - **Silent-channel isolation:** Pan scales L and R independently (never cross-mixes L into R or R into L). Stereo input `(L, 0.0F)` outputs `(L * linear_gain * left_gain, 0.0F)` for all `pan ∈ [-1.0F, +1.0F]`.
- **Muted-bus policy:** Because bus configuration is immutable within an offline render session (no unmute transition), muted buses skip filter processing, output exact `0.0F`, and are excluded from `has_pending_mixer_tail()`. Future live-host unmute requires a separate state-continuity or reset policy.

### G. Complete Proposed API & Type Contracts (`R1-13`)

#### In `include/kestrel/filter_svf.hpp` (leaf header; zero repo includes)
```cpp
struct StaticFilterConfig final {
    bool enabled{false};
    FilterMode mode{FilterMode::LowPass};
    float cutoff_hz{kDefaultFilterCutoffHz};
    float resonance_q{kDefaultFilterQ};
};
static_assert(sizeof(StaticFilterConfig) == 12U, "StaticFilterConfig must be 12 bytes");

struct StereoFilterState final {
    std::array<SvfChannelState, 2U> ch{}; // 32 B — ch[0] = L, ch[1] = R
};
static_assert(sizeof(StereoFilterState) == 32U);
static_assert(std::is_trivially_copyable_v<StereoFilterState>);
static_assert(std::is_standard_layout_v<StereoFilterState>);
static_assert(std::is_trivially_destructible_v<StereoFilterState>);

/// Validates StaticFilterConfig unconditionally (even when enabled == false).
/// Allocation-free, lock-free, noexcept.
[[nodiscard]] FilterErrorCode validate_static_filter_config(
    const StaticFilterConfig& config) noexcept;
```
- **Ownership / thread / mutability:** `StaticFilterConfig` is immutable value config copied during off-RT setup; `StereoFilterState` is owned by `BusMixerState`, mutated only by the render thread across blocks.

#### In `include/kestrel/instrument_manifest.hpp` (`#include "kestrel/filter_svf.hpp"`)
```cpp
inline constexpr float kMinBusGainDb = -96.0F;
inline constexpr float kMaxBusGainDb = 24.0F;
inline constexpr float kMinBusLinearGain = 1.58489311e-5F; // 0x3784F352: static_cast<float>(pow(10.0, -96.0 / 20.0))
inline constexpr float kMaxBusLinearGain = 15.8489323F;    // 0x417D953A: static_cast<float>(pow(10.0, +24.0 / 20.0))

struct BusDefinition final {
    std::string id;                // non-empty unique identifier (e.g. "bus_1")
    float gain_db{0.0F};           // finite, [-96.0F, +24.0F]
    float pan{0.0F};               // finite, [-1.0F, +1.0F]
    bool muted{false};             // session-static mute
    StaticFilterConfig filter{};   // validated unconditionally
};
```
- **Ownership / thread / mutability:** Owned by `InstrumentManifest::buses` or `BusMixerConfig::buses`; constructed/validated strictly off-RT; immutable during render.

#### In `include/kestrel/bus_mixer.hpp` (`#include "kestrel/filter_svf.hpp"`, `#include "kestrel/instrument_manifest.hpp"`)
```cpp
inline constexpr std::size_t kMaxBuses = 8U;
inline constexpr std::size_t kMaxMixerGroups = 256U;
inline constexpr std::size_t kMaxMixerScratchBytes = 16ULL * 1024ULL * 1024ULL;

enum class BusMixerErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    DuplicateIdentifier,
    UnknownBusReference,
    UnknownGroupReference,
    BusLimitExceeded,
    GroupLimitExceeded,
    MemoryBudgetExceeded,
    InvalidBufferSize,
    NonFiniteOutput,
};

struct BusMixerError final {
    BusMixerErrorCode code{BusMixerErrorCode::None};
    std::string message;
};

struct GroupFilterSetting final {
    std::string group_id;          // must match a manifest group id; unique
    StaticFilterConfig filter{};   // validated unconditionally
};

struct BusMixerConfig final {
    bool enabled{false};
    std::vector<BusDefinition> buses;              // optional override; falls back to manifest.buses -> "bus_1"
    std::vector<GroupFilterSetting> group_filters; // optional per-group static filters
};

struct VoiceRoutingState final {
    std::uint64_t voice_id{0U};    // matches kestrel::VoiceId (static_assert in bus_mixer.hpp)
    std::size_t group_index{0U};   // resolved index into [0, group_count)
};
static_assert(sizeof(std::size_t) != 8U || sizeof(VoiceRoutingState) == 16U);
static_assert(std::is_trivially_copyable_v<VoiceRoutingState>);
static_assert(std::is_standard_layout_v<VoiceRoutingState>);
static_assert(std::is_trivially_destructible_v<VoiceRoutingState>);

struct ResolvedBusConfig final {
    float linear_gain{1.0F};
    float pan_gain_l{1.0F};
    float pan_gain_r{1.0F};
    bool muted{false};
    StaticFilterConfig filter{};
};
static_assert(sizeof(ResolvedBusConfig) == 28U, "ResolvedBusConfig must be 28 bytes");

struct BusRoutingPlan final {
    bool use_legacy_fast_path{true};
    bool any_group_filter_enabled{false};
    bool any_bus_filter_enabled{false};
    std::size_t group_count{0U};
    std::size_t bus_count{0U};
    std::vector<std::uint8_t> group_to_bus;          // size = group_count
    std::vector<StaticFilterConfig> group_filters;   // size = group_count
    std::vector<ResolvedBusConfig> buses;            // size = bus_count
};

struct BusMixerState final {
    std::size_t block_size{0U};
    std::vector<VoiceRoutingState> voice_routing;    // size = max_voices (0 on fast path)
    std::vector<float> group_left;                   // size = any_group_filter ? group_count * block_size : 0
    std::vector<float> group_right;                  // size = any_group_filter ? group_count * block_size : 0
    std::vector<float> bus_left;                     // size = bus_count * block_size (0 on fast path)
    std::vector<float> bus_right;                    // size = bus_count * block_size (0 on fast path)
    std::vector<StereoFilterState> group_states;     // size = any_group_filter ? group_count : 0
    std::vector<StereoFilterState> bus_states;       // size = any_bus_filter ? bus_count : 0
};

struct BusRoutingPlanResult final {
    std::optional<BusRoutingPlan> plan;
    BusMixerError error;
    [[nodiscard]] bool ok() const noexcept { return plan.has_value(); }
};

/// Off-RT: validates manifest/config, resolves all string IDs to integer indices,
/// precomputes linear gain and stereo balance pan gains, and sets use_legacy_fast_path.
[[nodiscard]] BusRoutingPlanResult build_bus_routing_plan(
    const InstrumentManifest& manifest,
    const BusMixerConfig& config);

/// Off-RT: performs overflow-checked byte accounting against kMaxMixerScratchBytes
/// and allocates all required BusMixerState vectors once.
[[nodiscard]] BusMixerError allocate_bus_mixer_state(
    const BusRoutingPlan& plan,
    std::size_t max_voices,
    std::size_t block_size,
    BusMixerState& out_state);

/// RT-safe (allocation-free, lock-free, noexcept): processes group SVFs (ascending group_index),
/// sums groups into buses, processes non-muted bus SVFs + gain + pan (ascending bus_index),
/// and sums into out_left/out_right.
[[nodiscard]] BusMixerErrorCode mix_and_process_buses(
    const BusRoutingPlan& plan,
    BusMixerState& state,
    std::span<float> out_left,
    std::span<float> out_right) noexcept;

/// Self-contained bounds-safe public preflight helper (Option A, R8-31, R9-34):
/// allocation-free, lock-free, noexcept.
/// 1. Validates group_count <= kMaxMixerGroups, 1 <= bus_count <= kMaxBuses,
///    group_filters.size() == group_count, buses.size() == bus_count, and exact
///    any_group_filter_enabled / any_bus_filter_enabled flag consistency.
/// 2. Validates group_states.size() == group_count when any_group_filter_enabled,
///    and bus_states.size() == bus_count when any_bus_filter_enabled.
/// 3. Checks finiteness of every enabled group filter state and every non-muted
///    enabled bus filter state (muted bus filter states are never accessed/rejected).
/// Returns None on success, InvalidBufferSize on malformed plan/state dimensions
/// or counts/flags, and NonFiniteOutput on non-finite required integrators.
/// Zero state or output mutation is permitted.
[[nodiscard]] BusMixerErrorCode validate_enabled_mixer_filter_states(
    const BusRoutingPlan& plan,
    const BusMixerState& state) noexcept;

/// RT-safe (allocation-free, lock-free, noexcept): validates plan/state contract and
/// calls validate_enabled_mixer_filter_states() first (never accesses malformed or
/// undersized arrays; treats non-finite required state as invalid and returns false
/// immediately without inspecting later arrays). Otherwise returns true iff any enabled
/// group filter (targeting a non-muted bus) or non-muted enabled bus filter has non-zero
/// integrator state.
[[nodiscard]] bool has_pending_mixer_tail(
    const BusRoutingPlan& plan,
    const BusMixerState& state) noexcept;
```

### H. Voice-to-Mixer Rendering Contract (`R2-17`)

Declared in `include/kestrel/bus_mixer.hpp` (keeps `sample_cursor.hpp` **100% untouched** and preserves the acyclic DAG — `bus_mixer.hpp` includes `sample_cursor.hpp` and `voice_engine.hpp` alongside `filter_svf.hpp` and `instrument_manifest.hpp`):

```cpp
/// RT-safe (allocation-free, lock-free, noexcept): renders all active VoiceEngine slots
/// for frame_count frames in ascending slot_index order into BusMixerState group or bus
/// scratch buffers, ready for mix_and_process_buses().
/// Existing render_active_voices_block() remains unchanged verbatim for legacy fast path.
[[nodiscard]] PlaybackErrorCode render_active_voices_routed(
    VoiceEngine& engine,
    const SampleBank& bank,
    std::span<SampleCursor> cursors,
    std::span<float> envelope_scratch,
    const BusRoutingPlan& routing_plan,
    BusMixerState& mixer_state,
    std::size_t frame_count,
    InterpolationMode interpolation_mode = InterpolationMode::Linear,
    const ResamplerTable* resampler_table = nullptr,
    const VelocityCurveConfig& velocity_config = {},
    std::span<VoiceFilterState> filter_states = {},
    const VoiceFilterConfig& filter_config = {}) noexcept;
```

**Exact flat buffer layout & addressing:**
- Group stereo buffers (`plan.any_group_filter_enabled == true`):
  - Left:  `mixer_state.group_left[group_index * mixer_state.block_size + frame_index]`
  - Right: `mixer_state.group_right[group_index * mixer_state.block_size + frame_index]`
- Bus stereo buffers (`plan.use_legacy_fast_path == false`):
  - Left:  `mixer_state.bus_left[bus_index * mixer_state.block_size + frame_index]`
  - Right: `mixer_state.bus_right[bus_index * mixer_state.block_size + frame_index]`

**Per-block clearing ownership:**
- `render_active_voices_routed()` clears `[0, frame_count)` of every active group buffer (if `any_group_filter_enabled`) and every bus buffer (`0 .. bus_count - 1`) to `0.0F` **before** voice accumulation.
- `mix_and_process_buses()` clears `out_left` / `out_right` (`[0, frame_count)`) to `0.0F` **before** summing processed non-muted buses.

**Complete Pre-Mutation Runtime Buffer, State & Plan-Content Validation (`R3-21`, `R5-22`):**
All checks below execute **before** clearing any audio buffer, mutating `SampleCursor`, mutating `VoiceRoutingState`, mutating `VoiceFilterState`, or advancing any voice envelope. Zero out-of-bounds access is possible when invalid spans/states or manually constructed malformed `BusRoutingPlan` values are supplied. All checks are bounded, allocation-free, lock-free, and `noexcept`.

*Plan immutability & defense-in-depth:* Because `BusRoutingPlan` uses public fields for aggregate simplicity, runtime callers cannot rely solely on construction-time validation in `build_bus_routing_plan()`. Production callers treat `BusRoutingPlan` as immutable after setup (`const BusRoutingPlan&`), and **every** RT entry point (`render_active_voices_routed()`, `mix_and_process_buses()`, `has_pending_mixer_tail()`) runs the same bounded helper `validate_plan_and_state(plan, state, ...)` before touching any array:

1. **Plan dimension & content validation (`R5-22`):**
   - Reject `plan.use_legacy_fast_path == true` on `render_active_voices_routed()` / `mix_and_process_buses()`.
   - Require `plan.group_count <= kMaxMixerGroups` and `1U <= plan.bus_count <= kMaxBuses`.
   - Require `plan.group_to_bus.size() == plan.group_count`, `plan.group_filters.size() == plan.group_count`, and `plan.buses.size() == plan.bus_count`.
   - **Every** `g ∈ [0, plan.group_count)` (including groups with zero active voices): require `plan.group_to_bus[g] < plan.bus_count` and valid `StaticFilterConfig` (via `validate_static_filter_config()`).
   - Compute `computed_any_group = (∃ g : plan.group_filters[g].enabled)` and require `plan.any_group_filter_enabled == computed_any_group`.
   - Compute `computed_any_bus = (∃ b : plan.buses[b].filter.enabled)` and require `plan.any_bus_filter_enabled == computed_any_bus`.
   - Require every `plan.buses[b]` has valid `filter` (`validate_static_filter_config()`) and exact resolved gain/pan domain bounds (`R6-27`, using precomputed `constexpr` float constants — **zero** RT `pow()`):
     - `std::isfinite(linear_gain) && linear_gain >= kMinBusLinearGain && linear_gain <= kMaxBusLinearGain`
     - `std::isfinite(pan_gain_l) && pan_gain_l >= 0.0F && pan_gain_l <= 1.0F`
     - `std::isfinite(pan_gain_r) && pan_gain_r >= 0.0F && pan_gain_r <= 1.0F`
     - `std::max(pan_gain_l, pan_gain_r) == 1.0F` (enforces the stereo balance pan law; rejects pairs where both gains are `< 1.0F`)
     - Rejects negative, zero, below-min, above-max, `NaN`, `±Inf`, or non-compliant pan pairs **before** clearing any buffer or mutating any filter state.
   - *(Note: `kMinBusLinearGain = 1.58489311e-5F` (`0x3784F352`) and `kMaxBusLinearGain = 15.8489323F` (`0x417D953A`) are exact `inline constexpr float` constants matching `static_cast<float>(std::pow(10.0, static_cast<double>(gain_db) / 20.0))` at `-96.0F` and `+24.0F` dB, verified on GCC `15.2.0` & Clang `21.1.8` (`R7-28`). Off-RT `build_bus_routing_plan()` computes that exact formula and checks bounds; RT validation uses only cheap float comparisons with zero `pow()` calls. MSVC endpoint parity is verified in `BUS-36`.)*
   - Overflow-checked products: `expected_group_samples = checked_mul(group_count, block_size)` and `expected_bus_samples = checked_mul(bus_count, block_size)`. Reject on overflow.
2. **Existing `DSP-003` parameter & voice-filter validation:**
   - Validate `filter_config`, `velocity_config`, `interpolation_mode`, `resampler_table`, and `engine.sample_rate() == 48000.0` unconditionally at entry (even when disabled).
   - When `filter_config.enabled == true`: require `filter_states.size() == engine.max_voices()`. When disabled, `filter_states` must **not** be accessed.
3. **Voice-routing sidecar & cursor/envelope buffers (`render_active_voices_routed()`):**
   - Require `cursors.size() == engine.max_voices()`, `mixer_state.voice_routing.size() == engine.max_voices()`, `envelope_scratch.size() >= frame_count`, and `frame_count <= mixer_state.block_size`.
4. **Group buffers & group filter states:**
   - When `plan.any_group_filter_enabled == true`: require `state.group_left.size() == expected_group_samples`, `state.group_right.size() == expected_group_samples`, and `state.group_states.size() == plan.group_count`.
   - When `false`: group buffers and `group_states` must **not** be accessed.
5. **Bus buffers & bus filter states:**
   - On the mixer path: require `state.bus_left.size() == expected_bus_samples` and `state.bus_right.size() == expected_bus_samples`.
   - When `plan.any_bus_filter_enabled == true`: require `state.bus_states.size() == plan.bus_count`. When `false`: `bus_states` must **not** be accessed.
6. **Output span contract & self-contained filter-state preflight (`mix_and_process_buses()`, `R8-31`, `R9-34`):**
   - Define `frame_count = out_left.size()`. Require `out_right.size() == out_left.size()` and `out_left.size() <= state.block_size`.
   - Call `validate_enabled_mixer_filter_states(plan, state)` (Option A: self-contained bounds-safe validator checking counts, filter-vector sizes, flag consistency, state-array sizes, and finiteness of enabled group filters + non-muted enabled bus filters; muted bus states are never inspected) **before** clearing `out_left`/`out_right` or mutating any group/bus filter state. Complexity is strictly bounded `O(group_count + bus_count)`, allocation-free, lock-free, and `noexcept`. Returns `BusMixerErrorCode::InvalidBufferSize` on malformed dimensions/flags or `BusMixerErrorCode::NonFiniteOutput` on non-finite required integrators with **zero** state or output mutation.
7. **Safe behavior of `has_pending_mixer_tail(plan, state)` on invalid plan/state (`R5-22`, `R8-31`, `R9-34`):**
   - Runs full plan-dimension/content checks (`group_to_bus[g] < bus_count`) and calls `validate_enabled_mixer_filter_states(plan, state)`.
   - If **any** check fails (undersized arrays, inconsistent flags, invalid counts, or non-finite required integrator state): returns **`false` immediately without inspecting subsequent arrays** (never accesses out-of-bounds indices and never treats `NaN`/`Inf` as an ordinary pending tail). *(Callers such as `offline_renderer.cpp` also validate the plan/state during setup and render calls, so invalid states abort with an error before EOT is reached.)*

**Two-Pass Voice Routing Execution (`R5-23`, `R6-26`, `R7-29`):**
*Input immutability & single-thread ownership contract (`R7-29D`):*
- `VoiceEngine` **must not** be concurrently mutated between Pass 1 and Pass 2 (no MIDI event, voice advance, note-on, note-off, or other mutation during one `render_active_voices_routed()` invocation).
- `SampleBank` and its bound asset metadata/sample storage **must** remain immutable and alive throughout the routed render session.
- `BusRoutingPlan` and all configuration structs remain immutable after off-RT construction so Pass 1 and Pass 2 observe identical inputs.

Inside `render_active_voices_routed()`, after entry checks 1–5 succeed:

- **Pass 1 — Preflight (strictly zero mutation across all `0 .. max_voices - 1` slots):**
  - Scan every slot in ascending `slot_index` order.
  - Read `current_id = engine.slot_voice_id(slot_index)`.
  - If `current_id == 0U`, continue (no mutation yet).
  - Obtain `snapshot = engine.voice_snapshot_at_slot(slot_index)`. Require ALL of:
    - `snapshot.has_value()`
    - `snapshot->active == true`
    - `snapshot->slot_index == slot_index`
    - `snapshot->voice_id == current_id`
    (else return `PlaybackErrorCode::InvalidCursorState`).
  - Validate `snapshot->zone.group_index < routing_plan.group_count` and `routing_plan.group_to_bus[snapshot->zone.group_index] < routing_plan.bus_count` (else return `PlaybackErrorCode::InvalidCursorState`).
  - Enforce the paired identity invariant (`R6-26`) and deterministic initialization/state checks (`R7-29A–C`):
    - **State D — Inconsistent state:** if `cursors[slot_index].voice_id != mixer_state.voice_routing[slot_index].voice_id`, **reject immediately** with `PlaybackErrorCode::InvalidCursorState` (zero mutation).
    - **State A — First activation (`0/0`) & State C — Hard-cut replacement (matching old non-zero ID):**
      - Create a **temporary local** `SampleCursor candidate{};` (never pass the real `cursors[slot_index]`!).
      - Call `initialize_sample_cursor(candidate, *snapshot, bank, velocity_config)`.
      - If it returns any error code other than `PlaybackErrorCode::None`, **abort immediately** returning that exact `PlaybackErrorCode` before modifying any real cursor, routing state, filter state, envelope, or buffer.
      - *(When `filter_config.enabled == true`, `filter_states[slot]` is classified as a replacement state and will be reset + assigned `voice_id = current_id` in Pass 2; stale old integrator values are not validated or reused (`R8-30`).)*
    - **State B — Existing voice (`cursor == current_id && sidecar == current_id`):**
      - Require `voice_routing[slot].group_index == snapshot->zone.group_index` (else return `PlaybackErrorCode::InvalidCursorState`).
      - Validate cursor numerics (`R8-32`):
        - `std::isfinite(position_frames) && position_frames >= 0.0`
        - `std::isfinite(phase_increment) && phase_increment >= 0.0`
        - `std::isfinite(linear_gain) && linear_gain >= 0.0F`
        - `std::isfinite(pan) && pan >= -1.0F && pan <= 1.0F`
        *(No unsupported upper bound is imposed on `linear_gain` or `position_frames`; return `PlaybackErrorCode::InvalidCursorState` on failure.)*
      - Validate cursor `zone_index` and `asset_index` match `*snapshot` and `bank.zone_binding(zone_index)` and that the asset binding/metadata remain valid (returning `InvalidAsset` / `InvalidSampleBounds` / `UnsupportedChannelCount` / `InvalidCursorState` as appropriate).
      - When `filter_config.enabled == true` (`R8-30`):
        - If `filter_states[slot].voice_id == current_id` (reusable state): verify `ic1eq`/`ic2eq` of `filter_states[slot].ch[0]` (and `ch[1]` for stereo) are finite (else return `PlaybackErrorCode::NonFiniteOutput`).
        - If `filter_states[slot].voice_id != current_id` (stale state): schedule reset in Pass 2; do **not** reject stale non-finite values that will not be reused.
  - **Enabled group/bus filter-state integrity (`R7-29C`, `R8-31`, `R9-34`):**
    - Call `validate_enabled_mixer_filter_states(routing_plan, mixer_state)`. If it returns `InvalidBufferSize`, abort with `PlaybackErrorCode::InvalidBufferSize`; if `NonFiniteOutput`, abort with `PlaybackErrorCode::NonFiniteOutput` before any persistent mutation.
  - Pass 1 is bounded (`O(max_voices + group_count + bus_count)`), allocation-free, lock-free, and `noexcept`. **Pass 1 performs zero mutations to any persistent or shared engine/render state** (`VoiceEngine`, `SampleBank`, `cursors`, `voice_routing`, `filter_states`, `group_states`, `bus_states`, envelopes, or audio/scratch buffers), permitting writes **only** to temporary stack-local validation objects such as `SampleCursor candidate{}`.
- **Pass 2 — Rendering (mutation permitted only after Pass 1 succeeds for every slot):**
  - Clear active group buffers (if `any_group_filter_enabled`) and bus buffers (`[0, frame_count)`) to `0.0F`.
  - For each slot in ascending `slot_index` order:
    - Inactive slot (`current_id == 0U`): clear `cursor = SampleCursor{}`, `filter_states[slot] = VoiceFilterState{}` (if `filter_config.enabled`), and `voice_routing[slot] = VoiceRoutingState{}`.
    - Unified replacement predicate: `const bool needs_replace = (cursor.voice_id != current_id) || (voice_routing[slot].voice_id != current_id);` (guaranteed equivalent by Pass 1). When `needs_replace`, **refresh both** `cursor` (via `initialize_sample_cursor()`, guaranteed deterministic under the immutable-input contract) and `voice_routing[slot] = {current_id, snapshot.zone.group_index}`, and (if `filter_config.enabled`) reset `filter_states[slot] = VoiceFilterState{}; filter_states[slot].voice_id = current_id;`.
    - On State B when `filter_config.enabled && filter_states[slot].voice_id != current_id` (`R8-30`): reset `filter_states[slot] = VoiceFilterState{}; filter_states[slot].voice_id = current_id;` before processing (preserving exact DSP-003 `src/sample_cursor.cpp` behavior). When `filter_states[slot].voice_id == current_id`, preserve integrator state.
    - When `filter_config.enabled == false`, `filter_states` is never accessed.
    - Advance envelope, render per-voice audio, and accumulate into the validated group or bus buffer. No deterministic initialization or routing error can fail during Pass 2.

**Runtime Sample-Data Corruption Policy (`R7-29E`):**
- **Deterministic initialization/configuration/state errors** (missing binding, invalid bounds, wrong sample rate, malformed plan, bad cursor, non-finite active filter state) are **transactional**: detected in Pass 1 with **zero** mutation.
- **Runtime sample-data faults** (`NaN`/`Inf` discovered only while interpolating actual sample frames inside Pass 2, or overflow producing non-finite filter/sum output) are **fatal non-transactional errors**: `render_active_voices_routed()` / `mix_and_process_buses()` may leave a partially rendered scratch block and immediately return `NonFiniteSample` / `NonFiniteOutput`. `offline_renderer.cpp` **must** abort the render immediately and report `RenderErrorCode::NonFiniteOutput` rather than continuing or returning success.

**Complete `PlaybackErrorCode` → `RenderErrorCode` Mapping Table (`R5-24`):**
All **14** values of `PlaybackErrorCode` (verified verbatim from `include/kestrel/sample_cursor.hpp:23-38`) map to existing `RenderErrorCode` values (`include/kestrel/offline_renderer.hpp:25-37`):

| `PlaybackErrorCode` | `RenderErrorCode` | Rationale |
|---|---|---|
| `None` | `None` *(success)* | No error; proceed to `mix_and_process_buses()`. |
| `InvalidBufferSize` | `InvalidConfig` | Caller/state buffer or plan-dimension contract mismatch. |
| `InvalidAsset` | `VoiceEventFailed` | Asset missing/invalid during active voice playback (matches existing `offline_renderer.cpp`). |
| `InvalidSampleBounds` | `VoiceEventFailed` | Zone sample bounds invalid during active voice playback. |
| `UnsupportedChannelCount` | `VoiceEventFailed` | Asset channel count not mono/stereo during playback. |
| `UnsupportedSampleRate` | `InvalidConfig` | `VoiceEngine::sample_rate() != 48000.0` (configuration mismatch). |
| `InvalidCursorState` | `VoiceEventFailed` | Invalid snapshot, stale `VoiceRoutingState`, or out-of-range group/bus route. |
| `NonFiniteSample` | `NonFiniteOutput` | Matches existing `offline_renderer.cpp:318-322`. |
| `NonFiniteOutput` | `NonFiniteOutput` | Matches existing `offline_renderer.cpp:318-322`. |
| `InvalidInterpolationMode` | `InvalidConfig` | Invalid `OfflineRenderConfig::interpolation_mode`. |
| `MissingResamplerTable` | `InvalidConfig` | `WindowedSinc32` invoked without `ResamplerTable`. |
| `InvalidVelocityCurve` | `InvalidConfig` | Invalid `OfflineRenderConfig::velocity_config`. |
| `InvalidVelocity` | `VoiceEventFailed` | Active voice velocity outside `[1, 127]`. |
| `InvalidFilterConfig` | `InvalidConfig` | Invalid `OfflineRenderConfig::filter_config` (matches `DSP-003`). |

**Complete `BusMixerErrorCode` → `RenderErrorCode` Mapping Table (separate):**

| `BusMixerErrorCode` | `RenderErrorCode` |
|---|---|
| `None` | `None` *(success)* |
| `InvalidConfig`, `DuplicateIdentifier`, `UnknownBusReference`, `UnknownGroupReference`, `BusLimitExceeded`, `GroupLimitExceeded`, `InvalidBufferSize` | `InvalidConfig` |
| `MemoryBudgetExceeded` | `MemoryBudgetExceeded` |
| `NonFiniteOutput` | `NonFiniteOutput` |

**Mode behavior matrix:**
1. **Group-filter-enabled routing (`any_group_filter_enabled == true`):** Voices accumulate into `group_buf[routing.group_index]`; `mix_and_process_buses()` runs group SVFs in ascending `group_index` and sums into `bus_buf[plan.group_to_bus[g]]`.
2. **No group filters, bus filters enabled (`!any_group_filter_enabled && any_bus_filter_enabled`):** Voices accumulate directly into `bus_buf[plan.group_to_bus[routing.group_index]]`; `mix_and_process_buses()` runs bus SVFs + gain + pan into master.
3. **All filters disabled (Case C — non-neutral bus controls or multi-bus):** Voices accumulate directly into `bus_buf[plan.group_to_bus[routing.group_index]]`; `mix_and_process_buses()` skips all SVFs and applies bus mute/gain/pan into master.
4. **Legacy fast path (Cases A & B):** `offline_renderer.cpp` does **not** call `render_active_voices_routed()` or `mix_and_process_buses()`; it calls existing `render_active_voices_block()` verbatim straight into `out_left` / `out_right`.
5. **Voice stealing across different groups/buses:** New `VoiceId` immediately updates `voice_routing[slot].group_index`, routing sample `0` of the replacement voice to the new group/bus with zero leak to the stolen voice's group/bus.
6. **Release-articulation voices:** Auxiliary release voices carry their own `VoiceZoneSnapshot::group_index` and are routed identically through `voice_routing[slot].group_index` into their designated group/bus.

---

## 6. Real-Time Safety & Determinism Contracts

- Zero heap allocations, mutexes, filesystem I/O, `std::string`, platform APIs, or dynamic routing lookup inside the render callback.
- All loops bounded by `max_voices`, `group_count ≤ 256`, `bus_count ≤ 8`, `frame_count ≤ block_size`.
- Deterministic ascending index order (`slot_index → group_index → bus_index`).
- Exact `0`-ULP block-partition invariance across `block_size = 64, 128, 512`.
- Immutable `VoiceEngine`, `SampleBank`, and `BusRoutingPlan` inputs across Pass 1 and Pass 2 of every routed render call (`R7-29D`).
- Self-contained bounds-safe `validate_enabled_mixer_filter_states()` preflight (Option A) on every RT mixer entry point (`R8-31`, `R9-34`).

---

## 7. Deterministic Test Matrix (`tests/bus_mixer_tests.cpp`, 19th CTest Suite)

Preserves all `BUS-01`–`BUS-40` IDs (`R1-15`, `R3-21`, `R5-22`–`R5-23`, `R6-26`–`R6-27`, `R7-28`–`R7-29`, `R8-30`–`R8-32`, `R9-33`–`R9-35`):

| ID | Test Case | Exact Acceptance Criterion |
|---|---|---|
| `BUS-01` | Default single-bus routing | Neutral single `"bus_1"` matches legacy flat stereo **0 ULP**. |
| `BUS-02` | Multiple groups on same bus | Two groups on `"bus_1"` sum within `≤ 1e-6`. |
| `BUS-03` | Groups routed to different buses | Group A → `bus_1`, Group B → `bus_2` accumulate independently prior to master sum. |
| `BUS-04` | Unknown `output_bus` rejection | Missing bus fails off-RT with `UnknownBusReference`. |
| `BUS-05` | Duplicate bus ID rejection | Duplicate `"bus_1"` fails off-RT with `DuplicateIdentifier`. |
| `BUS-06` | Bus/group count limits | `9` buses and `257` groups rejected; `8` and `256` accepted. |
| `BUS-07` | Group isolation | Enabled LP on Group A leaves Group B on same bus unchanged vs. independent reference render (`0` diff). |
| `BUS-08` | Bus isolation | Enabled HP on `bus_1` leaves `bus_2` unchanged vs. independent reference render (`0` diff). |
| `BUS-09` | Group SVF LP/HP/BP response | Within `±0.25 dB` of exact digital TPT-SVF (`BP` peak `0.0 ± 0.1 dB`). |
| `BUS-10` | Bus SVF LP/HP/BP response | Same analytic tolerances on summed multi-voice bus audio. |
| `BUS-11` | Independent stereo filter state | Stereo impulse on L with silent R leaves R exact `0.0F` for group and bus SVFs. |
| `BUS-12` | Bus gain, pan & mute | `±6 dB` matches `10^(dB/20)` within `1e-5`; `pan = ±1.0` mutes opposite; `muted = true` yields exact `0.0F`. |
| `BUS-13` | Default-path golden render & hash | `kestrel_golden_reference_tests` passes **and** `golden_manifest.json` SHA-256 matches `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`. |
| `BUS-14` | Zero RT allocations | `ScopedNoAllocations` confirms `0` allocations with group & bus filters enabled. |
| `BUS-15` | Zero cross-group / cross-bus leakage | Muted `bus_2` contributes exact `0.0F` to master. |
| `BUS-16` | Non-finite handling | Injected `NaN`/`Inf` in voice/group/bus buffer or state returns `NonFiniteOutput`. |
| `BUS-17` | Denormal handling | Sub-`1e-30` group/bus states flush to exact `0.0`. |
| `BUS-18` | Block-partition invariance | Identical renders at `block_size = 64, 128, 512` match **0 ULP**. |
| `BUS-19` | Memory-budget & overflow checks | Checked math rejects overflow; `0 B` group scratch & `0 B` bus filter state when disabled; `16,384` / `40,960` / `270,336 B` all-disabled; `8,667,392 B` worst case `≤ 16 MiB`. |
| `BUS-20` | Legacy schema-v1 compatibility | Existing v1 manifests (incl. `zone_selector_tests.cpp:423` `"bus_2"` with omitted `"buses"`) load and render cleanly in legacy mode. |
| `BUS-21` | Voice stealing across groups/buses | Hard-cut steal from Group A (`bus_1`) to Group B (`bus_2`) routes replacement immediately to Group B/`bus_2` with zero stale Group A leak. |
| `BUS-22` | Group filter config validation | Duplicate `group_id`, unknown `group_id`, and invalid `StaticFilterConfig` (even when `enabled == false`) rejected off-RT. |
| `BUS-23` | `VoiceRoutingState` update & clear | Updates on new `VoiceId`, clears to `{0U, 0U}` at render-block entry when `current_id == 0U`. |
| `BUS-24` | Group SVF tail continuation | High-`Q` group filter continues ringing under zero input after final voice becomes inactive; decays over moving-window RMS. |
| `BUS-25` | Bus SVF tail continuation | High-`Q` bus filter continues ringing under zero input after final voice becomes inactive; decays over moving-window RMS. |
| `BUS-26` | Mixer tail drain & `max_tail_frames` cap | Render loop does not stop at `active_voice_count() == 0` while audible tail remains; caps drain cleanly at `max_tail_frames`. |
| `BUS-27` | Muted-bus tail exclusion | Muted bus with non-zero filter state does **not** extend render tail and outputs exact `0.0F`. |
| `BUS-28` | Static A/B parity (no runtime switch) | Separate static bypass vs. enabled renders produce expected finite output with no runtime-switching requirement. |
| `BUS-29` | Manifest `"buses"` parsing (`R1-15A`) | Tests omitted `"buses"`, valid optional `"buses"`, duplicate bus IDs, empty bus ID, and invalid `gain_db`/`pan`/`filter` values in JSON parser. |
| `BUS-30` | API precedence matrix (`R1-15B`) | Explicit API bus table overrides `manifest.buses`; empty API falls back to `manifest.buses`; both empty synthesize `"bus_1"`; missing `output_bus` rejected when mixer enabled; legacy mode ignores routing. |
| `BUS-31` | Static filter validation (`R1-15C`) | Rejects invalid `FilterMode`, cutoff `< 20` or `> 21,600`, `Q < 0.5` or `> 10.0`, `NaN`, and `±Inf` — **even when `enabled == false`**. |
| `BUS-32` | Bus gain & pan exact table (`R1-15D`) | Verifies `pow(10, dB/20)` across `[-96, +24] dB`; exact pan gains at `-1.0, -0.5, 0.0, +0.5, +1.0`; silent-channel isolation (`(L, 0) → (L*g*gl, 0)`); invalid gain/pan rejected **even when `muted == true`**. |
| `BUS-33` | Reference-render leakage proof (`R1-15E`) | Compares combined Group A+B render against sum of independent solo renders (`render(A) + render(B)`) with group and bus filters enabled; proves `|combined - (solo_A + solo_B)| ≤ 1e-6` (zero cross-routing leakage despite master sum). |
| `BUS-34` | Routed renderer buffer, plan-content & preflight validation (`R3-21`, `R5-22`, `R5-23`) | Verifies rejection with exact error codes and **bit-for-bit unchanged sentinel buffers, `SampleCursor`, `VoiceRoutingState`, `VoiceFilterState`, and envelopes** for every rejected case: (a) invalid `VoiceFilterState` span when enabled, (b) invalid `VoiceRoutingState` span, (c) invalid `group_left`/`group_right` when group filter enabled, (d) invalid `bus_left`/`bus_right`, (e) invalid `group_states`/`bus_states`, (f) mismatched `out_left`/`out_right` or `> block_size`, (g) invalid `group_to_bus[g] >= bus_count` **including for a group with no active voice**, (h) inconsistent `any_group_filter_enabled` or `any_bus_filter_enabled`, (i) malformed plan/state dimensions, (j) invalid active voice snapshot `group_index`, (k) invalid bus mapping for an active voice, (l) stale/inconsistent `VoiceRoutingState` for an active `VoiceId`, and (m) **later-slot failure test** placing an invalid route in a higher slot index with valid sentinel active slots in earlier indices (confirming Pass 1 fails before any earlier slot mutates). Also verifies `has_pending_mixer_tail(plan, state)` returns `false` without accessing malformed/undersized state arrays, and that disabled state/buffer arrays are never accessed. |
| `BUS-35` | Voice identity pairing & resolved bus gain/pan validation (`R6-26`, `R6-27`) | Covers: **(A)** first activation (`cursor=0, sidecar=0, current!=0`), **(B)** existing voice matching cursor/sidecar ID & `group_index`, **(C)** valid hard-cut steal (cursor & sidecar share old non-zero ID, current ID new), **(D)** inconsistent `cursor == current` with old sidecar, **(E)** inconsistent `sidecar == current` with different cursor, **(F)** inconsistent two different old IDs, **(G)** invalid snapshot `active == false`, `slot_index != slot`, or `voice_id != current`, **(H)** invalid resolved `linear_gain` (below min, above max, negative, zero, `Inf`, `NaN`), **(I)** invalid `pan_gain_l`/`pan_gain_r` (negative, `> 1.0`, `Inf`, `NaN`), **(J)** invalid pan pair with both gains `< 1.0`, and **(K)** valid edge values at `-96 dB`, `+24 dB`, and pan endpoints `±1.0`. Every rejected case asserts exact error code and **bit-for-bit unchanged** output/scratch buffers, `SampleCursor`, `VoiceRoutingState`, `VoiceFilterState`, and envelopes. |
| `BUS-36` | Float32 endpoint & voice initialization preflight validation (`R7-28`, `R7-29`) | Covers: **(A)** exact `-96.0F` dB accepted inside `[kMinBusLinearGain, kMaxBusLinearGain]`, **(B)** exact `+24.0F` dB accepted inside bounds, **(C)** `nextafter(-96.0F, 0.0F)` and `nextafter(+24.0F, 0.0F)` accepted, **(D)** conversion/bounds agreement verified under both MSVC and GCC/Clang builds, **(E)** replacement candidate with missing/invalid sample binding fails in Pass 1, **(F)** replacement candidate with invalid asset metadata/sample bounds fails in Pass 1, **(G)** existing voice with non-finite/negative cursor numerics fails in Pass 1, **(H)** existing voice with inconsistent cursor `zone_index`/`asset_index` fails in Pass 1, **(I)** non-finite active `VoiceFilterState` rejected in Pass 1, **(J)** non-finite enabled group/bus `StereoFilterState` rejected in Pass 1, **(K)** later-slot init failure leaves earlier valid slots' cursors, routing, filter states, envelopes, and sentinel buffers bit-for-bit unchanged, and **(L)** runtime non-finite sample data triggers fatal `NonFiniteSample`/`NonFiniteOutput` and aborts offline render without reporting success. |
| `BUS-37` | `VoiceFilterState` identity & lifecycle (`R8-30`, `R9-33`, `R9-35`) | Covers: **(A)** new activation resets filter state and assigns `current_id`, **(B)** hard-cut replacement resets filter state and assigns new `VoiceId`, **(C)** **existing enabled filter-state continuity (continuous vs. segmented reference render):** requires `filter_config.enabled == true` (valid config), `filter_states.size() == engine.max_voices()`, valid `SampleBank` binding with deterministic non-zero input, and two otherwise identical initialized setups (`VoiceEngine`, initialized `SampleCursor`, `VoiceFilterState` with `voice_id == current_id` and finite non-zero seeded integrators, identical interpolation mode and filter parameters within project `block_size`/frame limits): **(1)** Reference renders the complete sequence continuously; **(2)** Segmented renders the identical sequence across multiple consecutive blocks without reinitializing or resetting cursor or filter state between blocks; asserts **bit-for-bit identical (`0`-ULP) concatenated output**, **bit-for-bit identical final `VoiceFilterState` integrators**, `VoiceFilterState.voice_id` unchanged at every block boundary, zero inter-block filter reset, and **at least one relevant integrator changed from its initial seeded value** (proving filter processing actually executed), **(D)** existing voice with stale filter `voice_id` discards old integrators, resets, and assigns `current_id`, **(E)** stale filter state containing `NaN`/`Inf` is reset without rejection, **(F)** matching active filter state containing `NaN`/`Inf` is rejected in Pass 1 with zero mutation, **(G)** inactive slot clears filter state to `VoiceFilterState{}`, and **(H)** disabled `filter_config` never accesses `filter_states`. |
| `BUS-38` | Direct mixer filter-state preflight (`R8-31`) | Covers: **(A)** direct `mix_and_process_buses()` with non-finite early group state, **(B)** non-finite later group state after earlier valid group, **(C)** non-finite bus state after valid groups, **(D)** every group/bus integrator and output/scratch sentinel bit-for-bit unchanged on rejection, **(E)** muted bus filter state neither accessed nor rejected, **(F)** `has_pending_mixer_tail()` returns `false` on malformed/non-finite required state without inspecting later arrays, and **(G)** successful direct calls preserve group/bus tails across blocks. |
| `BUS-39` | Existing `SampleCursor` numeric domain (`R8-32`) | Covers: negative finite `linear_gain` rejected, zero `linear_gain` accepted per contract, `pan < -1.0F` and `pan > +1.0F` rejected, exact `pan = ±1.0F` accepted, `NaN`/`Inf` gain and pan rejected, and **zero mutation** across every live state and sentinel buffer on rejection. |
| `BUS-40` | Public `validate_enabled_mixer_filter_states()` standalone safety (`R9-34`) | Covers Option A direct calls: **(A)** valid dimensions & finite states return `None`, **(B)** undersized `group_states` returns `InvalidBufferSize` without out-of-bounds access, **(C)** undersized `bus_states` returns `InvalidBufferSize`, **(D)** mismatched `group_filters.size()`/`buses.size()`, **(E)** invalid `group_count`/`bus_count` or inconsistent `any_group_filter_enabled`/`any_bus_filter_enabled` flags, **(F)** non-finite early and later enabled filter states return `NonFiniteOutput`, **(G)** muted bus filter states remain completely uninspected, and **(H)** all rejected cases preserve every state content bit-for-bit. |

---

## 8. Listening & Benchmark Plan (Separate from CTest)

### Listening Fixtures (Synthetic Band-Limited Sawtooth, `48 kHz` Stereo Float32)
- Nominal RMS `-18.0 dBFS`, hard sample-peak ceiling `-1.0 dBFS`, matched tolerance `±0.2 dB` when uncapped; report achieved RMS where peak-capped.
1. **LB-1 — Single Bus vs. Multi-Bus**
2. **LB-2 — Two Independently Filtered Groups**
3. **LB-3 — Independent Bus Filters**
4. **LB-4 — Bus Gain, Pan & Mute**
5. **LB-5 — Static Bypass vs. Enabled A/B Comparison:** Two **separate** static renders (click-free runtime switching deferred).

### Standalone Benchmark Matrix (Outside CTest, Release)
- Full render path @ `48,000 Hz`, `2.0 s`, `1` warmup + `5` trials, median `ns/frame/voice` and `RTF`.
- Matrix: active voices `{1, 16, 64}` × filtered groups `{1, 8, 64, 256}` × buses `{1, 4, 8}` × block sizes `{64, 128, 512}` × `{mono, stereo}` × `{all disabled, group-only, bus-only, combined}`.
- *No benchmark numbers are invented in this design-only report.*

---

## 9. Complete File & API Impact Table

| File | Action | Reason |
|---|---|---|
| `include/kestrel/filter_svf.hpp` | Modify | Add `StaticFilterConfig`, `StereoFilterState` (`32 B` + `static_assert`s), `validate_static_filter_config()`. |
| `src/filter_svf.cpp` | Modify | Implement `validate_static_filter_config()`. |
| `include/kestrel/instrument_manifest.hpp` | Modify | `#include "kestrel/filter_svf.hpp"`; define `BusDefinition`; add optional `std::vector<BusDefinition> buses;` (keep `schema_version = 1`). |
| `src/instrument_manifest.cpp` | Modify | Optionally parse top-level `"buses"` array when present. |
| `include/kestrel/bus_mixer.hpp` | **New** | `kMaxBuses`, `kMaxMixerGroups`, `kMaxMixerScratchBytes`, `BusMixerErrorCode`, `BusMixerError`, `GroupFilterSetting`, `BusMixerConfig`, `VoiceRoutingState`, `ResolvedBusConfig`, `BusRoutingPlan`, `BusMixerState`, `build_bus_routing_plan()`, `allocate_bus_mixer_state()`, `render_active_voices_routed()`, `mix_and_process_buses()`, `validate_enabled_mixer_filter_states()`, `has_pending_mixer_tail()` (§5.G–§5.H). |
| `src/bus_mixer.cpp` | **New** | Implement `build_bus_routing_plan()`, `allocate_bus_mixer_state()`, `mix_and_process_buses()`, `validate_enabled_mixer_filter_states()`, `has_pending_mixer_tail()`. |
| `include/kestrel/offline_renderer.hpp` | Modify | Direct `#include "kestrel/filter_svf.hpp"` and `#include "kestrel/bus_mixer.hpp"`; append `BusMixerConfig bus_config{};`. |
| `src/offline_renderer.cpp` | Modify | Build `BusRoutingPlan`, allocate `BusMixerState` off-RT, run legacy fast path (`render_active_voices_block()`) or routed path (`render_active_voices_routed()` → `mix_and_process_buses()`), include `has_pending_mixer_tail()` in EOT check. |
| `include/kestrel/sample_cursor.hpp` | **Unchanged** | `SampleCursor` remains **strictly `48` bytes**; zero routing header dependency added. |
| `src/sample_cursor.cpp` | Modify (minimal) | Implement `render_active_voices_routed()` (§5.H), sharing internal per-voice playback helpers while leaving existing `render_active_voices_block()` untouched verbatim for legacy fast path. |
| `CMakeLists.txt` | Modify | Add `src/bus_mixer.cpp` to `kestrel_core`; register **19th CTest suite** `kestrel_bus_mixer_tests`. |
| `tests/bus_mixer_tests.cpp` | **New** | Complete `BUS-01`–`BUS-40` deterministic test suite. |
| **Untouched** | — | `zone_selector.*`, `voice_engine.*`, `resampler_table.*`, `golden_reference_tests.cpp`, `extended_listening_tests.cpp`, `windowed_sinc_tests.cpp`, `velocity_curve_tests.cpp`, `filter_svf_tests.cpp`, `.github/workflows/ci.yml`, `docs/ROADMAP.md`. |

---

## 10. Dependency Graph, Risks & Decisions Pending Formal Acceptance

```text
DSP-001 (Interpolation) ─┐
DSP-002 (Velocity Gain) ─┴─► DSP-003 (Per-Voice SVF) ──► DSP-004 (Group/Bus Routing + Static SVF) ──► DSP-005 (EQ/Comp) ──► DSP-006 (Convolution + Aux Sends)
```

### Risks
1. **Per-sample trig cost in `process_svf_sample()`:** Precomputed static SVF coefficients will be evaluated only if benchmark measurements warrant it.
2. **Worst-case group scratch (`8.27 MiB` @ `256` groups, `4096` frames):** Mitigated by lazy allocation (`0 B` when disabled) and hard `16 MiB` logical payload cap.
3. **Long high-`Q` tail drain:** Bounded by `max_tail_frames`.
4. **Source-only compatibility:** Appending `BusMixerConfig` requires caller recompilation (no binary ABI guarantee).

### Formally Accepted Architecture Decisions (2026-12-21)
1. Confirm `schema_version = 1` + optional `"buses"` + API-level `OfflineRenderConfig::bus_config` precedence.
2. Confirm `kMaxBuses = 8`, `kMaxMixerGroups = 256`, `kMaxMixerScratchBytes = 16 MiB` (logical payload).
3. Confirm deferring aux sends to `DSP-006`.
4. Confirm skipping muted bus filter execution for immutable offline sessions (live-host unmute policy deferred).
5. Confirm lazy off-RT allocation of group buffers, group filter states, and bus filter states.

---

## 11. Proposed Implementation Sequence (After Formal Acceptance Only)
1. Add `StaticFilterConfig`, `StereoFilterState`, `validate_static_filter_config()` to `filter_svf.hpp/.cpp`.
2. Add `BusDefinition` & optional `"buses"` parsing to `instrument_manifest.hpp/.cpp` (`schema_version = 1`).
3. Add `include/kestrel/bus_mixer.hpp` and `src/bus_mixer.cpp`.
4. Add minimal per-voice target-buffer routing helper in `sample_cursor.cpp` (preserving `48`-byte `SampleCursor` and default `0`-ULP fast path).
5. Wire `BusMixerConfig`, `BusRoutingPlan`, `BusMixerState`, and `has_pending_mixer_tail()` into `offline_renderer.hpp/.cpp`.
6. Register `kestrel_bus_mixer_tests` (`19th` suite) in `CMakeLists.txt` and implement `BUS-01`–`BUS-40`.
7. Verify MSVC Release, WSL2 GCC/Clang Release (`19/19`), golden render tests + SHA-256, run standalone benchmark, and generate `LB-1`–`LB-5` listening fixtures.

---

**Current Status:** **R10 Independent Design Review PASS; Formally Accepted (2026-12-21); DSP-004 Implementation Authorized.** *(Historical note: prior to formal acceptance on 2026-12-21, Revisions R0–R10 operated under a strict design-only workflow gate.)*

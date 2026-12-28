# Kestrel Product Roadmap

**Current product direction:** a reusable, Synthage-like multisample virtual-instrument platform and application, with category-based instrument selection and a large audited multisample library. CFX Premium is the first deep reference instrument, not the product boundary.

**Source of truth:** `docs/KSE_PROJECT_LEDGER.md`. This roadmap is a navigational summary. Verify current PR/branch state in GitHub; do not infer state from checkboxes alone.

## Completed / accepted engineering foundation

### KSE-001 — Portable Core Foundation
- [x] C++20 CMake baseline, AudioBuffer abstraction and test foundation.
- [x] Initial reference architecture and WAV/instrument metadata model.

### KSE-002 — WAV Reader and Instrument Manifest
- [x] Versioned JSON manifest and safe WAV RIFF parser/decoder.
- [x] PCM16/24/32, IEEE float32 and extensible WAV coverage.
- [x] Malformed-file, truncation, endian, overflow and bounds tests.
- [x] Sample provenance and local asset path policy.

### KSE-003 — Zone Selector and Velocity Layers
- [x] 88-key / nine-layer fixture, inclusive velocity boundaries and root-key/tuning validation.
- [x] Separate normal and damper articulations.
- [x] Full MIDI key-range indexing and invalid-articulation rejection.

### KSE-004 — Polyphonic Voice Engine
- [x] Note-on/off, voice IDs, ADSR, sustain CC64, deterministic voice stealing, repeated notes, panic/all-notes-off.
- [x] Damper selection policy, finite one-shot release behavior and zero-allocation real-time verification.
- [ ] Reconcile any remaining review/acceptance bookkeeping against GitHub before treating this milestone as formally closed.

### KSE-005 — Offline Renderer and Golden References
- [x] IMP-001 through IMP-010 implementation milestones recorded complete/merged.
- [x] IMP-011 controlled golden reference renders and matched-loudness listening package — merged via PR #21 (2026-12-20).

### KSE-006 — Playback Quality and DSP
- [x] DSP-001a/001b resampling.
- [x] DSP-002 velocity-to-amplitude response.
- [x] DSP-003 per-voice SVF and modulation.
- [x] DSP-004 group/bus routing and per-group/per-bus SVF (PR #26).
- [x] DSP-005a parametric EQ (PR #28).
- [x] DSP-005b peak-only dynamics compressor (PR #29).
- [x] DSP-006 auxiliary sends.
- [x] DSP-007 partitioned convolution reverb; PR #36 merged and accepted. The acceptance basis was objective QA; no human playback audition was claimed.

### KSE-007 — Live Windows Host and MIDI
- [x] KSE-007a portable live event/session foundation — PR #37 merged.
- [x] KSE-007b pitch bend and MIDI channel event behavior — PR #38 merged.
- [x] KSE-007c Windows WASAPI/WinMM host foundation and session controller — PR #39 merged.
- [ ] KSE-007d Windows host CLI, diagnostics and device verification — PR #40 open, Draft and unmerged at last verification. Preserve its defined scope and obtain formal user acceptance before merging. See the Ledger for exact head SHA, CI and physical-verification state.

## Current product workstreams — accepted sequencing and explicit authorization boundaries

### Phase 0 — Project continuity and product-vision alignment <complete 2026-12-27>
- [x] Update the canonical Ledger to the multi-instrument Synthage-like platform vision.
- [x] Keep README, roadmap, root agent instructions and session handoff synchronized.
- [x] Review and merge documentation-only PR #41 after successful CI run #199.

### Phase 1 — Full sample-library and instrument inventory <complete 2026-12-27>
- [x] Reconciled `20,074` unique sample references against `20,074` physical `.wav` files (`20.982 GiB`); strict audit returned `0` missing, `0` orphaned, `0` ambiguous references, `0` duplicate basenames, and `0` structurally invalid WAV headers.
- [x] Inventoried hashes (`115` SHA-256 duplicate pairs), formats (`11,025`/`22,050`/`48,000 Hz`, 16/24-bit PCM, mono/stereo), durations (`148.55` hours), and frames (`6,193,773,522`).
- [x] Built 12-category / 278-non-empty-group / 38,274-zone catalog (`7,246` cross-group shared samples, `5,736` looped zones).
- [x] Documented source provenance, `UNKNOWN` Kontakt/KSP fields, and distribution-rights gate (`docs/KSE_PHASE1_SAMPLE_LIBRARY_INVENTORY.md`).

### Phase 2 — Universal instrument model, memory governance and DFD streaming <R4 accepted; production implementation authorized 2026-12-27>

The user granted standing authorization on 2026-12-27 for subsequent KSE implementation increments within the accepted architecture and design constraints. New architectural decisions and material scope expansions still require documented review.
- [x] Accept Revision R4, including the 492 MiB global memory ceiling and pool caps, one RT audio thread plus one DFD worker, max phase increment 8.0 / 16,384 preload frames, and explicit `UNKNOWN` fields deferred to Phase 3 evidence.
- [ ] Implement schema v2 manifest types, five-state parameter semantics and schema v1 compatibility.
- [x] Implement and formally accept the shared 492 MiB `GlobalAudioMemoryBudget` foundation (**2A-001**; user accepted 2026-12-27 and PR #43 merged as `f1298cc9ccc0f6d5b04433a4268a0c5810dadd8f`), reserve-before-allocation, per-pool accounting, RAII rollback and concurrency tests.
- [ ] **2A-002 — implemented and verified on `feature/kse-phase2-2a002-samplebank-memory-budget` (Draft PR #45; CI #245 passed on Windows and Linux; independent review passed; pending formal user acceptance):** integrate `GlobalAudioMemoryBudget` into `SampleBank`, reserve all temporary and retained pools before allocation, deduplicate by canonical `PhysicalAssetKey` (Windows `CompareStringOrdinal` UTF-8->UTF-16 with explicit API-failure handling; POSIX case-sensitive) while preserving aliases, enforce the 256 MiB per-instrument preload limit in preflight, bound `DecoderScratch` via streaming WAV decode (`<= 1 MiB`) with file mutation detection, and test move ownership, failure rollback, WAV streaming parity, and concurrent instrument reservations.
- [ ] Implement fixed-capacity DFD rings, worker-only file/decode/cache operations, race-safe cancellation/retirement, frame-index continuity, and starvation behavior.
- [ ] Implement immutable runtime-package publication and off-RT epoch reclamation for instrument switches.
- [ ] Add offline/streaming parity, memory/performance measurements, cross-compiler tests and CI coverage.

### Phase 3 — Reusable sampler and Synthage-like processing
- [ ] Close evidence-backed gaps in envelopes, modulation, filters, group processing, EQ, dynamics, sends, convolution, delay, master processing and instrument-specific behavior.
- [ ] Separate common DSP features from per-instrument configuration.
- [ ] Implement through reviewed phases with automated tests, performance evidence and explicit authorization.

### Phase 4 — Library and application integration
- [ ] Integrate multi-instrument catalog and category browser.
- [ ] Support loading and switching representative instruments.
- [ ] Add mixer, routing and saved instrument state while keeping UI out of the real-time core.

### Phase 5 — Consolidated quality evaluation
- [ ] Broad mapping/articulation/velocity/streaming/DSP/routing/performance tests.
- [ ] Controlled reference renders across representative instruments, including CFX Premium.
- [ ] Comprehensive human listening at major integration gates, not after every small task.
- [ ] Evidence-driven correction and optimization cycles.

## Continuous verification policy

- Continue relevant automated unit, integration, regression, cross-compiler and CI tests for every implementation task.
- Keep automated tests, physical-device verification, and human listening as distinct evidence categories.
- A passing build or test suite does not establish Synthage sound-quality parity.
- Exact Synthage replication is not promised; target the closest defensible sound/behavior match supported by evidence and technical constraints.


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

The Kontakt mapping export for `Synthage_Test_Extract` reports 356 groups, 38,274 zones and 20,074 unique sample references overall. Actual local asset reconciliation, instrument/category cataloguing, complete per-instrument configuration and usage/distribution-rights review remain to be completed. CFX Premium is the first deep reference instrument, not the product boundary. The sound goal is to approach Synthage as closely as evidence and engineering constraints allow, not to promise exact copying.

## Verified repository/PR snapshot at handoff

- Repository: `natoymahalfifty1/Kestrel-Sampler-Engine`; default branch: `main`.
- PR #40: KSE-007d Windows host/diagnostics; OPEN, Draft, unmerged at the last live check. Do not merge before its own verification and formal user acceptance.
- PR #41: documentation branch `docs/kse-project-ledger`; OPEN and not merged at last verification. It contains Ledger Revision 1.3, updated README and ROADMAP, root AGENTS.md, this handoff, and a reusable new-session startup prompt. These files are not yet in main. Always query the live PR head, mergeability and ahead/behind status rather than relying on a saved SHA.
- KSE-007a/#37, KSE-007b/#38 and KSE-007c/#39 are recorded as merged. Verify latest GitHub state before relying on this snapshot.

## Existing technical context

- Portable sampler/DSP foundation through KSE-006 is substantially advanced.
- DSP-003 SVF, DSP-004 routing, DSP-005 EQ/compressor, DSP-006 auxiliary sends and DSP-007 convolution have completed/accepted work; consult the Ledger for precise boundaries and evidence.
- KSE-007d has physical Windows audio startup confirmation through earphones, but some physical MIDI/device and human listening checks remain outstanding.
- The corrected CFX MIDI-60 harness fixture covers only two normal velocity layers and two damper layers for one key. It is not full 88-key × nine-layer verification and does not demonstrate Synthage parity.
- The user previously reported the Kestrel CFX sound was far from Synthage; this is a user listening observation, not a full controlled A/B diagnosis.

## Current active task

**Phase 0 — Project Continuity and Product-Vision Alignment.**

The documentation updates have been written on PR #41. Remaining Phase 0 work: review the complete PR diff, run documentation consistency checks, then merge the documentation PR when it is verified and ready. Do not create another branch or PR for the same documentation work.

After Phase 0, the next product priority is **Phase 1 — Full Sample-Library and Instrument Inventory**, not another immediate full listening test and not an automatic new DSP implementation.

## Phase 1 expected deliverable

Reconcile mapping exports with actual local sample assets. Report:
- Actual file count and total bytes.
- Missing and orphaned references.
- Duplicate content by hash.
- Formats, sample rates, channel counts, bit depths and durations.
- Instrument/category/group/articulation catalog.
- Key/velocity coverage and mapping/configuration completeness.
- Provenance, source dependencies and unknown fields.
- Usage/distribution-rights questions that must be resolved before shipping assets.

Do not claim that 20,074 audio files are all physically present merely because the export reports 20,074 unique references.

## Workflow rules

- Run automated tests and regression checks continuously as relevant.
- Schedule full human listening and matched-loudness A/B comparisons at major integration gates, not after every small task.
- Keep technical tests, device checks and human listening distinct.
- No blanket authorization for unimplemented DSP or platform features is implied by this roadmap.
- Obtain explicit authorization for newly scoped implementation after requirements/design review.
- Preserve all unrelated work and local assets.

## End-of-session closeout

Update the Ledger for durable facts and decisions. Update this handoff with the verified branch/PR/commit, tests, current blockers and next authorized task. Keep this file short enough to serve as a quick startup document.

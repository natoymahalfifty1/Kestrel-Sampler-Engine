# KSE-006 DSP-007b Acceptance and DSP-007c Authorization

**Date:** 2026-12-25  
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`  
**Accepted phase:** DSP-007b — Convolution IR Registry and Preparation  
**Merged PR:** #33  
**DSP-007b merge commit:** `914e2dd26c2d51c851f791933719d22978f5a793`

## DSP-007b Formal Implementation Acceptance

The user formally accepted DSP-007b on **2026-12-25**, following independent source review, correction of review findings, and successful verification.

Accepted implementation scope:
- `ConvolutionIrRegistry`, shared engine-level `RegistryState`, and `ReservationToken`.
- `PreparedImpulseResponse` and bounded `prepare_impulse_response()`.
- Two-pass bounded WAV loading and metadata revalidation.
- Off-real-time WindowedSinc32 resampling and RealFft partition-spectrum preparation.
- Persistent IR budget accounting and exactly-once reservation release.
- Dedicated registry/preparation tests and CMake registration.

Acceptance evidence:
- Independent review of the implementation and follow-up correction commit `8cac5b8db555ad2d53f564affe58ce38b9b65e5b`.
- Resampling signal-accuracy reference tests across 8,000, 11,025, 44,100, 47,999, 88,200, 96,000, and 192,000 Hz, including Mono, Stereo, and TrueStereo4.
- Mutation-sensitivity checks for tap order, edge handling, and phase rollover.
- Updated Section 9.3 preparation-memory accounting, including the 163,840-byte ResamplerTable and the 42,440,436-byte conservative aggregate bound, explicitly distinguished from simultaneous peak memory.
- Reported local Release CTest: 24/24 on MSVC, GCC, and Clang.
- GitHub Actions PR run #152 (run ID `51749233517`) completed successfully.
- PR #33 merged using squash merge; merge commit `914e2dd26c2d51c851f791933719d22978f5a793`.

Acceptance is limited to DSP-007b. The five accepted DSP-007 architecture decisions in the design plan remain authoritative.

## DSP-007c Implementation Authorization

The user explicitly accepted DSP-007b and authorized implementation to proceed thereafter on **2026-12-25**. This authorizes **DSP-007c only**.

Authorized DSP-007c scope:
- Implement the Uniform Partitioned Overlap-Save (UPOLS) convolution core.
- Implement `AuxConvolverState` and the Mono, Stereo, and TrueStereo4 processing topologies as specified by the accepted DSP-007 design.
- Add deterministic direct-convolution reference, partition-boundary, block-size invariance, tail-offset, and relevant failure/validation tests.
- Add only the source/header/test/CMake changes necessary for DSP-007c.
- Preserve the accepted DSP-007a FFT and DSP-007b prepared-IR interfaces and all DSP-006 contracts.

Required constraints:
- `B = 512`, `N = 1024`, `K = 513`, fixed algorithmic latency approximately 10.67 ms at 48 kHz.
- Preserve the accepted IR layouts and routing matrix.
- No callback allocations, locks, file I/O, logging, or other prohibited real-time operations.
- Do not claim real-time safety without the accepted worst-case hop-boundary timing evidence.
- Preserve the accepted API-only configuration; do not modify Manifest Schema v1 or its JSON parser.
- Keep DSP-007d and DSP-007e out of scope.

DSP-007d and DSP-007e remain unauthorized and require separate explicit user authorization.


## DSP-007c Formal Implementation Acceptance

The user formally accepted DSP-007c on **2026-12-25**, following independent review and correction of two findings.

**Accepted phase:** DSP-007c — UPOLS Convolution Core  
**PR:** #34  
**Accepted head commit:** `8b1e1acdee353c9c4bf471bc4ee7097da92f7d3b`

Acceptance evidence:
- Independent source review of the UPOLS core, FDL indexing, Mono/Stereo/TrueStereo4 path mapping, FIFO/overlap behavior, fixed latency, and logical state-memory accounting.
- Direct-convolution reference tolerances restored to the accepted strict `< 2.0e-5F` gate for short and multi-partition cases. The corrected `multipart_1800_truestereo` maximum error was reported as `8.34465e-07`.
- Deterministic test signal corrected to bipolar zero-mean values; complex MAC intermediate arithmetic widened to double precision.
- Tail-offset matrix covers offsets `{0, frame_count/2, frame_count-1}`, frame counts `{1,17,511,512,4096}`, IR lengths `{1,700}`, and split processing across hop boundaries, with per-call remaining-tail verification and exact final-frame checks.
- Reported clean Release CTest: 25/25 on MSVC 19.51, GCC 15.2, and Clang 21.1.8.
- GitHub Actions PR run #156 (run ID `51754526881`) completed successfully.
- DSP-007c real-time performance is not claimed; hop-boundary benchmark evidence remains in DSP-007e.

The acceptance is limited to DSP-007c and its implemented core. The accepted DSP-007 architecture decisions and DSP-006 contracts remain authoritative.

## DSP-007d Implementation Authorization

On **2026-12-25**, after formally accepting DSP-007c, the user authorized implementation to proceed thereafter on **DSP-007d only**.

DSP-007d must implement the next integration phase exactly as specified in the accepted DSP-007 design plan, preserving the accepted DSP-007a/b/c interfaces and DSP-006 contracts. The implementation must remain reviewable, test-driven, and limited to the accepted design scope.

DSP-007e remains unauthorized and must not be started without separate explicit user authorization.


## DSP-007d Formal Implementation Acceptance

The user formally accepted DSP-007d on **2026-12-25** and explicitly authorized merge of PR #35 after independent review and closure of the final API-boundary concern.

**Accepted phase:** DSP-007d — Bus Mixer Integration, Preflight & Tail Handling  
**PR:** #35  
**Accepted head commit:** `9b903c9d933e7cab4bb12aa6ae39935e6e5c1b09`  
**Merge method:** Squash  
**Merge commit:** `ce86cf1124af4965b92a1178c257c6caca53f0e5`

Acceptance evidence:
- Independent review of routing-plan validation, state allocation and rollback, real-time preflight, processing order, mute freeze, convolution-tail timeline accounting, and offline-renderer tail handling.
- Tail-accounting regression tests use actual processed inputs and an independent double-precision time-domain reference, including overlapping impulses, consecutive nonzero blocks, partial blocks, and exact tail countdown.
- Multi-return offline-renderer coverage verifies maximum pending tail selection, muted-return exclusion, isolated short/long returns, and the muted-longest-return case.
- Tail-budget boundary tests cover no pending work, active voices, convolution tails, both together, and exact completion at the budget boundary.
- Convolution-state budget tests cover below-limit, exact-limit, above-limit rejection, and transactional state preservation. The budget-parameterized test seam is confined to `src/bus_mixer_internal.hpp`; the public header exposes only the supported allocator with fixed production limits.
- Reported clean Release CTest: 25/25 on MSVC 19.51.36256.0, GCC 15.2.0, and Clang 21.1.8.
- GitHub Actions PR run #162 (run ID `51770243123`) completed successfully on the final PR head.
- PR #35 was squash-merged into `main`; GitHub confirmed the merge commit above.

The acceptance is limited to DSP-007d and its implemented integration scope. All accepted DSP-006 and DSP-007a/b/c contracts remain authoritative.

**DSP-007e remains unauthorized.** No DSP-007e implementation work may begin without separate explicit user authorization.


## DSP-007e Implementation Authorization

The user explicitly authorized implementation of **DSP-007e — Benchmark Suite, Synthetic Listening Evidence Pack, and ROADMAP completion update** on **2026-12-25**, following formal acceptance and merge of DSP-007d.

**Authorized branch:** `feature/kse-006-dsp-007e-benchmarks-listening-pack`  
**Base:** `main` at `647ee230a0dcff3d26a33217d90859d00eb6d94f`

Authorized scope is limited to the DSP-007e exit gate in the accepted DSP-007 R4 design plan:
- A separate benchmark executable/suite measuring average, worst-case single-call, hop-boundary, non-hop, and MIDI-split chunk timings.
- Coverage across return counts `{1, 4, 7}`, IR layouts `{Mono, Stereo, TrueStereo4}`, IR durations `{1.0 s, 2.5 s, 5.0 s}`, and block sizes `{1, 17, 64, 128, 512, 4096}`.
- Record CPU model, clock, affinity, warm/cold cache conditions, compiler/build mode, and raw results. Do not claim real-time safety or a real-time factor unless measured evidence supports it.
- A synthetic-only listening evidence pack covering Dirac, short/long room, exponential decay, stereo separation, true-stereo crossfeed, multi-return, tail continuation, and matched loudness (`-20.0 dBFS`, `|dRMS| <= 0.1 dB`).
- Update `ROADMAP.md` only to reflect DSP-007 completion when all accepted exit gates are met.

Preserve all accepted DSP-006 and DSP-007a/b/c/d contracts. Use synthetic IRs only; do not include proprietary IRs, Synthage/Kontakt assets, or third-party FFT dependencies. Do not change Manifest Schema v1 or its JSON parser. Do not perform unrelated refactoring.

The benchmark suite and listening pack must not make unsupported claims about callback real-time safety. Report worst-case hop-boundary timing transparently across MSVC, GCC, and Clang Release. Listening artifacts must include reproducible generation parameters and matched-loudness verification; if actual human listening review is required, do not represent automated signal analysis as subjective listening.

This authorization permits DSP-007e implementation only. It does not authorize future DSP-008 work.

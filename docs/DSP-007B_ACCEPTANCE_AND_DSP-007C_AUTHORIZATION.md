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

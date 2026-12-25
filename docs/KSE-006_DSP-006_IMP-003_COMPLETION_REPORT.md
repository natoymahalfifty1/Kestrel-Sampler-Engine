# KSE-006 DSP-006 IMP-003 — Completion Report

**Status:** Accepted by the user as part of formal DSP-006 acceptance on 2026-12-25.
**Base:** IMP-002 commit `5238edfd32eba8896fa19905abd2b5cc34e49172`
**Implementation commit:** `3d71169026941b65ebffcaf51e2297d707cefeda`
**Scope:** Send sample accumulation, auxiliary return processing, master integration, and aux tail participation. No convolution/reverb or live plan publication.

## Changed files

- `src/bus_mixer.cpp` — deterministic send copies, aux return DSP/gain/pan, master summation integration, and aux SVF/EQ tail detection.
- `tests/bus_mixer_tests.cpp` — signal-flow, determinism, mute/freeze, tail, zero-allocation, partition, preflight, and DSP regression coverage.
- `docs/ROADMAP.md` — records IMP-003 as implemented, pending independent review.
- `docs/KSE-006_DSP-006_IMP-003_COMPLETION_REPORT.md` — this report.

## Signal flow

- Source groups accumulate before source SVF → EQ → compressor.
- After source inserts, active sends copy stereo samples into aux accumulators. `PreFader` taps before source gain/pan; `PostFader` taps after source gain/pan. Send gain applies equally to both channels. The source direct contribution is preserved once.
- Source buses are traversed in ascending effective index, with configured send order inside each source. Direct source sums are accumulated in ascending source index. Auxiliary returns are processed and summed in declaration order: SVF → EQ → compressor → gain → pan. Master EQ then compressor remain last.
- Muted sources contribute neither direct audio nor sends. Muted returns contribute exact silence and do not advance SVF/EQ/compressor state. No live unmute behavior is introduced.
- Audible enabled aux SVF and EQ states now extend tail detection. Muted returns are excluded and compressor envelope remains excluded. The existing offline `max_tail_frames` cap applies to aux tails.

## Real-time and failure behavior

The complete plan/state preflight remains before output clearing, aux scratch clearing, or DSP state mutation. It checks routing counts, all send indices and uniqueness, `requires_aux_processing`, stage flags, exact scratch/state lengths, resolved DSP parameters, and active DSP state finiteness. `render_active_voices_routed()` invokes that validation before clearing source/group scratch or advancing voice envelopes. The independent-review follow-up adds an active-voice test that runs a valid plan with multiple sends and returns through rendering and mixing, then corrupts a later send and verifies the voice snapshot/envelope, cursors, routing state, voice filter state, scratch buffers, and envelope output remain unchanged. Offline invalid-route propagation is also checked to leave both output and report absent. Processing uses only bounded bus/send loops and preallocated vectors; no strings, locks, atomics, graph traversal, or allocation were added to RT.

Once sample processing begins, non-finite samples or arithmetic can fail after earlier frames/stages have changed state. This is the established processing-time failure boundary; no rollback is promised. Offline render reports failure rather than successful output. Live callback policy and live routing publication remain out of scope.

## Tests

- Pre/post tap placement, source insert tap timing, source mute, direct-path once-only behavior, multiple sources/returns, deterministic accumulation order, stereo isolation, and repeated bitwise render.
- Aux SVF/EQ/compressor, return gain/pan, master EQ/compressor order, active-path scale-aware comparison, zero allocation, and block partition invariance.
- Muted return exact silence and DSP state freeze; aux SVF/EQ tail detection, compressor exclusion, muted tail exclusion, and offline `max_tail_frames` cap.
- Active-voice valid auxiliary render plus mix; malformed later-send preflight with complete engine/cursor/filter/routing/scratch/output no-mutation assertions; offline invalid-route error propagation without output/report success.
- Existing DSP-004/005, golden, offline, EQ, compressor, and IMP-002 allocation/preflight regression tests.

## Verification

Commands and results:

```text
cmake -S . -B build-imp002-gcc-clean -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++
cmake --build build-imp002-gcc-clean --parallel 4
ctest --test-dir build-imp002-gcc-clean --output-on-failure  # 21/21 passed

cmake -S . -B build-imp002-clang-clean -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build build-imp002-clang-clean --parallel 4
ctest --test-dir build-imp002-clang-clean --output-on-failure # 21/21 passed
```

GCC 15.2.0 and Clang 21.1.8 Release builds completed successfully after the review-follow-up tests, and each full CTest run passed **21/21**. Windows MSVC was not available in the environment. GitHub Actions **Kestrel CI run #132** for pull-request commit `8c460aa750626e718abae8a7ba87e9ffce9ad999` completed successfully, including build, test, golden-reference artifact, and extended-listening artifact steps.

## Remaining limitations

Convolution/reverb, live plan publication, live callback non-finite recovery policy, and benchmarks remain outside DSP-006 IMP-003. The separate LST-001 listening evidence milestone is complete and accepted; manual headphone listening was explicitly waived by the user in favor of the delegated objective signal-quality review.

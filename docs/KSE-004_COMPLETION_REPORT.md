# KSE-004 Completion Report — Polyphonic Voice Engine & Note Lifecycle

**Date:** 2026-12-19  
**Milestone:** KSE-004 (Polyphonic Voice Engine and Note Lifecycle)  
**Specification:** [`KSE-004_VOICE_ENGINE_SPEC.md`](./KSE-004_VOICE_ENGINE_SPEC.md) (v4, formally accepted)  
**Tracking Issue:** #4  

## Scope Delivered
- [`include/kestrel/voice_engine.hpp`](../include/kestrel/voice_engine.hpp) & [`src/voice_engine.cpp`](../src/voice_engine.cpp):
  - Preallocated fixed-size voice pool (`1..512`) and `pending_releases_` pool in `VoiceEngine::create()`.
  - Full `1..UINT64_MAX` monotonic `VoiceId` allocation with `voice_id_exhausted_` flag (never wraps, never reset by `panic()`).
  - Repeated same-pitch `note_on` and deterministic FIFO `note_off` matching; unmatched `note_off` returns `Ok` with `released_voice_id == 0`.
  - Per-channel CC64 sustain (`>= 64` down, `<= 63` up), idempotent transitions, and two-pass pedal-up release.
  - Sample-rate-aware linear ADSR (`Attack`, `Decay`, `Sustain`, `Release`, `Idle`) and dedicated finite one-shot `OneShotEnvelopeParameters` (`Attack -> Release -> Idle`) for auxiliary `Release` voices, both advancing in strictly `O(max_voices)` via integer stage subtraction.
  - Deterministic voice-stealing total order (Tier 0 `Release` → Tier 1 `sustain_deferred` → Tier 2 held; lowest `envelope_level`; smallest `voice_id`).
  - `channel_all_notes_off`, `all_notes_off` (no auxiliary Release spawn, exact `affected_count`), and immediate `panic()`.
  - `VoiceZoneSnapshot` & `PendingRelease` POD copying (no strings, paths, or raw pointers retained).
  - Allocation-free single-voice and `copy_active_snapshots(std::span<VoiceSnapshot>)` inspection APIs.
- [`tests/voice_engine_tests.cpp`](../tests/voice_engine_tests.cpp) & [`CMakeLists.txt`](../CMakeLists.txt):
  - Scoped `operator new`/`operator delete` allocation counter proving `0` real-time allocations across every event, advance, and snapshot call.
  - Exhaustive unit tests for all Section 5 cases including `UINT64_MAX` exhaustion, block-partition determinism, one-shot envelope boundaries, and pedal-up multi-release handling.

## Clean Windows Build & CTest Output
- **Compiler:** `MSVC 19.51.36256.0` (Visual Studio 18 2026, Windows SDK `10.0.26100.0`)
- **CMake / CTest:** `4.4.3`
- **Commands:**
  ```powershell
  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
  cmake --build build --config Release
  ctest --test-dir build -C Release --output-on-failure
  ```
- **Build Result:** Exit code `0`, 0 warnings, 0 errors (`/W4 /WX /permissive-`).
- **CTest Output:**
  ```text
  Test project D:/projects/Kestrel-Sampler-Engine/build
      Start 1: kestrel_core_tests
  1/5 Test #1: kestrel_core_tests ...............   Passed    0.03 sec
      Start 2: kestrel_wav_reader_tests
  2/5 Test #2: kestrel_wav_reader_tests .........   Passed    0.02 sec
      Start 3: kestrel_manifest_tests
  3/5 Test #3: kestrel_manifest_tests ...........   Passed    0.02 sec
      Start 4: kestrel_zone_selector_tests
  4/5 Test #4: kestrel_zone_selector_tests ......   Passed    0.02 sec
      Start 5: kestrel_voice_engine_tests
  5/5 Test #5: kestrel_voice_engine_tests .......   Passed    0.03 sec

  100% tests passed out of 5

  Total Test time (real) =   0.14 sec
  ```

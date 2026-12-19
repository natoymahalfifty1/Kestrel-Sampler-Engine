# KSE-003 Completion Report — Deterministic Zone Selector & Velocity-Layer Mapping

**Date:** 2026-12-19  
**Milestone:** KSE-003 (Zone Selector and Velocity Layers)  
**Tracking Issue:** #3  

## Design Decisions
- **Specification:** Documented in [`ZONE_SELECTOR_SPEC.md`](./ZONE_SELECTOR_SPEC.md) prior to implementation.
- **Immutable Build / Real-Time Safe Lookup:** `ZoneSelector::create(const InstrumentManifest&)` validates all groups, `group_id` references, key/velocity bounds, `root_key`, and `tuning_cents` off the audio thread, and pre-buckets zone indices by `(ArticulationType, midi_key)`. `ZoneSelector::select(midi_key, midi_velocity, articulation)` is `noexcept`, allocation-free, lock-free, and `O(zones_at_key)`.
- **Inclusive Boundaries & Velocity Semantics:** Matches `key_low <= midi_key <= key_high` and `velocity_low <= midi_velocity <= velocity_high`. Positive note-on velocity `1..127` is required (`midi_velocity == 0` or `> 127` or `midi_key > 127` returns `ZoneSelectionStatus::InvalidInput`).
- **Ambiguity Policy:** Never silently selects the first overlapping zone. `0` matches -> `NoMatch`; `1` match -> `Matched`; `>= 2` matches -> `Ambiguous` with `match_count` and `selected == std::nullopt`.
- **Root Key & Tuning Constraints:** `root_key` must be in `0..127`; `tuning_cents` must be finite and in `[-1200.0f, +1200.0f]` (±1 octave) without silent clamping, enforced in both [`instrument_manifest.cpp`](../src/instrument_manifest.cpp) and [`zone_selector.cpp`](../src/zone_selector.cpp).

## Scope Delivered
- [`docs/ZONE_SELECTOR_SPEC.md`](./ZONE_SELECTOR_SPEC.md)
- [`include/kestrel/zone_selector.hpp`](../include/kestrel/zone_selector.hpp)
- [`src/zone_selector.cpp`](../src/zone_selector.cpp)
- [`include/kestrel/instrument_manifest.hpp`](../include/kestrel/instrument_manifest.hpp) & [`src/instrument_manifest.cpp`](../src/instrument_manifest.cpp) (shared `kMinTuningCents`/`kMaxTuningCents` validation)
- [`tests/zone_selector_tests.cpp`](../tests/zone_selector_tests.cpp) & [`tests/instrument_manifest_tests.cpp`](../tests/instrument_manifest_tests.cpp)
- [`CMakeLists.txt`](../CMakeLists.txt) (`kestrel_zone_selector_tests` target and CTest registration)

## Test Coverage
- Synthetic 88-key (`21..108`) × 9-velocity-layer (`1–24, 25–48, 49–61, 62–72, 73–83, 84–94, 95–105, 106–116, 117–127`) fixture for both `Normal` (792 zones) and `Damper` (792 zones) articulations — exhaustively tested at every key and every layer boundary.
- Multi-key span endpoints (`key_low`, `key_high`, `semitone_offset`), out-of-range keys, and unmapped articulations (`NoMatch`).
- Overlapping zones (`Ambiguous` with `match_count == 2`).
- Invalid inputs (`velocity == 0`, `velocity == 128`, `key == 128`).
- `root_key` (`0`, `127`, `128`) and `tuning_cents` (`-1200`, `+1200`, `-1200.1`, `+1200.1`, `NaN`) validation.

## KSE-003-R1 Remediation Fixes Applied
1. **Non-wrapping bucket loop (`src/zone_selector.cpp`):** Replaced `std::uint8_t` loop counter with `std::size_t` when populating `(articulation, key)` buckets, and added regression tests for `key_high = 127`, full `0..127` range, and selection at MIDI key `127`.
2. **Explicit invalid articulation rejection (`include/kestrel/zone_selector.hpp`, `src/zone_selector.cpp`):** Changed `articulation_index()` to return `std::optional<std::size_t>` with no `Normal` fallback; `ZoneSelector::create()` rejects invalid group articulations with `ZoneSelectorErrorCode::InvalidArticulation`, and `ZoneSelector::select()` returns `ZoneSelectionStatus::InvalidInput`.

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
  1/4 Test #1: kestrel_core_tests ...............   Passed    0.04 sec
      Start 2: kestrel_wav_reader_tests
  2/4 Test #2: kestrel_wav_reader_tests .........   Passed    0.04 sec
      Start 3: kestrel_manifest_tests
  3/4 Test #3: kestrel_manifest_tests ...........   Passed    0.04 sec
      Start 4: kestrel_zone_selector_tests
  4/4 Test #4: kestrel_zone_selector_tests ......   Passed    0.06 sec

  100% tests passed out of 4

  Total Test time (real) = 0.21 sec
  ```

## Independent Review & Acceptance
- **Reviewed commit:** `16aed5968a784e92143f6f307cdfb373f3d71291` on public `main`.
- **Review findings:** Both KSE-003-R1 findings independently verified as resolved:
  1. Bucket construction uses a non-wrapping `std::size_t` key counter and tests cover key 127 and the full MIDI range 0..127.
  2. Invalid articulation values are explicitly rejected during selector construction and lookup; tests cover both paths.
- **Linux GitHub Actions:** [Run 50441652322](https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50441652322) completed successfully on `ubuntu-latest`; Configure, Build, and Test steps all succeeded.
- **Windows evidence:** The clean Windows Release configure/build/CTest output above was supplied by the Antigravity execution log. This independent GitHub source review did not execute MSVC locally.
- **Acceptance:** KSE-003 accepted after independent source review. GitHub Issue #3 closed as completed.
- **Acceptance documentation commits:** `5b0e039f9b75189bf100766c6c49f62a084a5174` updates `docs/ROADMAP.md`; `25ad6a17ea7e8d54d972b25e3f043d14815785dd` updates this completion report.

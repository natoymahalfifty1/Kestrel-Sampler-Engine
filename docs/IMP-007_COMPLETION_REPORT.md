# KSE-005 IMP-007 Completion Report — SampleCursor & Sample Playback Core

**Branch:** `codex/kse-005-imp-007-sample-cursor`
**Base commit (`main`):** `4fea77801fa632cd911f6d0c2fb33d5276a45612`
**Specification:** `docs/KSE-005_OFFLINE_RENDERER_SPEC.md` v14 Sections 6.1–6.4 (commit `c42a8c706f482c008f0dffccc9b14433e9cd1f27`)

> Note: `docs/KSE-005_OFFLINE_RENDERER_SPEC.md` was intentionally not modified in this PR. Its header line 3 still reads `**Status:** Revised Proposal v14 (Design Only — awaiting independent review and acceptance)` despite formal acceptance on Issue #5.

## Summary of Changes

1. **`include/kestrel/sample_cursor.hpp`** (new public header)
   - `kOfflineOutputSampleRate = 48000.0`
   - `PlaybackErrorCode` (`None`, `InvalidBufferSize`, `InvalidAsset`, `InvalidSampleBounds`, `UnsupportedChannelCount`, `InvalidCursorState`, `NonFiniteSample`, `NonFiniteOutput`)
   - Exact 48-byte `SampleCursor` layout on 64-bit targets (`static_assert(sizeof(std::size_t) != 8U || sizeof(SampleCursor) == 48U)`)
   - `initialize_sample_cursor(...)` and `render_active_voices_block(...)` (`noexcept`, allocation-free, lock-free, zero file I/O)
2. **`src/sample_cursor.cpp`** (new core implementation)
   - Section 6.1 cursor initialization: `source_sr / output_sr`, semitone + cents pitch ratio via `std::exp2`, combined zone+group dB gain via `std::pow(10.0F, (z+g)/20.0F)`, clamped combined pan in `[-1.0F, 1.0F]`.
   - Section 6.2 bounded `O(1)` forward-loop wrapping with `std::fmod` plus post-wrap rounding clamp to `[loop_start, loop_end)` so `idx0` is always in bounds even for short loops and high transposition; continues looping during `Release`.
   - Linear interpolation with double-precision fractional weight.
   - Section 6.3 mono constant-power pan, stereo linear balance (unity at center), gain + envelope multiplication, ascending `slot_index` accumulation, no implicit limiter, deterministic non-finite sample/output rejection.
   - Section 6.4 hard-cut voice-steal policy: immediately replaces cursor on `slot_voice_id(i)` change with zero residual tail (crossfades remain deferred to KSE-006).
3. **`tests/sample_cursor_tests.cpp`** (new test suite)
   - Standalone header compile check (`"kestrel/sample_cursor.hpp"` included first).
   - Scoped `operator new`/`delete` zero-allocation verification (`KESTREL_NOINLINE` for GCC 15 compatibility).
   - Covers 48-byte layout, init/pitch ratios, root-key & +12 semitone doubling, fractional linear interpolation, non-looping end-of-sample silence, loop boundary & release continuation, 2-frame short loop at +48 semitones, mono/stereo pan laws, multi-voice accumulation without limiting, hard-cut voice steal, buffer mismatch / inactive snapshot errors, and float32 sum overflow (`NonFiniteOutput`).
4. **`CMakeLists.txt`**
   - Added `src/sample_cursor.cpp` to `kestrel_core`.
   - Registered `kestrel_sample_cursor_tests` as the 10th CTest suite under strict warnings (`/W4 /WX /permissive-` and `-Wall -Wextra -Wpedantic -Werror`).
5. **`docs/ROADMAP.md`**
   - Updated KSE-005 progress to record merged IMP-001 through IMP-006 and IMP-007 pending review.

## Local Validation Evidence (Windows Release)

- **Compiler:** `MSVC 19.51.36256.0` (`Visual Studio 18 2026`, Windows SDK `10.0.26100.0`)
- **Build directory:** `%LOCALAPPDATA%\Temp\kse-build-imp-007` (clean configure, Release build, `/W4 /WX /permissive-`)
- **Compiler warnings:** 0 warnings from project source files (MSBuild emitted `MSB8029` only because the build dir resides under `Temp`).
- **CTest result:** `100% tests passed out of 10` (`1.07 sec`):
  1. `kestrel_core_tests` — Passed (0.02s)
  2. `kestrel_wav_reader_tests` — Passed (0.02s)
  3. `kestrel_manifest_tests` — Passed (0.02s)
  4. `kestrel_zone_selector_tests` — Passed (0.11s)
  5. `kestrel_voice_engine_tests` — Passed (0.03s)
  6. `kestrel_bounded_arena_tests` — Passed (0.03s)
  7. `kestrel_sample_bank_tests` — Passed (0.09s)
  8. `kestrel_midi_file_tests` — Passed (0.58s)
  9. `kestrel_midi_scheduler_tests` — Passed (0.03s)
  10. `kestrel_sample_cursor_tests` — Passed (0.07s)

## R1 Remediation — Fixed 48 kHz Output Contract

Following independent review finding **R1**, the configurable `output_sample_rate` parameter was removed from both public APIs in `include/kestrel/sample_cursor.hpp` and `src/sample_cursor.cpp`:

- `initialize_sample_cursor(SampleCursor&, const VoiceSnapshot&, const SampleBank&)`
- `render_active_voices_block(VoiceEngine&, const SampleBank&, std::span<SampleCursor>, std::span<float>, std::span<float>, std::span<float>)`

`phase_increment` is always computed using `kOfflineOutputSampleRate` (`48000.0`), guaranteeing agreement with `VoiceEngine` envelope timing and KSE-005 v14 Section 6.1. Because the parameter was removed rather than runtime-checked, unsupported output rates are disallowed at compile time.

### R1 Local Validation Evidence (Windows Release)

- **Compiler:** `MSVC 19.51.36256.0` (`Visual Studio 18 2026`, Windows SDK `10.0.26100.0`)
- **Build directory:** `%LOCALAPPDATA%\Temp\kse-build-imp-007-r1` (clean configure, Release build, `/W4 /WX /permissive-`)
- **Compiler warnings:** 0 warnings from project source files (MSBuild emitted `MSB8029` only because the build dir resides under `Temp`).
- **CTest result:** `100% tests passed out of 10` (`1.04 sec`):
  1. `kestrel_core_tests` — Passed (0.04s)
  2. `kestrel_wav_reader_tests` — Passed (0.03s)
  3. `kestrel_manifest_tests` — Passed (0.03s)
  4. `kestrel_zone_selector_tests` — Passed (0.12s)
  5. `kestrel_voice_engine_tests` — Passed (0.04s)
  6. `kestrel_bounded_arena_tests` — Passed (0.03s)
  7. `kestrel_sample_bank_tests` — Passed (0.10s)
  8. `kestrel_midi_file_tests` — Passed (0.53s)
  9. `kestrel_midi_scheduler_tests` — Passed (0.04s)
  10. `kestrel_sample_cursor_tests` — Passed (0.04s)

## R2 Remediation — VoiceEngine 48 kHz Timing Compatibility

Following independent review finding **R2**, `render_active_voices_block()` now enforces that the passed `VoiceEngine` is configured at exactly `kOfflineOutputSampleRate` (`48000.0`), while preserving KSE-004's ability to create `VoiceEngine` instances at `1.0..384000.0` Hz:

- Added `VoiceEngine::sample_rate() const noexcept` in `include/kestrel/voice_engine.hpp`.
- Added `PlaybackErrorCode::UnsupportedSampleRate` in `include/kestrel/sample_cursor.hpp`.
- Checked `engine.sample_rate() != kOfflineOutputSampleRate` at the entry of `render_active_voices_block()` in `src/sample_cursor.cpp`, before zero-filling outputs, modifying cursors, or advancing any voice envelope.
- Added `test_engine_sample_rate_contract()` in `tests/sample_cursor_tests.cpp` verifying:
  - 48000 Hz `VoiceEngine` is accepted and returns `sample_rate() == 48000.0`.
  - 44100 Hz `VoiceEngine` remains constructible (KSE-004 compatibility) and is rejected with `PlaybackErrorCode::UnsupportedSampleRate`.
  - On rejection, envelope stage/level and cursor `voice_id`/`position_frames` remain unchanged.

### R2 Local Validation Evidence (Windows Release)

- **Compiler:** `MSVC 19.51.36256.0` (`Visual Studio 18 2026`, Windows SDK `10.0.26100.0`)
- **Build directory:** `%LOCALAPPDATA%\Temp\kse-build-imp-007-r2` (clean configure, Release build, `/W4 /WX /permissive-`)
- **Compiler warnings:** 0 warnings from project source files (MSBuild emitted `MSB8029` only because the build dir resides under `Temp`).
- **CTest result:** `100% tests passed out of 10` (`1.10 sec`):
  1. `kestrel_core_tests` — Passed (0.05s)
  2. `kestrel_wav_reader_tests` — Passed (0.04s)
  3. `kestrel_manifest_tests` — Passed (0.03s)
  4. `kestrel_zone_selector_tests` — Passed (0.13s)
  5. `kestrel_voice_engine_tests` — Passed (0.03s)
  6. `kestrel_bounded_arena_tests` — Passed (0.05s)
  7. `kestrel_sample_bank_tests` — Passed (0.13s)
  8. `kestrel_midi_file_tests` — Passed (0.53s)
  9. `kestrel_midi_scheduler_tests` — Passed (0.03s)
  10. `kestrel_sample_cursor_tests` — Passed (0.05s)

## Known Limitations / Deferred Scope

- De-clicking crossfades on stolen voices are explicitly deferred to KSE-006 (hard cut per Section 6.4).
- WAV float32 streaming writer, full offline MIDI renderer, and audio analysis metrics belong to subsequent KSE-005 milestones.
- `SampleBank` rejects non-finite WAV samples at decode time; runtime `NonFiniteSample` guard is defensive and not triggered through `load_sample_bank()` in tests.
- Local host does not have `g++`, `clang++`, or WSL installed; Linux GCC verification runs on GitHub Actions upon PR push.

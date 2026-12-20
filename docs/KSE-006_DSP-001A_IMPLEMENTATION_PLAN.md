# KSE-006 DSP-001a â€” Implementation Plan (`Linear` + `CubicHermite4`)

**Status:** `PLANNING ONLY â€” Awaiting Independent Review & Implementation Authorization`
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`
**Verified base branch / commit:** `main` @ `4f94f23050f2cb9df4d6aef5f5db50cb1bcd5350`
**Parent accepted design:** `docs/KSE-006_PLAYBACK_QUALITY_DSP_PLAN.md` (`4f94f23050f2cb9df4d6aef5f5db50cb1bcd5350`)
**Scope restriction:** Strictly planning documentation. Zero C++, test, CMake, CI, or `ROADMAP.md` changes. No `DSP-001b` / `WindowedSinc16` work. No implementation PR or merge.

---

## 1. Objective & Scope

`DSP-001a` introduces explicit interpolation-mode selection inside the portable playback core (`sample_cursor`) and offline renderer (`offline_renderer`):

- **`InterpolationMode::Linear`** (default): preserves **100% bit-exact** KSE-005 playback behavior and all 24 golden reference WAV hashes.
- **`InterpolationMode::CubicHermite4`**: 4-point Catmull-Rom / cubic Hermite interpolation with zero heap tables, improved reconstruction smoothness, and bounded loop/edge tap indexing.

> **Important technical boundary (per accepted KSE-006 plan Section 4):** `CubicHermite4` improves reconstruction smoothness and passband flatness relative to linear interpolation, **but is NOT by itself a sufficient anti-aliasing solution for `phase_increment > 1.0`**. True anti-aliasing belongs to `DSP-001b` (`WindowedSinc16` with immutable cutoff-band tables).

---

## 2. Exact Technical Specification

### 2.1 `InterpolationMode` Definition & Placement

Place in `include/kestrel/sample_cursor.hpp` (inside `namespace kestrel`):

```cpp
enum class InterpolationMode : std::uint8_t {
    Linear = 0,
    CubicHermite4 = 1,
};
```

- `Linear` is enumerator `0`, guaranteeing zero-initialized structs default to `InterpolationMode::Linear`.
- Do **not** add `WindowedSinc16` yet (deferred to `DSP-001b` so the enum never exposes an unimplemented mode).

### 2.2 Public API Changes & Compatibility (`Source` vs `Binary ABI`)

1. **`include/kestrel/sample_cursor.hpp`:**
   - Keep `SampleCursor` **completely unchanged** (exact `sizeof == 48` bytes on 64-bit targets, `static_assert` preserved).
   - Append `InvalidInterpolationMode` to the **end** of `enum class PlaybackErrorCode` (after `NonFiniteOutput`) so all existing numeric enumerator values (`0..8`) remain unchanged.
   - Add a defaulted trailing parameter to `render_active_voices_block()`:
     ```cpp
     [[nodiscard]] PlaybackErrorCode render_active_voices_block(
         VoiceEngine& engine,
         const SampleBank& bank,
         std::span<SampleCursor> cursors,
         std::span<float> envelope_scratch,
         std::span<float> out_left,
         std::span<float> out_right,
         InterpolationMode interpolation_mode = InterpolationMode::Linear) noexcept;
     ```
   - **Compatibility note:** Adding a defaulted trailing parameter is **source-compatible** with existing 6-argument call sites, **but is NOT binary ABI-compatible** (it changes the C++ mangled symbol name; callers must recompile).
2. **`include/kestrel/offline_renderer.hpp`:**
   - Add **`#include "kestrel/sample_cursor.hpp"`** directly to `include/kestrel/offline_renderer.hpp` so `OfflineRenderConfig::interpolation_mode{InterpolationMode::Linear}` has the complete definition of `InterpolationMode` without relying on transitive includes. (Verified acyclic: `sample_cursor.hpp` includes `midi_scheduler.hpp`, `sample_bank.hpp`, and `voice_engine.hpp` â€” none of which include `offline_renderer.hpp`.)
   - Add field to `OfflineRenderConfig`:
     ```cpp
     InterpolationMode interpolation_mode{InterpolationMode::Linear};
     ```
   - **Compatibility note:** Adding a trailing defaulted member preserves source compatibility for default-constructed configs, **but is NOT binary ABI-compatible** (`sizeof(OfflineRenderConfig)` changes; callers must recompile).
   - Validate enum value in `validate_config()` (`src/offline_renderer.cpp:30-58`): reject any value other than `Linear` or `CubicHermite4` with `RenderErrorCode::InvalidConfig` (never silently fall back to `Linear`).
   - Pass `config.interpolation_mode` at the existing call site in `src/offline_renderer.cpp:293-294`.

### 2.3 Exact `CubicHermite4` Formula & Tap Ordering

For fractional cursor position `pos` with integer index `i1 = static_cast<std::size_t>(pos)` and fractional offset `t = pos - static_cast<double>(i1)` (`t âˆˆ [0.0, 1.0)`), gather four source samples in ascending temporal order:

- `y0 = x[i0]` (one frame before `i1`)
- `y1 = x[i1]` (floor frame)
- `y2 = x[i2]` (one frame after `i1`)
- `y3 = x[i3]` (two frames after `i1`)

Check `std::isfinite()` on all four taps (`y0..y3`); return `PlaybackErrorCode::NonFiniteSample` if any tap is non-finite.

Promote to `double` and evaluate the standard 4-point Catmull-Rom / cubic Hermite polynomial (Horner form):

```cpp
const double c0 = y1;
const double c1 = 0.5 * (y2 - y0);
const double c2 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
const double c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2);
const double interpolated = ((c3 * t + c2) * t + c1) * t + c0;
out_sample = static_cast<float>(interpolated);
return std::isfinite(out_sample);
```

Properties:
- At `t = 0.0`: returns exact `y1` (within floating-point identity).
- At `t â†’ 1.0â»`: approaches `y2` with continuous first derivative across frame boundaries.
- Constant DC input (`y0 = y1 = y2 = y3 = C`): returns exact `C` (note: `c1 = 0`, `c2 = 0`, `c3 = 0`).
- Linear ramp (`y_k = a + b*k`): reproduces exact `a + b*(1 + t)`.
- Matches existing `lerp_channel_sample()` precision policy: compute in `double`, narrow to `float`, verify `std::isfinite(out_sample)`.

### 2.4 Boundary & Loop-Wrapping Behavior

Let `start = static_cast<std::size_t>(binding->sample_start)`, `end = static_cast<std::size_t>(binding->effective_end)` (`start < end <= asset->frame_count`), `lstart = static_cast<std::size_t>(binding->loop_start_frame)`, `lend = static_cast<std::size_t>(binding->loop_end_frame)` (`lstart < lend <= asset->frame_count`), `llen = lend - lstart`.

1. **Looped playback (`binding->loop_enabled == true`):**
   - Wrap `pos` identically to KSE-005 (`if (pos >= loop_end) pos = loop_start + std::fmod(pos - loop_start, loop_len);` with guard clamp if rounding produces `pos >= loop_end || pos < loop_start`).
   - Let `i1 = static_cast<std::size_t>(pos)`. Two distinct `sample_start` vs `loop_start_frame` cases exist:
     - **Case A â€” Pre-loop attack (`sample_start < loop_start_frame`):**
       - While `i1 < lstart` (cursor has not yet entered the loop): **do NOT subtract `lstart`** (avoids unsigned underflow) and **do NOT read before `sample_start`**. Use non-loop edge-clamping inside `[start, end)`:
         - `i0 = (i1 > start) ? (i1 - 1U) : start`
         - `i2 = (i1 + 1U < end) ? (i1 + 1U) : (end - 1U)`
         - `i3 = (i1 + 2U < end) ? (i1 + 2U) : (end - 1U)`
       - Once `i1 >= lstart`, switch to modulo loop-domain wrapping below.
     - **Case B â€” Start inside or past loop (`sample_start >= loop_start_frame`):**
       - When `sample_start > loop_start_frame` (and `< loop_end_frame`), initial playback begins inside the declared loop region `[lstart, lend)`. Modulo wrapping **is explicitly permitted** to read valid loop frames in `[lstart, sample_start - 1]` for `i0` (and across `lend - 1 â†’ lstart` for `i2`/`i3`), because the asset defines `[lstart, lend)` as a continuous periodic loop; it will **never** read outside `[lstart, lend)`.
       - When `sample_start >= loop_end_frame`, KSE-005's initial `if (pos >= loop_end)` wrap immediately places `pos` inside `[lstart, lend)`, and the same modulo rule applies.
   - Loop-domain modulo tap rule (`i1 >= lstart && i1 < lend`, `offset = i1 - lstart`):
     - `i0 = lstart + ((offset + llen - 1U) % llen)`
     - `i1 = lstart + offset`
     - `i2 = lstart + ((offset + 1U) % llen)`
     - `i3 = lstart + ((offset + 2U) % llen)`
   - **Special short-loop verification:**
     - `llen == 1`: `i0 = i1 = i2 = i3 = lstart` â†’ outputs constant `x[lstart]` (no division by zero, no OOB).
     - `llen == 2`: `i0 = lstart + ((offset + 1) % 2)`, `i2 = i0`, `i3 = i1` (symmetric wrap, exact bounds).
     - `llen == 3`: `(offset + 2) % 3`, `offset`, `(offset + 1) % 3`, `(offset + 2) % 3` (all strictly in `[lstart, lend)`).
2. **Non-looping playback (`binding->loop_enabled == false`):**
   - Active while `pos < effective_end`; `i1` satisfies `start <= i1 < end`.
   - Edge-clamp all four taps strictly inside `[start, end)` (matching KSE-005's non-loop hold-last-sample policy):
     - `i0 = (i1 > start) ? (i1 - 1U) : start`
     - `i1 = i1`
     - `i2 = (i1 + 1U < end) ? (i1 + 1U) : (end - 1U)`
     - `i3 = (i1 + 2U < end) ? (i1 + 2U) : (end - 1U)`
   - **Important:** When `sample_start > 0`, `i0` clamps to `sample_start` (never reads frames before `sample_start`). When `i1` is near `effective_end`, `i2`/`i3` clamp to `effective_end - 1` (never reads past `effective_end`).
   - Advance `pos += cursor.phase_increment`; clamp `if (pos > effective_end) pos = effective_end;`.

### 2.5 Determinism, Error Handling & Real-Time Safety

- Check invalid `interpolation_mode` once at the top of `render_active_voices_block()` (returning `PlaybackErrorCode::InvalidCursorState` or a new explicit enum value? â€” **note:** prefer adding `PlaybackErrorCode::InvalidInterpolationMode` or reusing `InvalidCursorState`; see Section 2.6).
- **Zero heap allocations**, **zero mutexes**, **zero file I/O**, **no global mutable state**, strictly `noexcept`.
- For `InterpolationMode::Linear`, execute the **exact existing `lerp_channel_sample()` code path untouched**, guaranteeing bit-exact KSE-005 outputs across MSVC, GCC, and Clang.
- Loop wrap uses `std::fmod` identically to KSE-005.
- `SampleCursor` layout and `static_assert(sizeof(std::size_t) != 8U || sizeof(SampleCursor) == 48U)` remain untouched.

### 2.6 Technical Uncertainties Identified Before Implementation

1. **Error code for invalid `InterpolationMode`:** Append `PlaybackErrorCode::InvalidInterpolationMode` to the end of `PlaybackErrorCode` (preserving existing numeric values `0..8`) for explicit diagnostics.
2. **Pre-loop vs mid-loop `sample_start` (resolved in Section 2.4):** edge-clamp inside `[start, end)` while `i1 < lstart` (`sample_start < loop_start_frame`); modulo loop-domain wrap inside `[lstart, lend)` when `sample_start >= loop_start_frame`.
3. **Overshoot / ringing on step discontinuities:** Cubic Hermite is not monotonicity-preserving and can slightly overshoot `Â±1.0F` near sharp transients (e.g., `G01` impulse). Expected mathematically; existing no-clamping float32 policy preserves these values faithfully.

---

## 3. Exact File-Level Change Plan

### Files to Modify (4 files)

| File | Intended Change | Why Necessary |
|---|---|---|
| `include/kestrel/sample_cursor.hpp` | Add `enum class InterpolationMode : std::uint8_t { Linear = 0, CubicHermite4 = 1 };`, optional `PlaybackErrorCode::InvalidInterpolationMode`, and defaulted trailing `interpolation_mode` parameter on `render_active_voices_block()`. Keep `SampleCursor` 48 bytes. | Exposes explicit, backward-compatible interpolation selection. |
| `src/sample_cursor.cpp` | Validate `interpolation_mode`; add `hermite4_channel_sample()` and safe unsigned index helpers for looped & non-looped 4-tap reads (handling `i1 < lstart` safely); keep `Linear` path untouched. | Implements `CubicHermite4` without altering `Linear` or `SampleCursor`. |
| `include/kestrel/offline_renderer.hpp` | Add `#include "kestrel/sample_cursor.hpp"` and `InterpolationMode interpolation_mode{InterpolationMode::Linear};` to `OfflineRenderConfig`. | Makes `offline_renderer.hpp` self-contained and enables offline renderer selection with safe `Linear` default. |
| `src/offline_renderer.cpp` | Validate `config.interpolation_mode` in `validate_config()`; pass it to `render_active_voices_block()`. | Ensures invalid modes are rejected cleanly and chosen mode flows through the render loop. |
| `tests/sample_cursor_tests.cpp` | Add unit tests for `CubicHermite4`, boundaries, short loops, `i1 < lstart`, invalid mode, `SampleCursor` size assertion check, and `ScopedNoAllocations` zero-alloc check for both modes. | Verifies correctness and RT safety. |
| `tests/offline_renderer_tests.cpp` *(optional minimal test)* | Verify `OfflineRenderConfig::interpolation_mode` default (`Linear`), `CubicHermite4` selection, and invalid-enum rejection (`InvalidConfig`). | Covers end-to-end config forwarding. |

*(6 files total if adding the focused offline renderer config test; 5 files minimum.)*

### Files That MUST Remain Untouched

- `tests/golden_reference_tests.cpp` (all 24 KSE-005 golden WAVs & hashes stay 100% intact)
- `tests/extended_listening_tests.cpp` (all 11 extended listening WAVs stay 100% intact)
- `include/kestrel/voice_engine.hpp` & `src/voice_engine.cpp`
- `include/kestrel/sample_bank.hpp` & `src/sample_bank.cpp`
- `include/kestrel/instrument_manifest.hpp` & `src/instrument_manifest.cpp`
- `include/kestrel/zone_selector.hpp` & `src/zone_selector.cpp`
- `include/kestrel/audio_analysis.hpp` & `src/audio_analysis.cpp`
- `include/kestrel/wav_reader.hpp`, `src/wav_reader.cpp`, `include/kestrel/wav_writer.hpp`, `src/wav_writer.cpp`
- `CMakeLists.txt` (no new target required for correctness tests)
- `.github/workflows/ci.yml`

---

## 4. Test & Verification Plan

### 4.1 Correctness Tests (CTest â€” Strictly Deterministic, Zero Timing Gates)

1. **Bit-exact `Linear` regression:** All 15 existing CTest suites pass, including `kestrel_golden_reference_tests` verifying all 24 WAVs (`69,712` frames, `559,040` bytes) and unchanged `golden_manifest.json` SHA-256 (`972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`).
2. **`CubicHermite4` DC & linear-ramp exactness:** Constant DC reproduces exact `C`; linear ramp reproduces exact `a + b*(1 + t)` within `1e-5`.
3. **`CubicHermite4` impulse response:** Verify exact 4-tap Catmull-Rom impulse kernel shape at `t = 0.0, 0.25, 0.5, 0.75` including expected slight overshoot.
4. **Band-limited sine-wave reconstruction (explicit scope â€” NOT alias rejection):**
   - Source signals at `48,000 Hz`: pure sines at **`f = 1,000 Hz`** (`~0.0208 Ã— f_s`) and **`f = 6,000 Hz`** (`0.125 Ã— f_s`).
   - Fractional step / offset conditions: **`phase_increment = 0.5`** (half-step), **`phase_increment = 1.0 / 3.0`**, and fixed mid-sample offset **`t = 0.5`**.
   - Assertion: on these specific band-limited low/mid-frequency test signals with `phase_increment <= 1.0`, **reconstruction error** (RMS and max absolute error vs the analytic sine) is strictly lower for `CubicHermite4` than for `Linear`.
   - Do **not** generalize this assertion into a claim of universal superiority across all frequencies, sharp transients, or `phase_increment > 1.0`. Report **reconstruction error** separately from **alias rejection** (alias rejection for `phase_increment > 1.0` belongs to `DSP-001b`).
5. **Loop-boundary tests:** Lengths `1`, `2`, `3`, and `128`, **plus both** `sample_start < loop_start_frame` (pre-loop edge-clamp, zero reads before `sample_start`) and `sample_start > loop_start_frame` (mid-loop start, modulo tap wrap stays strictly within `[lstart, lend)`).
6. **Non-looping boundary tests:** `sample_start > 0`, frames near `effective_end - 1`, `frame_count = 1, 2, 3`, and clamping without reading outside `[sample_start, effective_end)`.
7. **Fractional cursor & sample-rate/pitch-ratio tests:** Non-integer `phase_increment` values (e.g., `44100/48000`, `1.25Ã—`, `+7 st`, `+12 st`) and non-finite tap rejection (`PlaybackErrorCode::NonFiniteSample`).
8. **Standalone header compilation check:** Compile a minimal translation unit whose only `#include` is `"kestrel/offline_renderer.hpp"` to confirm the explicit `#include "kestrel/sample_cursor.hpp"` makes `offline_renderer.hpp` self-contained.
9. **Invalid enum rejection:** Out-of-range cast `static_cast<InterpolationMode>(255)` rejected explicitly by both `render_active_voices_block()` (`InvalidInterpolationMode`) and `OfflineRenderConfig` validation (`InvalidConfig`).
10. **Zero-allocation real-time verification:** Run both `Linear` and `CubicHermite4` inside `ScopedNoAllocations` (in `tests/sample_cursor_tests.cpp`) and assert `g_allocation_count == 0`.
11. **`SampleCursor` layout assertion:** Existing `static_assert(sizeof(std::size_t) != 8U || sizeof(SampleCursor) == 48U)` passes unchanged.

### 4.2 Build & CI Requirements

- Clean Windows Release configure/build/CTest with `MSVC 19.51.36256.0`, `/W4 /WX /permissive-`, `0` project warnings, `15/15` CTest suites passing.
- Linux GitHub Actions CI (`-Wall -Wextra -Wpedantic -Werror`, `Release`), `15/15` CTest suites passing, artifact `golden_manifest.json` hash unchanged.

---

## 5. Performance Evaluation Plan (Separate From CTest)

Executed outside CTest via a standalone scratch benchmark program compiled in `Release` mode (no timing pass/fail gates inside CTest):

- **Modes compared:** `Linear` vs `CubicHermite4`
- **Active voice counts:** `1`, `16`, `64` voices
- **Output sample rate:** `48,000 Hz`
- **Block sizes:** `64`, `128`, `512` frames
- **Required recorded metadata:** exact compiler version, build configuration (`Release`), optimization/warning flags, OS/CPU description
- **Reported metrics:** `ns/frame/voice` and `RTF` (`render_wall_time / audio_duration`)
- **Warmup:** discard warmup iterations before timing; report median of multiple runs.

---

## 6. Acceptance Gates & Regression Risks

### Measurable Acceptance Gates
- `Linear` mode produces **bit-exact** output matching all 24 KSE-005 golden WAVs (`0` LSB diff).
- `CubicHermite4` achieves strictly lower **reconstruction error** (RMS and max abs error vs analytic sine) than `Linear` on the specified band-limited test cases (`1,000 Hz` and `6,000 Hz` at `48 kHz`; `phase_increment = 0.5`, `1.0 / 3.0`, and fixed `t = 0.5`), reported separately from alias rejection.
- Both `sample_start < loop_start_frame` and `sample_start > loop_start_frame` loop boundary tests, short-loop (`1, 2, 3`), non-loop, standalone `offline_renderer.hpp` compile, invalid-enum, and non-finite tests pass.
- `0` dynamic allocations during `render_active_voices_block()` for both modes.
- `sizeof(SampleCursor) == 48` on 64-bit targets preserved.
- Clean Windows Release + Linux CI green (`15/15` suites, `0` warnings).
- Separate performance comparison report recorded with all required metadata.

### Possible Regression Risks
1. **Unsigned underflow when `sample_start < loop_start_frame`:** Mitigated by explicit `i1 < lstart` fallback to non-loop clamped indexing.
2. **Accidental change to `Linear` floating-point rounding:** Mitigated by keeping `lerp_channel_sample()` untouched and branching cleanly by `interpolation_mode`.
3. **Misinterpreting `CubicHermite4` as anti-aliasing:** Mitigated by documenting clearly that `phase_increment > 1.0` still requires `DSP-001b` (`WindowedSinc16`).

---

**Workflow gate:** Planning artifact ONLY. Do not begin `DSP-001a` implementation until independent ChatGPT review and separate explicit user authorization.

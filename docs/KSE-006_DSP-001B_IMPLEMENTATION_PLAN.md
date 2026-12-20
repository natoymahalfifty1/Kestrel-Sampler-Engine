# KSE-006 DSP-001b — Implementation Plan (`WindowedSinc16` Anti-Alias Resampling)

**Status:** `PLANNING ONLY — Awaiting Independent Review & Implementation Authorization`
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`
**Verified baseline (`main`):** `480426f9cc00e05ee1ae73ab361c25ff0d521c61` (merged PR #22, `DSP-001a`)
**Parent accepted design:** `docs/KSE-006_PLAYBACK_QUALITY_DSP_PLAN.md` (`4f94f23050f2cb9df4d6aef5f5db50cb1bcd5350`)
**Scope restriction:** Planning and documentation only. Zero C++, test, CMake, CI, or `ROADMAP.md` changes. No implementation branch or PR.

---

## 1. Baseline Audit (Verified From `main` @ `480426f9`)

### 1.1 Existing `DSP-001a` Interpolation API & Implementation
- `include/kestrel/sample_cursor.hpp`:
  - `enum class InterpolationMode : std::uint8_t { Linear = 0, CubicHermite4 = 1 };`
  - `PlaybackErrorCode` values `0..9` (`InvalidInterpolationMode = 9`).
  - `SampleCursor` is locked to `sizeof == 48` bytes on 64-bit targets via `static_assert`.
  - `render_active_voices_block(...)` accepts a defaulted trailing `InterpolationMode interpolation_mode = InterpolationMode::Linear` (`noexcept`, zero-allocation, lock-free).
- `src/sample_cursor.cpp`:
  - `lerp_channel_sample()` (`Linear`) is untouched from KSE-005.
  - `hermite4_channel_sample()` (`CubicHermite4`) evaluates 4-point Catmull-Rom in `double` using overflow-safe helpers `compute_clamped_hermite_taps()` and `compute_loop_hermite_taps()`.
  - `phase_increment = (asset.sample_rate / 48000.0) * exp2((semitone_offset + tuning_cents / 100.0) / 12.0)`.
- `include/kestrel/offline_renderer.hpp` & `src/offline_renderer.cpp`:
  - Explicitly includes `"kestrel/sample_cursor.hpp"`.
  - `OfflineRenderConfig::interpolation_mode{InterpolationMode::Linear}` is validated in `validate_config()` and forwarded into `render_active_voices_block()`.
- `src/sample_bank.cpp:369`: enforces `loop_start_frame >= sample_start` during bank load.
- **Confirmed gap:** Neither `Linear` nor `CubicHermite4` provides anti-alias low-pass filtering when `phase_increment > 1.0`. Energy above output Nyquist (`24,000 Hz` @ `48 kHz`) folds back into the audible band.

---

## 2. `WindowedSinc16` Immutable Table Architecture

### 2.1 Fixed Design Constants

| Constant | Value | Rationale |
|---|---:|---|
| `kSincTaps` | `16` | Even symmetric FIR length (`k ∈ [0, 15]`, center between taps `7` and `8` at `μ = 0`). |
| `kSincPhases` | `256` | Uniform fractional bins `μ = p / 256.0` for `p ∈ [0, 255]`. Nearest-phase lookup initially. |
| `kSincHalfTaps` | `8` | `kSincTaps / 2`; tap offset relative to floor index `i1` is `m = k - (kSincHalfTaps - 1)` ⇒ `m ∈ [-7, +8]`. |
| `kSincCutoffBands` | `5` | Ratios `{1.0, 1.5, 2.0, 3.0, 4.0}`. |
| **Window** | 4-term **Blackman-Harris** | Zero tuning parameters; ideal continuous sidelobes ~`-92 dB` (actual finite-tap attenuation measured in Section 5). |

### 2.2 Cutoff-Band Selection & Exact Math

For each band `b ∈ [0, 4]` with ratio `B_b ∈ {1.0, 1.5, 2.0, 3.0, 4.0}`:

- Normalized cutoff frequency (cycles per source sample):
  `f_c(b) = min(0.45, 0.45 / max(1.0, B_b))`
  - Band `0` (`B = 1.0×`): `f_c = 0.4500`
  - Band `1` (`B = 1.5×`): `f_c = 0.3000`
  - Band `2` (`B = 2.0×`): `f_c = 0.2250`
  - Band `3` (`B = 3.0×`): `f_c = 0.1500`
  - Band `4` (`B = 4.0×`): `f_c = 0.1125`
- For each phase `p ∈ [0, 255]` (`μ = p / 256.0`) and tap `k ∈ [0, 15]`:
  - Tap position relative to interpolation instant: `x = (k - 7.0) - μ` (so `x ∈ [-7.996, +8.0]`).
  - Window argument mapped over `[0, 1]` centered at `x = 0`:
    `u = (x + 8.0) / 16.0` (clamped to `[0.0, 1.0]`).
    `w(u) = a0 - a1*cos(2πu) + a2*cos(4πu) - a3*cos(6πu)`
    with exact 4-term Blackman-Harris coefficients:
    `a0 = 0.35875`, `a1 = 0.48829`, `a2 = 0.14128`, `a3 = 0.01168`.
  - Ideal low-pass sinc kernel (`sinc(z) = (z == 0) ? 1.0 : sin(πz) / (πz)`):
    `raw[k] = w(u) * (2.0 * f_c) * sinc(2.0 * f_c * x)`
  - **Per-phase DC normalization (in `double`):**
    `sum = Σ_{k=0}^{15} raw[k]`
    `coeff[b][p][k] = static_cast<float>(raw[k] / sum)`
    Guarantees unity DC gain (`Σ coeff == 1.0 ± float rounding`) and prevents phase-dependent amplitude ripple.

### 2.3 Runtime Band & Phase Selection

- **Band selection (per voice, `noexcept`, O(1)):**
  - `if (phase_increment <= 1.0) return 0;` (`1.0×`)
  - `if (phase_increment <= 1.5) return 1;` (`1.5×`)
  - `if (phase_increment <= 2.0) return 2;` (`2.0×`)
  - `if (phase_increment <= 3.0) return 3;` (`3.0×`)
  - `return 4;` (`4.0×` — **deterministic clamp when `phase_increment > 4.0×`**)
- **Behavior above `4.0×`:** Always clamps deterministically to band `4` (`4.0×`) with zero allocation and no dynamic coefficient generation. Stopband attenuation above `4.0×` is **explicitly limited** (frequencies above `0.1125 * f_src` are attenuated relative to `1.0×`, not fully eliminated above `f_out_nyq / phase_increment`). Optional strict off-RT validation may be considered separately if a caller requires rejecting `phase_increment > 4.0×`.
- **Phase index (per sample, `noexcept`, O(1)):**
  - Given `frac ∈ [0.0, 1.0)`:
    `phase = min(255U, static_cast<std::size_t>(std::llround(frac * 256.0)))` — wait: careful! If `frac = 0.999`, `llround(frac * 256.0) = 256` which corresponds to **next integer sample `i1 + 1`, phase `0`**, NOT `phase = 255`!
    **Exact rule (zero half-phase bias):**
    Use truncation with explicit clamp: `phase = std::min<std::size_t>(kSincPhases - 1U, static_cast<std::size_t>(frac * static_cast<double>(kSincPhases)))` (matches uniform table grid `μ = p / 256.0` for `[p/256, (p+1)/256)` — or add `0.5` phase offset at table build time `μ = (p + 0.5) / 256.0` for zero mean rounding bias! **Recommended: `μ = p / 256.0` with `std::size_t(frac * 256.0)`** for exact `t = 0.0` tap alignment where `phase = 0` reproduces exact sample `x[i1]`!).

### 2.4 Memory Footprint & Ownership

- Table size: `5 × 256 × 16 × sizeof(float) = 81,920 bytes` (**`80 KiB`**).
- Ownership: Immutable `ResamplerTable` object constructed **once off-RT** (`ResamplerTable::create()`) backed by a `std::array` inside a heap-allocated `std::unique_ptr<const ResamplerTable>` (or `std::array` directly — `80 KiB` is small enough for `std::unique_ptr` to avoid blowing stack frames!).
- **Real-time safety guarantees:**
  - **Zero** dynamic allocation inside the audio callback.
  - **Zero** dynamic coefficient generation or table construction inside the audio callback.
  - **Zero** coefficient mutation (`const` table pointer / `const` accessors only).
  - **Zero** mutexes or global mutable lazy-init singletons (table is passed explicitly as a `const ResamplerTable*` or owned by `OfflineRenderer` setup off-RT).

---

## 3. Overflow-Safe 16-Tap Boundary & Loop Indexing

For each tap `k ∈ [0, 15]` (signed relative offset `rel = static_cast<std::ptrdiff_t>(k) - 7`, range `[-7, +8]`):

1. **Looped playback (`binding->loop_enabled == true`):**
   - If `i1 < lstart` (Case A: pre-loop attack `sample_start < loop_start_frame`): use non-loop edge-clamp inside `[start, end)`.
   - If `lstart <= i1 < lend`: `llen = lend - lstart >= 1`, `offset = i1 - lstart < llen`.
     Compute overflow-safe wrapped offset:
     - If `rel >= 0`: `dist = static_cast<std::size_t>(rel) % llen`; `off_k = (dist < llen - offset) ? (offset + dist) : (dist - (llen - offset))`.
     - If `rel < 0`: `dist = static_cast<std::size_t>(-rel) % llen`; `off_k = (dist <= offset) ? (offset - dist) : (llen - (dist - offset))`.
     - `tap_idx = lstart + off_k`.
   - **Proof:** Handles `llen = 1, 2, 3, ..., SIZE_MAX` with zero signed/unsigned overflow or underflow!
2. **Non-looping playback (`binding->loop_enabled == false`):**
   - `start <= i1 < end`:
     - If `rel >= 0`: `rem = (end - 1U) - i1`; `tap_idx = (static_cast<std::size_t>(rel) <= rem) ? (i1 + static_cast<std::size_t>(rel)) : (end - 1U)`.
     - If `rel < 0`: `back = i1 - start`; `tap_idx = (static_cast<std::size_t>(-rel) <= back) ? (i1 - static_cast<std::size_t>(-rel)) : start`.
   - **Non-finite check:** Check `std::isfinite()` on every loaded tap and on the narrowed output `float`; return `PlaybackErrorCode::NonFiniteSample` if any tap is non-finite.

---

## 4. Proposed File Scope & API Changes

### New Files (2 production + 1 test)
| File | Purpose |
|---|---|
| `include/kestrel/resampler_table.hpp` | `kSincTaps`, `kSincPhases`, `kSincCutoffBands`, `ResamplerTable` immutable class (`create()`, `select_band(double phase_increment)`, `phase_coeffs(std::size_t band, std::size_t phase)`). |
| `src/resampler_table.cpp` | Off-RT 4-term Blackman-Harris windowed-sinc table generator with `double` per-phase DC normalization. |
| `tests/windowed_sinc_tests.cpp` | Dedicated unit + spectral (FFT) + boundary + zero-alloc test suite for `DSP-001b`. |

### Modified Files (5 files)
| File | Minimal Change |
|---|---|
| `include/kestrel/sample_cursor.hpp` | Append `WindowedSinc16 = 2` to `InterpolationMode`, append `MissingResamplerTable` to `PlaybackErrorCode` (preserving `0..9`), add defaulted trailing `const ResamplerTable* resampler_table = nullptr` to `render_active_voices_block()`. Keep `SampleCursor` at `48` bytes. |
| `src/sample_cursor.cpp` | Reject `WindowedSinc16` with `resampler_table == nullptr` (`MissingResamplerTable`); add overflow-safe `sinc16_channel_sample()` path; leave `Linear` and `CubicHermite4` paths untouched. |
| `src/offline_renderer.cpp` | When `config.interpolation_mode == WindowedSinc16`, build immutable `ResamplerTable` **once off-RT** before entering the render loop and pass `table.get()` into `render_active_voices_block()`. |
| `CMakeLists.txt` | Add `src/resampler_table.cpp` to `kestrel_core` and register `kestrel_windowed_sinc_tests` (16th CTest suite). |
| `tests/sample_cursor_tests.cpp` | Optional focused test confirming `WindowedSinc16` with `nullptr` table returns `MissingResamplerTable` (leaving all existing assertions untouched). |

### Files That MUST Remain Untouched
- `tests/golden_reference_tests.cpp` (24 KSE-005 golden WAVs & `golden_manifest.json` unchanged)
- `tests/extended_listening_tests.cpp` (11 extended listening WAVs unchanged)
- `include/kestrel/voice_engine.hpp`, `src/voice_engine.cpp`
- `include/kestrel/sample_bank.hpp`, `src/sample_bank.cpp`
- `include/kestrel/instrument_manifest.hpp`, `src/instrument_manifest.cpp`
- `include/kestrel/zone_selector.hpp`, `src/zone_selector.cpp`
- `.github/workflows/ci.yml`
- `docs/ROADMAP.md`

---

## 5. Reproducible Test & Spectral Validation Plan

**Strict separation:** All claims of anti-alias performance MUST be backed by measured FFT spectra. **Interpolation/reconstruction error** (`phase_increment <= 1.0`) and **anti-alias rejection** (`phase_increment > 1.0`) MUST be reported as **separate** metrics.

1. **Table integrity tests (`ResamplerTable`):**
   - For all `5` bands × `256` phases: all coefficients finite, per-phase DC sum `Σ coeff == 1.0` within `1e-5`, symmetry check at `phase = 0` (`coeff[0][0][7] ≈ 1.0`, off-center near `0.0`).
   - Exact band-selection boundaries (`0.5, 1.0, 1.001, 1.5, 2.0, 3.0, 4.0, 4.001, 16.0`).
2. **Passband frequency response:**
   - Measure steady-state gain in `dB` at `phase_increment = 1.0×` across `{100, 1000, 6000, 12000, 18000, 20000} Hz` at `48 kHz` (target flat within `±0.5 dB` up to `18 kHz`; report exact measured curve).
3. **Stopband attenuation & alias rejection (`phase_increment > 1.0`):**
   - Feed high-frequency sines that **would** fold into the audible band at `phase_increment ∈ {1.5×, 2.0×, 3.0×, 4.0×}` (plus `5.0×` to explicitly document above-max-band residual aliasing!).
   - Measure folded alias peak in **`dBc`** relative to an in-band reference tone using existing `kestrel::analyze_audio_buffer()` / radix-2 FFT.
   - Compare `Linear` vs `CubicHermite4` vs `WindowedSinc16` side-by-side and record actual measured `dBc` values (do **not** hardcode theoretical `-92 dB` as an unverified claim!).
4. **Log frequency sweep (`20 Hz – 22 kHz`):** Compare spectral floor and aliasing trajectories for all 3 modes (offline synthetic render).
5. **Loop-boundary continuity & short samples:**
   - Periodic `128`-frame loop wrapped across `127.5 → 0.0`.
   - Short loops `llen = 1, 2, 3`; non-loop `frame_count = 1, 2, 3`; Case A (`sample_start < loop_start_frame`); non-finite tap in tap `k = 15` (`NonFiniteSample`).
6. **Invalid config & RT safety:**
   - `WindowedSinc16` with `resampler_table == nullptr` returns `MissingResamplerTable`.
   - `ScopedNoAllocations` confirms `0` allocations during `render_active_voices_block()` in `WindowedSinc16` mode.
7. **Regression preservation:**
   - All `15` existing CTest suites pass; `golden_manifest.json` SHA-256 unchanged (`972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`).

---

## 6. Standalone Release Benchmark Plan (Separate From CTest)

Compare `Linear`, `CubicHermite4`, and `WindowedSinc16` in a standalone Release executable (no timing gates in CTest):
- **Required metadata:** OS + version, CPU model + core/thread count, architecture, exact compiler version, build configuration + flags, sample rate (`48,000 Hz`), block sizes (`64, 128, 512`), active voice counts (`1, 16, 64`).
- **Metrics:** median `ns/frame/voice` and `RTF` over `5` trials after `1` warmup (`2.0 s` audio per trial), plus static table memory footprint (`81,920` bytes).

---

## 7. Risks, Acceptance Criteria & Unresolved Questions

### Risks
1. **16-tap stopband transition width:** With only `16` taps and 4-term Blackman-Harris window, attenuation just past `f_c` is gentler than a 32- or 64-tap filter. Measured FFT spectra will determine whether `16` taps is sufficient or whether a future `WindowedSinc32` tier is warranted.
2. **Phase quantization noise:** Nearest-phase (`256` phases) introduces small quantization error; measure whether linear phase interpolation between adjacent phases is needed.
3. **CPU cost on future Android backend (`KSE-009`):** `WindowedSinc16` is expected to be slower than `CubicHermite4`; keep `Linear` as default and `WindowedSinc16` strictly opt-in until benchmarked.
4. **Ratios above `4.0×`:** Clamping to band `4.0×` is deterministic and RT-safe, but leaves residual aliasing above `4.0×`.

### Measurable Acceptance Criteria
- `16/16` CTest suites pass on Windows Release (`/W4 /WX /permissive-`, `0` project warnings) and Linux CI (`-Wall -Wextra -Wpedantic -Werror`).
- `Linear` and `CubicHermite4` regression tests and all `24` KSE-005 golden WAV hashes remain byte-for-byte unchanged.
- Measured alias rejection (`dBc`) for `WindowedSinc16` at `1.5×, 2.0×, 3.0×, 4.0×` strictly exceeds both `Linear` and `CubicHermite4` on the above-output-Nyquist test sines, with exact numbers published.
- `0` dynamic allocations in `render_active_voices_block()` for `WindowedSinc16`.
- `sizeof(SampleCursor) == 48` on 64-bit targets preserved.
- Standalone Release benchmark completed with all required metadata.

### Unresolved Questions for Review
1. Should `phase` lookup use `μ = p / 256.0` with `std::size_t(frac * 256.0)` (exact `t = 0` tap alignment) or `μ = (p + 0.5) / 256.0` (symmetric rounding)?
2. Should `OfflineRenderConfig::interpolation_mode == WindowedSinc16` automatically build the immutable `ResamplerTable` once off-RT inside `render_midi_to_*()`, or accept an optional caller-owned `const ResamplerTable*` for reuse across multiple renders? *(Plan recommends auto-build once off-RT inside `render_midi_to_*()`, with `const ResamplerTable*` directly on `render_active_voices_block()`.)*
3. Should we retain `Linear` as the default or document recommended defaults per quality tier (`Fast = Linear`, `Balanced = CubicHermite4`, `High = WindowedSinc16`)?

---

**Workflow gate:** Planning and documentation only. Do not begin `DSP-001b` implementation until independent review and explicit user authorization.

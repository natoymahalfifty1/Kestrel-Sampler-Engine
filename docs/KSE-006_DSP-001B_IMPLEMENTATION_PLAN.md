# KSE-006 DSP-001b — Implementation Plan (`WindowedSinc16` Anti-Alias Resampling)

**Status:** `PLANNING ONLY — Revised Blueprint Awaiting Independent Review`
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`
**Verified baseline (`main`):** `480426f9cc00e05ee1ae73ab361c25ff0d521c61` (merged PR #22, `DSP-001a`)
**Parent accepted design:** `docs/KSE-006_PLAYBACK_QUALITY_DSP_PLAN.md` (`4f94f23050f2cb9df4d6aef5f5db50cb1bcd5350`)
**Scope restriction:** Planning and documentation only. Zero C++, test, CMake, CI, or `ROADMAP.md` changes. No implementation branch or PR.

---

## 1. Baseline Audit (Verified From `main` @ `480426f9`)

- `include/kestrel/sample_cursor.hpp`: `InterpolationMode { Linear = 0, CubicHermite4 = 1 }`, `PlaybackErrorCode` (`0..9`), `SampleCursor` locked to `48` bytes on 64-bit targets via `static_assert`.
- `src/sample_cursor.cpp`: `lerp_channel_sample()` untouched from KSE-005; `hermite4_channel_sample()` uses overflow-safe 4-tap indexing (`compute_clamped_hermite_taps`, `compute_loop_hermite_taps`).
- `include/kestrel/offline_renderer.hpp` & `src/offline_renderer.cpp`: explicit `#include "kestrel/sample_cursor.hpp"`, `OfflineRenderConfig::interpolation_mode{Linear}` validated and forwarded.
- `src/sample_bank.cpp:369`: enforces `loop_start_frame >= sample_start`.
- **Confirmed gap:** Neither `Linear` nor `CubicHermite4` provides anti-alias low-pass filtering for `phase_increment > 1.0`.

---

## 2. `WindowedSinc16` Immutable Table Architecture

### 2.1 Fixed Design Constants

| Constant | Value | Rationale |
|---|---:|---|
| `kSincTaps` | `16` | Even-length FIR (`k ∈ [0, 15]`). |
| `kSincPhases` | `256` | Uniform grid `μ_p = p / 256.0` for `p ∈ [0, 255]`, nearest-phase lookup. |
| `kSincHalfTaps` | `8` | Relative tap offset `rel_k = k - 7` ⇒ `rel ∈ [-7, +8]`. |
| `kSincCutoffBands` | `5` | Ratios `{1.0, 1.5, 2.0, 3.0, 4.0}`. |
| **Window** | 4-term **Blackman-Harris** | `a0=0.35875, a1=0.48829, a2=0.14128, a3=0.01168`. |

### 2.2 Exact 16-Tap Coefficient Derivation & Even-Tap Alignment

For each band `b ∈ [0, 4]` (`B_b ∈ {1.0, 1.5, 2.0, 3.0, 4.0}`):
- Normalized cutoff (cycles / source sample):
  `f_c(b) = min(0.45, 0.45 / max(1.0, B_b))`
  ⇒ `{0.4500, 0.3000, 0.2250, 0.1500, 0.1125}`.
- For each phase `p ∈ [0, 255]` (`μ = p / 256.0`) and tap `k ∈ [0, 15]`:
  - Signed tap offset relative to floor index `eff_i1`: `rel_k = k - 7` (`rel ∈ [-7, +8]`).
  - Distance from interpolation instant: `x_k(μ) = rel_k - μ` (`x ∈ [-7 - μ, +8 - μ]`).
  - **Even-tap support note:** At `μ = 0.0`, the 16 taps cover `[-7, +8]` (slightly asymmetric at the far edge `k = 15`, where `x = +8` and `w(1.0) ≈ 6e-5`). At `μ = 0.5`, the taps cover `[-7.5, +7.5]` (perfectly symmetric around `x = 0`).
  - Symmetric window argument centered at `x = 0`:
    `u_k(μ) = clamp((x_k(μ) + 8.0) / 16.0, 0.0, 1.0)`
    `w(u) = a0 - a1*cos(2πu) + a2*cos(4πu) - a3*cos(6πu)`
  - Raw low-pass sinc tap (`sinc(z) = (z == 0) ? 1.0 : sin(πz) / (πz)`):
    `raw[k] = w(u_k(μ)) * (2.0 * f_c(b)) * sinc(2.0 * f_c(b) * x_k(μ))`
  - **Per-phase DC normalization (in `double`):**
    `coeff[b][p][k] = static_cast<float>(raw[k] / Σ_{j=0}^{15} raw[j])`

**Valid Mathematical Table-Integrity & Symmetry Assertions** *(replaces the incorrect earlier claim that `coeff[0][0][7] ≈ 1.0`)*:
- **Why `coeff[b][0][7]` is NOT `1.0`:** A band-limited low-pass sinc with `f_c < 0.5` has center value `raw[7] = w(0.5) * 2.0 * f_c(b) * 1.0 = 2.0 * f_c(b)` (`≈ 0.90` for Band `0`, `≈ 0.45` for Band `2`, `≈ 0.225` for Band `4`), with **non-zero** damped sidelobes on neighboring taps!
- **Required assertions for every `(b, p)`:**
  1. All entries finite: `std::isfinite(coeff[b][p][k])`.
  2. Per-phase DC unity: `|Σ_{k=0}^{15} coeff[b][p][k] - 1.0| <= 1e-5`.
  3. Phase-0 interior symmetry (`m ∈ [1, 7]`): `|coeff[b][0][7 - m] - coeff[b][0][7 + m]| <= 1e-6`.
  4. Half-phase full symmetry (`p = 128`, `μ = 0.5`, `k ∈ [0, 7]`): `|coeff[b][128][k] - coeff[b][128][15 - k]| <= 1e-6`.
  5. Cross-phase mirror symmetry (`p ∈ [1, 255]`, `k ∈ [0, 14]`): `|coeff[b][p][k] - coeff[b][256 - p][14 - k]| <= 1e-6`.
  6. Center-tap band trend at `p = 0`: `coeff[b][0][7]` within `±0.05` of `2.0 * f_c(b)` and strictly decreasing across `b = 0..4`.

### 2.3 Nearest-Phase Lookup & Rollover Carry (Reconciled With Parent Design)

For `pos >= 0` with `base_i1 = static_cast<std::size_t>(pos)` and `frac = pos - static_cast<double>(base_i1)` (`frac ∈ [0.0, 1.0)`):

```cpp
std::size_t phase = static_cast<std::size_t>(std::llround(frac * static_cast<double>(kSincPhases)));
std::size_t eff_i1 = base_i1;
if (phase >= kSincPhases) {
    phase = 0U;
    if (in_loop) {
        eff_i1 = (base_i1 + 1U < lend_u) ? (base_i1 + 1U) : lstart_u;
    } else {
        const std::size_t rem = (end_u - 1U) - base_i1;
        eff_i1 = (rem >= 1U) ? (base_i1 + 1U) : (end_u - 1U);
    }
}
```

- Matches the parent design's **nearest-phase** requirement exactly with zero half-phase bias.
- **Deterministic boundary test cases:**
  - `frac = 0.0` ⇒ `phase = 0`, `carry = 0`
  - `frac = (0.5 / 256.0) - 1e-6` ⇒ `phase = 0`, `carry = 0`
  - `frac = (0.5 / 256.0) + 1e-6` ⇒ `phase = 1`, `carry = 0`
  - `frac = 255.0 / 256.0` ⇒ `phase = 255`, `carry = 0`
  - `frac = (255.5 / 256.0) + 1e-6` ⇒ `phase = 0`, `carry = 1` (tested both at interior `base_i1 < lend - 1` and wrap edge `base_i1 == lend - 1`).

### 2.4 Cutoff-Band Quantization Analysis (No Dynamic RT Coefficients)

Band selection chooses the smallest `B_b >= phase_increment` (clamping `phase_increment > 4.0×` deterministically to Band `4`). Stepping across a band boundary causes a discrete step drop in cutoff frequency:

| Transition | Band Step | `f_c` Step (cycles/src) | Cutoff Drop | Worst-Case Output Corner (`f_c * 48k / inc`) |
|---|---|---:|---:|---:|
| `1.000 → 1.001` | `1.0× → 1.5×` | `0.4500 → 0.3000` | `-33.3%` | `21.6 kHz → 14.4 kHz` |
| `1.500 → 1.501` | `1.5× → 2.0×` | `0.3000 → 0.2250` | `-25.0%` | `14.4 kHz → 10.8 kHz` |
| `2.000 → 2.001` | `2.0× → 3.0×` | `0.2250 → 0.1500` | `-33.3%` | `10.8 kHz → 7.2 kHz` |
| `3.000 → 3.001` | `3.0× → 4.0×` | `0.1500 → 0.1125` | `-25.0%` | `7.2 kHz → 5.4 kHz` |

- **Accepted tradeoff:** Fixed 5-band immutable tables guarantee **zero** RT coefficient generation, allocation, or mutation. Slight over-filtering immediately above a band threshold is expected and documented. Above `4.0×`, clamping to Band `4` provides partial attenuation only.

### 2.5 Memory Footprint & Real-Time Safety
- Table footprint: `5 × 256 × 16 × 4 B = 81,920 bytes` (`80 KiB`), held in `std::unique_ptr<const ResamplerTable>` built once off-RT.
- Zero allocation, zero coefficient generation, zero table construction, zero mutation, and zero mutexes inside `render_active_voices_block()`.

---

## 3. Overflow-Safe 16-Tap Boundary & Loop Indexing

Using `eff_i1` (after nearest-phase rollover carry) and signed `rel = static_cast<std::ptrdiff_t>(k) - 7` (`[-7, +8]`):
- **Looped (`lstart <= eff_i1 < lend`, `llen = lend - lstart >= 1`, `offset = eff_i1 - lstart`):**
  - If `rel >= 0`: `dist = static_cast<std::size_t>(rel) % llen`; `off_k = (dist < llen - offset) ? (offset + dist) : (dist - (llen - offset))`.
  - If `rel < 0`: `dist = static_cast<std::size_t>(-rel) % llen`; `off_k = (dist <= offset) ? (offset - dist) : (llen - (dist - offset))`.
  - `tap_idx = lstart + off_k`. (Handles `llen = 1, 2, 3, ..., SIZE_MAX` with zero overflow/underflow.)
- **Pre-loop (`eff_i1 < lstart`) & Non-loop (`start <= eff_i1 < end`):**
  - If `rel >= 0`: `rem = (end - 1U) - eff_i1`; `tap_idx = (static_cast<std::size_t>(rel) <= rem) ? (eff_i1 + static_cast<std::size_t>(rel)) : (end - 1U)`.
  - If `rel < 0`: `back = eff_i1 - start`; `tap_idx = (static_cast<std::size_t>(-rel) <= back) ? (eff_i1 - static_cast<std::size_t>(-rel)) : start`.
- Check `std::isfinite()` on every loaded tap and output `float`; return `PlaybackErrorCode::NonFiniteSample` on failure.

---

## 4. Proposed File Scope & API Changes

- **New:** `include/kestrel/resampler_table.hpp`, `src/resampler_table.cpp`, `tests/windowed_sinc_tests.cpp`.
- **Modified:** `include/kestrel/sample_cursor.hpp` (append `WindowedSinc16 = 2` and `MissingResamplerTable`; defaulted `const ResamplerTable* resampler_table = nullptr`; `SampleCursor` stays `48` bytes), `src/sample_cursor.cpp` (leave `Linear` and `CubicHermite4` untouched), `src/offline_renderer.cpp` (build table once off-RT when `WindowedSinc16` is selected), `CMakeLists.txt` (16th CTest suite `kestrel_windowed_sinc_tests`), `tests/sample_cursor_tests.cpp` (`nullptr` table returns `MissingResamplerTable`).
- **Untouched:** `tests/golden_reference_tests.cpp`, `tests/extended_listening_tests.cpp`, `voice_engine.*`, `sample_bank.*`, `instrument_manifest.*`, `zone_selector.*`, `.github/workflows/ci.yml`, `docs/ROADMAP.md`.

---

## 5. Reproducible Spectral & Passband Test Protocol

**Separate metrics:** Reconstruction error (`phase_increment <= 1.0`) and anti-alias rejection (`phase_increment > 1.0`) MUST be measured and reported independently.

### 5.1 FFT Methodology
- **Output count:** `N_out = 4,096` frames @ `48,000 Hz` (`Δf = 11.71875 Hz/bin`).
- **Source asset:** Mono `48,000 Hz` float32 WAV, `N_src = 8,192` frames, peak amplitude `0.80`, looped `[0, 8,192)`.
- **Analysis window (test harness only):** 4-term Blackman-Harris window applied before radix-2 FFT to suppress spectral leakage on non-integer pitch ratios.
- **Peak measurement:** Magnitude peak within `±3` bins of the target frequency bin.

### 5.2 Exact Alias-Rejection Matrix (`f_out_nyq = 24,000 Hz`)

| `phase_increment` | Active Band | `f_src` (Hz) | Apparent `f` (Hz) | Expected Folded Alias (Hz) | Reference In-Band Tone |
|---:|---|---:|---:|---:|---|
| `1.5×` | Band 1 (`f_c=0.3000`) | `20,000` | `30,000` | `18,000` | `1,000 Hz` out (`f_src=666.67`) |
| `2.0×` | Band 2 (`f_c=0.2250`) | `16,000` | `32,000` | `16,000` | `1,000 Hz` out (`f_src=500.0`) |
| `3.0×` | Band 3 (`f_c=0.1500`) | `12,000` | `36,000` | `12,000` | `1,000 Hz` out (`f_src=333.33`) |
| `4.0×` | Band 4 (`f_c=0.1125`) | `10,000` | `40,000` | `8,000` | `1,000 Hz` out (`f_src=250.0`) |
| `5.0×` *(clamped)* | Band 4 (`4.0×` clamp) | `6,000` | `30,000` | `18,000` *(documented residual)* | `1,000 Hz` out (`f_src=200.0`) |

- **Metric:** `alias_dBc = 20 * log10(alias_peak / ref_in_band_peak)`.
- **Initial threshold:** Require `WindowedSinc16` to achieve **at least `12 dB` greater alias rejection** than both `Linear` and `CubicHermite4` across `{1.5×, 2.0×, 3.0×, 4.0×}`. Publish actual measured `dBc` values for all 3 modes (do not assume theoretical `-92 dB`).

### 5.3 Passband Coverage Across Every Band & Transition
- Measure gain (`dB` relative to `100 Hz` reference) across every supported band (`1.0×, 1.5×, 2.0×, 3.0×, 4.0×`) AND immediately below/above each transition:
  `{0.999, 1.000, 1.001, 1.499, 1.500, 1.501, 1.999, 2.000, 2.001, 2.999, 3.000, 3.001, 3.999, 4.000, 4.001}`.
- Report measured **passband ripple** (`max_dB - min_dB` up to `0.7 * f_c * f_out / inc`) and **attenuation** at `0.5 * f_c`, `0.8 * f_c`, `1.0 * f_c`, and `1.2 * f_c`.
- Initial passband threshold: ripple `<= 1.0 dB` inside `[100 Hz, 0.7 * f_c * f_src / inc]` for each band.

### 5.4 Other Required Tests
- Phase lookup boundary & rollover carry cases (Section 2.3).
- Table integrity & symmetry assertions (Section 2.2).
- `128`-frame loop wrap across `127.5 → 0.0`, short loops `1, 2, 3`, non-loop `1, 2, 3`, Case A (`sample_start < loop_start_frame`), non-finite 16th tap (`NonFiniteSample`), `nullptr` table (`MissingResamplerTable`).
- `ScopedNoAllocations` zero-alloc check for `WindowedSinc16`.
- All `15` existing CTest suites & `golden_manifest.json` SHA-256 unchanged (`972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`).

---

## 6. Standalone Release Benchmark & Acceptance Criteria

- Separate Release benchmark comparing `Linear`, `CubicHermite4`, and `WindowedSinc16` with full metadata (OS, CPU, architecture, compiler version, build config/flags, `48 kHz`, block sizes `{64, 128, 512}`, voices `{1, 16, 64}`, median `ns/frame/voice` and `RTF` of `5` trials after `1` warmup, static table size `81,920` B).
- **Acceptance criteria:** `16/16` CTest suites green on Windows Release & Linux CI (`0` warnings), all `24` golden WAV hashes unchanged, measured spectral thresholds met and published, `0` RT allocations, `sizeof(SampleCursor) == 48` on 64-bit targets.

---

**Workflow gate:** Documentation-only revision. Stop for independent review; do not begin `DSP-001b` implementation without explicit user authorization.

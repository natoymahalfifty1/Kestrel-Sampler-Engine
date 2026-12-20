# KSE-006 DSP-001b — Implementation Plan (`WindowedSinc32` Anti-Alias Resampling)

**Status:** `PLANNING ONLY — 32-Tap Kaiser β=6 Revision Awaiting Independent Review`
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`
**Verified baseline (`main`):** `480426f9cc00e05ee1ae73ab361c25ff0d521c61` (merged PR #22, `DSP-001a`)
**Previous blueprint commit:** `b4b624edbaccea696d444309f910bd382f6e7178` (`16-tap BH4`, superseded per diagnostic evidence)
**Parent accepted design:** `docs/KSE-006_PLAYBACK_QUALITY_DSP_PLAN.md` (`4f94f23050f2cb9df4d6aef5f5db50cb1bcd5350`)
**Scope restriction:** Planning and documentation only. Zero C++, test, CMake, CI, or `ROADMAP.md` changes. No implementation branch push or PR.

---

## 1. Motivation & Supporting Scratch Diagnostic Evidence

An independent diagnostic run (Windows 11 Pro 64-bit, `i5-13420H`, `MSVC 19.51.36256.0`, `Release /O2`, `48 kHz`) demonstrated why the earlier **16-tap 4-term Blackman-Harris** design cannot meet the original passband ripple criterion (`<= 1.0 dB` through `0.7 * f_out_cutoff` across all 5 bands):

- **16-tap BH4 (`80 KiB`):** Band `2` measured **`1.15 dB`** ripple (DTFT-verified to `0.00 dB` discrepancy — inherent transition-width limitation, not a bug), Band `3` **`1.99 dB`**, Band `4` **`2.05 dB`**; alias rejection `-21.12` to `-27.66 dBc`.
- **16-tap Kaiser `β = 5` (`80 KiB`):** Still failed Bands `3` (`1.08 dB`) and `4` (`1.84 dB`).
- **32-tap Kaiser `β = 6.0` (`160 KiB`, scratch reference only — does NOT establish production acceptance):**
  - Passband ripple through `0.7 * f_out_cutoff`: B0 `0.00 dB`, B1 `0.00 dB`, B2 `0.01 dB`, B3 `0.07 dB`, B4 **`0.41 dB`** (all well under `1.0 dB`).
  - Alias rejection (scratch DTFT): **`-65.81` to `-88.72 dBc`** across Bands `1–4`.
  - Isolated MAC kernel cost (`64` voices, `2.0 s` @ `48 kHz`): `35.81 ns/frame/voice` (`RTF 0.1100`) vs `20.66 ns/frame/voice` for 16-tap.

Production acceptance will be determined **strictly** by the full production implementation, spectral tests, and full-renderer CPU benchmarks (Sections 5–6).

---

## 2. `WindowedSinc32` Immutable Table Architecture

### 2.1 Fixed Design Constants

| Constant | Value | Rationale |
|---|---:|---|
| `kSincTaps` | `32` | Even-length FIR (`k ∈ [0, 31]`). |
| `kSincHalfTaps` | `16` | Relative tap offset `rel_k = k - 15` ⇒ `rel ∈ [-15, +16]`. |
| `kSincPhases` | `256` | Uniform grid `μ_p = p / 256.0` for `p ∈ [0, 255]`, nearest-phase lookup. |
| `kSincCutoffBands` | `5` | Ratios `{1.0, 1.5, 2.0, 3.0, 4.0}`. |
| **Window** | **Kaiser (`β = 6.0`)** | Optimal sidelobe vs mainlobe tradeoff for 32-tap anti-aliasing. |

### 2.2 Exact Kaiser Window & 32-Tap Coefficient Derivation

For each band `b ∈ [0, 4]` (`B_b ∈ {1.0, 1.5, 2.0, 3.0, 4.0}`):
- Normalized cutoff (cycles / source sample):
  `f_c(b) = min(0.45, 0.45 / max(1.0, B_b))` ⇒ `{0.4500, 0.3000, 0.2250, 0.1500, 0.1125}`.
- Modified Bessel function of the first kind, order `0` (off-RT convergent power series in `double`):
  ```cpp
  double bessel_i0(const double z) noexcept {
      double sum = 1.0;
      double term = 1.0;
      const double y = z * z * 0.25;
      for (int m = 1; m <= 39; ++m) {
          term *= y / (static_cast<double>(m) * static_cast<double>(m));
          sum += term;
          if (term < 1e-16 * sum) {
              break;
          }
      }
      return sum;
  }
  ```
  - Initializes `term = 1.0` and `sum = 1.0`; iterates `m = 1..39`; early termination occurs only when `term < 1e-16 * sum`.
- For each phase `p ∈ [0, 255]` (`μ = p / 256.0`) and tap `k ∈ [0, 31]`:
  - Signed tap offset relative to floor index `eff_i1`: **`rel_k = k - 15`** (`rel ∈ [-15, +16]`).
  - Distance from interpolation instant: **`x_k(μ) = rel_k - μ`** (`x ∈ [-15 - μ, +16 - μ]`).
  - **Even-tap support:** At `μ = 0.0`, taps span `[-15, +16]`. At `μ = 0.5` (`p = 128`), taps span `[-15.5, +15.5]` (perfectly symmetric around `x = 0`).
  - Kaiser window argument (`β = 6.0`):
    `u_k(μ) = clamp((x_k(μ) + 16.0) / 32.0, 0.0, 1.0)`
    `r = 2.0 * u_k(μ) - 1.0` (`r ∈ [-1.0, +1.0]`)
    `w(u) = I_0(6.0 * sqrt(max(0.0, 1.0 - r * r))) / I_0(6.0)`
  - Raw low-pass sinc tap (`sinc(z) = (z == 0) ? 1.0 : sin(πz) / (πz)`):
    `raw[k] = w(u_k(μ)) * (2.0 * f_c(b)) * sinc(2.0 * f_c(b) * x_k(μ))`
  - **Per-phase DC normalization (in `double`):**
    `coeff[b][p][k] = static_cast<float>(raw[k] / Σ_{j=0}^{31} raw[j])`

**Exact Mathematical Integrity & Symmetry Assertions:**
1. All entries finite: `std::isfinite(coeff[b][p][k])`.
2. Per-phase DC unity: `|Σ_{k=0}^{31} coeff[b][p][k] - 1.0| <= 1e-5` for all `(b, p)`.
3. Phase-0 interior symmetry (`m ∈ [1, 15]`): `|coeff[b][0][15 - m] - coeff[b][0][15 + m]| <= 1e-6`.
4. Half-phase full 32-tap symmetry (`p = 128`, `μ = 0.5`, `k ∈ [0, 15]`): `|coeff[b][128][k] - coeff[b][128][31 - k]| <= 1e-6`.
5. **Cross-phase mirror symmetry (`p ∈ [1, 255]`, `k ∈ [0, 31]`):**
   `|coeff[b][p][k] - coeff[b][256 - p][31 - k]| <= 1e-6`.
   - *Derivation:* `x_k(p) = (k - 15) - μ`. For `p' = 256 - p` (`μ' = 1 - μ`), `x_{k'}(p') = (k' - 16) + μ = -x_k(p) = (15 - k) + μ` ⇒ **`k' = 31 - k`** across all `32` taps (`0 ↔ 31`, `15 ↔ 16`). Since `w(1 - u) = w(u)` and `sinc(-z) = sinc(z)`, `raw[b][256 - p][31 - k] == raw[b][p][k]`.
6. Center-tap band trend at `p = 0`: `coeff[b][0][15]` within `±0.05` of `2.0 * f_c(b)` (`≈ 0.90, 0.60, 0.45, 0.30, 0.225`) and strictly decreasing across `b = 0..4`.

### 2.3 Nearest-Phase Lookup & Rollover Carry
Identical to the verified rule:
```cpp
std::size_t phase = static_cast<std::size_t>(std::llround(frac * static_cast<double>(kSincPhases)));
std::size_t eff_i1 = base_i1;
if (phase >= kSincPhases) {
    phase = 0U;
    if (in_loop) {
        const std::size_t llen = lend_u - lstart_u;
        const std::size_t offset = base_i1 - lstart_u;
        eff_i1 = (offset + 1U < llen) ? (base_i1 + 1U) : lstart_u;
    } else {
        const std::size_t rem = (end_u - 1U) - base_i1;
        eff_i1 = (rem >= 1U) ? (base_i1 + 1U) : (end_u - 1U);
    }
}
```
Boundary tests: `frac = 0.0`, `(0.5/256) - 1e-6`, `(0.5/256) + 1e-6`, `255.0/256.0`, and `(255.5/256) + 1e-6` (interior & loop-wrap edge).

### 2.4 Deterministic Cutoff-Band Selection, Mapping & Memory Footprint

**Deterministic band-selection rule (`noexcept`, O(1), zero dynamic generation):**
- Select the smallest pre-built band ratio `B_b >= phase_increment` from `{1.0, 1.5, 2.0, 3.0, 4.0}`:
  - `phase_increment <= 1.0` ⇒ Band `0` (`B_0 = 1.0×`, `f_c = 0.4500`)
  - `1.0 < phase_increment <= 1.5` ⇒ Band `1` (`B_1 = 1.5×`, `f_c = 0.3000`)
  - `1.5 < phase_increment <= 2.0` ⇒ Band `2` (`B_2 = 2.0×`, `f_c = 0.2250`)
  - `2.0 < phase_increment <= 3.0` ⇒ Band `3` (`B_3 = 3.0×`, `f_c = 0.1500`)
  - `3.0 < phase_increment <= 4.0` ⇒ Band `4` (`B_4 = 4.0×`, `f_c = 0.1125`)
  - `phase_increment > 4.0` ⇒ **deterministically clamp to Band `4` (`4.0×`, `f_c = 0.1125`)** with zero allocation, no fallback to dynamic coefficient generation, and explicitly documented partial stopband attenuation above `4.0×`.
- **Cutoff relationships:**
  - `f_out = f_src * phase_increment`
  - `f_src_cutoff(b) = f_c(b) * 48,000 Hz`
  - `f_out_cutoff(b, inc) = f_c(b) * 48,000 Hz * inc` *(equals `21,600 Hz` at every exact band ratio `inc = B_b`)*

| Transition | Band Step | `f_c` Step | `f_src_cutoff` Step | `f_out_cutoff` (`f_c * 48k * inc`) |
|---|---|---:|---:|---:|
| `0.999 → 1.001` | `1.0× → 1.5×` | `0.4500 → 0.3000` | `21.60 → 14.40 kHz` | `21.578 → 14.414 kHz` |
| `1.499 → 1.501` | `1.5× → 2.0×` | `0.3000 → 0.2250` | `14.40 → 10.80 kHz` | `21.586 → 16.211 kHz` |
| `1.999 → 2.001` | `2.0× → 3.0×` | `0.2250 → 0.1500` | `10.80 → 7.20 kHz` | `21.589 → 14.407 kHz` |
| `2.999 → 3.001` | `3.0× → 4.0×` | `0.1500 → 0.1125` | `7.20 → 5.40 kHz` | `21.593 → 16.205 kHz` |
| `3.999 → 4.001` *(clamp)* | `4.0× → 4.0×` | `0.1125 → 0.1125` | `5.40 → 5.40 kHz` | `21.595 → 21.605 kHz` |

- **Table memory layout:** `std::array<std::array<std::array<float, 32>, 256>, 5>` = **`163,840` bytes (`160 KiB`)**, owned via `std::unique_ptr<const ResamplerTable>` built once off-RT.
- **Real-time safety:** Zero allocation, zero dynamic coefficient generation, zero table construction, zero mutation, zero mutexes inside the audio callback.

---

## 3. Overflow-Safe 32-Tap Boundary & Loop Indexing

Using `eff_i1` (after nearest-phase rollover carry) and signed `rel = static_cast<std::ptrdiff_t>(k) - 15` (`[-15, +16]`):
- **Looped (`lstart <= eff_i1 < lend`, `llen = lend - lstart >= 1`, `offset = eff_i1 - lstart`):**
  - If `rel >= 0`: `dist = static_cast<std::size_t>(rel) % llen`; `rem_to_end = llen - offset`; `off_k = (dist < rem_to_end) ? (offset + dist) : (dist - rem_to_end)`.
  - If `rel < 0`: `dist = static_cast<std::size_t>(-rel) % llen`; `off_k = (dist <= offset) ? (offset - dist) : (llen - (dist - offset))`.
  - `tap_idx = lstart + off_k`. (Overflow-free for all `llen ∈ [1, SIZE_MAX]`.)
- **Pre-loop (`eff_i1 < lstart`) & Non-loop (`start <= eff_i1 < end`):**
  - If `rel >= 0`: `rem = (end - 1U) - eff_i1`; `tap_idx = (static_cast<std::size_t>(rel) <= rem) ? (eff_i1 + static_cast<std::size_t>(rel)) : (end - 1U)`.
  - If `rel < 0`: `back = eff_i1 - start`; `tap_idx = (static_cast<std::size_t>(-rel) <= back) ? (eff_i1 - static_cast<std::size_t>(-rel)) : start`.
- Check `std::isfinite()` on every loaded tap and output `float`; return `PlaybackErrorCode::NonFiniteSample` on failure.

---

## 4. Proposed File Scope & API Changes

- **New:** `include/kestrel/resampler_table.hpp`, `src/resampler_table.cpp`, `tests/windowed_sinc_tests.cpp`.
- **Modified:** `include/kestrel/sample_cursor.hpp` (append `WindowedSinc32 = 2` to `InterpolationMode`, append `MissingResamplerTable` to `PlaybackErrorCode`, defaulted `const ResamplerTable* resampler_table = nullptr`; `SampleCursor` stays `48` bytes), `src/sample_cursor.cpp` (`Linear` and `CubicHermite4` untouched), `src/offline_renderer.cpp` (build table once off-RT when `WindowedSinc32` selected), `CMakeLists.txt` (register 16th CTest suite `kestrel_windowed_sinc_tests`), `tests/sample_cursor_tests.cpp` (`nullptr` table returns `MissingResamplerTable`).
- **Untouched:** `tests/golden_reference_tests.cpp`, `tests/extended_listening_tests.cpp`, `voice_engine.*`, `sample_bank.*`, `instrument_manifest.*`, `zone_selector.*`, `.github/workflows/ci.yml`, `docs/ROADMAP.md`.

---

## 5. Fully Reproducible Spectral & Acceptance Protocol

### 5.1 Signal Generation, DFT Convention & Exact One-Sided Parseval Estimator
1. **Source sine generation:** Mono `48,000 Hz` IEEE-754 float32 buffer (`loop_enabled = false`), **`N_src = 24,576` frames** (`0.512 s`, `96 KiB`), amplitude `A_src = 0.80`, initial phase `φ_0 = 0.0`:
   `x[n] = static_cast<float>(0.80 * std::sin(2.0 * std::numbers::pi * f_src * static_cast<double>(n) / 48000.0))` for `n ∈ [0, 24,576)`.
2. **Initial cursor & safety margins:** `sample_start = 32`, `pos_0 = 32.0`, `gain_db = 0.0`, `pan = 0.0` (mono center gain `√0.5`), `attack_ms = 0.0`, `sustain_level = 1.0`.
3. **Output frame count & tap bounds:** **`N_out = 4,096` frames** @ `48,000 Hz` (`Δf = 48,000 / 4,096 = 11.71875 Hz/bin`). At max `phase_increment = 5.0×`: minimum tap `= 32 - 15 = 17 >= 0`; maximum tap `= 32 + 4,095 * 5.0 + 16 = 20,523 < 24,576`. Zero loop discontinuities and zero boundary clamping.
4. **Output & alias folding formulas:**
   `f_out = f_src * phase_increment`
   `m = fmod(f_out, 48000.0)`
   `f_fold(f_out) = (m > 24000.0) ? (48000.0 - m) : m`.
5. **Unnormalized forward radix-2 DFT convention:**
   `X[k] = Σ_{n=0}^{N-1} w_a[n] * y[n] * exp(-j * 2π * k * n / N)` for `N = 4,096`, `k ∈ [0, 4,095]`.
6. **Analysis window (test harness only):** 4-term Blackman-Harris window with exact coefficients `a0 = 0.35875, a1 = 0.48829, a2 = 0.14128, a3 = 0.01168`:
   `w_a[n] = a0 - a1*cos(2πn/N) + a2*cos(4πn/N) - a3*cos(6πn/N)`.
7. **Window energy normalization:** `E_w = Σ_{n=0}^{N-1} (w_a[n] * w_a[n])`.
8. **Exact one-sided Parseval tone-amplitude estimator:** For target frequency `f_target`, center bin `k_t = llround(f_target / Δf)`, clamp `[k_lo, k_hi] = [max(1, k_t - 4), min(N/2 - 1, k_t + 4)]`:
   `P_1sided = Σ_{k = k_lo}^{k_hi} (Re(X[k])^2 + Im(X[k])^2)`
   **`A_tone = 2.0 * sqrt(P_1sided / (N * E_w))`**.
9. **Estimator self-validation:** Verify `|20 * log10(A_tone / A_true)| <= 0.05 dB` for `A_true = 0.80 * √0.5` at coherent bins (`1024.0, 1536.0`) and fractional bins (`85.333, 85.5, 682.667, 1365.333`).
10. **Named measurement helpers:**
    - `A_src(inc, f_src)`: `A_tone` measured at `f_fold(f_src * inc)` when rendering fixed source frequency `f_src` at step `inc`.
    - `A_out(inc, f_out)`: `A_tone` measured at `f_out` when rendering source frequency `f_src = f_out / inc` at step `inc`.

### 5.2 Alias-Rejection Matrix (`N_out = 4,096`, `Δf = 11.71875 Hz/bin`)
- **Reference-tone measurement:** For each row's `inc`, render `f_ref_src = 1,000.0 / inc` and measure `A_ref = A_src(inc, f_ref_src)` at `f_target = 1,000.0 Hz` (bin `85.333`).
- **Alias dBc calculation:** `alias_dBc = 20.0 * log10(A_alias / A_ref)` (floor `1e-12` on zero amplitude).

| `inc` | Band | `f_src` (Hz) | `f_out` (Hz) | `f_fold` Alias (Hz / Bin) | Coherent? | `f_ref_src` (Hz) |
|---:|---|---:|---:|---|---|---:|
| `1.5×` | Band `1` | `20,000` | `30,000` | `18,000` (`1536.00`) | Yes | `666.67` |
| `2.0×` | Band `2` | `16,000` | `32,000` | `16,000` (`1365.33`) | No | `500.00` |
| `3.0×` | Band `3` | `12,000` | `36,000` | `12,000` (`1024.00`) | Yes | `333.33` |
| `4.0×` | Band `4` | `10,000` | `40,000` | `8,000` (`682.67`) | No | `250.00` |
| `5.0×` *(clamp)* | Band `4` | `6,000` | `30,000` | `18,000` (`1536.00`, residual) | Yes | `200.00` |

- **Gate:** `WindowedSinc32` achieves **`>= 12 dB` greater alias rejection** than both `Linear` and `CubicHermite4` across `{1.5×, 2.0×, 3.0×, 4.0×}`. Actual measured `dBc` values published for all 3 modes.

### 5.3 Passband Ripple & Audited Band-Transition Matrix
- **Passband sweep points (per band `inc ∈ {1.0, 1.5, 2.0, 3.0, 4.0}`):**
  `f_out ∈ {100, 250, 500, 1000, 2000, 4000, 6000, 8000, 10000, 12000, 14000, 16000, 18000, 20000} Hz` (`f_out <= 0.7 * f_c(b) * 48,000 * inc`).
- **Exact passband ripple calculation:**
  `gain_dB(inc, f_out) = 20.0 * log10(A_out(inc, f_out) / A_out(inc, 100.0))`
  `ripple_dB(b) = max(gain_dB) - min(gain_dB)`.
  **Original criterion retained:** **`ripple_dB(b) <= 1.0 dB`** across all 5 bands.
- **Deterministic DC/Nyquist estimator-validity guard:** Both `f_fold(f_src * inc_below)` and `f_fold(f_src * inc_above)` must lie inside **`[58.59 Hz, 23,941.41 Hz]`** (`>= 5` bins from DC bin `0` and Nyquist bin `2048`).
- **Absolute transition delta (no per-increment `100 Hz` renormalization):**
  `ΔA_dB(f_src) = 20.0 * log10(A_src(inc_above, f_src) / A_src(inc_below, f_src))`.

- **Classification method (applied independently to all 40 `(pair, f_src)` cells):**
  - `f_fold_below = f_fold(f_src * inc_below)`, `f_fold_above = f_fold(f_src * inc_above)`
  - `cutoff_below = 0.7 * f_out_cutoff(b_below, inc_below)`, `cutoff_above = 0.7 * f_out_cutoff(b_above, inc_above)`
  - **Excluded:** if either `f_fold_below` or `f_fold_above` is outside **`[58.59 Hz, 23,941.41 Hz]`** (`>= 5` bins from DC/Nyquist).
  - **Actual band-switch pairs (`b_below != b_above`: `0.999→1.001`, `1.499→1.501`, `1.999→2.001`, `2.999→3.001`):**
    - **In-Band Acceptance:** valid under the DC/Nyquist guard **AND** `f_fold_below <= cutoff_below` **AND** `f_fold_above <= cutoff_above`.
    - **Upper-Band Attenuation:** valid, not in-band, and `f_src ∈ [0.8 * f_src_cutoff(b_above), 1.0 * f_src_cutoff(b_below)]`.
    - **Supplementary:** all remaining valid cells (reported for completeness).
  - **Same-band clamp pair (`b_below == b_above == 4`: `3.999 → 4.001`, `B4 → B4`, `f_src_cutoff(4) = 5,400.0 Hz`):**
    Because `WindowedSinc32` filters in the **source-sample domain**, valid `3.999 → 4.001` cells are classified using **source-domain frequency** relative to `f_src_cutoff(4) = 5,400.0 Hz` (not folded output frequency, which maps deep stopband tones back inside `[0, 15.1 kHz]`):
    - **Source-Domain Passband Acceptance:** valid **AND** `f_src <= 0.7 * f_src_cutoff(4)` (`<= 3,780.0 Hz`).
    - **Stopband Residual Acceptance:** valid **AND** `f_src >= 1.6 * f_src_cutoff(4)` (`>= 8,640.0 Hz`).
    - **Transition-Band Supplementary:** valid **AND** `f_src ∈ (0.7 * f_src_cutoff(4), 1.6 * f_src_cutoff(4))` (`(3,780.0, 8,640.0) Hz`).

| Transition Pair (`cutoff_below / cutoff_above`) | In-Band Acceptance (`\|ΔA_dB\| <= 0.5 dB`, or `<= 0.1 dB` clamp) | Upper-Band / Stopband Acceptance | Supplementary (Valid) | Excluded (DC/Nyquist Guard Violation) |
|---|---|---|---|---|
| `0.999 → 1.001` (`B0 → B1`, `15,104.9 / 10,090.1 Hz`) | **`1, 4, 6, 8, 10 kHz`** | `12, 16, 18 kHz` (`ΔA_dB < 0`, `[11.52, 21.60] kHz`) | None | None |
| `1.499 → 1.501` (`B1 → B2`, `15,109.9 / 11,347.6 Hz`) | **`1, 4, 6 kHz`** | `10, 12 kHz` (`ΔA_dB < 0`, `[8.64, 14.40] kHz`) | `8, 18 kHz` | `16 kHz` (`23,984.0 Hz`, Nyquist) |
| `1.999 → 2.001` (`B2 → B3`, `15,112.4 / 10,085.0 Hz`) | **`1, 4 kHz`** | `6, 8, 10 kHz` (`ΔA_dB < 0`, `[5.76, 10.80] kHz`) | `16, 18 kHz` | `12 kHz` (`23,988.0 Hz`, Nyquist) |
| `2.999 → 3.001` (`B3 → B4`, `15,115.0 / 11,343.8 Hz`) | **`1, 18 kHz`** *(`18 kHz` folds to `5,982/6,018 Hz`)* | `6 kHz` (`ΔA_dB < 0`, `[4.32, 7.20] kHz`) | `4, 10, 12 kHz` | `8 kHz` (`23,992.0 Hz`), `16 kHz` (`16.0 Hz`) |
| `3.999 → 4.001` (`B4 → B4` clamp, source-domain `0.7*f_src_cut = 3,780 Hz`, `1.6*f_src_cut = 8,640 Hz`) | **`1 kHz`** (`\|ΔA_dB\| <= 0.1 dB`; `f_fold = 3,999/4,001 Hz`) | **`10, 16 kHz`** (`alias_dBc <= -60.0 dBc` on both sides; `f_fold = 8,010/7,990, 15,984/16,016 Hz`) | `4, 8 kHz` (`f_fold = 15,996/16,004, 16,008/15,992 Hz`, transition band) | `6 kHz` (`23,994.0 Hz`), `12 kHz` (`12.0 Hz`), `18 kHz` (`23,982.0 Hz`) |

- **Executable transition acceptance assertions (enforced in `kestrel_windowed_sinc_tests`):**
  1. **Every In-Band Acceptance cell** on the four actual band-switch transitions (`0.999→1.001`, `1.499→1.501`, `1.999→2.001`, `2.999→3.001`): assert **`std::fabs(ΔA_dB) <= 0.5`**.
  2. **Every Upper-Band Attenuation cell** on the four actual band-switch transitions: assert **`ΔA_dB < 0.0`**.
  3. **Same-band clamp transition (`3.999 → 4.001`, `B4 → B4`):**
     - **Source-domain passband cell (`1 kHz`, `f_src <= 3,780.0 Hz`):** assert **`std::fabs(ΔA_dB) <= 0.1`** as a mandatory pass/fail test assertion.
     - **Stopband residual cells (`10, 16 kHz`, `f_src >= 8,640.0 Hz`):** compute `alias_dBc(inc, f_src) = 20.0 * log10(max(A_src(inc, f_src), 1e-12) / max(A_ref(inc), 1e-12))` with `A_ref(inc) = A_src(inc, 1,000.0 / inc)` (Section 5.2 convention) and assert **`alias_dBc(3.999, f_src) <= -60.0`** **AND** **`alias_dBc(4.001, f_src) <= -60.0`** as mandatory pass/fail assertions (no `±0.1 dB` stability gate is applied to deep stopband residuals).
     - **Transition-band supplementary cells (`4, 8 kHz`, `f_src ∈ (3,780.0, 8,640.0) Hz`):** measure and report `ΔA_dB` (and both-side `alias_dBc` for transparency; no stopband pass/fail ceiling applied).
  4. **Published measurements:** Actual measured numerical `ΔA_dB` values MUST be printed/published for **every valid transition cell** — including all supplementary cells (`4, 8 kHz` on `3.999 → 4.001` and all other pairs) and all stopband residual cells (`10, 16 kHz`, explicitly reported alongside their `alias_dBc` values on both sides; no pre-filled or invented results).
  5. **Excluded cells:** Excluded cells are explicitly **omitted from amplitude acceptance assertions** because they violate the documented DC/Nyquist estimator-validity guard (`[58.59 Hz, 23,941.41 Hz]`).

### 5.4 Boundaries, Compatibility & Real-Time Safety Tests
- Table coefficient finiteness, DC normalization, phase-0 interior symmetry, half-phase full symmetry, cross-phase mirror symmetry (`k' = 31 - k`), and center-tap decreasing trend across bands.
- `128`-frame loop wrap (`127.5 → 0.0`), short loops `1, 2, 3`, non-loop `1, 2, 3`, Case A (`sample_start < loop_start_frame`), non-finite 32nd tap (`k = 31` → `NonFiniteSample`), `nullptr` table (`MissingResamplerTable`), `ScopedNoAllocations` zero-alloc check, and all `24` KSE-005 golden WAV hashes unchanged (`972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`).

---

## 6. Full-Renderer Benchmark & Acceptance Criteria

- **Standalone Release benchmark (separate from CTest):** Must benchmark the **full `render_active_voices_block()` path** (not only an isolated MAC kernel) comparing `Linear`, `CubicHermite4`, and `WindowedSinc32` across voices `{1, 16, 64}` and block sizes `{64, 128, 512}` at `48,000 Hz`, recording OS, CPU, architecture, exact compiler version, Release flags, median `ns/frame/voice`, `RTF`, and table memory (`163,840` bytes).
- **Acceptance criteria:** `16/16` CTest suites green on Windows Release (`/W4 /WX /permissive-`, `0` project warnings) and Linux CI (`-Wall -Wextra -Wpedantic -Werror`), `<= 1.0 dB` passband ripple on all 5 bands, alias-rejection gate passed with published `dBc` values, **all Section 5.3 transition acceptance assertions passing (`std::fabs(ΔA_dB) <= 0.5` for all in-band switch cells, `ΔA_dB < 0.0` for all upper-band switch cells, and for the `3.999→4.001` Band 4 same-band clamp transition: `std::fabs(ΔA_dB) <= 0.1` for the source-domain passband cell at `1 kHz`, `alias_dBc <= -60.0 dBc` on both increments for the stopband residual cells at `10 kHz` and `16 kHz`, and numerical `ΔA_dB` plus both-side `alias_dBc` reported for the transition-band supplementary cells at `4 kHz` and `8 kHz` with no stopband ceiling or `±0.1 dB` stability assertion; actual numerical `ΔA_dB` published for every valid cell including supplementary cells, and excluded cells omitted from acceptance assertions)**, `0` RT allocations, `sizeof(SampleCursor) == 48` on 64-bit targets, and all `24` golden WAV hashes unchanged.

---

**Workflow gate:** Design-only revision. Do not begin `WindowedSinc32` implementation until independent review and explicit user authorization.

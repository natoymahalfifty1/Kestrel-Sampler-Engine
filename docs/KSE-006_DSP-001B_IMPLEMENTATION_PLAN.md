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
  5. Cross-phase mirror symmetry (`p ∈ [1, 255]`, **`k ∈ [0, 15]`**):
     `|coeff[b][p][k] - coeff[b][256 - p][15 - k]| <= 1e-6`.
     - **Derivation:** Given `rel_k = k - 7` and `μ = p / 256`, `x_k(p) = (k - 7) - μ`. For mirrored phase `p' = 256 - p` (`μ' = 1 - μ`) and index `k'`, `x_{k'}(p') = (k' - 7) - (1 - μ) = (k' - 8) + μ`. Mirror symmetry requires `x_{k'}(p') = -x_k(p) = (7 - k) + μ`, yielding **`k' = 15 - k`** across all `16` taps (`k = 0 ↔ 15`, `k = 7 ↔ 8`). Because the symmetric Blackman-Harris window satisfies `w(1 - u) = w(u)` and `sinc(-z) = sinc(z)`, `raw[b][256 - p][15 - k] == raw[b][p][k]` identically for all `k ∈ [0, 15]`.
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

Band selection chooses the smallest `B_b >= phase_increment` (clamping `phase_increment > 4.0×` deterministically to Band `4`). Because the cursor advances by `position_frames += phase_increment`, output frequency scales as **`f_out = f_src * phase_increment`**:
- **Source-frequency cutoff:** `f_src_cutoff(b) = f_c(b) * 48,000 Hz`
- **Output-frequency cutoff:** **`f_out_cutoff(b, inc) = f_c(b) * 48,000 Hz * inc`**

Stepping across a band boundary causes a discrete step drop in both source and output cutoff frequencies:

| Transition | Band Step | `f_c` Step (cyc/src) | `f_src_cutoff` Step | Cutoff Drop | `f_out_cutoff` (`f_c * 48k * inc`) |
|---|---|---:|---:|---:|---:|
| `0.999 → 1.001` | `1.0× → 1.5×` | `0.4500 → 0.3000` | `21.60 → 14.40 kHz` | `-33.3%` | `21.578 → 14.414 kHz` |
| `1.499 → 1.501` | `1.5× → 2.0×` | `0.3000 → 0.2250` | `14.40 → 10.80 kHz` | `-25.0%` | `21.586 → 16.211 kHz` |
| `1.999 → 2.001` | `2.0× → 3.0×` | `0.2250 → 0.1500` | `10.80 → 7.20 kHz` | `-33.3%` | `21.589 → 14.407 kHz` |
| `2.999 → 3.001` | `3.0× → 4.0×` | `0.1500 → 0.1125` | `7.20 → 5.40 kHz` | `-25.0%` | `21.593 → 16.205 kHz` |
| `3.999 → 4.001` *(clamp)* | `4.0× → 4.0×` | `0.1125 → 0.1125` | `5.40 → 5.40 kHz` | `0.0%` | `21.595 → 21.605 kHz` |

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

### 5.1 FFT Methodology & Derived One-Sided Parseval Estimator
- **Why the previous looped `N_src = 8,192` source is rejected:** At `48,000 Hz` over `N_src = 8,192` frames (`Δf_src = 5.859375 Hz/cycle`), nearly all test frequencies (`20,000`, `16,000`, `12,000`, `10,000`, `6,000`, `1,000`, `666.67`, `500`, `333.33`, `250`, `200` Hz) have **non-integer** cycle counts in `8,192` frames (e.g., `20,000 * 8192 / 48000 = 3,413.33` cycles; `1,000 * 8192 / 48000 = 170.67` cycles). Looping them creates a step/slope discontinuity at frame `8,191 -> 0` that injects broadband harmonics and contaminates FFT alias-rejection measurements!
- **Deterministic zero-discontinuity solution (applied uniformly to ALL alias, reference, passband, and band-transition tests):**
  Use **non-looping** (`loop_enabled = false`) mono `48,000 Hz` float32 buffers of length **`N_src = 24,576` frames** (`0.512 s`, `96 KiB`) with initial cursor **`pos_0 = 16.0`** (`sample_start = 16`):
  `x[n] = static_cast<float>(0.80 * std::sin(2.0 * std::numbers::pi * f_src * static_cast<double>(n) / 48000.0))` for `n ∈ [0, 24,576)`.
  - At max `phase_increment = 5.0×` over `N_out = 4,096` output frames: minimum tap index is `16 - 7 = 9 >= 0`; maximum tap index is `16 + 4,095 * 5.0 + 8 = 20,499 < 24,576`.
  - Guarantees **zero loop-wrap discontinuities** and **zero boundary-clamp artifacts** for every test frequency (coherent or non-coherent).
  - Rendered with `gain_db = 0.0`, `pan = 0.0` (mono center gain `√0.5`), `attack_ms = 0.0`, `sustain_level = 1.0`.
- **DFT convention & resolution:** Standard **unnormalized** forward radix-2 DFT `X[k] = Σ_{n=0}^{N-1} w_a[n] y[n] e^{-j 2πkn/N}` with `N = N_out = 4,096` @ `48,000 Hz` (`Δf = 48,000 / 4,096 = 11.71875 Hz/bin`).
- **Analysis window (test harness only):** 4-term Blackman-Harris window `w_a[n]` with energy norm `E_w = Σ_{n=0}^{N-1} w_a[n]^2`.
- **One-sided positive-frequency Parseval derivation (real sinusoid, `0 < f < f_s / 2`):**
  - By Parseval's theorem, `Σ |w_a[n] y[n]|^2 = (1 / N) Σ_{k=0}^{N-1} |X[k]|^2 ≈ (A^2 / 2) * E_w`.
  - For a real tone strictly inside `(0, N/2)`, half the total energy resides in positive-frequency bins `1 <= k <= N/2 - 1`.
  - Summing one-sided power across `±4` bins around target bin `k_t = round(f_target / Δf)` (clamped to `[1, N/2 - 1]` to exclude DC/Nyquist and cover the 4-term BH mainlobe):
    `P_1sided = Σ_{k = k_t - 4}^{k_t + 4} |X[k]|^2`
  - Solving `(2 / N) * P_1sided ≈ (A^2 / 2) * E_w` yields the exact amplitude estimator:
    **`A_tone = 2.0 * sqrt(P_1sided / (N * E_w))`**
  - Sanity check (rectangular window `E_w = N`, coherent sine): `|X[k_t]| = A*N/2`, `P_1sided = A^2*N^2/4`, so `A_tone = 2 * sqrt((A^2*N^2/4) / N^2) = A`.
  - **Alias ratio (consistent across all rows):**
    `alias_dBc = 20 * log10(A_alias / A_ref) = 10 * log10(P_alias / P_ref)`
- **Mandatory estimator self-validation (do NOT assume scalloping-free without proof):**
  Before scoring DSP-001b, validate `A_tone` directly on synthetic sines of known amplitude `A_true = 0.80 * sqrt(0.5)` at coherent bins (`k = 1024.0`, `1536.0`) and fractional/non-coherent bins (`k = 85.33`, `85.5`, `682.67`, `1365.33`), asserting **`|20 * log10(A_tone / A_true)| <= 0.05 dB`** for every case.

### 5.2 Exact Alias-Rejection Matrix (`f_out_nyq = 24,000 Hz`)

| `phase_increment` | Active Band | `f_src` (Hz) | Apparent `f` (Hz) | Expected Alias (Hz / Bin) | Coherent? | Reference Tone (`1,000 Hz` out / Bin `85.33`) |
|---:|---|---:|---:|---|---|---|
| `1.5×` | Band 1 (`f_c=0.3000`) | `20,000` | `30,000` | `18,000` (`1536.00`) | Yes | `f_src=666.67` (non-coh, BH ±4-bin) |
| `2.0×` | Band 2 (`f_c=0.2250`) | `16,000` | `32,000` | `16,000` (`1365.33`) | No | `f_src=500.00` (non-coh, BH ±4-bin) |
| `3.0×` | Band 3 (`f_c=0.1500`) | `12,000` | `36,000` | `12,000` (`1024.00`) | Yes | `f_src=333.33` (non-coh, BH ±4-bin) |
| `4.0×` | Band 4 (`f_c=0.1125`) | `10,000` | `40,000` | `8,000` (`682.67`) | No | `f_src=250.00` (non-coh, BH ±4-bin) |
| `5.0×` *(clamped)* | Band 4 (`4.0×` clamp) | `6,000` | `30,000` | `18,000` (`1536.00`, residual) | Yes | `f_src=200.00` (non-coh, BH ±4-bin) |

- **Comparability rule:** Every alias and reference measurement uses the **identical** Section 5.1 one-sided `±4`-bin BH Parseval estimator (self-validated to `<= 0.05 dB` error across coherent and fractional-bin offsets), keeping `alias_dBc` comparisons consistent across all 5 rows.
- **Initial threshold:** Require `WindowedSinc16` to achieve **at least `12 dB` greater alias rejection** than both `Linear` and `CubicHermite4` across `{1.5×, 2.0×, 3.0×, 4.0×}`. Publish actual measured `dBc` values for all 3 modes (do not assume theoretical `-92 dB`).

### 5.3 Passband Coverage & Quantitative Band-Transition Protocol
- **Explicit estimator naming (no ambiguity between `f_src` and `f_out`):**
  - `A_out(inc, f_out)`: output tone amplitude measured when rendering source tone `f_src = f_out / inc` at step `inc` (holds output frequency at `f_out`).
  - `A_src(inc, f_src)`: output tone amplitude measured when rendering fixed source tone `f_src` at step `inc` (output frequency `f_out = f_src * inc`).
- **Deterministic passband frequency points:** Using the non-looping `N_src = 24,576` (`pos_0 = 16.0`) source from Section 5.1, evaluate each supported band `inc ∈ {1.0, 1.5, 2.0, 3.0, 4.0}` across output frequencies `f_out ∈ {100, 250, 500, 1000, 2000, 4000, 6000, 8000, 10000, 12000, 14000, 16000, 18000, 20000} Hz` (`N_out = 4,096`).
  - `f_src_cutoff(b) = f_c(b) * 48,000 Hz`
  - `f_out_cutoff(b, inc) = f_c(b) * 48,000 Hz * inc` *(equals `21,600 Hz` at every exact band ratio `inc = B_b`)*
  - `gain_dB(inc, f_out) = 20 * log10(A_out(inc, f_out) / A_out(inc, 100))`
  - **Passband ripple:** `max(gain_dB) - min(gain_dB)` across `f_out ∈ [100 Hz, 0.7 * f_c(b) * 48,000 * inc]` (initial gate: `<= 1.0 dB`).
  - **Transition attenuation:** Report `gain_dB` at `0.5, 0.8, 1.0, 1.2 × f_out_cutoff(b, inc)` (for points `< 24,000 Hz` output Nyquist).
- **Quantitative band-transition comparison (absolute amplitude delta — NO per-increment `100 Hz` renormalization):**
  Let `b_below = select_band(inc_below)` and `b_above = select_band(inc_above)`, and let `f_fold(f) = min(mod(f, 48000), 48000 - mod(f, 48000))`.
  - **Deterministic DC/Nyquist estimator-validity guard:** For the one-sided `±4`-bin Parseval estimator (`N_out = 4,096`, `Δf = 11.71875 Hz/bin`) to keep `[k_t - 4, k_t + 4]` strictly inside `[1, 2047]` (excluding DC bin `0` and Nyquist bin `2048`), require **both** `f_fold(f_src * inc_below)` and `f_fold(f_src * inc_above)` to lie within **`[58.59 Hz, 23,941.41 Hz]`** (`>= 5` bins from DC and Nyquist). Any frequency failing this guard for a given pair is **EXCLUDED** from acceptance and never silently averaged.
  - **Per-pair audited frequency classification** (candidate set `{1, 4, 6, 8, 10, 12, 16, 18} kHz`, non-looping `N_src = 24,576`, `pos_0 = 16.0`, `A_src = 0.80`, `φ_0 = 0.0`, `gain_db = 0.0`, `N_out = 4,096`):

| Transition Pair | Acceptance: In-Band Continuity (`\|ΔA_dB\| <= 0.5 dB`, or `<= 0.1 dB` for clamp) | Acceptance: Upper-Band Attenuation (`ΔA_dB < 0`, measured & published) | Supplementary (Valid, Outside Primary Intervals) | Excluded (DC/Nyquist Guard Violation — `f_fold`) |
|---|---|---|---|---|
| `0.999 → 1.001` (`0 → 1`) | `1, 4, 6 kHz` (`f_src <= 7.2 kHz`) | `12, 16, 18 kHz` (`[11.52, 21.60] kHz`) | `8, 10 kHz` | None |
| `1.499 → 1.501` (`1 → 2`) | `1, 4 kHz` (`f_src <= 5.4 kHz`) | `10, 12 kHz` (`[8.64, 14.40] kHz`) | `6, 8, 18 kHz` | `16 kHz` (`23,984.0 Hz`, Nyquist) |
| `1.999 → 2.001` (`2 → 3`) | `1 kHz` (`f_src <= 3.6 kHz`) | `6, 8, 10 kHz` (`[5.76, 10.80] kHz`) | `4, 16, 18 kHz` | `12 kHz` (`23,988.0 Hz`, Nyquist) |
| `2.999 → 3.001` (`3 → 4`) | `1 kHz` (`f_src <= 2.7 kHz`) | `6 kHz` (`[4.32, 7.20] kHz`) | `4, 10, 12, 18 kHz` | `8 kHz` (`23,992.0 Hz`, Nyquist), `16 kHz` (`16.0 Hz`, DC) |
| `3.999 → 4.001` (`4 → 4` clamp) | **`1, 4 kHz`** (`\|ΔA_dB\| <= 0.1 dB`; `f_fold = 3.999/4.001, 15.996/16.004 kHz`) | N/A (same Band `4`, no switch) | `8, 10, 16 kHz` (`\|ΔA_dB\| <= 0.1 dB`) | `6 kHz` (`23,994.0 Hz`, Nyquist), `12 kHz` (`12.0 Hz`, DC), `18 kHz` (`23,982.0 Hz`, Nyquist) |

  - Compute the **absolute** amplitude ratio directly (no `100 Hz` renormalization):
    **`ΔA_dB(f_src) = 20 * log10(A_src(inc_above, f_src) / A_src(inc_below, f_src))`**
  - **Every** actual band-switch upper-band attenuation step (`ΔA_dB < 0`) must be measured, published, and reviewed (never hidden).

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

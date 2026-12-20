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
  `I_0(z) = Σ_{m=0}^{39} (((z / 2)^m) / m!)^2`
  computed iteratively (`term *= (z*z*0.25) / (m*m)`, early exit when `term < 1e-16 * sum`).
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

### 2.4 Cutoff-Band Mapping & Memory Footprint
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

## 5. Reproducible Spectral & Acceptance Protocol

- **Non-looping source:** Mono `48,000 Hz` float32, `N_src = 24,576` frames (`0.512 s`, `96 KiB`), `sample_start = 32`, `pos_0 = 32.0`, `A_src = 0.80`, `φ_0 = 0.0`, `gain_db = 0.0`, `pan = 0.0` (`√0.5`).
  - At `5.0×` over `N_out = 4,096` frames: min tap `= 32 - 15 = 17 >= 0`; max tap `= 32 + 4,095 * 5.0 + 16 = 20,523 < 24,576`. Zero loop discontinuities and zero boundary clamping.
- **Estimator:** Standard unnormalized radix-2 DFT + 4-term Blackman-Harris window + one-sided `±4`-bin Parseval energy estimator: `A_tone = 2.0 * sqrt(P_1sided / (N * E_w))`, self-validated to `<= 0.05 dB` on coherent and fractional bins.
- **Alias rejection matrix (`N_out = 4,096`, `Δf = 11.71875 Hz/bin`):**
  `1.5×` (`f_src = 20 kHz → 18 kHz` alias), `2.0×` (`16 kHz → 16 kHz`), `3.0×` (`12 kHz → 12 kHz`), `4.0×` (`10 kHz → 8 kHz`), `5.0×` clamped residual (`6 kHz → 18 kHz`).
  - Gate: `WindowedSinc32` achieves **`>= 12 dB` greater alias rejection** than both `Linear` and `CubicHermite4` across `{1.5×, 2.0×, 3.0×, 4.0×}` (actual measured `dBc` published for all 3 modes).
- **Passband ripple (original criterion RETAINED):** **`<= 1.0 dB`** across `f_out ∈ [100 Hz, 0.7 * f_c(b) * 48,000 * inc]` for **all 5 bands** `{1.0×, 1.5×, 2.0×, 3.0×, 4.0×}`.
- **DC/Nyquist-safe band transitions (`[58.59 Hz, 23,941.41 Hz]`):** Identical audited table across `{(0.999, 1.001), (1.499, 1.501), (1.999, 2.001), (2.999, 3.001), (3.999, 4.001)}`, absolute `ΔA_dB(f_src) = 20 * log10(A_src(inc_above, f_src) / A_src(inc_below, f_src))`, `|ΔA_dB| <= 0.5 dB` in-band, `|ΔA_dB| <= 0.1 dB` on `3.999→4.001` clamp (`1, 4 kHz`).
- **Boundaries & RT safety:** `128`-frame loop wrap (`127.5 → 0.0`), short loops `1, 2, 3`, non-loop `1, 2, 3`, Case A (`sample_start < loop_start_frame`), non-finite 32nd tap (`k = 31` → `NonFiniteSample`), `nullptr` table (`MissingResamplerTable`), `ScopedNoAllocations` zero-alloc check, and all `24` KSE-005 golden WAV hashes unchanged (`972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`).

---

## 6. Full-Renderer Benchmark & Acceptance Criteria

- **Standalone Release benchmark (separate from CTest):** Must benchmark the **full `render_active_voices_block()` path** (not only an isolated MAC kernel) comparing `Linear`, `CubicHermite4`, and `WindowedSinc32` across voices `{1, 16, 64}` and block sizes `{64, 128, 512}` at `48,000 Hz`, recording OS, CPU, architecture, exact compiler version, Release flags, median `ns/frame/voice`, `RTF`, and table memory (`163,840` bytes).
- **Acceptance criteria:** `16/16` CTest suites green on Windows Release (`/W4 /WX /permissive-`, `0` project warnings) and Linux CI (`-Wall -Wextra -Wpedantic -Werror`), `<= 1.0 dB` passband ripple on all 5 bands, alias-rejection gate passed with published `dBc` values, `0` RT allocations, `sizeof(SampleCursor) == 48` on 64-bit targets, and all `24` golden WAV hashes unchanged.

---

**Workflow gate:** Design-only revision. Do not begin `WindowedSinc32` implementation until independent review and explicit user authorization.

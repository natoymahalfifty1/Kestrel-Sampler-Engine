# KSE-006 DSP-005 — Parametric EQ & Dynamics Compressor Design Plan

**Status:** `DESIGN ONLY — Revision R6 (INDEPENDENT REVIEW REMEDIATION)`  
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`  
**Branch:** `design/kse-006-dsp-005-eq-compressor`  
**Verified Base Commit (`origin/main`):** `4538088c4d90c3249afc03cab7ec4ac9581ab1bd` (merged PR #26, `DSP-004`, post-merge CI run #111 `50818691647` `completed/success`)  
**Scope:** Strictly **DESIGN ONLY**. No C++ source, header, test, CMake, CI, or runtime behavior has been modified.

---

## Revision History

| Revision | Date | Findings Addressed | Status |
|---|---|---|---|
| **R0** | 2026-12-21 | Initial DSP-005 Parametric EQ & Dynamics Compressor design plan. | Superseded by R1 |
| **R1** | 2026-12-21 | **`R1`** (master DSP location, state ownership, preflight, tail, error guarantees, non-silent `BusMixerConfig::enabled == false` rule); **`R2`** (fast bounded `log2`/`exp2` compressor math, domain, error `< 1e-4 dB`, reference test); **`R3`** (3-tier atomic error handling + bounded input pre-scan); **`R4`** (dedicated EQ shelf `slope` parameter); **`R5`** (`BusMixerConfig::enabled`, master-only activation, fast-path eligibility, precedence); **`R6`** (0-ULP bypass vs. active tolerances, atomic rejection, master-only & max-config benchmark). | Superseded by R2 |
| **R2** | 2026-12-22 | **`R2-Poly`** (upgraded `fast_log2`/`fast_exp2` from degree-5 to degree-6 Chebyshev polynomials after numerical check showed degree-5 `log2` error `9.943e-5 dB` had insufficient margin; specified exact 17-digit `double` coefficients, Horner evaluation order, IEEE-754 bit decomposition/reconstruction, boundary handling, error metrics, and reproducible `CMP-13` protocol; marked as proposed contract pending implementation tests and Release benchmarks). | Superseded by R3 |
| **R3** | 2026-12-22 | **`R3-Mem`** (replaced `std::optional` master state ambiguity with explicit off-RT `std::vector` ownership inside `BusMixerState`, distinguishing `0 B` dynamic heap payload when disabled from `96 B`–`128 B` inline `std::vector` container headers and `1,224 B` worst-case dynamic payload; scoped `branch-free` strictly to the Horner polynomial evaluation kernel; clarified that `1.471e-5 dB` / `2.198e-8 dB` are sampled verification results rather than a continuous-domain proof). | Superseded by R4 |
| **R4** | 2026-12-22 | **`R4-Shelf`** (derived exact coupled Cookbook shelf radicand validity condition $(A + 1/A)(1/S - 1) + 2 \ge 0$ and $S_{\max}(\pm 24\text{ dB}) \approx 1.89595284$; selected coupled off-RT validation retaining `gain_db ∈ [-24, +24]` and `slope ∈ [0.1, 2.0]`; required finite generated `BiquadCoefficients`; added §10 shelf boundary tests). | Superseded by R5 |
| **R5** | 2026-12-22 | **User Design Decisions Recorded** (accepted peak-only stereo-linked detector `max(\|L\|, \|R\|)` excluding RMS; accepted API-only configuration excluding manifest JSON parsing from DSP-005; accepted two-stage implementation split into `DSP-005a` Parametric EQ and `DSP-005b` Dynamics Compressor; resolved §14 open questions; updated §4.1, §13, §14, §15). | Superseded by R6 |
| **R6** | 2026-12-22 | **`R6-01`–`R6-03`** (reconciled unambiguous API ownership across `BusDefinition`, `BusMixerConfig`, and `OfflineRenderConfig::bus_config` in §5.3/§6/§13/§15; prevented silent bypass of enabled per-bus EQ/Compressor in `manifest.buses`/`config.buses` when `BusMixerConfig::enabled == false`; cleanly separated `DSP-005a` EQ-only and `DSP-005b` Compressor/combined acceptance gates in §10/§15). | **Ready for final review** |

---

## 1. Executive Summary

`DSP-005` adds **per-bus and master 4-band Parametric EQ** and **per-bus and master Stereo-Linked Feed-Forward Dynamics Compression** on top of the `DSP-004` Group → Bus → Master routing architecture.

Key design pillars:
1. **Strict preservation of `DSP-001`–`DSP-004` invariants:** `SampleCursor` stays `48 B`, `VoiceFilterState` stays `40 B`, `render_active_voices_block()` remains unchanged verbatim, `kMaxBuses = 8`, `kMaxMixerGroups = 256`, `kMaxMixerScratchBytes = 16 MiB`, `schema_version = 1`, and the `0`-ULP legacy fast path (`use_legacy_fast_path`) and all `24` KSE-005 golden WAVs (`golden_manifest.json` SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`) remain untouched.
2. **Portable C++20 DSP with `double` internal state:**
   - **Parametric EQ (`dsp_eq.hpp/.cpp`):** Up to `kMaxEqBands = 4` bands per bus and `4` bands on master (`LowShelf`, `Peaking`, `HighShelf`, `HighPass`, `LowPass`), Audio EQ Cookbook biquads with dedicated `slope` parameter for shelves and `q` for peaking/HPF/LPF, Direct Form II Transposed (`DF2T`) in `double` precision (`32 B` stereo state per band) with off-RT coefficient precomputation.
   - **Dynamics Compressor (`dsp_compressor.hpp/.cpp`):** Stereo-linked feed-forward peak compressor (`max(|L|, |R|)`), decoupled attack/release exponential ballistics in dB, quadratic soft-knee transfer curve, post-gain-reduction makeup gain, and bounded fast IEEE-754 `log2`/`exp2` degree-6 Chebyshev polynomial approximations (`< 1e-4 dB` error vs. `std::log10`/`std::pow`, zero lookup tables).
3. **Atomic preflight & zero RT allocations:** All EQ/Compressor coefficients and dynamic state buffers are precomputed/allocated once off-RT (`0 B` dynamically allocated state payload when disabled; `BusMixerState` retains fixed inline `std::vector` headers). RT entry runs 3-tier atomic preflight (config/resolved params, state finiteness, and bounded input-buffer finiteness scan) before clearing outputs or mutating any state.

---

## 2. Current Source Architecture Audit

### Verified Current Behavior (from `main` @ `4538088c4d90c3249afc03cab7ec4ac9581ab1bd`)
- **Per-voice path (`src/sample_cursor.cpp`):** `SampleCursor` (`48 B`), `VoiceFilterState` (`40 B`), and `render_active_voices_block()` (legacy fast path).
- **Group/Bus Mixer (`include/kestrel/bus_mixer.hpp`, `src/bus_mixer.cpp`):**
  - `build_bus_routing_plan(manifest, config)` resolves `kMaxBuses = 8`, `kMaxMixerGroups = 256`, bus gain `[-96, +24] dB`, pan `[-1, +1]`, `StaticFilterConfig`, and sets `use_legacy_fast_path`.
  - `allocate_bus_mixer_state()` performs overflow-checked byte accounting against `kMaxMixerScratchBytes = 16 MiB` and lazily allocates scratch and filter states.
  - `mix_and_process_buses()` validates plan/state, runs Group SVFs → Bus buffers, then non-muted Bus SVFs → Bus Gain → Bus Pan → Master `out_left`/`out_right`.
  - `has_pending_mixer_tail()` keeps offline renders alive while enabled non-muted group/bus SVFs have non-zero integrators, bounded by `max_tail_frames`.
- **Offline Renderer (`include/kestrel/offline_renderer.hpp`, `src/offline_renderer.cpp`):** Fixed `48,000 Hz` stereo float32 output, `block_size <= 4096U`. No master post-sum DSP stage exists.

---

## 3. Parametric EQ Algorithm and Architecture (Proposed)

### 3.1 Supported Filter Types & Shelf Parameterization (`R4`)
All five filter types use the **Audio EQ Cookbook** (Bristow-Johnson) bilinear-transform formulas evaluated in `double` precision at `fs = 48000.0 Hz`:

Let:
- $\omega_0 = \frac{2\pi f_0}{f_s}$, $c = \cos(\omega_0)$, $s = \sin(\omega_0)$
- $A = 10^{G_{\text{dB}} / 40}$
- $\alpha_Q = \frac{s}{2 Q}$ (used by `Peaking`, `HighPass`, `LowPass`)
- $\alpha_S = \frac{s}{2} \sqrt{\left(A + \frac{1}{A}\right)\left(\frac{1}{S} - 1\right) + 2}$ (used by `LowShelf`, `HighShelf`, where $S = \text{slope} \in [0.1, 2.0]$, default `1.0F`)

**Coupled Shelf Validity Condition & Policy (`R4-Shelf`):**
The Cookbook shelf radicand is:
$$R(A, S) = \left(A + \frac{1}{A}\right)\left(\frac{1}{S} - 1\right) + 2$$
Since $A = 10^{G_{\text{dB}} / 40} > 0$, $A + 1/A \ge 2$:
- For $S \le 1.0$: $1/S - 1 \ge 0 \implies R(A, S) \ge 2 > 0$ unconditionally for all `gain_db`.
- For $S > 1.0$: $R(A, S) \ge 0$ holds **if and only if**:
  $$S \le S_{\max}(A) = \frac{A + 1/A}{A + 1/A - 2}$$
  At $G_{\text{dB}} = \pm 24.0\text{ dB}$ ($A = 10^{\pm 0.6} \approx 3.9810717055$, $A + 1/A \approx 4.2322603487$), $S_{\max}(\pm 24\text{ dB}) \approx 1.8959528404$; at $S = 2.0$, $R = -0.1161301743 < 0$, which would produce `NaN`.
- **Chosen policy:** Retain `gain_db ∈ [-24.0F, +24.0F]` and `slope ∈ [0.1F, 2.0F]` (so moderate boosts/cuts such as `±12 dB` can use `slope = 2.0F`), and enforce the **coupled radicand check** $R(A, S) \ge 0.0$ in `double` precision off-RT for `LowShelf` and `HighShelf` **before** coefficient generation or render-state allocation (rejecting any negative radicand with `InvalidConfig` even when `enabled == false` or `muted == true`). All generated `BiquadCoefficients` (`b0, b1, b2, a1, a2`) **must** also be verified finite (`std::isfinite`) with $a_0 \ne 0$ off-RT.

**Why `slope` is dedicated (`R4`):** For shelf filters, `Q` in peaking/resonant filters represents center-frequency bandwidth, whereas the Cookbook shelf equation is parameterized by shelf slope $S$ ($S = 1.0$ yields the maximally flat Butterworth-like transition without overshoot; $S > 1.0$ adds resonant under/overshoot). Reusing `q` for `S` causes semantic confusion (e.g., `Q = 0.7071` would give $S = 0.7071$ instead of $S = 1.0$). Therefore, `EqBandConfig` exposes a dedicated `float slope{1.0F}` for `LowShelf`/`HighShelf` and `float q{0.70710677F}` for `Peaking`/`HighPass`/`LowPass`. Both fields are validated unconditionally off-RT (even when unused by the selected `EqBandType` or when `enabled == false`).

1. **Low-Pass (`EqBandType::LowPass`, 2nd-order, -12 dB/oct):**
   $$b_0 = \frac{1 - c}{2},\; b_1 = 1 - c,\; b_2 = \frac{1 - c}{2},\; a_0 = 1 + \alpha_Q,\; a_1 = -2c,\; a_2 = 1 - \alpha_Q$$
2. **High-Pass (`EqBandType::HighPass`, 2nd-order, -12 dB/oct):**
   $$b_0 = \frac{1 + c}{2},\; b_1 = -(1 + c),\; b_2 = \frac{1 + c}{2},\; a_0 = 1 + \alpha_Q,\; a_1 = -2c,\; a_2 = 1 - \alpha_Q$$
3. **Peaking / Bell (`EqBandType::Peaking`):**
   $$b_0 = 1 + \alpha_Q A,\; b_1 = -2c,\; b_2 = 1 - \alpha_Q A,\; a_0 = 1 + \frac{\alpha_Q}{A},\; a_1 = -2c,\; a_2 = 1 - \frac{\alpha_Q}{A}$$
4. **Low-Shelf (`EqBandType::LowShelf`):**
   Let $\beta = 2\sqrt{A}\,\alpha_S$:
   $$b_0 = A((A+1) - (A-1)c + \beta),\; b_1 = 2A((A-1) - (A+1)c),\; b_2 = A((A+1) - (A-1)c - \beta)$$
   $$a_0 = (A+1) + (A-1)c + \beta,\; a_1 = -2((A-1) + (A+1)c),\; a_2 = (A+1) + (A-1)c - \beta$$
5. **High-Shelf (`EqBandType::HighShelf`):**
   $$b_0 = A((A+1) + (A-1)c + \beta),\; b_1 = -2A((A-1) + (A+1)c),\; b_2 = A((A+1) + (A-1)c - \beta)$$
   $$a_0 = (A+1) - (A-1)c + \beta,\; a_1 = 2((A-1) - (A+1)c),\; a_2 = (A+1) - (A-1)c - \beta$$

Normalized off-RT by $1 / a_0$: $\tilde{b}_k = b_k / a_0$, $\tilde{a}_1 = a_1 / a_0$, $\tilde{a}_2 = a_2 / a_0$.

### 3.2 Biquad Processing Form: `double`-Precision Direct Form II Transposed (`DF2T`)
$$\begin{aligned}
y[n] &= \tilde{b}_0 x[n] + s_1 \\
s_1  &= \tilde{b}_1 x[n] - \tilde{a}_1 y[n] + s_2 \\
s_2  &= \tilde{b}_2 x[n] - \tilde{a}_2 y[n]
\end{aligned}$$
- **Why `DF2T` in `double`:** 2 state variables (`16 B`) per channel per band (`32 B` stereo per band, `128 B` for 4 bands), 53-bit `double` significand eliminates `float32` low-frequency roundoff noise at `20 Hz / 48 kHz`, and static offline coefficients require zero delay-history swaps.
- **Band topology & bypass:** Fixed `kMaxEqBands = 4U` per bus and on master; disabled bands (`enabled == false`) are skipped (`0`-ULP bypass). Independent L/R `BiquadChannelState`. Denormals flushed (`|s| < 1e-30` → `0.0`).

---

## 4. Dynamics Compressor Algorithm and Architecture (Proposed)

### 4.1 Stereo-Linked Feed-Forward Topology & Detection
$$x_{\text{det}}[n] = \max(|x_L[n]|,\; |x_R[n]|), \qquad x_{\text{clamped}}[n] = \text{clamp}(x_{\text{det}}[n],\; 10^{-12},\; 10^{6})$$
$$L_{\text{in}}[n] = 20 \log_{10}(x_{\text{clamped}}[n]) \in [-240.0,\; +120.0]\text{ dBFS}$$
*(Accepted design decision: Peak-only stereo-linked detection using `max(|L|, |R|)` is used for `DSP-005`. RMS detection, RMS modes, and RMS-specific state are explicitly excluded from `DSP-005`.)*

### 4.2 Static Transfer Curve with Soft Knee & Ballistics
With `threshold_db` ($T$), `ratio` ($R \ge 1.0$), `knee_width_db` ($W \ge 0.0$), overshoot $d = L_{\text{in}} - T$, and $S_R = 1.0 - 1.0 / R$:
- **Hard knee ($W == 0$):** $L_{\text{out}} = (d \le 0) ? L_{\text{in}} : (T + d / R)$
- **Soft knee ($W > 0$):**
  $$L_{\text{out}} = \begin{cases}
  L_{\text{in}}, & 2d \le -W \\
  L_{\text{in}} - S_R \frac{(d + W/2)^2}{2W}, & -W < 2d < W \\
  T + \frac{d}{R}, & 2d \ge W
  \end{cases}$$
- **Target GR:** $G_{\text{target}}[n] = L_{\text{out}}[n] - L_{\text{in}}[n] \le 0.0\text{ dB}$.
- **Attack/Release Ballistics ($f_s = 48,000\text{ Hz}$):**
  $$\alpha_{\text{atk}} = \exp\left(\frac{-1.0}{f_s \cdot t_{\text{atk\_ms}} \cdot 10^{-3}}\right), \qquad \alpha_{\text{rel}} = \exp\left(\frac{-1.0}{f_s \cdot t_{\text{rel\_ms}} \cdot 10^{-3}}\right)$$
  $$G_{\text{env}}[n] = \alpha \cdot G_{\text{env}}[n-1] + (1.0 - \alpha) \cdot G_{\text{target}}[n] \quad (\alpha = \alpha_{\text{atk}} \text{ if } G_{\text{target}} < G_{\text{env}}[n-1] \text{ else } \alpha_{\text{rel}})$$
- **Makeup Gain Placement:** Applied **post-gain-reduction** ($g_{\text{total}}[n] = 10^{G_{\text{env}}[n]/20} \cdot g_{\text{makeup}}$), preserving threshold/ratio behavior.

### 4.3 Bounded Fast Real-Time `log2`/`exp2` Approximation (`R2`, Revised R2)
*(Proposed implementation contract — subject to independent verification via `CMP-13` unit tests and standalone Release benchmarks.)*

To avoid per-sample `std::log10` and `std::pow(10.0, ...)` FPU overhead across up to `9` stereo compressors, `fast_log2` and `fast_exp2` use **degree-6 Chebyshev minimax polynomials** in `double` precision. *(Numerical evaluation showed a degree-5 `log2` polynomial reaches `9.943e-5 dB`, leaving almost zero margin below `1e-4 dB`; upgrading to degree-6 achieves `1.471e-5 dB` for `fast_log2` and `2.198e-8 dB` for `fast_exp2`.)*

1. **Assumptions & Input Boundaries:**
   - Inputs to `fast_log2(x)` are pre-clamped finite normal positive `double` values in $[10^{-12},\; 10^{6}]$ (`[-240.0, +120.0] dBFS`). Non-finite inputs are rejected upstream by Tier 3 preflight (§8).
   - Inputs to `fast_exp2(y)` are clamped finite `double` values in $[-40.0,\; 0.0]$ (covering `[-240.0, 0.0] dB` gain reduction via $y = G_{\text{env}} \cdot \frac{\log_2(10)}{20}$).
2. **IEEE-754 `double` Decomposition & Reconstruction:**
   - **`fast_log2(double x)`:**
     1. Clamp `x = std::clamp(x, 1e-12, 1e6)`.
     2. Bit-cast `u = std::bit_cast<std::uint64_t>(x)`. Since `x` is finite normal positive, extract unbiased exponent $e = \text{int}((u \gg 52) \ \& \ 0x7\text{FFU}) - 1023$.
     3. Reconstruct normalized mantissa $m \in [1.0, 2.0)$ via `m = std::bit_cast<double>((u & 0x000FFFFFFFFFFFFFULL) | 0x3FF0000000000000ULL)`.
     4. Evaluate $P_{\log_2}(m)$ via **Horner's method** (`c6 * m + c5`, etc.) and return `static_cast<double>(e) + P_log2(m)`.
     5. Detector level: $L_{\text{in}} = 20.0 \cdot \log_{10}(2) \cdot \text{fast\_log2}(x_{\text{clamped}})$ (`20.0 * 0.30102999566398119521 * fast_log2(x)`).
   - **`fast_exp2(double y)`:**
     1. Clamp `y = std::clamp(y, -40.0, 0.0)`.
     2. Decompose `k = static_cast<std::int64_t>(std::floor(y))` (so $k \in [-40, 0]$) and fractional part $f = y - \text{static\_cast<double>}(k) \in [0.0, 1.0)$.
     3. Evaluate $P_{\exp_2}(f)$ via **Horner's method** on $[0.0, 1.0)$.
     4. Construct $2^k$ directly in IEEE-754 `double`: `scale = std::bit_cast<double>(static_cast<std::uint64_t>(k + 1023) << 52)` (exact normal power of 2 for all $k \in [-40, 0]$).
     5. Return `scale * P_exp2(f)`.
     6. Linear GR gain: $10^{G_{\text{env}}/20} = \text{fast\_exp2}(G_{\text{env}} \cdot (\log_2(10) / 20.0))$ (`0.16609640474436811739`).
3. **Complete Degree-6 Polynomial Coefficients (`double`, Horner evaluation order):**
   - **`fast_log2` ($P_{\log_2}(m) = \sum_{j=0}^{6} c_j m^j$, $m \in [1, 2)$):**
     - `c0 = -3.02915153887888877e+00`
     - `c1 =  6.06687145146394347e+00`
     - `c2 = -5.26168250767231260e+00`
     - `c3 =  3.21280028704711507e+00`
     - `c4 = -1.22929100629904831e+00`
     - `c5 =  2.65024292521427396e-01`
     - `c6 = -2.45685347435136391e-02`
     - Horner form: `((((((c6 * m + c5) * m + c4) * m + c3) * m + c2) * m + c1) * m + c0)`
   - **`fast_exp2` ($P_{\exp_2}(f) = \sum_{j=0}^{6} d_j f^j$, $f \in [0, 1)$):**
     - `d0 =  1.00000000253074517e+00`
     - `d1 =  6.93146932758870626e-01`
     - `d2 =  2.40230454412262512e-01`
     - `d3 =  5.54806301968877244e-02`
     - `d4 =  9.68418630999384571e-03`
     - `d5 =  1.23913318375007387e-03`
     - `d6 =  2.18657847762545145e-04`
     - Horner form: `((((((d6 * f + d5) * f + d4) * f + d3) * f + d2) * f + d1) * f + d0)`
4. **Numerical Error Metrics & Acceptance Thresholds:**
   - **Reference functions:** `std::log10(x)` and `std::pow(10.0, g_db / 20.0)` in `double`.
   - **Metric:** Absolute error in dB:
     - `err_log_db = |20.0 * log10(2) * fast_log2(x) - 20.0 * std::log10(x)|` (sampled max `1.471e-5 dB` over `20,001` points, acceptance threshold **`< 1.0e-4 dB`**).
     - `err_exp_db = |20.0 * std::log10(fast_exp2(g_db * log2(10)/20) / std::pow(10.0, g_db / 20.0))|` (sampled max `2.198e-8 dB`, relative linear error `2.531e-9` over `20,001` points, acceptance threshold **`< 1.0e-4 dB`**).
   - *(Note: Reported error values are **sampled verification results** on the discrete test grid, not a mathematical proof of the continuous-domain supremum; `CMP-13` independently verifies the `10,001`-point grid in C++.)*
- **Performance caveat:** No claim of real-time deadline compliance is made until measured in the standalone Release benchmark (§11).

---

## 5. Master DSP Integration, Configuration Semantics & Signal Chain (`R1`, `R5`)

### 5.1 Signal Chain
```text
Legacy Fast Path (use_legacy_fast_path == true):
  Voices ──► Master out_left / out_right  [0-ULP vs DSP-003/DSP-004]

Routed Path (use_legacy_fast_path == false):
  Per-Voice Slot ──► [Group Buffer] ──► Group Static SVF ──► Bus Buffer
                                                                 │
    Per Non-Muted Bus (ascending bus_index):                     ▼
      Bus Static SVF ──► Bus 4-Band EQ ──► Bus Comp ──► Bus Gain ──► Bus Pan
                                                                 │
    Master Sum (out_left, out_right) ◄───────────────────────────┘
        │
        ▼
    Master 4-Band EQ ──► Master Compressor ──► Master out_left / out_right
```

### 5.2 Exact Master Processing Location & State Ownership (`R1`)
- **Processing location:** Inside `mix_and_process_buses(plan, state, out_left, out_right)` immediately **after** all non-muted buses are summed into `out_left` / `out_right`.
- **State ownership & lifetime (`R3-Mem`):** `BusMixerState` owns four off-RT heap-allocated `std::vector` containers (matching `group_states` and `bus_states` in `DSP-004`):
  - `std::vector<StereoEqState> bus_eq_states;` (`size = any_bus_eq_enabled ? bus_count : 0`)
  - `std::vector<CompressorState> bus_comp_states;` (`size = any_bus_comp_enabled ? bus_count : 0`)
  - `std::vector<StereoEqState> master_eq_state;` (`size = master_eq.enabled ? 1 : 0`)
  - `std::vector<CompressorState> master_comp_state;` (`size = master_compressor.enabled ? 1 : 0`)
  Allocated once off-RT inside `allocate_bus_mixer_state()` with overflow-checked multiplication/addition against `kMaxMixerScratchBytes = 16 MiB` (`MemoryBudgetExceeded` / `bad_alloc` mapped to `RenderErrorCode::MemoryBudgetExceeded` off-RT), immutable in size during render, and freed when `BusMixerState` is destroyed.
- **Tail detection integration:** `has_pending_mixer_tail(plan, state)` returns `true` if any enabled non-muted bus SVF, enabled group SVF targeting a non-muted bus, enabled non-muted bus EQ band, **or enabled master EQ band** has non-zero state (`s1 != 0 || s2 != 0`). Compressor `env_db` never extends tail on zero input.

### 5.3 API Ownership, Data Flow & Configuration Semantics (`R1`, `R5`, `R6-01`, `R6-02`)
- **Unambiguous API Ownership (`R6-01`):**
  - **Per-bus DSP settings** belong to `BusDefinition` (`include/kestrel/instrument_manifest.hpp`): `eq` (`ParametricEqConfig`, added in `DSP-005a`) and `compressor` (`CompressorConfig`, added in `DSP-005b`). Both default-initialize to disabled; manifest JSON parsing (`parse_instrument_manifest_json()`) is unchanged (API-only configuration).
  - **Master DSP settings** belong to `BusMixerConfig` (`include/kestrel/bus_mixer.hpp`): `master_eq` (`ParametricEqConfig`, added in `DSP-005a`) and `master_compressor` (`CompressorConfig`, added in `DSP-005b`).
  - **`OfflineRenderConfig`** (`include/kestrel/offline_renderer.hpp`) exposes all bus and master DSP settings exclusively through its existing `bus_config` member (`config.bus_config.master_eq`, `config.bus_config.master_compressor`, and `config.bus_config.buses[i].eq` / `.compressor`). No duplicate top-level master DSP fields are added to `OfflineRenderConfig`.
- **Data Flow (`build_bus_routing_plan` → `BusRoutingPlan` → `mix_and_process_buses`):**
  - `build_bus_routing_plan(manifest, config)` reads `config.master_eq` / `config.master_compressor` from `BusMixerConfig` and per-bus `eq` / `compressor` from `config.buses` or `manifest.buses` (preserving DSP-004 precedence: `config.buses` > `manifest.buses` > synthesized `"bus_1"`), validates all parameters off-RT, precomputes `ResolvedParametricEq` / `ResolvedCompressorConfig`, and stores per-bus resolved configs in `BusRoutingPlan::buses[b]` and master resolved configs in `BusRoutingPlan::master_eq` / `BusRoutingPlan::master_compressor` (plus `any_bus_eq_enabled` / `any_bus_comp_enabled` flags).
- **Rule when `BusMixerConfig::enabled == false` (`R6-02`):**
  - *DSP-004 baseline note:* Currently `build_bus_routing_plan()` returns `use_legacy_fast_path = true` immediately when `!config.enabled`. Under `DSP-005`, enabled per-bus or master DSP must **never** be silently ignored.
  - **Validation order when `config.enabled == false`:**
    1. Check master DSP: if `config.master_eq.enabled || config.master_compressor.enabled`, reject off-RT with `BusMixerErrorCode::InvalidConfig`.
    2. Check per-bus DSP across **both** `manifest.buses` and `config.buses`: if any bus in `manifest.buses` or `config.buses` has `eq.enabled || compressor.enabled`, reject off-RT with `BusMixerErrorCode::InvalidConfig`.
    3. Only when **no** master DSP and **no** per-bus EQ/Compressor is enabled does `build_bus_routing_plan()` return `use_legacy_fast_path = true` with `BusMixerErrorCode::None`, preserving exact `DSP-004` legacy fast-path behavior and its `0`-ULP guarantee.
- **Rule when `BusMixerConfig::enabled == true`:**
  - Existing API precedence (`config.buses` > `manifest.buses` > synthesized `"bus_1"`) is preserved unchanged.
  - **Master-only DSP:** Leaving `buses` and `group_filters` empty with `master_eq.enabled || master_compressor.enabled` synthesizes neutral `"bus_1"` and sets `use_legacy_fast_path = false`, routing audio through `"bus_1"` → `Master EQ` → `Master Compressor`.
  - **Legacy fast-path eligibility:** `use_legacy_fast_path == true` iff (`config.enabled == false` AND no per-bus or master DSP is enabled) OR (`config.enabled == true` AND all 8 DSP-004 neutral conditions hold AND `!any_bus_eq_enabled && !any_bus_comp_enabled && !master_eq.enabled && !master_compressor.enabled`).

---

## 6. API & Configuration Proposal

### Acyclic Header DAG (`R6-01`)
```text
filter_svf.hpp ──────┐
dsp_eq.hpp ──────────┼──► instrument_manifest.hpp ──► bus_mixer.hpp ──► offline_renderer.hpp
dsp_compressor.hpp ──┘
```
*(In `DSP-005a`, only `dsp_eq.hpp` is added; `dsp_compressor.hpp` is added in `DSP-005b`. Neither `dsp_eq.hpp` nor `dsp_compressor.hpp` includes `instrument_manifest.hpp` or `bus_mixer.hpp`.)*

### Proposed Types (`include/kestrel/dsp_eq.hpp`)
```cpp
inline constexpr std::size_t kMaxEqBands = 4U;
inline constexpr float kMinEqFreqHz = 20.0F;
inline constexpr float kMaxEqFreqHz = 21600.0F;
inline constexpr float kMinEqGainDb = -24.0F;
inline constexpr float kMaxEqGainDb = 24.0F;
inline constexpr float kMinEqQ = 0.1F;
inline constexpr float kMaxEqQ = 18.0F;
inline constexpr float kMinEqSlope = 0.1F;
inline constexpr float kMaxEqSlope = 2.0F;

enum class EqBandType : std::uint8_t { LowShelf = 0, Peaking, HighShelf, HighPass, LowPass };

struct EqBandConfig final {
    bool enabled{false};
    EqBandType type{EqBandType::Peaking};
    float frequency_hz{1000.0F};
    float gain_db{0.0F};
    float q{0.70710677F};
    float slope{1.0F};
};

struct ParametricEqConfig final {
    bool enabled{false};
    std::array<EqBandConfig, kMaxEqBands> bands{};
};
```
*(Plus `BiquadCoefficients`, `ResolvedEqBand`, `ResolvedParametricEq`, `BiquadChannelState`, `StereoEqBandState`, `StereoEqState`.)*

### Proposed Types (`include/kestrel/dsp_compressor.hpp`)
```cpp
struct CompressorConfig final {
    bool enabled{false};
    float threshold_db{-12.0F};   // [-60.0F, 0.0F]
    float ratio{4.0F};            // [1.0F, 100.0F]
    float attack_ms{10.0F};       // [0.05F, 500.0F]
    float release_ms{100.0F};     // [5.0F, 5000.0F]
    float knee_width_db{6.0F};    // [0.0F, 24.0F]
    float makeup_gain_db{0.0F};   // [-24.0F, 24.0F]
};
```
### Proposed Bus, Mixer & Renderer Ownership Additions (`R6-01`)
```cpp
// In include/kestrel/instrument_manifest.hpp (BusDefinition):
struct BusDefinition final {
    std::string id;
    float gain_db{0.0F};
    float pan{0.0F};
    bool muted{false};
    StaticFilterConfig filter{};
    ParametricEqConfig eq{};          // added in DSP-005a (default disabled)
    CompressorConfig compressor{};    // added in DSP-005b (default disabled)
};

// In include/kestrel/bus_mixer.hpp (BusMixerConfig, ResolvedBusConfig, BusRoutingPlan):
struct BusMixerConfig final {
    bool enabled{false};
    std::vector<BusDefinition> buses;
    std::vector<GroupFilterSetting> group_filters;
    ParametricEqConfig master_eq{};          // added in DSP-005a (default disabled)
    CompressorConfig master_compressor{};    // added in DSP-005b (default disabled)
};
// ResolvedBusConfig gains `ResolvedParametricEq eq{}` (DSP-005a) and `ResolvedCompressorConfig compressor{}` (DSP-005b).
// BusRoutingPlan gains `any_bus_eq_enabled`, `master_eq` (DSP-005a), and `any_bus_comp_enabled`, `master_compressor` (DSP-005b).

// In include/kestrel/offline_renderer.hpp (OfflineRenderConfig):
// Exposes master_eq and master_compressor exclusively via existing `bus_config`:
//   config.bus_config.master_eq
//   config.bus_config.master_compressor
// No duplicate master DSP fields on OfflineRenderConfig.
```

---

## 7. Parameter Validation Rules

All validation executes **unconditionally off-RT** (even when `enabled == false`, `muted == true`, or a field is unused by `EqBandType`):

| Parameter | Valid Domain | Invalid Action |
|---|---|---|
| `EqBandType` | `{LowShelf, Peaking, HighShelf, HighPass, LowPass}` | `InvalidConfig` |
| `frequency_hz` | Finite, `[20.0F, 21600.0F]` | `InvalidConfig` |
| `gain_db` (EQ) | Finite, `[-24.0F, +24.0F]` | `InvalidConfig` |
| `q` (EQ) | Finite, `[0.1F, 18.0F]` | `InvalidConfig` |
| `slope` (EQ) | Finite, `[0.1F, 2.0F]`; plus coupled shelf radicand $(A + 1/A)(1/S - 1) + 2 \ge 0$ for `LowShelf`/`HighShelf` | `InvalidConfig` |
| `BiquadCoefficients` | All normalized `b0, b1, b2, a1, a2` finite (`std::isfinite`) off-RT | `InvalidConfig` |
| `threshold_db` | Finite, `[-60.0F, 0.0F]` | `InvalidConfig` |
| `ratio` | Finite, `[1.0F, 100.0F]` | `InvalidConfig` |
| `attack_ms` | Finite, `[0.05F, 500.0F]` | `InvalidConfig` |
| `release_ms` | Finite, `[5.0F, 5000.0F]` | `InvalidConfig` |
| `knee_width_db` | Finite, `[0.0F, 24.0F]` | `InvalidConfig` |
| `makeup_gain_db` | Finite, `[-24.0F, +24.0F]` | `InvalidConfig` |

---

## 8. Real-Time Processing, Memory Ownership & Atomic Error Handling (`R3`)

### Three-Tier Atomic Validation Contract (`R3`)
1. **Tier 1 — Off-RT Configuration Validation:** `build_bus_routing_plan()` validates all configs and precomputes all biquad/compressor coefficients.
2. **Tier 2 — RT State & Plan Preflight (before any mutation):** `mix_and_process_buses()` and `has_pending_mixer_tail()` validate plan dimensions/flags, resolved coefficient finiteness, state array sizes, and finiteness of all active non-muted bus EQ/Comp states + enabled master EQ/Comp states (`validate_enabled_mixer_filter_states()` / `validate_enabled_mixer_dsp_states()`).
3. **Tier 3 — Bounded RT Input-Buffer Preflight (before clearing `out_left`/`out_right` or mutating any state):** `mix_and_process_buses()` scans `[0, frame_count)` of all active group buffers (if `any_group_filter_enabled`) and all non-muted bus buffers (`0 .. bus_count - 1`) for `std::isfinite()`. Complexity is strictly bounded `O((group_count + bus_count) * frame_count)` where `frame_count <= 4096`. If any sample is non-finite, `mix_and_process_buses()` immediately returns `BusMixerErrorCode::NonFiniteOutput` with **zero mutation** of `out_left`, `out_right`, `group_states`, `bus_states`, `bus_eq_states`, `bus_comp_states`, `master_eq_state`, or `master_comp_state`.
   - *(Any non-finite intermediate overflow generated during processing itself aborts the render immediately via `NonFiniteOutput` in `offline_renderer.cpp`.)*

### State Storage & Memory Accounting (`R3-Mem`)
- **Disabled DSP (`0 B` dynamic heap payload, non-zero inline container headers):**
  - When EQ and compressor are disabled, all four `std::vector` members (`bus_eq_states`, `bus_comp_states`, `master_eq_state`, `master_comp_state`) remain empty with **`0 B` dynamically allocated heap payload** (`capacity == 0`).
  - `BusMixerState` itself carries the fixed inline `std::vector` object headers (`4 × 24 B = 96 B` on 64-bit libstdc++/libc++; `4 × 32 B = 128 B` on 64-bit MSVC).
- **Per-element size & alignment (64-bit):**
  - `BiquadChannelState`: `2 × double = 16 B` (align `8 B`, zero padding).
  - `StereoEqBandState`: `2 × 16 B = 32 B` (align `8 B`, zero padding).
  - `StereoEqState`: `4 × 32 B = 128 B` (align `8 B`, zero padding).
  - `CompressorState`: `1 × double = 8 B` (align `8 B`, zero padding).
- **Worst-case dynamically allocated logical payload (all `8` buses + master enabled):**
  - `bus_eq_states`: `8 × 128 B = 1,024 B`
  - `master_eq_state`: `1 × 128 B = 128 B`
  - `bus_comp_states`: `8 × 8 B = 64 B`
  - `master_comp_state`: `1 × 8 B = 8 B`
  - **Total dynamic logical payload:** **`1,224 B` (`~1.20 KiB`)**, accounted inside `allocate_bus_mixer_state()` against `kMaxMixerScratchBytes = 16 MiB` (plus `96 B`–`128 B` inline `std::vector` headers in `BusMixerState` and OS heap allocator metadata).

---

## 9. Numerical Stability & Smoothing Strategy

- `double` `DF2T` EQ states (`s1, s2`) and `double` compressor `env_db` prevent limit cycles and low-frequency coefficient quantization.
- Denormal flush (`|x| < 1e-30` → `0.0`) on all EQ and compressor states.
- Offline renders use immutable off-RT coefficient snapshots; live-host parameter smoothing is deferred to a future live-host milestone.

---

## 10. Detailed Test Matrix (`R6`)

- **Bypass `0`-ULP Guarantees:** Disabled EQ bands, disabled `ParametricEqConfig`, disabled `CompressorConfig`, and `use_legacy_fast_path == true` must match un-effected reference output at **0 ULP**.
- **Active DSP Tolerances (single-build analytic verification; not claimed bit-identical across different algorithms or compilers):**
  - `EQ-01`–`EQ-06`: Analytic magnitude response within `±0.2 dB` (`±0.3 dB` 4-band cascade).
  - `EQ-07`–`EQ-12`: Stereo isolation, `0`-ULP bypass, validation (incl. `slope` `[0.1, 2.0]`, coupled shelf radicand boundaries: `±24.0 dB` with accepted `slope = 1.8959F` passing and `±24.0 dB` with `slope = 1.8960F` / `2.0F` rejected as `InvalidConfig`, `±12.0 dB` with maximum `slope = 2.0F` accepted, and finite `BiquadCoefficients` assertion), denormal flush, reset, extreme corner (`20 Hz, Q=18, +24 dB`) stability.
  - `CMP-01`–`CMP-13`: Static transfer curve (`±0.1 dB`), threshold/ratio/soft-knee continuity, step attack/release (`±1` sample), stereo-link (`1e-6`), makeup gain (`1e-5`), silence (`0.0F` safe), `0`-ULP bypass, validation, denormal flush, reset, and **`CMP-13` reproducible polynomial verification**:
    - **`fast_log2` sweep:** `10,001` deterministic log-spaced points `x_i = std::pow(10.0, -12.0 + 18.0 * i / 10000.0)` for `i = 0 .. 10000` (exact endpoints `1e-12`, `1.0`, `1e6`, plus `nextafter` around `1.0` and `2.0`), computing `max_i |20.0 * log10(2) * fast_log2(x_i) - 20.0 * std::log10(x_i)| < 1.0e-4 dB`.
    - **`fast_exp2` sweep:** `10,001` deterministic uniform points `g_i = -240.0 + 240.0 * i / 10000.0` for `i = 0 .. 10000` (exact endpoints `-240.0`, `-12.0`, `0.0`, plus integer boundaries `-6.0205999...` / `y = -1.0`), computing `max_i |20.0 * std::log10(fast_exp2(g_i * log2(10)/20) / std::pow(10.0, g_i / 20.0))| < 1.0e-4 dB`.
- **Integration & Atomic Rejection (`INT-EQ-*` in `DSP-005a`, full `INT-01`–`INT-10` in `DSP-005b`):**
  - `INT-01`–`INT-03`: Bus isolation, Master EQ/Comp, full `SVF → EQ → Comp → Gain → Pan → Master EQ → Master Comp` chain (`DSP-005a` verifies `SVF → EQ → Gain → Pan → Master EQ` without compressor).
  - `INT-04`: Block-partition invariance (`64, 128, 512` frames match `0` ULP within same build).
  - `INT-05`: `ScopedNoAllocations` (`0` RT allocations).
  - `INT-06`: **Atomic rejection tests** (`snapshot_bytes`/`bytes_equal`) proving `group_left/right`, `bus_left/right`, `out_left/right`, and all active SVF/EQ/Comp states remain bit-for-bit unchanged on non-finite input or state rejection (`DSP-005a` covers SVF + EQ states; `DSP-005b` covers SVF + EQ + Compressor states).
  - `INT-07`: High-Q EQ tail continuation (`DSP-005a`) and combined EQ + Compressor release tail (`DSP-005b`) + `max_tail_frames`; muted bus exclusion.
  - `INT-08`: Golden reference preservation (`24` WAVs, `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`) and `DSP-004` regression preservation.
  - `INT-09`: **Master-only DSP integration** (`BusMixerConfig::enabled = true`, default `"bus_1"`, `master_eq` in `DSP-005a` / `master_eq` + `master_compressor` in `DSP-005b`).
  - `INT-10` (**`R6-02` Disabled-`BusMixerConfig` Rejection & Legacy Preservation**):
    - `BusMixerConfig::enabled == false` with active per-bus EQ in `manifest.buses` or `config.buses` → `BusMixerErrorCode::InvalidConfig` (`DSP-005a` & `DSP-005b`).
    - `BusMixerConfig::enabled == false` with active per-bus Compressor in `manifest.buses` or `config.buses` → `BusMixerErrorCode::InvalidConfig` (`DSP-005b`).
    - `BusMixerConfig::enabled == false` with active `master_eq` (`DSP-005a` & `DSP-005b`) or `master_compressor` (`DSP-005b`) → `BusMixerErrorCode::InvalidConfig`.
    - `BusMixerConfig::enabled == false` with all per-bus and master DSP disabled → `use_legacy_fast_path == true` and `0`-ULP match against `DSP-004` legacy output.
- **Extended Listening (`LC-1`–`LC-5`, off-CTest, `48 kHz` stereo float32, `≥ 4.0 s`, `-18.0 dBFS` RMS / `-1.0 dBFS` peak ceiling):** `LC-1` Bus EQ A/B & `LC-2` Master HPF+LowShelf A/B (`DSP-005a`); `LC-3` 6-second step-transient compressor (`-24 → -6 → -24 dBFS`), `LC-4` soft-vs-hard knee, and `LC-5` full Bus+Master EQ+Comp mix A/B (`DSP-005b`).

---

## 11. Standalone Benchmark Plan (Separate from CTest, `R6`)

- Reports compiler, Release flags, `48,000 Hz`, block sizes `{64, 128, 512}`, active voices `{1, 16, 64}`, bus counts `{1, 4, 8}`, EQ bands `{0, 4}`, compressor `{off, on}`, `ns/frame/voice`, and `RTF` (`1` warmup + `5` timed trials, median).
- **Mandatory Maximum Configuration:** `64` stereo voices, `8` buses × `4` active EQ bands + `8` bus compressors + `master` 4-band EQ + `master` compressor across block sizes `{64, 128, 512}`. No pass/fail timing gates in CTest.

---

## 12. Risks & Trade-Offs

1. **Per-sample compressor math:** Fast `log2`/`exp2` polynomial reduces cost vs. `std::log10`/`std::pow` while keeping `< 1e-4 dB` accuracy; worst-case 9-compressor CPU cost must be measured in the benchmark.
2. **Input pre-scan cost:** Tier 3 bounded finiteness scan touches `bus_left`/`bus_right` once before processing; negligible on L1/L2 scratch buffers (`8 × 512 × 4 B = 16 KiB`), guaranteeing 100% atomic rejection.

---

## 13. Explicit Design Decisions & Rationale

1. **Dedicated `slope` (`[0.1, 2.0]`, default `1.0`) for EQ shelves (`R4`):** Prevents `Q`/`slope` ambiguity.
2. **Fast IEEE-754 `log2`/`exp2` degree-6 Chebyshev polynomials in Compressor (`R2`):** `< 1e-4 dB` acceptance threshold (`1.471e-5 dB` / `2.198e-8 dB` sampled verification results), `0 B` LUT, **branch-free Horner polynomial evaluation kernel** (clamping/flooring outside the kernel may use conditional moves or branches depending on compiler/ISA; proposed contract pending `CMP-13` and benchmark verification).
3. **3-tier atomic validation with bounded input pre-scan (`R3`):** Guarantees zero partial mutation on invalid state or non-finite scratch input.
4. **Explicit `InvalidConfig` when `BusMixerConfig::enabled == false` and any per-bus or master DSP is enabled (`R1`, `R5`, `R6-02`):** Never silently ignores enabled per-bus EQ/Compressor (in `manifest.buses` or `config.buses`) or enabled master DSP, while preserving `BusMixerConfig::enabled == false` legacy fast-path `0`-ULP semantics when no DSP is enabled.
5. **Compressor detector: Peak-only (`max(|L|, |R|)`), stereo-linked (`R5` — accepted):** Provides clean transient control with minimal per-sample cost and zero RMS ring-buffer/window state. RMS detection, RMS modes, and RMS-specific state are excluded from `DSP-005`.
6. **Configuration interface: API-only & unambiguous ownership (`R5` — accepted, `R6-01`):** Per-bus EQ/Compressor belong to `BusDefinition`, master EQ/Compressor belong to `BusMixerConfig`, and `OfflineRenderConfig` exposes them solely through `config.bus_config` (no duplicate top-level master fields). Optional manifest JSON parsing in `instrument_manifest.cpp` is excluded from `DSP-005` and deferred to a separate future milestone.
7. **Two-stage implementation split (`DSP-005a` then `DSP-005b`) (`R5` — accepted):** Implementing `DSP-005a` (Parametric EQ) followed by `DSP-005b` (Dynamics Compressor + full chain integration) keeps each PR focused, independently testable, and easier to review and benchmark.

---

## 14. Unresolved Questions Requiring User Decision

**None.** All three previously open design questions (Compressor detector mode, API-only vs. manifest JSON configuration, and two-stage implementation split) have been resolved by formal user design decisions recorded in §13 (Decisions 5–7).

*Deferred future items (explicitly outside `DSP-005` scope):*
- Optional `"eq"` and `"compressor"` manifest JSON parsing (`instrument_manifest.cpp`) — deferred to a separate future milestone.
- Live-host parameter smoothing/crossfading — deferred to future live-host control milestones (`DSP-005` targets block-boundary / render-start immutable configuration).

---

## 15. Proposed Implementation Milestones & Acceptance Gates

### Stage 1: `DSP-005a` — Parametric EQ (Bus EQ + Master EQ Only)
- **Scope (`R6-01`, `R6-03`):**
  - `include/kestrel/dsp_eq.hpp` and `src/dsp_eq.cpp` (4-band stereo parametric EQ with `DF2T` biquad topology, Audio EQ Cookbook coefficients, coupled shelf validity, and off-RT coefficient generation).
  - API-only ownership: `BusDefinition::eq` (`ParametricEqConfig`) and `BusMixerConfig::master_eq` (`ParametricEqConfig`), exposed via `OfflineRenderConfig::bus_config` with no duplicate top-level `OfflineRenderConfig` fields and no manifest JSON parser changes.
  - Bus EQ integration (`SVF -> EQ -> Gain -> Pan`) and Master EQ integration (`Master Sum -> Master EQ`), including 3-tier atomic validation, bounded non-finite pre-scan, `BusMixerConfig::enabled == false` + enabled per-bus/master EQ `InvalidConfig` guard, and EQ tail detection.
  - **Explicit exclusion:** **No** Compressor implementation, Compressor headers/fields, or Compressor-dependent acceptance requirements in `DSP-005a`.
- **Dependencies & Sequencing:**
  - Builds directly on merged `DSP-004` (`main`). Must be completed, verified, and merged before `DSP-005b` begins.
- **Verification & Acceptance Gates (`R6-03`):**
  - `EQ-01`–`EQ-12` EQ-only unit and boundary tests (bypass bit-exactness, bell/shelf frequency responses, coupled shelf `gain_db`/`slope` validation, non-finite rejection, zero-allocation RT check).
  - EQ-only integration subset: Bus EQ integration, Master EQ integration (`INT-09` EQ), EQ state & tail continuation (`INT-07` EQ), EQ atomic rejection (`INT-06` EQ), zero-allocation RT check (`INT-05` EQ), and `BusMixerConfig::enabled == false` per-bus/master EQ rejection + no-DSP `0`-ULP legacy preservation (`INT-10` EQ).
  - Standalone header compilation checks (`dsp_eq.hpp`, `instrument_manifest.hpp`, `bus_mixer.hpp`, `offline_renderer.hpp`).
  - Clean MSVC, GCC, and Clang Release builds and full CTest pass.
  - Existing `DSP-004` and KSE-005 golden WAV SHA-256 hash preservation (`972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`).
  - EQ listening fixtures (`LC-1` Bus EQ, `LC-2` Master EQ).

### Stage 2: `DSP-005b` — Dynamics Compressor (Bus Compressor + Master Compressor & Full Chain)
- **Scope (`R6-01`, `R6-03`):**
  - `include/kestrel/dsp_compressor.hpp` and `src/dsp_compressor.cpp` (peak-only stereo-linked `max(|L|, |R|)` detector, decoupled attack/release envelope, soft-knee gain computer, degree-6 Chebyshev `fast_log2`/`fast_exp2` kernels, and off-RT parameter validation; no RMS mode or state).
  - API-only ownership: `BusDefinition::compressor` (`CompressorConfig`) and `BusMixerConfig::master_compressor` (`CompressorConfig`), exposed via `OfflineRenderConfig::bus_config`, completing the full `DSP-005` signal chain: `SVF -> EQ -> Compressor -> Gain -> Pan` per bus, and `Master EQ -> Master Compressor` on master.
  - Full compressor preflight validation, `BusMixerConfig::enabled == false` + enabled per-bus/master Compressor `InvalidConfig` guard, bounded non-finite pre-scan, and release-tail detection.
- **Dependencies & Sequencing:**
  - **Depends on merged and formally accepted `DSP-005a` (`Parametric EQ`)** and `DSP-004` bus/master infrastructure.
- **Verification & Acceptance Gates (`R6-03`):**
  - `CMP-01`–`CMP-13` Compressor-only unit and accuracy tests (bypass bit-exactness, threshold/ratio/knee static curves, attack/release ballistics, stereo-linked peak detection, `fast_log2`/`fast_exp2` `< 1e-4 dB` accuracy, zero-allocation RT check).
  - Full combined `INT-01`–`INT-10` EQ + Compressor Bus/Master integration, ordering, tail, atomic no-mutation, zero-allocation, and disabled-`BusMixerConfig` rejection tests.
  - Standalone header compilation checks (`dsp_compressor.hpp`, `instrument_manifest.hpp`, `bus_mixer.hpp`, `offline_renderer.hpp`).
  - Clean MSVC, GCC, and Clang Release builds and full CTest pass.
  - Existing `DSP-004` and KSE-005 golden WAV SHA-256 hash preservation (`972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`).
  - Standalone Release performance benchmark (including max-configuration EQ + Compressor sweep).
  - Full listening fixtures (`LC-1`–`LC-5`, completing `LC-3` Bus Compressor, `LC-4` Master Compressor, and `LC-5` Combined EQ + Compressor).

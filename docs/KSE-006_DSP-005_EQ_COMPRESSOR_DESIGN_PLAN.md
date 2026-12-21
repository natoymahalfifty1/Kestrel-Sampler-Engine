# KSE-006 DSP-005 — Parametric EQ & Dynamics Compressor Design Plan

**Status:** `DESIGN ONLY — PROPOSED FOR INDEPENDENT REVIEW`  
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`  
**Branch:** `design/kse-006-dsp-005-eq-compressor`  
**Verified Base Commit (`origin/main`):** `4538088c4d90c3249afc03cab7ec4ac9581ab1bd` (merged PR #26, `DSP-004`, post-merge CI run #111 `50818691647` `completed/success`)  
**Scope:** Strictly **DESIGN ONLY**. No C++ source, header, test, CMake, CI, or runtime behavior has been modified.

---

## 1. Executive Summary

`DSP-005` adds **per-bus and master 4-band Parametric EQ** and **per-bus and master Stereo-Linked Feed-Forward Dynamics Compression** on top of the `DSP-004` Group → Bus → Master routing architecture.

Key design pillars:
1. **Strict preservation of `DSP-001`–`DSP-004` invariants:** `SampleCursor` stays `48 B`, `VoiceFilterState` stays `40 B`, `render_active_voices_block()` remains unchanged verbatim, `kMaxBuses = 8`, `kMaxMixerGroups = 256`, `kMaxMixerScratchBytes = 16 MiB`, `schema_version = 1`, and the `0`-ULP legacy fast path (`use_legacy_fast_path`) and all `24` KSE-005 golden WAVs (`golden_manifest.json` SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`) remain untouched.
2. **Portable C++20 DSP with `double` internal state:**
   - **Parametric EQ (`dsp_eq.hpp/.cpp`):** Up to `kMaxEqBands = 4` bands per bus and `4` bands on master (`LowShelf`, `Peaking`, `HighShelf`, `HighPass`, `LowPass`), Audio EQ Cookbook biquads, Direct Form II Transposed (`DF2T`) in `double` precision (`32 B` stereo state per band) with off-RT coefficient precomputation for immutable offline sessions.
   - **Dynamics Compressor (`dsp_compressor.hpp/.cpp`):** Stereo-linked feed-forward compressor (`max(|L|, |R|)` peak detector by default; optional RMS detector discussed), decoupled/branching attack & release exponential ballistics, quadratic soft-knee transfer curve in dB, makeup gain, and `double` detector state (`16 B` per compressor).
3. **Zero RT allocations & lazy off-RT state:** All EQ coefficient tables, EQ states, and compressor states are pre-allocated once off-RT inside `allocate_bus_mixer_state()` (or `Dsp005State`) only when enabled (`0 B` when disabled/bypassed).
4. **Tail-aware EOT & preflight safety:** EQ biquad states integrate cleanly into `has_pending_mixer_tail()` and `validate_enabled_mixer_filter_states()`-style preflight checks before any buffer mutation.

---

## 2. Current Source Architecture Audit

### Verified Current Behavior (from `main` @ `4538088c4d90c3249afc03cab7ec4ac9581ab1bd`)
- **Per-voice path (`src/sample_cursor.cpp`):**
  - `SampleCursor` (`48 B`) and `VoiceFilterState` (`40 B`) process per-voice interpolation (`Linear`, `CubicHermite4`, `WindowedSinc32`), per-voice `VoiceFilterConfig` SVF, velocity curve, ADSR envelope, and pan.
  - `render_active_voices_block()` renders directly to master `out_left`/`out_right` when `BusRoutingPlan::use_legacy_fast_path == true` (`0`-ULP fast path).
- **Group/Bus Mixer (`include/kestrel/bus_mixer.hpp`, `src/bus_mixer.cpp`):**
  - `build_bus_routing_plan(manifest, config)` resolves string IDs off-RT, validates `kMaxBuses = 8`, `kMaxMixerGroups = 256`, bus gain `[-96, +24] dB`, pan `[-1, +1]`, and `StaticFilterConfig`, and sets `use_legacy_fast_path`.
  - `allocate_bus_mixer_state()` performs overflow-checked byte accounting against `kMaxMixerScratchBytes = 16 MiB` and lazily allocates `voice_routing`, `group_left/right`, `bus_left/right`, `group_states`, and `bus_states`.
  - `mix_and_process_buses()` runs:
    1. `validate_bus_routing_plan_and_state()` + `validate_enabled_mixer_filter_states()` preflight.
    2. Group SVF (`StaticFilterConfig`) + sum into `bus_left`/`bus_right` (when `any_group_filter_enabled`).
    3. Non-muted buses: Bus SVF (`StaticFilterConfig`) → `linear_gain` → `pan_gain_l/r` → sum into `out_left`/`out_right`.
  - `has_pending_mixer_tail()` keeps offline renders alive while enabled non-muted group/bus SVFs have non-zero integrators, bounded by `max_tail_frames`.
- **Offline Renderer (`include/kestrel/offline_renderer.hpp`, `src/offline_renderer.cpp`):**
  - Fixed `48,000 Hz` stereo float32 output (`kOfflineOutputSampleRate = 48000U`), `block_size` up to `4096U`.
  - `OfflineRenderConfig` holds `bus_config` (`BusMixerConfig`). No master post-sum DSP stage currently exists.

### Architectural Gap Addressed by `DSP-005`
- No per-bus or master multi-band Parametric EQ exists.
- No per-bus or master Dynamics Compressor exists.
- `OfflineRenderConfig` / `BusMixerConfig` have no master-bus DSP configuration or state.

---

## 3. Parametric EQ Algorithm and Architecture (Proposed)

### 3.1 Supported Filter Types (5 Modes)
All five filter types use the **Audio EQ Cookbook** (Bristow-Johnson) bilinear-transform formulas evaluated in `double` precision at `fs = 48000.0 Hz`:

Let:
- $\omega_0 = \frac{2\pi f_0}{f_s}$, $c = \cos(\omega_0)$, $s = \sin(\omega_0)$
- $A = 10^{G_{\text{dB}} / 40}$ (for shelving & peaking)
- $\alpha_Q = \frac{s}{2 Q}$
- For shelves, $\alpha_S = \frac{s}{2} \sqrt{\left(A + \frac{1}{A}\right)\left(\frac{1}{S} - 1\right) + 2}$ where $S \in [0.1, 2.0]$ (default $S = 1.0$, or mapped cleanly from `q` when `S` is not separately exposed; see §14 Question 1).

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

All coefficients are normalized by $1 / a_0$ off-RT:
$$\tilde{b}_k = b_k / a_0 \;(k=0,1,2),\quad \tilde{a}_1 = a_1 / a_0,\quad \tilde{a}_2 = a_2 / a_0$$

### 3.2 Biquad Processing Form: `double`-Precision Direct Form II Transposed (`DF2T`)
Per sample $x[n]$ on a single channel with state $(s_1, s_2)$ in `double`:
$$\begin{aligned}
y[n] &= \tilde{b}_0 x[n] + s_1 \\
s_1  &= \tilde{b}_1 x[n] - \tilde{a}_1 y[n] + s_2 \\
s_2  &= \tilde{b}_2 x[n] - \tilde{a}_2 y[n]
\end{aligned}$$

**Why `DF2T` in `double` is selected:**
- Only **2 state variables** (`16 B`) per channel per band (`32 B` stereo per band, matching `StereoFilterState`), vs. `4` state variables (`64 B`) for Direct Form I (`DF1`).
- In `double` (53-bit significand), `DF2T` eliminates the low-frequency quantization/roundoff noise concerns of `float32` DF2T at `20 Hz / 48 kHz`.
- For immutable offline renders, coefficients are static per session, so `DF2T` avoids `DF1`'s extra delay history while maintaining identical steady-state transfer function. *(If future live-host real-time coefficient modulation is added, either `DF1` or coefficient-ramp smoothing at block/sample rate can be layered cleanly; see §9.)*

### 3.3 Band Topology, Stereo Independence, Bypass, Denormals & Non-Finites
- **Fixed maximum bands:** `kMaxEqBands = 4U` per bus and on master. Bands `[0 .. 3]` execute in ascending index order; any band with `enabled == false` is skipped (`0` CPU cost).
- **Stereo independence:** Each band maintains independent `ch[0]` (L) and `ch[1]` (R) `BiquadChannelState { double s1{0.0}; double s2{0.0}; }`. Zero cross-channel mixing.
- **Denormal flush:** After updating `s1` and `s2`, flush `if (std::fabs(s) < 1e-30) s = 0.0;` (matching `src/filter_svf.cpp`).
- **Non-finite guard:** Preflight checks finite `s1, s2` for all enabled bands on active/non-muted buses and master before processing; per-sample checks reject non-finite input or output with `NonFiniteOutput`.

---

## 4. Dynamics Compressor Algorithm and Architecture (Proposed)

### 4.1 Stereo-Linked Feed-Forward Topology
A feed-forward design computes gain reduction from the stereo input level $(x_L[n], x_R[n])$ and applies the **same** scalar linear gain $g[n]$ to both channels, preserving stereo image and pan balance.

### 4.2 Detection Law: Stereo-Linked Peak (Recommended Default) vs. RMS
- **Recommended default (`DetectorMode::Peak`):**
  $$x_{\text{det}}[n] = \max\left(|x_L[n]|,\; |x_R[n]|\right)$$
  Followed by dB conversion with a strict silence floor $\epsilon_{\text{lin}} = 10^{-12}$ (`-240 dBFS`, preventing $\log(0)$):
  $$L_{\text{in}}[n] = 20 \log_{10}\left(\max(x_{\text{det}}[n],\; 10^{-12})\right)$$
- **Why Peak over RMS as default:** Musical sampler transients (percussion, piano hammers, plucked strings) require fast peak catching to prevent digital overs and preserve consistent stereo-linked transient control. *(An optional `DetectorMode::Rms` using a single-pole mean-square filter $P[n] = \alpha_{\text{rms}} P[n-1] + (1 - \alpha_{\text{rms}}) \cdot \frac{1}{2}(x_L^2 + x_R^2)$ is trivial to support if desired; see §14 Question 2.)*

### 4.3 Static Transfer Curve with Soft Knee (dB Domain)
Given `threshold_db` ($T$), `ratio` ($R \ge 1.0$), and `knee_width_db` ($W \ge 0.0$):

Let $d = L_{\text{in}} - T$ (overshoot in dB) and slope factor $S_R = 1.0 - \frac{1.0}{R}$:
- **Hard knee ($W == 0$):**
  $$L_{\text{out}} = \begin{cases} L_{\text{in}}, & d \le 0 \\ T + \frac{d}{R}, & d > 0 \end{cases}$$
- **Soft knee ($W > 0$):**
  $$L_{\text{out}} = \begin{cases}
  L_{\text{in}}, & 2d \le -W \\
  L_{\text{in}} - S_R \frac{(d + W/2)^2}{2W}, & -W < 2d < W \\
  T + \frac{d}{R}, & 2d \ge W
  \end{cases}$$
- **Target Gain Reduction (in dB, always $\le 0$):**
  $$G_{\text{target}}[n] = L_{\text{out}}[n] - L_{\text{in}}[n] \le 0.0$$

*(Continuous $C^1$ first derivative at both $d = -W/2$ and $d = +W/2$.)*

### 4.4 Attack & Release Ballistics (Decoupled Gain-Computer Envelope in dB)
Time constants at $f_s = 48,000\text{ Hz}$:
$$\alpha_{\text{atk}} = \exp\left(\frac{-1.0}{f_s \cdot (t_{\text{atk\_ms}} \cdot 10^{-3})}\right), \qquad \alpha_{\text{rel}} = \exp\left(\frac{-1.0}{f_s \cdot (t_{\text{rel\_ms}} \cdot 10^{-3})}\right)$$
*(Precomputed once off-RT in `double`.)*

Smooth gain reduction $G_{\text{env}}[n] \le 0.0$ (initialized to `0.0` dB = unity gain):
$$\text{if } G_{\text{target}}[n] < G_{\text{env}}[n-1] \quad (\text{more reduction needed} \implies \text{Attack}):$$
$$G_{\text{env}}[n] = \alpha_{\text{atk}} G_{\text{env}}[n-1] + (1.0 - \alpha_{\text{atk}}) G_{\text{target}}[n]$$
$$\text{else} \quad (\text{less reduction needed} \implies \text{Release}):$$
$$G_{\text{env}}[n] = \alpha_{\text{rel}} G_{\text{env}}[n-1] + (1.0 - \alpha_{\text{rel}}) G_{\text{target}}[n]$$

### 4.5 Linear Gain Application & Makeup Gain Placement
- Precompute off-RT: $g_{\text{makeup}} = 10^{M_{\text{dB}} / 20}$.
- Per sample:
  $$g_{\text{total}}[n] = 10^{G_{\text{env}}[n] / 20} \cdot g_{\text{makeup}}$$
  $$y_L[n] = x_L[n] \cdot \text{float}(g_{\text{total}}[n]), \qquad y_R[n] = x_R[n] \cdot \text{float}(g_{\text{total}}[n])$$
- **Makeup gain placement:** Applied **post-gain-reduction** (on the compressed output), not inside the detector sidechain, so makeup gain restores loudness without altering threshold/compression behavior.
- **Bypass semantics:** When `enabled == false`, the compressor stage is skipped completely (`0` CPU cost, `0`-ULP identical to bypassed output).
- **Denormal & non-finite handling:** Flush `|G_env| < 1e-30` to `0.0`; check `std::isfinite(x_L)`, `std::isfinite(x_R)`, `std::isfinite(G_env)`, and `std::isfinite(y_L/y_R)`.

---

## 5. Signal-Chain Diagrams

```text
Legacy Fast Path (use_legacy_fast_path == true — all DSP-004 + DSP-005 neutral/disabled):
  Voices (SVF/Vel/Interp/ADSR/Pan) ──► Master out_left / out_right  [0-ULP vs DSP-003/DSP-004]

Routed Path (use_legacy_fast_path == false):
  Per-Voice Slot ──► [Group Buffer (if any group SVF)] ──► Group Static SVF ──┐
                 └────────────────────────────────────────────────────────────┴──► Bus Buffer
                                                                                      │
    Per Non-Muted Bus:                                                                ▼
      Bus Static SVF ──► Bus 4-Band EQ ──► Bus Compressor ──► Bus Gain ──► Bus Balance Pan
                                                                                      │
    Master Sum ◄──────────────────────────────────────────────────────────────────────┘
        │
        ▼
    Master 4-Band EQ ──► Master Compressor ──► Master out_left / out_right
```

**Processing Order Rationale:**
- **EQ before Compressor (on both Bus and Master):** Subtractive/HPF EQ removes unwanted sub-bass rumble before the compressor detector so low-frequency energy does not cause pumping; post-compressor EQ (if needed on master) can use master EQ when bus compressors handle individual stems, or see §14 Question 3 regarding fixed `SVF → EQ → Comp` vs. configurable order.
- **Bus EQ/Comp before Bus Gain/Pan:** Bus fader (`gain_db`) and stereo pan (`pan`) act as post-insert console fader/pan controls, so changing bus fader level does not shift compressor threshold behavior.
- **Muted Buses:** Skipped completely (`0` CPU, `0.0F` master contribution, excluded from `has_pending_mixer_tail()`), matching DSP-004's immutable offline session policy.

---

## 6. API & Configuration Proposal

### Acyclic Header DAG
```text
filter_svf.hpp ──► instrument_manifest.hpp ──┬──► bus_mixer.hpp ──► offline_renderer.hpp
dsp_eq.hpp ──────────────────────────────────┤
dsp_compressor.hpp ──────────────────────────┘
```
(`dsp_eq.hpp` and `dsp_compressor.hpp` are leaf headers with zero repo-internal dependencies, matching `filter_svf.hpp`.)

### Proposed Types (`include/kestrel/dsp_eq.hpp`)
```cpp
inline constexpr std::size_t kMaxEqBands = 4U;
inline constexpr float kMinEqFreqHz = 20.0F;
inline constexpr float kMaxEqFreqHz = 21600.0F;
inline constexpr float kMinEqGainDb = -24.0F;
inline constexpr float kMaxEqGainDb = 24.0F;
inline constexpr float kMinEqQ = 0.1F;
inline constexpr float kMaxEqQ = 18.0F;

enum class EqBandType : std::uint8_t {
    LowShelf = 0,
    Peaking,
    HighShelf,
    HighPass,
    LowPass,
};

struct EqBandConfig final {
    bool enabled{false};
    EqBandType type{EqBandType::Peaking};
    float frequency_hz{1000.0F};
    float gain_db{0.0F};
    float q{0.70710677F};
};

struct ParametricEqConfig final {
    bool enabled{false};
    std::array<EqBandConfig, kMaxEqBands> bands{};
};

struct BiquadCoefficients final {
    double b0{1.0};
    double b1{0.0};
    double b2{0.0};
    double a1{0.0};
    double a2{0.0};
}; // 40 B

struct ResolvedEqBand final {
    bool enabled{false};
    BiquadCoefficients coeffs{};
};

struct ResolvedParametricEq final {
    bool enabled{false};
    std::array<ResolvedEqBand, kMaxEqBands> bands{};
};

struct BiquadChannelState final {
    double s1{0.0};
    double s2{0.0};
}; // 16 B

struct StereoEqBandState final {
    std::array<BiquadChannelState, 2U> ch{};
}; // 32 B

struct StereoEqState final {
    std::array<StereoEqBandState, kMaxEqBands> bands{};
}; // 128 B
```

### Proposed Types (`include/kestrel/dsp_compressor.hpp`)
```cpp
inline constexpr float kMinCompThresholdDb = -60.0F;
inline constexpr float kMaxCompThresholdDb = 0.0F;
inline constexpr float kMinCompRatio = 1.0F;
inline constexpr float kMaxCompRatio = 100.0F;
inline constexpr float kMinCompAttackMs = 0.05F;
inline constexpr float kMaxCompAttackMs = 500.0F;
inline constexpr float kMinCompReleaseMs = 5.0F;
inline constexpr float kMaxCompReleaseMs = 5000.0F;
inline constexpr float kMinCompKneeDb = 0.0F;
inline constexpr float kMaxCompKneeDb = 24.0F;
inline constexpr float kMinCompMakeupDb = -24.0F;
inline constexpr float kMaxCompMakeupDb = 24.0F;

struct CompressorConfig final {
    bool enabled{false};
    float threshold_db{-12.0F};
    float ratio{4.0F};
    float attack_ms{10.0F};
    float release_ms{100.0F};
    float knee_width_db{6.0F};
    float makeup_gain_db{0.0F};
};

struct ResolvedCompressorConfig final {
    bool enabled{false};
    double threshold_db{-12.0};
    double ratio{4.0};
    double knee_width_db{6.0};
    double attack_coeff{0.0};
    double release_coeff{0.0};
    double makeup_linear{1.0};
};

struct CompressorState final {
    double env_db{0.0}; // <= 0.0; 0.0 = unity gain
}; // 8 B (or 16 B with RMS power state if RMS mode is added)
```

### Integration into `BusDefinition`, `BusMixerConfig`, `BusRoutingPlan`, `BusMixerState`
- `BusDefinition` gains `ParametricEqConfig eq{};` and `CompressorConfig compressor{};` (defaulted disabled so existing aggregate/JSON configs remain valid).
- `BusMixerConfig` gains `ParametricEqConfig master_eq{};` and `CompressorConfig master_compressor{};`.
- `BusRoutingPlan` adds `bool any_bus_eq_enabled`, `bool any_bus_comp_enabled`, `ResolvedParametricEq master_eq`, `ResolvedCompressorConfig master_compressor`, and per-bus `ResolvedParametricEq` / `ResolvedCompressorConfig` in `ResolvedBusConfig` (or parallel vectors).
- **Fast-path preservation:** `use_legacy_fast_path` requires `!master_eq.enabled && !master_compressor.enabled` and per-bus `!eq.enabled && !compressor.enabled` (in addition to the 8 existing DSP-004 neutral conditions).
- **Manifest `schema_version`:** Remains `1U`; optional `"eq"` and `"compressor"` JSON fields may be parsed on buses or deferred to API-only configuration (see §14 Question 4).

---

## 7. Parameter Validation Rules

All validation executes **unconditionally off-RT** (even when `enabled == false` or `muted == true`):

| Parameter | Valid Domain | Invalid Action |
|---|---|---|
| `EqBandType` | `{LowShelf, Peaking, HighShelf, HighPass, LowPass}` | Reject (`InvalidConfig`) |
| `frequency_hz` | Finite, `[20.0F, 21600.0F]` | Reject (`InvalidConfig`) |
| `gain_db` (EQ) | Finite, `[-24.0F, +24.0F]` | Reject (`InvalidConfig`) |
| `q` (EQ) | Finite, `[0.1F, 18.0F]` | Reject (`InvalidConfig`) |
| `threshold_db` | Finite, `[-60.0F, 0.0F]` | Reject (`InvalidConfig`) |
| `ratio` | Finite, `[1.0F, 100.0F]` | Reject (`InvalidConfig`) |
| `attack_ms` | Finite, `[0.05F, 500.0F]` | Reject (`InvalidConfig`) |
| `release_ms` | Finite, `[5.0F, 5000.0F]` | Reject (`InvalidConfig`) |
| `knee_width_db` | Finite, `[0.0F, 24.0F]` | Reject (`InvalidConfig`) |
| `makeup_gain_db` | Finite, `[-24.0F, +24.0F]` | Reject (`InvalidConfig`) |

---

## 8. Real-Time Processing & Memory Ownership

- **Off-RT (`build_bus_routing_plan`, `allocate_bus_mixer_state`):**
  - Validate all EQ and compressor configs unconditionally.
  - Precompute `BiquadCoefficients` (`cos/sin/pow/sqrt`) and `ResolvedCompressorConfig` (`exp/pow`).
  - Lazy-allocate `bus_eq_states` (`size = any_bus_eq_enabled ? bus_count : 0`), `bus_comp_states` (`size = any_bus_comp_enabled ? bus_count : 0`), and single-element / `optional` master states inside `BusMixerState`.
  - Include all allocated bytes in the overflow-checked `kMaxMixerScratchBytes = 16 MiB` budget.
- **Worst-Case Additional Memory (when all 8 buses + master have all 4 EQ bands + compressors enabled):**
  - Bus EQ states: `8 × 128 B = 1,024 B`
  - Master EQ state: `1 × 128 B = 128 B`
  - Bus + Master Compressor states: `9 × 8 B = 72 B` (or `144 B` with RMS)
  - **Total additional RT state:** **`1,224 B` (~1.2 KiB)** (`0 B` when disabled).
- **RT Callback (`mix_and_process_buses`):**
  - Zero allocations, zero locks, zero `std::string`, zero `cos/sin/exp` (only `std::log10` and `std::pow(10.0, ...)` or fast `exp2` in compressor per sample).
  - Bounded `O(frame_count * (active_bus_eq_bands + active_bus_comps + active_master_eq_bands + active_master_comp))`.
  - Worst-case CPU overhead (36 stereo biquads + 9 stereo compressors per frame) will be measured in the dedicated standalone benchmark before any real-time deadline claims are made.

---

## 9. Numerical Stability & Smoothing Strategy

1. **Double-precision internal states:** Both `BiquadChannelState` (`s1, s2`) and `CompressorState` (`env_db`) use `double` to prevent limit cycles, low-frequency coefficient quantization, and gain-envelope drift.
2. **Offline immutable snapshot vs. live smoothing:** Because `DSP-004` / `OfflineRenderConfig` runs immutable offline sessions, coefficients are computed once off-RT with zero mid-stream jumps. When future live-host parameter automation is added, `ResolvedParametricEq` / `ResolvedCompressorConfig` snapshots can be published lock-free and smoothed via per-block or per-sample coefficient interpolation (with `DF1` or SVF fallback if rapid sweep stability is needed).
3. **Tail detection (`has_pending_mixer_tail()`):**
   - Enabled non-muted bus EQ bands and enabled master EQ bands with non-zero `(s1, s2)` keep `has_pending_mixer_tail() == true` so resonant EQ tails (e.g., high-Q Peaking/HPF/LPF) do not truncate at EOT, capped by `max_tail_frames`.
   - Compressor `env_db` (gain scalar on zero input) does not generate audio energy, so `env_db != 0` does **not** extend render tail on silence.

---

## 10. Detailed Test Matrix (Proposed: `EQ-01`–`EQ-12`, `CMP-01`–`CMP-12`, `INT-01`–`INT-10`, `LC-1`–`LC-5`)

### Parametric EQ (`tests/dsp_eq_tests.cpp`)
- `EQ-01`–`EQ-05`: Analytic frequency response (`±0.2 dB`) for `LowShelf`, `Peaking`, `HighShelf`, `HighPass` (-3.01 dB corner, -12 dB/oct), `LowPass` (-3.01 dB corner, -12 dB/oct).
- `EQ-06`: Multi-band cascade (4 active bands simultaneously) matches product of analytic magnitudes (`±0.3 dB`).
- `EQ-07`: Stereo channel independence (impulse on L, silent R → R stays exact `0.0F`).
- `EQ-08`: Bypass bit-exactness (`enabled == false` → `0`-ULP identical).
- `EQ-09`: Parameter validation boundaries (out-of-range freq, gain, Q, enum, `NaN`, `±Inf` rejected even when disabled).
- `EQ-10`: Denormal flush (`< 1e-30` → `0.0`) & non-finite input/state rejection (`NonFiniteOutput`, zero mutation).
- `EQ-11`: State reset clears `s1, s2` cleanly.
- `EQ-12`: Extreme corner stability (`20 Hz`, `Q = 18.0`, `+24 dB`; `21.6 kHz`, `Q = 18.0`) remains finite and bounded.

### Dynamics Compressor (`tests/dsp_compressor_tests.cpp`)
- `CMP-01`: Static transfer curve across `[-60, 0] dBFS` at `2:1, 4:1, 10:1` matches analytic curve within `±0.1 dB`.
- `CMP-02`: Threshold & ratio boundary (`ratio = 1.0` produces `0.0 dB` GR; `input <= threshold` with hard knee produces `0.0 dB` GR).
- `CMP-03`: Soft-knee continuity at `T - W/2`, `T`, and `T + W/2` (`±0.1 dB`).
- `CMP-04`: Step attack timing (10→0→10 ms step reaches `1 - 1/e` of target dB GR within `±1` sample).
- `CMP-05`: Step release timing (reaches `1/e` recovery within `±1` sample).
- `CMP-06`: Stereo-link preservation (`L = -6 dBFS`, `R = -24 dBFS` → both channels receive identical gain reduction; L/R ratio preserved to `1e-6`).
- `CMP-07`: Makeup gain accuracy (`+6 dB` scales compressed output by `10^(6/20)` within `1e-5`).
- `CMP-08`: Silence, impulse transient, and sustained sine behavior (no `log(0)` NaNs on exact `0.0F` input).
- `CMP-09`: Bypass bit-exactness (`0`-ULP identical).
- `CMP-10`: Parameter validation boundaries (all 6 parameters + `NaN`/`±Inf`, even when disabled).
- `CMP-11`: Denormal flush (`|env_db| < 1e-30` → `0.0`) & non-finite input/state rejection with zero mutation.
- `CMP-12`: State reset restores `env_db = 0.0`.

### Integration (`tests/bus_mixer_tests.cpp` or `tests/dsp_eq_comp_integration_tests.cpp`)
- `INT-01`: Bus isolation (EQ/Comp on `bus_1` leaves `bus_2` bit-for-bit unchanged).
- `INT-02`: Master EQ & Master Compressor process summed multi-bus output.
- `INT-03`: Combined Group SVF → Bus SVF → Bus EQ → Bus Comp → Bus Gain/Pan → Master EQ → Master Comp chain.
- `INT-04`: Block-partition invariance (`block_size = 64, 128, 512` produce `0`-ULP identical output).
- `INT-05`: `ScopedNoAllocations` confirms `0` RT allocations with bus & master EQ + Comp enabled.
- `INT-06`: Non-finite preflight & zero-mutation rejection for bus/master EQ & Comp states.
- `INT-07`: High-Q EQ resonant tail continuation + `max_tail_frames` cap; muted bus EQ/Comp excluded from tail.
- `INT-08`: Legacy fast path & `kestrel_golden_reference_tests` (`24` WAVs, `golden_manifest.json` SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`) unchanged.

### Extended Synthetic Listening Fixtures (Off-CTest, `48 kHz` Stereo Float32, `≥ 4.0 s` duration)
- `LC-1`: Parametric EQ A/B (bypass vs. 4-band sculpted curve on band-limited sawtooth chord, matched `-18.0 dBFS` RMS).
- `LC-2`: High-pass + Low-shelf clarity A/B.
- `LC-3`: Compressor step-transient & sustain demo (`2 s` quiet `-24 dBFS` → `2 s` loud `-6 dBFS` → `2 s` quiet `-24 dBFS` so attack, gain reduction, and release recovery are clearly audible).
- `LC-4`: Soft-knee vs. hard-knee A/B near threshold.
- `LC-5`: Full Bus + Master EQ + Comp mix A/B (matched loudness, `-1.0 dBFS` peak ceiling).

---

## 11. Standalone Benchmark Plan (Separate from CTest)

Executed via standalone Release CMake target (mirroring `docs/benchmarks/dsp004/`):
- **Reported metadata:** Compiler & version, Release flags, `48,000 Hz`, block sizes `{64, 128, 512}`, active voices `{1, 16, 64}`, bus counts `{1, 4, 8}`, EQ bands `{0, 4}`, compressor `{off, on}`, `ns/frame/voice`, and `RTF` (`1` warmup + `5` timed trials, median).
- **No pass/fail timing gates in CTest.**

---

## 12. Risks & Trade-Offs

1. **Per-sample `log10`/`pow` cost in Compressor:** Computing `20*log10` and `pow(10, ...)` per sample per active compressor (`9` max) is accurate and portable; if benchmarked `RTF` is high, fast `exp2`/`log2` equivalents can be evaluated without changing the transfer curve.
2. **Offline static coefficients vs. live modulation:** Precomputing biquads off-RT maximizes offline speed and avoids RT trig, but live-host parameter automation later will require a smoothing/update mechanism.
3. **`DF2T` vs. `DF1` for future live modulation:** `DF2T` is optimal for static coefficients (`32 B` stereo state); switching to `DF1` (`64 B`) is localized to `BiquadChannelState` if live modulation is added later.

---

## 13. Explicit Design Decisions & Rationale

1. **Audio EQ Cookbook biquads with `double` `DF2T`:** Standard analytic response, low state footprint (`128 B` for 4 stereo bands), and immunity to `float32` low-frequency roundoff error.
2. **Stereo-linked feed-forward peak compressor with dB-domain decoupled ballistics:** Preserves stereo imaging, guarantees monotonic attack/release without overshoot, and matches console/bus-compressor conventions.
3. **Fixed `SVF → EQ → Compressor → Gain → Pan` bus order + `Master EQ → Master Compressor`:** Prevents sub-bass rumble from triggering compressor pumping and keeps fader/pan independent of threshold.
4. **Separate leaf headers (`dsp_eq.hpp`, `dsp_compressor.hpp`) integrated into `BusMixer`:** Preserves the acyclic header DAG and leaves `SampleCursor` (`48 B`) and `VoiceFilterState` (`40 B`) completely untouched.

---

## 14. Unresolved Questions Requiring User Decision

1. **EQ Shelf Parameterization:** Should `LowShelf` and `HighShelf` reuse `EqBandConfig::q` (with `Q = 0.70710677F` corresponding to shelf slope `S = 1.0`, or clamping `S`), or should `EqBandConfig` expose a dedicated `slope` field?
2. **Compressor Detector Mode:** Is `Peak` (`max(|L|, |R|)`) sufficient for `DSP-005`, or should `CompressorConfig` also include an opt-in `DetectorMode::Rms`?
3. **Manifest JSON Schema:** Should optional `"eq"` and `"compressor"` objects be parsed in `instrument_manifest.cpp` (remaining `schema_version = 1`), or should `DSP-005` be API-only via `BusMixerConfig` / `OfflineRenderConfig` first?
4. **Implementation Split:** Implement `DSP-005` in two smaller milestones (`DSP-005a` EQ, then `DSP-005b` Compressor + Master Integration) or as one unified `DSP-005` PR?

---

## 15. Proposed Implementation Milestones & Acceptance Gates

- **Milestone 1 (`DSP-005a` — Parametric EQ):** `dsp_eq.hpp/.cpp`, `EQ-01`–`EQ-12`, standalone header checks, MSVC/GCC/Clang Release CTest.
- **Milestone 2 (`DSP-005b` — Compressor & Bus/Master Integration):** `dsp_compressor.hpp/.cpp`, `CMP-01`–`CMP-12`, `BusMixer` + `OfflineRenderer` wiring, `INT-01`–`INT-08`, golden hash preservation, standalone benchmark, and `LC-1`–`LC-5` listening fixtures.

# KSE-006 DSP-003 — Per-Voice State-Variable Filter (SVF) & Modulation Design Review Report

**Status:** `DESIGN ACCEPTED (R2) — IMPLEMENTATION, B-01 REMEDIATION & HUMAN LISTENING (LF-1–LF-4) COMPLETE; Awaiting Final Formal Acceptance & Commit/PR Authorization`
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`
**Verified remote `main` HEAD:** `4816755f861a1f0a635af9b22b35367338e7fbc4` (merged PR #24, `DSP-002`)
**Local checkout:** Clean on `feature/kse-006-dsp-002-velocity-curves` @ `763921e14de0ce3d2996c062f90308772fdff9e6` (`git merge-base --is-ancestor 763921e 4816755` = `0`, zero file diff `git diff --stat 763921e..4816755` empty — identical file tree).
**Scope restriction:** Design and architecture audit only. Zero C++ source, test, CMake, CI, `ROADMAP.md`, or existing design-doc edits. No build, implementation, staging, commit, push, PR, approval, or merge.

## Revision History

| Revision | Date | Summary | Status |
|---|---|---|---|
| **R0 (Initial)** | 2026-12-21 | Initial architecture audit, TPT-SVF math, API-level config proposal, `SVF-01`–`SVF-18` test matrix, listening and benchmark plans. | Conditional — R1 required |
| **R1** | 2026-12-21 | Resolved `R1-01`–`R1-07`: SVF placed before gain/envelope; locked per-sample TPT update with no extra smoother; `40`-byte `VoiceFilterState`; exact digital BandPass `-3.01 dB` math; acyclic `filter_svf.hpp` include; expanded benchmark matrix; stronger `Q=10` & state tests. | Conditionally Pass — R2 required |
| **R2** | 2026-12-21 | Resolved all remaining R1 review findings: clarified `SVF-13` render-block-entry clear timing; split `SVF-14` into filter-level and end-to-end block-partition invariance; replaced instantaneous decay check in `SVF-07` with exact moving-window RMS, theoretical resonant peak frequencies, and added `SVF-07b` cutoff-modulation stress test; established single authoritative `VoiceId` ownership + direct `offline_renderer.hpp` include; tightened listening level/ceiling/tolerance and `LF-2` note timing; closed both previously open design decisions. | Accepted for implementation |
| **Post-Impl / B-01** | 2026-12-21 | Implemented on `feature/kse-006-dsp-003-svf` (`4816755f861a1f0a635af9b22b35367338e7fbc4`). Remediated blocking finding **B-01** (zero-input SVF tail continuation after non-looping sample exhaustion + hoisted `if constexpr` bypass branch outside per-sample loop); added **`SVF-19`**; strengthened **`SVF-11`** (mono pre-pan) and **`SVF-13`** (actual `Idle` transition). Verified `18/18` CTest (`21/21` `SVF` test functions) across MSVC `19.51.36256.0`, GCC `15.2.0`, and Clang `21.1.8` with `0` warnings; golden manifest SHA-256 exact match (`972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`); complete `144`-row benchmark (`RTF = 3.0291` max @ `512` active stereo voices, `LP +4`-oct env mod, `block_size = 64`); all 4 human listening tests (`LF-1`–`LF-4`) **PASS**. | Awaiting final commit/PR authorization |

### R1 Finding-Resolution Matrix

| R2 Item | R1 Finding | Resolution in R2 | Section |
|---|---|---|---|
| **R2-01** | `SVF-13` state clear lifecycle timing | Clarified state is cleared when `current_id == 0U` is observed at render-block entry (not asynchronously at the instant `VoiceEngine` marks `Idle`). Test updated accordingly. | §4.2, §9 (`SVF-13`) |
| **R2-02** | `SVF-14` block-partition invariance | Split into `SVF-14a` (filter-level `process_svf_sample()`) and `SVF-14b` (end-to-end renderer with identical inputs, envelope sequence, note events, timing, and initial states). Removed sole attribution to per-sample filter math. | §9 (`SVF-14a`, `SVF-14b`) |
| **R2-03** | `SVF-07` `Q = 10.0` stability | Replaced instantaneous decay claim with cycle-aligned moving-window RMS decay; specified exact theoretical resonant peak sine frequencies (`19.950 Hz`, `20.050 Hz`, `21,594.076 Hz`, `21,605.910 Hz`); added `SVF-07b` cutoff-modulation stress test. | §9 (`SVF-07`, `SVF-07b`) |
| **R2-04** | Header & `VoiceId` ownership | Designated `voice_engine.hpp:28` as single authoritative `VoiceId`; `VoiceFilterState` uses `std::uint64_t` with `static_assert(std::is_same_v<...>)` in `sample_cursor.hpp`; required direct `#include "kestrel/filter_svf.hpp"` in `offline_renderer.hpp`. Documented final acyclic include DAG. | §4.2, §4.4, §8 |
| **R2-05** | Listening level & `LF-2` timing | Specified `-18 dBFS` nominal RMS target, `-1 dBFS` hard peak ceiling, `±0.2 dB` matched A/B tolerance, ceiling-priority gain rule, and exact `LF-2` note-on/note-off frame schedule (`12.0 s` / `576,000` frames). | §10 |
| **R2-06** | Close open design decisions | Closed both open decisions (API-level `OfflineRenderConfig::filter_config`; defaulted trailing `filter_states`/`filter_config` params); documented source-compat vs. binary-ABI caveat and deferred items. | §4.1, §12 |

### Final Design Decisions (Closed in R2)

| Decision | Selected Design | Deferred / Out of Scope |
|---|---|---|
| Configuration ownership | **API-level `OfflineRenderConfig::filter_config`** (default `enabled = false`) | Manifest JSON & per-zone/per-group overrides |
| Function signature convention | **Defaulted trailing `filter_states = {}` and `filter_config = {}`** on `render_active_voices_block()` (matches `DSP-002` source-compatibility convention) | Separate binary-ABI-frozen overload |
| Signal-chain placement | `Interpolation → Per-Voice SVF → Existing Gain → ADSR Amplitude Envelope → Pan → Non-Finite Check → Accumulation` | Per-group / per-bus filtering (`DSP-004`) |
| Coefficient update strategy | Exact per-sample modulation and TPT coefficient calculation; no one-pole cutoff smoother | Live-host parameter automation smoothing; sub-block optimization |
| `VoiceFilterState` layout | `40` bytes/voice (`std::uint64_t voice_id` + `2 × SvfChannelState`) | — |
| BandPass output | Peak-normalized `y = k * v1` (`|H_BP(fc)| = 1.0`) | Unnormalized constant-skirt `v1` |

*Compatibility caveat:* Defaulted trailing parameters and appending `filter_config` to `OfflineRenderConfig` preserve **source compatibility after caller recompilation**, and do **not** guarantee binary ABI compatibility with precompiled binaries.

---

## 1. Verified Repository Baseline & Working Tree

- **Local branch:** `feature/kse-006-dsp-002-velocity-curves`
- **Local `HEAD`:** `763921e14de0ce3d2996c062f90308772fdff9e6`
- **Remote `origin/main`:** `4816755f861a1f0a635af9b22b35367338e7fbc4`
- **Tree equivalence:** `git diff --stat 763921e..4816755` is empty (`0` differing files); `763921e` is an ancestor of `origin/main`.
- **Working tree before R2:** Only untracked `DSP-003_DESIGN_REVIEW_REPORT.md`.
- **Only file modified in R2:** `DSP-003_DESIGN_REVIEW_REPORT.md` (untracked).

---

## 2. Current Architecture Findings (Verified from Source)

| Component | Verified Location | Current Fact |
|---|---|---|
| `VoiceId` (authoritative) | [voice_engine.hpp:28](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/voice_engine.hpp#L28) | `using VoiceId = std::uint64_t; // 0 is reserved as invalid/empty sentinel; valid IDs are 1..UINT64_MAX`. |
| `SampleCursor` ABI | [sample_cursor.hpp:68-80](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/sample_cursor.hpp#L68-L80) | Locked by `static_assert(sizeof(std::size_t) != 8U \|\| sizeof(SampleCursor) == 48U)`. No room for filter state inside `SampleCursor`. |
| `render_active_voices_block()` | [sample_cursor.hpp:96-105](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/sample_cursor.hpp#L96-L105), [sample_cursor.cpp:314-392](file:///d:/projects/Kestrel-Sampler-Engine/src/sample_cursor.cpp#L314-L392), [L568-L570](file:///d:/projects/Kestrel-Sampler-Engine/src/sample_cursor.cpp#L568-L570) | Validates `velocity_config`, `interpolation_mode`, `resampler_table`, `sample_rate` (`48000.0`), and buffer sizes at entry. Per-voice loop resets `cursor` when `current_id == 0U`, re-initializes on `cursor.voice_id != current_id` (hard-cut steal), advances `env_span`, computes mono/stereo pan gains once per block, and per-sample computes:<br>`scale = cursor.linear_gain * env`<br>Mono: `scaled = sample * scale; left = scaled * mono_gain_l; right = scaled * mono_gain_r`<br>Stereo: `left = sample_l * scale * stereo_gain_l; right = sample_r * scale * stereo_gain_r`. |
| Velocity & envelope access | [voice_engine.hpp:143-156](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/voice_engine.hpp#L143-L156), [L206-L215](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/voice_engine.hpp#L206-L215) | `VoiceSnapshot` exposes `midi_key`, `note_on_velocity` (`1..127`), `zone.root_key` (`0..127`), `envelope_level`, and `VoiceZoneSnapshot`. `advance_slot_envelope()` populates `env_span` sample-for-sample (`[0.0F, 1.0F]`) once per voice block **before** the sample loop. |
| `OfflineRenderConfig` | [offline_renderer.hpp:1-25](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/offline_renderer.hpp#L1-L25), [L43-L54](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/offline_renderer.hpp#L43-L54); [offline_renderer.cpp:221-245](file:///d:/projects/Kestrel-Sampler-Engine/src/offline_renderer.cpp#L221-L245) | `cursors`, `env_scratch`, `block_left`, `block_right`, and `eot_snapshots` are allocated **once off-RT** inside `run_render_loop()` and passed as `std::span` into `render_active_voices_block()`. Last member is `VelocityCurveConfig velocity_config{}`. |
| `InstrumentManifest` & `BoundedZoneSelector` | [instrument_manifest.hpp:59-87](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/instrument_manifest.hpp#L59-L87); [zone_selector.hpp:62-104](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/zone_selector.hpp#L62-L104); [voice_engine.cpp:39-110](file:///d:/projects/Kestrel-Sampler-Engine/src/voice_engine.cpp#L39-L110) | `BoundedGroup` and `BoundedZone` are trivially copyable aggregate structs stored in `BoundedArena`. `copy_selected_zone()` copies both `SelectedZone` and `BoundedSelectedZone` into `VoiceZoneSnapshot`. Zero filter fields exist anywhere in manifest, selector, or snapshot structs today. |
| Existing filter code | Repo-wide | **Zero** filter headers, sources, states, coefficients, or modulation parameters exist. |
| Existing golden baseline | `golden_manifest.json` | `24` WAVs (`69,712` frames, `559,040` bytes), SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`. |
| CTest suite count | `CMakeLists.txt` | `17/17` suites currently registered (up through `kestrel_velocity_curve_tests`). |

---

## 3. Confirmed Gaps & Ambiguities in Existing `DSP-003` Specification

Reviewing [KSE-006_PLAYBACK_QUALITY_DSP_PLAN.md](file:///d:/projects/Kestrel-Sampler-Engine/docs/KSE-006_PLAYBACK_QUALITY_DSP_PLAN.md#L185-L202) against the actual code identifies **6 concrete gaps**:

1. **Dependency ambiguity:** Line `194` states `Dependencies: DSP-002 (per-voice); DSP-004 (per-group)` even though per-group filtering is explicitly deferred to `DSP-004`. Per-voice `DSP-003` has **zero** dependency on `DSP-004` bus routing.
2. **Configuration ownership unspecified:** Does not pick between API-level `OfflineRenderConfig` vs. manifest/group/zone JSON fields, nor specify precedence or `schema_version = 1` backward compatibility.
3. **State layout & stereo channel independence unspecified:** Does not define `VoiceFilterState` fields, bytes per voice, stereo L/R integrator independence, or exact reset/clear lifecycle on `VoiceId` change / slot idle.
4. **Modulation mathematics missing:** Names "velocity + env + key tracking" without equations, units, polarity, reference key, clamping bounds, or parameter ranges.
5. **TPT/ZDF & Q/resonance math unspecified:** No concrete Andy Simper / Vadim Zavalishin TPT equations, mode outputs (`LP`, `HP`, `BP`), `Q` range, or denormal/non-finite handling rules.
6. **Coefficient-update / smoothing strategy unspecified:** Envelope changes every sample; no rule selects per-sample trig (`std::tan`) vs. block-rate interpolation vs. one-pole cutoff smoothing.

---

## 4. Selected Filter Architecture

### 4.1 Decision A — Canonical Configuration Ownership (Selected: API-Level)

Following the exact same pattern accepted for `DSP-001` (`InterpolationMode`) and `DSP-002` (`VelocityCurveConfig`):
- Define `VoiceFilterConfig` and `VoiceFilterState` in the new leaf portable header `include/kestrel/filter_svf.hpp` (default `enabled = false`).
- Append `VoiceFilterConfig filter_config{};` as the **last data member** of `OfflineRenderConfig` in `include/kestrel/offline_renderer.hpp` (immediately after `velocity_config`), with direct `#include "kestrel/filter_svf.hpp"`.
- `#include "kestrel/filter_svf.hpp"` in `include/kestrel/sample_cursor.hpp` and append defaulted trailing `std::span<VoiceFilterState> filter_states = {}` and `const VoiceFilterConfig& filter_config = {}` parameters to `render_active_voices_block()`.
- **Source vs. binary compatibility:** Defaulted trailing arguments and appending `filter_config` to `OfflineRenderConfig` preserve **source compatibility after caller recompilation** (matching `DSP-002`), and do **not** guarantee binary ABI compatibility with precompiled binaries.
- **Deferred:** Manifest JSON fields and per-zone/per-group overrides remain deferred to a separate future milestone. `schema_version = 1`, `instrument_manifest.*`, `zone_selector.*`, `BoundedArena` size budgets, and `voice_engine.*` stay **100% untouched**.

### 4.2 Decision B — Minimal Per-Voice `VoiceFilterState` Array (`40` Bytes/Voice)

`SampleCursor` stays **exactly `48` bytes** on 64-bit targets.

Filter state is stored in a separate caller-owned, off-RT-allocated `std::span<VoiceFilterState>` indexed by `slot_index` (`size == engine.max_voices()` when filtering is enabled; empty `{}` permitted when `filter_config.enabled == false`):

```cpp
struct SvfChannelState final {
    double ic1eq{0.0}; // Integrator 1 state (band-pass capacitor)
    double ic2eq{0.0}; // Integrator 2 state (low-pass capacitor)
};

struct VoiceFilterState final {
    std::uint64_t voice_id{0U};           // 8 B — matches kestrel::VoiceId (verified via static_assert in sample_cursor.hpp)
    std::array<SvfChannelState, 2U> ch{}; // 32 B — independent L (ch[0]) & R (ch[1]) integrators
};
// Total: 40 bytes per voice slot on 64-bit targets (double integrators prevent float32 drift)

static_assert(sizeof(SvfChannelState) == 16U, "SvfChannelState must be 16 bytes");
static_assert(sizeof(VoiceFilterState) == 40U, "VoiceFilterState must be 40 bytes");
static_assert(std::is_trivially_copyable_v<VoiceFilterState>, "VoiceFilterState must be trivially copyable");
static_assert(std::is_standard_layout_v<VoiceFilterState>, "VoiceFilterState must have standard layout");
static_assert(std::is_trivially_destructible_v<VoiceFilterState>, "VoiceFilterState must be trivially destructible");
```

- **Memory cost:** `40 B × max_voices`:
  - `64` voices = **`2,560 bytes` (`2.5 KiB`)**
  - `512` voices = **`20,480 bytes` (`20 KiB`)**
  Pre-allocated once off-RT in `offline_renderer.cpp` alongside `cursors`.
- **Mono vs. stereo independence:**
  - **Mono asset (`channel_count == 1U`):** Filter **once** using `ch[0]` **before** applying gain, envelope, and `mono_gain_l` / `mono_gain_r`.
  - **Stereo asset (`channel_count == 2U`):** Filter L with `ch[0]` and R with `ch[1]` **independently** (never share integrator state between L and R).
- **Lifecycle & exact clear timing (`R2-01`):**
  1. When `current_id == 0U` is observed for a slot at **render-block entry inside `render_active_voices_block()`**: clear `filter_state = VoiceFilterState{}` if `filter_state.voice_id != 0U`. *(State is **not** cleared asynchronously at the exact instant `VoiceEngine` transitions a slot to `Idle`; clearing occurs on the next `render_active_voices_block()` call observing `current_id == 0U`.)*
  2. When `filter_state.voice_id != current_id` (new note OR hard-cut voice steal): **immediately reset** `ch[0] = {}`, `ch[1] = {}`, `voice_id = current_id` so zero stale energy from the stolen voice leaks into the replacement voice.
  3. When `filter_config.enabled == false`: skip all filter state access and math (no `filter_states` span required when disabled).

### 4.3 Decision C — Exact Signal-Chain Placement

Verified against [sample_cursor.cpp:568-570](file:///d:/projects/Kestrel-Sampler-Engine/src/sample_cursor.cpp#L568-L570):

```text
Sample Interpolation (Linear / CubicHermite4 / WindowedSinc32)
  → Per-Voice TPT/ZDF SVF (bypassed completely when enabled == false)
  → Existing Gain (cursor.linear_gain: zone + group + DSP-002 velocity gain)
  → ADSR Amplitude Envelope (env_span[f])
  → Constant-Power Mono Pan  OR  Stereo Balance Pan
  → Non-finite check → Stereo Accumulation into out_left / out_right
```

- **Why SVF precedes the ADSR amplitude envelope:** A resonant SVF stores energy inside its two integrators (`ic1eq`, `ic2eq`) and continues oscillating after its input drops to zero. Placing the SVF **before** the gain and amplitude envelope ensures the ADSR envelope cleanly attenuates the entire filter output — including resonant release tails — down to exact `0.0F` when `env_span[f] == 0.0F`.
- **Independent cutoff modulation:** `env_span[f]` continues to drive `envelope_to_cutoff_oct` sample-by-sample inside the SVF cutoff calculation (Section 5.3).
- **Mono pre-pan invariant:** Filtering before panning ensures mono assets run only 1 SVF channel (`ch[0]`) and filter response is invariant to pan position.
- **Disabled-filter path:** When `filter_config.enabled == false`, the signal chain is completely bypassed with zero arithmetic changes, preserving exact `0`-ULP parity with `DSP-002` and KSE-005 golden WAVs.

### 4.4 Decision D — Authoritative `VoiceId` Ownership & Acyclic Header Graph (`R2-04`)

- **Single authoritative `VoiceId` definition:** [voice_engine.hpp:28](file:///d:/projects/Kestrel-Sampler-Engine/include/kestrel/voice_engine.hpp#L28) (`using VoiceId = std::uint64_t;`). No second `VoiceId` alias is declared in `filter_svf.hpp`.
- `include/kestrel/filter_svf.hpp` is a **leaf portable header** using `std::uint64_t voice_id{0U};` and standard library headers only (`<array>`, `<cstddef>`, `<cstdint>`, `<type_traits>`). It exposes a lightweight `FilterErrorCode` (`None`, `InvalidConfig`, `NonFinite`), avoiding any dependency on `sample_cursor.hpp` or `voice_engine.hpp`.
- `include/kestrel/sample_cursor.hpp` directly writes `#include "kestrel/filter_svf.hpp"` (valid for the defaulted `const VoiceFilterConfig& filter_config = {}` parameter) and enforces compile-time equivalence with the authoritative type:
  ```cpp
  static_assert(
      std::is_same_v<decltype(VoiceFilterState::voice_id), VoiceId>,
      "VoiceFilterState::voice_id must match authoritative kestrel::VoiceId");
  ```
- `include/kestrel/offline_renderer.hpp` **directly** writes `#include "kestrel/filter_svf.hpp"` rather than relying on transitive inclusion through `sample_cursor.hpp`.
- `src/sample_cursor.cpp` maps `FilterErrorCode::InvalidConfig` → `PlaybackErrorCode::InvalidFilterConfig` and `FilterErrorCode::NonFinite` → `PlaybackErrorCode::NonFiniteOutput`.
- **Final acyclic include DAG:**
  ```text
  filter_svf.hpp ──┬──► sample_cursor.hpp ──┐
                   └────────────────────────┴──► offline_renderer.hpp
  voice_engine.hpp ──► sample_cursor.hpp ──► offline_renderer.hpp
  ```
- Standalone compilation check for `filter_svf.hpp`, `sample_cursor.hpp`, and `offline_renderer.hpp` will be verified during implementation.

---

## 5. Exact Filter & Modulation Mathematics

### 5.1 TPT / Zero-Delay Feedback SVF (Andy Simper / Cytomic Form, `double` Internals)

Fixed output sample rate: `fs = 48000.0` (verified from `kOfflineOutputSampleRate`).

For a given sample's clamped cutoff `fc ∈ [kMinFilterCutoffHz, kMaxFilterCutoffHz]` (`[20.0, 21600.0]` Hz at `48 kHz`) and resonance `Q ∈ [kMinFilterQ, kMaxFilterQ]` (`[0.5, 10.0]`):

```cpp
const double g  = std::tan(std::numbers::pi * fc / fs); // pre-warped frequency gain
const double k  = 1.0 / Q;                              // damping factor (Butterworth: Q = 1/sqrt(2) ≈ 0.70710678 => k = sqrt(2))
const double a1 = 1.0 / (1.0 + g * (g + k));
const double a2 = g * a1;
const double a3 = g * a2;
```

Per-sample update for input `v0`:
```cpp
const double v3 = v0 - ic2eq;
const double v1 = a1 * ic1eq + a2 * v3;
const double v2 = ic2eq + a2 * ic1eq + a3 * v3;
ic1eq = 2.0 * v1 - ic1eq;
ic2eq = 2.0 * v2 - ic2eq;
```

Flush denormals to exact zero:
```cpp
if (std::fabs(ic1eq) < 1e-30) { ic1eq = 0.0; }
if (std::fabs(ic2eq) < 1e-30) { ic2eq = 0.0; }
```

**Mode output equations (exact, zero extra state):**
- **`FilterMode::LowPass`:** `y = v2` (`-12 dB/oct` asymptotic rolloff, unity DC gain, `-3.0103 dB` at `fc` for `Q = 1/√2`).
- **`FilterMode::HighPass`:** `y = v0 - k * v1 - v2` (`+12 dB/oct` asymptotic rolloff, unity Nyquist gain, `-3.0103 dB` at `fc` for `Q = 1/√2`).
- **`FilterMode::BandPass`:** `y = k * v1` (**peak-normalized BandPass**, with exact unity peak gain `|H_BP(fc)| = 1.0` / `0.0 dB` at the resonant frequency `fc`, regardless of `Q`).

### 5.2 Exact Digital TPT-SVF Transfer Functions & `-3.01 dB` Crossings

Defining the bilinear-prewarped normalized frequency ratio:
$$u(f) = \frac{\tan(\pi f / f_s)}{\tan(\pi f_c / f_s)} = \frac{\tan(\pi f / f_s)}{g}$$

the exact digital frequency responses are:

- **LowPass (`y = v2`):**
  $$|H_{\text{LP}}(f)| = \frac{1}{\sqrt{(1 - u^2)^2 + (k u)^2}}$$
- **HighPass (`y = v0 - k * v1 - v2`):**
  $$|H_{\text{HP}}(f)| = \frac{u^2}{\sqrt{(1 - u^2)^2 + (k u)^2}}$$
- **Peak-Normalized BandPass (`y = k * v1`):**
  $$|H_{\text{BP}}(f)| = \frac{k u}{\sqrt{(1 - u^2)^2 + (k u)^2}}$$

**Exact digital `-3.0103 dB` (`|H_BP| = 1/√2`) BandPass frequencies:**
$$u_{\pm} = \sqrt{1 + \frac{k^2}{4}} \pm \frac{k}{2} = \sqrt{1 + \frac{1}{4 Q^2}} \pm \frac{1}{2 Q}, \qquad f_{\pm} = \frac{f_s}{\pi} \arctan\!\left(g \cdot u_{\pm}\right)$$

*(Verified numerically at `fs = 48,000 Hz`, `fc = 1,000 Hz`, `Q = 2.0` (`k = 0.5`): `g = 0.0655434628152382`, `u- = 0.780776406404415`, `u+ = 1.28077640640442`, yielding **`f- = 781.21 Hz`** and **`f+ = 1,279.61 Hz`**, compared with the inaccurate arithmetic values `750.0 Hz` and `1,250.0 Hz`.)*

### 5.3 Octave-Domain Modulation Mathematics

- **Normalized velocity (`v_norm ∈ [0.0, 1.0]`):** `v_norm = static_cast<double>(snapshot.note_on_velocity) / 127.0`
- **Envelope modulation source (`e ∈ [0.0, 1.0]`):** `e = static_cast<double>(env_span[f])`
- **Key tracking in octaves relative to `zone.root_key`:**
  `key_oct = static_cast<double>(static_cast<int>(snapshot.midi_key) - static_cast<int>(snapshot.zone.root_key)) / 12.0`
- **Total modulation offset (octaves):**
  `mod_oct = velocity_to_cutoff_oct * v_norm + envelope_to_cutoff_oct * e + key_track * key_oct`
- **Target cutoff frequency (Hz):**
  `fc_target = std::clamp(static_cast<double>(config.cutoff_hz) * std::exp2(mod_oct), 20.0, 0.45 * fs)` *(at `48 kHz`: `[20.0 Hz, 21,600.0 Hz]`)*

---

## 6. Parameter Ranges, Defaults, Validation & Update Strategy

```cpp
inline constexpr float kMinFilterCutoffHz      = 20.0F;
inline constexpr float kMaxFilterCutoffHz      = 21600.0F; // 0.45 * 48000 Hz
inline constexpr float kDefaultFilterCutoffHz  = 20000.0F;
inline constexpr float kMinFilterQ             = 0.5F;
inline constexpr float kMaxFilterQ             = 10.0F;
inline constexpr float kDefaultFilterQ         = 0.70710678F; // Butterworth 1/sqrt(2)
inline constexpr float kMaxFilterModOctaves    = 8.0F;        // [-8.0, +8.0] octaves
inline constexpr float kMinFilterKeyTrack      = 0.0F;
inline constexpr float kMaxFilterKeyTrack      = 2.0F;

enum class FilterMode : std::uint8_t {
    LowPass = 0,
    HighPass = 1,
    BandPass = 2,
};

enum class FilterErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    NonFinite,
};

struct VoiceFilterConfig final {
    bool enabled{false};
    FilterMode mode{FilterMode::LowPass};
    float cutoff_hz{kDefaultFilterCutoffHz};
    float resonance_q{kDefaultFilterQ};
    float velocity_to_cutoff_oct{0.0F};
    float envelope_to_cutoff_oct{0.0F};
    float key_track{0.0F};
};
```

**Unconditional entry validation (mirrors `DSP-002` F-05 contract):**
- `render_active_voices_block()` validates `filter_config` **at entry** (before clearing outputs, mutating cursors/filter states, or returning early for zero frames/voices), even when `enabled == false`.
- Rejects unknown `FilterMode` enum values and non-finite / out-of-range parameters → `PlaybackErrorCode::InvalidFilterConfig` (and `RenderErrorCode::InvalidConfig` in `offline_renderer.cpp`).
- When `filter_config.enabled == true`, require `filter_states.size() == engine.max_voices()`; otherwise return `PlaybackErrorCode::InvalidBufferSize`.
- Non-finite filter input, integrator state (`ic1eq`, `ic2eq`), or output returns `PlaybackErrorCode::NonFiniteOutput`.

### Decision E — Coefficient Update Strategy (Locked)
- Compute modulation (`mod_oct`, `fc_target`) and TPT coefficients (`g`, `k`, `a1`, `a2`, `a3`) **per sample** from the actual per-sample cutoff frequency, with **no** extra one-pole cutoff smoother.
- `VoiceFilterConfig` remains constant during a single render session. Future live-host parameter automation is deferred to a separate milestone.
- Performance optimization (if warranted) will be decided solely from standalone benchmark measurements (Section 11).

---

## 7. Real-Time Safety & Memory Analysis

- **Zero heap allocation, zero mutexes, zero file I/O, zero `std::string`, zero platform APIs** inside the render callback.
- **Memory:** `sizeof(VoiceFilterState) == 40 B` → `2.5 KiB` (`64` voices) / `20 KiB` (`512` voices), allocated once off-RT in `offline_renderer.cpp`.
- **`SampleCursor`:** Remains **exactly `48` bytes** on 64-bit targets.
- **Bypass cost (`enabled == false`):** Single branch outside the per-sample loop → **zero** filter arithmetic and **0-ULP bit-exact** parity with `DSP-002` and KSE-005 golden WAVs.

---

## 8. Complete Proposed File / API Impact Table

| File | Action | Reason |
|---|---|---|
| `include/kestrel/filter_svf.hpp` | **New** | Leaf portable header: `FilterMode`, `FilterErrorCode`, `VoiceFilterConfig`, `SvfChannelState`, `VoiceFilterState` (`40` B, `std::uint64_t voice_id`, `static_assert`s), constants, `validate_filter_config()`, `compute_target_cutoff_hz()`, `process_svf_sample()`. |
| `src/filter_svf.cpp` | **New** | Portable C++20 per-sample TPT/ZDF SVF implementation, validation, denormal flush, non-finite input/state/output checks. |
| `include/kestrel/sample_cursor.hpp` | Modify | `#include "kestrel/filter_svf.hpp"`; `static_assert` `VoiceFilterState::voice_id` matches `kestrel::VoiceId`; append `InvalidFilterConfig` to `PlaybackErrorCode`; add defaulted trailing `filter_states = {}` and `filter_config = {}` to `render_active_voices_block()`. Keep `SampleCursor` 48 bytes. |
| `src/sample_cursor.cpp` | Modify | Unconditional entry validation; per-slot `VoiceFilterState` clear on `current_id == 0U` observed at block entry and reset on `VoiceId` change; insert SVF **before** gain, envelope, and pan when `enabled == true`; map `FilterErrorCode` to `PlaybackErrorCode`; leave disabled path untouched. |
| `include/kestrel/offline_renderer.hpp` | Modify | Direct `#include "kestrel/filter_svf.hpp"`; append `VoiceFilterConfig filter_config{};` as last member of `OfflineRenderConfig`. |
| `src/offline_renderer.cpp` | Modify | Validate `config.filter_config`; allocate `std::vector<VoiceFilterState>(engine.max_voices())` once off-RT; pass span & config into `render_active_voices_block()`. |
| `CMakeLists.txt` | Modify | Add `src/filter_svf.cpp` to `kestrel_core`; register **18th CTest suite** `kestrel_filter_svf_tests`. |
| `tests/filter_svf_tests.cpp` | **New** | Complete deterministic test suite (`SVF-01`–`SVF-18`, including `SVF-07b`, `SVF-14a`, `SVF-14b`). |
| `tests/offline_renderer_tests.cpp` | Modify | `OfflineRenderConfig::filter_config` forwarding & `InvalidConfig` checks. |
| `tests/sample_cursor_tests.cpp` | Modify | Entry validation & missing-span (`InvalidBufferSize`) check. |
| **Untouched** | — | `instrument_manifest.*`, `zone_selector.*`, `voice_engine.*`, `resampler_table.*`, `golden_reference_tests.cpp`, `extended_listening_tests.cpp`, `windowed_sinc_tests.cpp`, `velocity_curve_tests.cpp`, `.github/workflows/ci.yml`, `docs/ROADMAP.md`. |

---

## 9. Deterministic Test Matrix (`tests/filter_svf_tests.cpp`, 18th CTest Suite)

All tests use deterministic synthetic signals; existing KSE-005 golden reference fixtures are never modified.

| ID | Test Case | Exact Acceptance Criterion |
|---|---|---|
| `SVF-01` | `LowPass` response vs. exact digital TPT-SVF `|H_LP(f)|` (`Q = 1/√2`, `fc = 1 kHz`) | Steady-state magnitude within `±0.25 dB` of exact formula at `100`, `500`, `1,000` (`-3.0103 dB`), `2,000`, `4,000`, and `8,000 Hz`. |
| `SVF-02` | `HighPass` response vs. exact digital TPT-SVF `|H_HP(f)|` (`Q = 1/√2`, `fc = 1 kHz`) | Steady-state magnitude within `±0.25 dB` of exact formula across `100 Hz–16 kHz`. |
| `SVF-03` | `BandPass` peak-normalized response (`k * v1`, `fc = 1 kHz`, `Q = 2.0`) | Peak gain at `fc = 1,000 Hz` is `0.0 dB ± 0.1 dB`; magnitude matches exact `|H_BP(f)|` within `±0.25 dB`; digital `-3.0103 dB` crossings match `f- = 781.21 Hz` and `f+ = 1,279.61 Hz` within `±2.0 Hz` (`|H_BP(f±)|` within `-3.0103 ± 0.15 dB`). |
| `SVF-04` | Impulse & sine-wave steady-state behavior | Finite decaying impulse response; steady-state sine has DC offset `< 1e-6` and zero drift. |
| `SVF-05` | Cutoff boundaries (`20.0 Hz` and `21,600.0 Hz`) | Stable, finite output; `LP` attenuates `10 kHz` relative to `20 Hz` at `fc = 20 Hz`; `HP` attenuates `20 Hz` relative to `10 kHz` at `fc = 21.6 kHz`. |
| `SVF-06` | `Q` range (`0.5`, `0.7071`, `2.0`, `10.0`) | Finite bounded output at all `Q`; for `LP`/`HP`, `|H(fc)|` matches `Q` within `±0.25 dB`; for `BP`, peak gain at `fc` remains `0.0 dB ± 0.1 dB` across all `Q`. |
| `SVF-07` | Resonance stability (`48,000` frames at `Q = 10.0`, `fc = 20 Hz` & `21,600 Hz`, unit-amplitude sine at resonant peak + unit impulse) | Sine frequencies set to exact theoretical digital resonant peaks: `LP` `19.950 Hz` / `21,594.076 Hz`, `HP` `20.050 Hz` / `21,605.910 Hz`, `BP` `20.000 Hz` / `21,600.000 Hz` (`LP`/`HP` theoretical peak `10.012523` / `+20.011 dB`). Zero `NaN`/`Inf`; steady-state sine peak `≤ 10.5` (`LP`/`HP`) and `≤ 1.05` (`BP`). Impulse decay measured with non-overlapping moving-window RMS over final quarter `[36,000, 48,000)`: `fc = 21,600 Hz` uses `1,024`-sample windows (final window RMS `< 0.01 × peak`); `fc = 20 Hz` uses cycle-aligned `2,400`-sample (`50 ms`) windows (`5` consecutive windows, each RMS strictly less than the previous window). |
| `SVF-07b` | Cutoff-modulation stress test (`Q = 10.0`, `48,000` frames) | Exercises allowed modulation depths (`velocity_to_cutoff_oct = ±8.0`, `envelope_to_cutoff_oct = ±8.0`, `key_track = 2.0`) forcing repeated clamping at both `20.0 Hz` and `21,600.0 Hz` boundaries with unit-amplitude synthetic sine input; zero `NaN`/`Inf`, zero blow-up, all output samples bounded finite. |
| `SVF-08` | Velocity-to-cutoff modulation (`vel = 1, 64, 127`, `±4.0` oct) | Target `fc` matches `cutoff_hz * 2^(vel_oct * vel / 127)` within `1e-3 Hz` (pre-clamp). |
| `SVF-09` | Envelope-to-cutoff modulation & envelope-zero output (`A/D/S/R`) | Cutoff tracks `env_span[f]` across all stages; when `env_span[f] == 0.0F`, final post-envelope voice output is **exact `0.0F`** even while SVF integrator states may hold decaying finite energy. |
| `SVF-10` | Key tracking relative to `zone.root_key` (`key_track = 0.0, 0.5, 1.0`) | `+12 st` above `root_key` doubles `fc` at `key_track = 1.0`, leaves `fc` unchanged at `0.0` (within `1e-3 Hz`). |
| `SVF-11` | Mono & stereo channel independence | Stereo L impulse with silent R leaves R **exact `0.0F`** (zero L→R bleed); mono pre-pan filtering produces outputs identical to `filtered_mono * mono_gain_l/r`. |
| `SVF-12` | `VoiceId` replacement & hard-cut voice steal | High-`Q` (`Q = 10.0`) ringing voice stolen by new note immediately resets `ic1eq == 0.0`, `ic2eq == 0.0`, and `voice_id = new_id`; replacement voice with zero-input buffer produces **exact `0.0F`** (zero residual ringing). |
| `SVF-13` | State initialization & idle clear at render-block entry (`R2-01`) | Default-constructed `VoiceFilterState` has `voice_id == 0U`, `ic1eq == 0.0`, `ic2eq == 0.0`. After a voice transitions to `Idle`, invoking the next `render_active_voices_block()` (which observes `current_id == 0U` at slot entry) clears `voice_id == 0U`, `ic1eq == 0.0`, and `ic2eq == 0.0`. *(Clearing is **not** claimed to happen asynchronously before that block call.)* |
| `SVF-14a` | Filter-level block-partition invariance (`R2-02`) | Direct `process_svf_sample()` calls partitioned into chunks of `64`, `128`, and `512` samples with identical input and cutoff sequences match **exact `0` ULP**. |
| `SVF-14b` | End-to-end renderer block-partition invariance (`R2-02`) | Calling `render_active_voices_block()` / `offline_renderer` with identical input samples, envelope sample sequences, note events, event timing, and initial states for block sizes `64`, `128`, and `512` matches **exact `0` ULP** (verifies full pipeline partition invariance, not solely filter math). |
| `SVF-15` | Denormal & non-finite handling | Sub-`1e-30` integrator states flush to exact `0.0`; injected `NaN`/`Inf` in **input** or directly in **`ic1eq`/`ic2eq`** returns `PlaybackErrorCode::NonFiniteOutput`. |
| `SVF-16` | Zero RT allocations & ABI | `ScopedNoAllocations` confirms `0` allocations; `static_assert` verifies `sizeof(SampleCursor) == 48`, `sizeof(VoiceFilterState) == 40`, trivial copy/destruct, standard layout, and `VoiceFilterState::voice_id` type equivalence with `kestrel::VoiceId`. |
| `SVF-17` | Disabled-filter 0-ULP bit-exact regression | `filter_config.enabled = false` matches pre-DSP-003 output **bit-for-bit (`0` ULP)** across `Linear`, `CubicHermite4`, `WindowedSinc32`, and `DSP-002` velocity curves. |
| `SVF-18` | Golden manifest regression | All `24` KSE-005 golden WAVs unchanged (`golden_manifest.json` SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`). |

---

## 10. Human Listening Test Plan (Extended Harmonic-Rich Fixtures, `8–12 s+`, `R2-05`)

Use a **synthetic band-limited sawtooth / additive harmonic tone** (harmonics up to `18 kHz`, zero proprietary assets, **never** constant-DC fixtures). Emit `48 kHz` stereo float32 WAVs.

**Matched-loudness & peak-ceiling protocol:**
- **Nominal RMS target:** `-18.0 dBFS` RMS.
- **Hard peak ceiling:** `-1.0 dBFS` true sample peak (never exceeded).
- **Matched A/B loudness tolerance:** `±0.2 dB` RMS between compared files when the `-1.0 dBFS` ceiling does not constrain gain.
- **Ceiling-priority rule:** If normalizing to `-18.0 dBFS` RMS would push peak above `-1.0 dBFS`, cap gain so peak equals `-1.0 dBFS` and report the actual achieved RMS for both files in the listening manifest.

| Pair | Duration | Exact Timing | Comparison | Level Mode | Audible Focus |
|---|---:|---|---|---|---|
| **LF-1 — Static Filter Modes** | `10.0 s` (`480,000` frames) | `2 × 5.0 s` notes (`note_on` `0.0 s`, `note_off` `4.5 s`; `note_on` `5.0 s`, `note_off` `9.5 s`) | `Bypass` vs `LP (1 kHz, Q=0.707)` vs `HP (1 kHz, Q=0.707)` vs `BP (1 kHz, Q=2.5)` | Matched (`-18 dBFS` nominal RMS, `-1 dBFS` hard ceiling, `±0.2 dB` tolerance) | Clear brightness cut (LP), low-end removal (HP), focused resonant band (BP); zero clicks or distortion. |
| **LF-2 — Envelope Cutoff Sweep** | `12.0 s` (`576,000` frames) | `note_on` at `0.0 s` (frame `0`); `A = 2.0 s` (`[0.0, 2.0)`), `D = 3.0 s` (`[2.0, 5.0)`), `S = 0.3` hold `[5.0, 9.0)`, **`note_off` at `9.0 s` (frame `432,000`)**, `R = 2.5 s` (`[9.0, 11.5)`), silence pad `[11.5, 12.0)` (`24,000` frames) | `Bypass` vs `LP (300 Hz, env=+4.0 oct, Q=2.0)` | Matched (`-18 dBFS` nominal RMS, `-1 dBFS` hard ceiling, `±0.2 dB` tolerance) | Smooth, zipper-free filter opening during attack, closing during decay, and clean resonant tail attenuated by the post-SVF envelope during release. |
| **LF-3 — Velocity-to-Cutoff** | `12.0 s` (`576,000` frames) | `4 × 3.0 s` notes (`vel = 24, 64, 100, 127` at `0.0, 3.0, 6.0, 9.0 s`; `note_off` `+2.5 s`) | `LP (400 Hz, vel=+4.0 oct)` vs `Bypass` | Native + matched copies (`-1 dBFS` hard ceiling) | Brighter harmonic content as velocity rises (not just louder). |
| **LF-4 — Key Tracking** | `10.0 s` (`480,000` frames) | `4 × 2.5 s` notes (`C3, C4, C5, C6` at `0.0, 2.5, 5.0, 7.5 s`; `note_off` `+2.2 s`) | `key_track = 0.0` vs `key_track = 1.0` (`LP 500 Hz` @ `C4`) | Matched (`-18 dBFS` nominal RMS, `-1 dBFS` hard ceiling, `±0.2 dB` tolerance) | Fixed timbre darkening high notes (`0.0`) vs consistent brightness across octaves (`1.0`). |

---

## 11. Standalone Performance Benchmark Plan (Separate from CTest)

- Dedicated benchmark harness compiled in `Release` **outside CTest** (not registered in `add_test`).
- Full `render_active_voices_block()` path @ `48,000 Hz`, `2.0 s` audio/trial, median of `5` trials after `1` warmup.

| `engine.max_voices()` Capacity | Active Voice Counts | Block Sizes | Asset Channels | Filter Mode | Envelope Modulation (`env_to_cutoff_oct`) |
|---:|---|---|---|---|---|
| `64` | `{1, 16, 64}` | `{64, 128, 512}` | `{mono, stereo}` | `{disabled, LP enabled}` | `{0.0 (disabled), +4.0 (enabled)}` |
| `512` | `{1, 16, 64, 256, 512}` | `{64, 128, 512}` | `{mono, stereo}` | `{disabled, LP enabled}` | `{0.0 (disabled), +4.0 (enabled)}` |

- Required metadata: OS, CPU, architecture, exact compiler version, Release flags, median `ns/frame/voice`, `RTF`, and `VoiceFilterState` memory (`40 B/voice` → `2.5 KiB` @ `64`, `20 KiB` @ `512`).
- *No CPU timing estimates or fabricated benchmark numbers are included in this design-only report.*

---

## 12. Dependency Graph, Risks & Remaining Limitations

### Corrected Dependency Graph
```text
DSP-001 (Interpolation) ─┐
DSP-002 (Velocity Gain) ─┴─► DSP-003 (Per-Voice SVF & Modulation) ──► DSP-004 (Bus Routing + Per-Group/Bus SVF) ──► DSP-005 (EQ/Comp) ──► DSP-006 (Convolution)
```
`DSP-003` does **NOT** depend on `DSP-004`; per-group/per-bus filtering stays cleanly deferred to `DSP-004`.

### Risks & Honest Remaining Limitations
1. **High-Q gain peak at `Q = 10.0`:** `LP`/`HP` peak near `+20.011 dB` (`10.012523×`) when driven at the resonant peak; float32 pass-through preserves over-unity values without clamping, so listening fixtures must enforce the `-1.0 dBFS` hard peak ceiling.
2. **Per-sample transcendental CPU cost:** `DSP-003` uses exact per-sample `std::exp2` + `std::tan` for correctness and block-size invariance. Actual overhead on desktop (and future Android `KSE-009` targets) is not yet measured; optimization is deferred until benchmark data exists.
3. **No binary ABI stability guarantee:** Appending `filter_config` to `OfflineRenderConfig` and trailing defaulted parameters to `render_active_voices_block()` preserves source compatibility after recompilation only, not precompiled binary ABI compatibility.
4. **Session-static filter parameters:** `VoiceFilterConfig` is immutable for a single render session; live-host parameter automation smoothing is deferred.
5. **No manifest / per-zone / per-group config yet:** All voices in a render share the API-level `VoiceFilterConfig` (while retaining per-voice state, velocity, envelope, and key tracking). Manifest JSON overrides are deferred.
6. **Deferred idle-slot clearing:** `VoiceFilterState` is cleared on the next `render_active_voices_block()` call observing `current_id == 0U`, not asynchronously when `VoiceEngine` transitions a slot to `Idle`.
7. **Open design decisions:** **None.** All design decisions are closed for `DSP-003` pending formal user acceptance.

---

## 13. Proposed Implementation Sequence (After Formal Acceptance Only)
1. Add `include/kestrel/filter_svf.hpp` and `src/filter_svf.cpp` (with `40`-byte `VoiceFilterState` and `static_assert`s).
2. Wire `#include "kestrel/filter_svf.hpp"`, `VoiceId` type-equivalence `static_assert`, `VoiceFilterState` span, and `VoiceFilterConfig` into `sample_cursor.hpp/.cpp` and `offline_renderer.hpp/.cpp`.
3. Register `kestrel_filter_svf_tests` (`18th` suite) in `CMakeLists.txt` and implement `SVF-01`–`SVF-18` (including `SVF-07b`, `SVF-14a`, `SVF-14b`).
4. Verify Windows MSVC Release (`18/18`), WSL2 GCC/Clang Release (`18/18`), standalone header compilation checks, `golden_manifest.json` SHA-256 unchanged, and run standalone full-renderer benchmark (Section 11).
5. Generate extended `LF-1`–`LF-4` listening WAVs for user review.

---

**Workflow gate:** Strictly **DESIGN ONLY (Revision R2)**. No C++ source, header, test, CMake, CI, golden-file, `ROADMAP.md`, official design doc, build, commit, push, PR, approval, or merge action has been performed.

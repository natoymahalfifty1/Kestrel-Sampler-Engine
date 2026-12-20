# KSE-006 — Playback Quality & DSP Design and Architecture Plan

**Status:** `DESIGN ONLY — Proposed for Independent Review`
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`
**Starting branch / commit:** `main` @ `1ff3a868e217df3b2e2e0e367a0e1d624c5705f9` (merged PR #21, KSE-005 IMP-011)
**Scope restriction:** Strictly design and architecture audit. Zero C++ source, test, CMake, CI, or `ROADMAP.md` changes. No third-party DSP dependencies. No proprietary Synthage/Kontakt assets. No live Windows/Android host work.

---

## 1. Executive Summary

KSE-005 established a deterministic, zero-allocation, portable C++20 offline rendering pipeline with verified golden references (`15/15` CTest suites, `24` golden WAVs, `11` extended listening WAVs, and passing human listening tests).

This audit identifies **five concrete playback-quality and DSP gaps** between KSE-005 and a production multisample instrument engine:

1. **Two-point linear interpolation only** (`src/sample_cursor.cpp`), producing measurable high-frequency rolloff and aliasing under upward transposition.
2. **No velocity-to-amplitude scaling or velocity curve** (`note_on_velocity` is captured in `VoiceSnapshot` but used only for discrete zone selection).
3. **No filter or filter-modulation infrastructure** (zero per-voice/per-group filter state, cutoff, resonance, or modulation targets).
4. **Unused bus routing metadata** (`GroupDefinition::output_bus` defaults to `"bus_1"` in `include/kestrel/instrument_manifest.hpp` but is ignored; all voices sum directly into a single stereo pair).
5. **No insert/send DSP effects** (no EQ, compressor, or convolution reverb; intentional no-clamping float32 pass-through preserved by `G10`).

**Recommended first milestone:** **`DSP-001` — Selectable Interpolation Quality** (keeping `Linear` as the explicit default to preserve 100% bit-exact KSE-005 golden regression stability, while adding `CubicHermite4` and evaluating `WindowedSinc` behind controlled A/B renders and listening tests).

---

## 2. Current Architecture Audit & Implementation Inventory

### 2.1 Verified File Inventory

| Component | Files | Current Responsibility |
|---|---|---|
| Core buffer | `include/kestrel/audio_buffer.hpp`, `src/audio_buffer.cpp` | Planar mono/stereo float buffer, `make_empty()`, bounds-checked `channel_data()`. |
| Manifest | `include/kestrel/instrument_manifest.hpp`, `src/instrument_manifest.cpp` | `schema_version = 1`, `GroupDefinition` (`id`, `name`, `articulation`, `gain_db`, `pan`, `output_bus{"bus_1"}`), `ZoneDefinition` (`key/vel` ranges, `root_key`, `gain_db`, `tuning_cents`, `pan`, `sample_start/end`, `loop`). |
| Zone selection | `include/kestrel/zone_selector.hpp`, `src/zone_selector.cpp` | Heap-backed `ZoneSelector` and arena-backed `BoundedZoneSelector`; discrete velocity-layer matching and articulation routing. |
| Sample bank | `include/kestrel/sample_bank.hpp`, `src/sample_bank.cpp` | Immutable off-RT decoded planar float32 assets + `ZoneAssetBinding` metadata inside `BoundedArena`. |
| Voice engine | `include/kestrel/voice_engine.hpp`, `src/voice_engine.cpp` | Fixed pools (`max_voices`), `VoiceId` (`1..UINT64_MAX`), ADSR + one-shot Release envelopes, CC64 sustain, deterministic oldest-first voice stealing (hard-cut), `slot_voice_id()`, `advance_slot_envelope()`. |
| Sample cursor & playback | `include/kestrel/sample_cursor.hpp`, `src/sample_cursor.cpp` | Exact 48-byte `SampleCursor` (64-bit), fixed `48,000 Hz` output contract, constant-power mono pan, stereo balance pan, 2-point linear interpolation, O(1) `std::fmod` loop wrap, flat stereo accumulation. |
| Offline renderer | `include/kestrel/offline_renderer.hpp`, `src/offline_renderer.cpp` | Deterministic block loop (`block_size` default `128`, max `4096`), EOT sustain/release sequence, `render_midi_to_buffer()` / `render_midi_to_wav_file()`, `RenderReport`. |
| Audio analysis | `include/kestrel/audio_analysis.hpp`, `src/audio_analysis.cpp` | Peak, RMS, dBFS (`-144 dBFS` floor), crest factor, clipping (`|x| > 1.0F`), deterministic radix-2 FFT, band energies, spectral centroid. |
| Golden & listening baselines | `tests/golden_reference_tests.cpp`, `tests/extended_listening_tests.cpp` | `24` golden WAVs (`golden_manifest.json` SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`) + `11` extended listening WAVs (`Pairs 3–7`). |

### 2.2 Interpolation & Resampling Audit (`src/sample_cursor.cpp`)
- `phase_increment` (`lines 109–112`) is computed once per voice start:
  `phase_increment = (asset.sample_rate / 48000.0) * exp2((semitone_offset + tuning_cents / 100.0) / 12.0)`
- `lerp_channel_sample()` (`lines 64–79`) performs **2-point linear interpolation** in `double`, then narrows to `float`:
  `y = s0 + frac * (s1 - s0)`
- Loop wrapping (`lines 243–256`) uses O(1) `std::fmod(pos - loop_start, loop_len)` and wraps `idx1` from `loop_end_frame - 1` back to `loop_start_frame`.
- Non-looping playback (`lines 280–286`) clamps `idx1` to `idx0` at `effective_end - 1` (hold-last-sample).
- **Limitations:**
  - Linear interpolation acts as a weak sinc² low-pass (attenuates high frequencies near Nyquist when transposing slightly, while leaking strong imaging/aliasing lobes under upward pitch shifts).
  - No multi-tap boundary helper exists for 4-point or N-point kernels across `sample_start`, `effective_end`, or `loop_start_frame..loop_end_frame`.
  - Output rate is fixed at `48,000 Hz` (`kOfflineOutputSampleRate`).
  - No anti-aliasing pre-filter or mip-mapped/band-limited sample tables exist for extreme upward transposition (e.g., `+37 st` / `+48 st`).
  - `SampleCursor` is locked to `sizeof == 48` on 64-bit targets via `static_assert` (`include/kestrel/sample_cursor.hpp:37-39`), so per-voice DSP state must live in a separate bounded parallel array (not inside `SampleCursor`).

### 2.3 Velocity Response & Filter Modulation Audit
- `VoiceSlot::note_on_velocity` and `VoiceSnapshot::note_on_velocity` (`include/kestrel/voice_engine.hpp:149, 246`) already exist and are preserved for the lifetime of each voice.
- However, `initialize_sample_cursor()` (`src/sample_cursor.cpp:113-114`) computes:
  `linear_gain = pow(10.0F, (zone_gain_db + group_gain_db) / 20.0F)`
  It **does not** apply velocity-to-amplitude scaling. Velocity currently affects only discrete zone selection.
- **Filter modulation:** Zero filter state, zero filter coefficients, zero cutoff/resonance fields, and zero modulation matrix entries exist anywhere in `include/kestrel/` or `src/`.

### 2.4 Routing Architecture Audit
- `GroupDefinition::output_bus` (`include/kestrel/instrument_manifest.hpp:65`) defaults to `"bus_1"`, and `ZoneSelector` / `BoundedZoneSelector` preserve group definitions, **but**:
  - `VoiceZoneSnapshot` carries only `group_index`, `group_gain_db`, and `group_pan` (no bus index).
  - `render_active_voices_block()` accumulates every active voice straight into a single stereo pair (`out_left`, `out_right`).
  - There is no bus mixer, send matrix, per-instrument submix, or master DSP stage.

### 2.5 Real-Time Safety & Memory Ownership Audit
- All per-block rendering functions (`slot_voice_id()`, `advance_slot_envelope()`, `initialize_sample_cursor()`, `render_active_voices_block()`) are strictly **`noexcept`**, **allocation-free**, **lock-free**, and operate on caller-owned `std::span` buffers.
- No global mutable state or platform API calls exist in `kestrel_core`.
- Offline rendering and future live playback share the exact same block-render path.
- Any KSE-006 additions **must** preserve:
  - Fixed-capacity pre-allocated state pools (allocated off-RT during `create()` / setup).
  - Bounded O(`max_voices × block_size`) / O(`num_buses × block_size`) callback work.
  - Zero allocations, zero mutexes, zero file I/O, and zero `std::string` usage in the render loop.
  - Explicit `non-finite` checks at stage boundaries.

---

## 3. Identified Technical Gaps

| Gap ID | Area | Current State | Impact |
|---|---|---|---|
| G-DSP-1 | Interpolation / Resampling | 2-point linear only | High-frequency droop & audible aliasing on pitched/transposed samples (e.g., `G04`, `G11`). |
| G-DSP-2 | Velocity Dynamics | Zone selection only | Single-layer or sparse-layer instruments lack continuous velocity amplitude dynamics. |
| G-DSP-3 | Voice/Group Filtering | None | Cannot shape timbre by velocity, key tracking, or envelope; no brightness control. |
| G-DSP-4 | Bus & Master Routing | Flat stereo sum; `output_bus` unused | Prevents per-group/per-bus EQ, compression, reverb sends, and multi-instrument mixing. |
| G-DSP-5 | Insert / Send Effects | None | No EQ, compressor, or convolution reverb. |
| G-DSP-6 | Click Mitigation | Hard-cut voice steal | Audible discontinuity on forced voice steal (`G10`). *(Keep hard-cut as selectable/baseline policy for regression tests.)* |

---

## 4. Interpolation & Resampling Evaluation

| Method | Taps / Frame | Relative CPU Cost | Passband Flatness & Stopband Aliasing | Loop-Boundary Complexity | RT Suitability |
|---|---:|---|---|---|---|
| **2-point Linear** (current) | 2 | 1× (baseline) | High-freq rolloff; poor imaging rejection (`-15` to `-30 dB` typical on upper octaves) | Trivial (`idx0`, `idx1`) | Excellent (baseline) |
| **4-point Cubic Hermite (Catmull-Rom)** | 4 | ~2–3× | Lower passband droop and smoother derivative than linear; **NOT sufficient anti-aliasing alone for `phase_increment > 1.0`** | Low (4-tap wrap helper across loop/bounds) | **Excellent** — zero tables, branch-predictable, tiny register footprint |
| **4-point Lagrange** | 4 | ~2–3× | Slightly better LF passband than Hermite, worse aliasing/oscillation near discontinuities; **NOT sufficient anti-aliasing alone for `phase_increment > 1.0`** | Low | Good, slightly less smooth than Hermite for audio |
| **Windowed Sinc (Polyphase FIR, 16-tap, 256 phases)** | 16–32 | ~8–16× | Near-transparent passband; strong aliasing rejection when cutoff scales with `phase_increment` (`-60` to `-90 dB` target) | Medium (multi-tap wrap + pre-computed off-RT table) | Good for high-quality/offline mode; higher cache pressure on mobile/Android |

**Engineering assessment:**
- **Do not** replace `Linear` silently — keep `InterpolationMode::Linear` as the default for backward compatibility and exact KSE-005 golden reference reproduction (`G01`–`G13`).
- **`CubicHermite4`** is a worthwhile first real-time upgrade for reconstruction smoothness and zero table memory (0 extra heap bytes), **but it does not eliminate aliasing when `phase_increment > 1.0`** (large upward pitch transposition or downsampling). It must not be described or marketed as an anti-aliasing solution by itself.
- **`WindowedSinc16`** (fixed-phase polyphase table computed once off-RT with phase-increment-aware cutoff) is the required candidate for genuine alias suppression in high-quality/offline playback, evaluated quantitatively with separate interpolation-error and alias-rejection measurements plus controlled matched-loudness A/B listening tests.

### 4.1 Distinction Between Interpolation, Anti-Aliasing, SRC, and Pitch Transposition

These four concepts are distinct and must remain explicitly separated in APIs, documentation, and test metrics:

1. **Interpolation quality:** How accurately intermediate values are reconstructed between discrete stored source samples at fractional index positions (measured primarily for `phase_increment <= 1.0`, e.g., passband flatness and waveform reconstruction SNR).
2. **Anti-alias filtering:** Attenuating source-signal energy that would fold above the output Nyquist frequency (`f_out_nyq = output_sample_rate / 2`) when stepping through the source faster than one sample per output frame (`phase_increment > 1.0`). Higher-order polynomial interpolators (such as Cubic Hermite) do **not** provide a sharp stopband cutoff at `f_out_nyq`.
3. **Sample-rate conversion (SRC):** Mapping the stored asset timebase to the engine output timebase via `src_ratio = asset.sample_rate / output_sample_rate` (currently fixed `output_sample_rate = 48,000 Hz`).
4. **Pitch transposition:** Shifting perceived pitch via `pitch_ratio = exp2((semitone_offset + tuning_cents / 100.0) / 12.0)`. The combined source-sample step per output frame is `phase_increment = src_ratio * pitch_ratio`.

### 4.2 Proposed Windowed-Sinc / Polyphase Filter Specification (Pre-Implementation)

Before implementing `WindowedSinc16`, the following design parameters are proposed for review:

- **Cutoff rule (phase-increment aware, pre-built immutable bands ONLY):**
  - Normalized cutoff frequency in cycles per source sample:
    `f_c = min(0.45, 0.45 / max(1.0, phase_increment))`
  - **Only supported real-time approach:** Pre-built **immutable cutoff-band polyphase tables** constructed once off-RT (e.g., bands at `1.0×, 1.5×, 2.0×, 3.0×, 4.0×`).
  - **Strictly prohibited in the real-time render callback:** Dynamic coefficient generation, table construction, heap allocation, or coefficient mutation of any kind.
  - **Band selection rule:** Using each voice's `phase_increment`, deterministically select the **next-higher safe cutoff band** (the smallest band ratio `B >= phase_increment`; for `phase_increment <= 1.0`, select the `1.0×` band).
  - **Behavior when `phase_increment > 4.0×` (exceeds maximum supported band):** Deterministically clamp selection to the highest pre-built band (`4.0×`) with zero allocation and no fallback to dynamic coefficient generation, documenting reduced stopband anti-aliasing protection above `4.0×` (an optional strict validation mode may reject unsupported ratios off-RT when configuring a voice/asset).
- **Tap count:** `kSincTaps = 16` symmetric taps per phase (even count, centered on fractional offset `μ ∈ [0, 1)`). A future `32`-tap tier may be evaluated separately if stopband rejection proves insufficient.
- **Phase count:** `kSincPhases = 256` uniformly spaced fractional phases over `[0, 1)` (nearest-phase selection initially, with linear interpolation between adjacent phases documented as an optional refinement if phase-quantization noise is measurable).
- **Window function:** 4-term **Blackman-Harris** window (zero tuning parameters, ~`-92 dB` peak sidelobe in the continuous ideal case; actual in-band attenuation depends on tap count and transition width).
- **Coefficient normalization:** Each phase `p ∈ [0, kSincPhases)` is computed in `double` as `h_p[k] = w(x_k) * 2 * f_c * sinc(2 * f_c * x_k)` and **explicitly normalized so `Σ h_p[k] == 1.0`** before narrowing to `float`, guaranteeing unity DC gain and preventing amplitude modulation across fractional phases.
- **Boundary behavior:**
  - **Looped playback (`loop_enabled == true`):** Every tap index wraps modulo `loop_len` inside `[loop_start_frame, loop_end_frame)` for any `loop_len >= 1`.
  - **Non-looping playback (`loop_enabled == false`):** Out-of-range tap indices clamp to `[sample_start, effective_end - 1]`, matching KSE-005's non-loop end-hold convention while preserving unity DC gain across boundaries.

---

## 5. Should Interpolation/Resampling Be the First Milestone?

**YES — `DSP-001` should be the first implementation milestone.**

Technical justification:
1. **Smallest blast radius:** Touches only the playback kernel (`sample_cursor` + optional config enum on `OfflineRenderConfig`). Zero manifest schema changes, zero routing refactors, zero new `VoiceEngine` state.
2. **Direct baseline comparison:** `G04` (`+12 st` octave) and `G11` (`+37 st` / `+48 st` short loops) already provide deterministic FFT/spectral reference fixtures to quantify aliasing reduction immediately.
3. **Establishes the KSE-006 A/B evaluation workflow:** Builds the reusable benchmark + matched-loudness A/B render pattern before introducing stateful DSP (filters, compressor, convolution).
4. **Zero risk to KSE-005:** Defaulting to `InterpolationMode::Linear` keeps all 24 golden WAVs byte-for-byte identical.

---

## 6. Proposed KSE-006 Phased Implementation Sequence

### DSP-001 — Selectable Interpolation Quality (`DSP-001a` and `DSP-001b`)
- **Sub-milestone split:**
  - **`DSP-001a`:** Implements `InterpolationMode::Linear` (default, preserving KSE-005 bit-exactness) and `InterpolationMode::CubicHermite4` (zero extra table memory, improved reconstruction smoothness).
  - **`DSP-001b`:** Separately evaluates and implements `InterpolationMode::WindowedSinc16` using the pre-built immutable cutoff-band tables specified in Section 4.2, **subject to spectral and per-voice CPU benchmark results**.
- **Objective & scope:** Introduce explicit `InterpolationMode`, bounded multi-tap loop/edge indexing, and opt-in selection in `OfflineRenderConfig`.
- **Dependencies:** KSE-005 IMP-007 through IMP-011.
- **Likely affected files/APIs:**
  - `include/kestrel/sample_cursor.hpp`, `src/sample_cursor.cpp` (keep `SampleCursor` 48 bytes; add overload or optional `InterpolationMode` parameter).
  - `include/kestrel/offline_renderer.hpp`, `src/offline_renderer.cpp` (`OfflineRenderConfig::interpolation_mode{InterpolationMode::Linear}`).
  - New in `DSP-001b` only: `include/kestrel/resampler_table.hpp`, `src/resampler_table.cpp` (off-RT immutable cutoff-band table builder).
- **Data flow:** Off-RT creates optional immutable polyphase table (per Section 4.2) → RT reads `2` (`Linear`), `4` (`CubicHermite4`), or `16` (`WindowedSinc16`) wrapped taps per frame in `double` → finite-checked float output.
- **Risks & performance:** Multi-tap wrap edge cases (`loop_len < 4`, `loop_len < 16`, `frame_count < 16`, `sample_start > 0`). Fixed-band `WindowedSinc16` tables trade off memory (`bands × 256 × 16 × 4 B` = `16 KiB` per cutoff band) against stopband tightness. Benchmark `ns/frame/voice` separately from correctness tests.
- **Required tests:**
  - Bit-exact `Linear` regression on all 24 KSE-005 golden WAVs.
  - Impulse, DC unity, and sine continuity tests for `CubicHermite4` and `WindowedSinc16`.
  - **Frequency sweeps** (log chirp across `20 Hz–20 kHz`) comparing passband droop and folded aliasing across modes.
  - **High-frequency sine tests** at multiple pitch ratios (`phase_increment = 0.5×, 1.0×, 1.5×, 2.0×, 4.0×`, plus `+37 st` short loop).
  - **Passband and stopband measurements** reported separately from total error.
  - **Alias rejection measurements** (in `dBc` relative to fundamental, isolated from **interpolation-error / reconstruction SNR** results).
  - **Loop-boundary continuity** tests for short loops (`len = 1, 2, 3`) and standard periodic loops (`len = 128`).
  - **CPU benchmarks per active voice** (`ns/frame/voice` and `RTF`) executed separately from unit tests.
  - Matched-loudness A/B listening pair (user-reviewed).
- **Acceptance criteria:** Zero allocations in RT render; `0` regression diffs in `Linear` mode; separately reported interpolation-error and alias-rejection metrics with preserved reference renders; confirmed loop-boundary stability; clean Windows Release + Linux CI.

### DSP-002 — Velocity-to-Amplitude Response & Curves
- **Objective & scope:** Add explicit, opt-in velocity amplitude scaling (e.g., `VelocityCurve`: `Bypass` default for KSE-005 parity, `Linear`, `Power`/`Gamma`) applied at voice initialization in `sample_cursor`.
- **Dependencies:** `DSP-001` (or independent; low coupling).
- **Likely affected files/APIs:** `include/kestrel/sample_cursor.hpp`, `src/sample_cursor.cpp`, `include/kestrel/offline_renderer.hpp`.
- **Data flow:** `velocity_gain = curve(snapshot.note_on_velocity)` multiplied into `cursor.linear_gain` at voice init (`noexcept`, O(1)).
- **Risks & performance:** Negligible CPU (`1` gain multiply per voice start); must preserve `Bypass` default so KSE-005 `G05` stays unchanged.
- **Required tests:** Boundary velocities (`1`, `64`, `127`), monotonicity, `Bypass` bit-exactness, combined with `G05` velocity layers, plus listening check.
- **Acceptance criteria:** Monotonic response, exact analytic gain values within `1e-5`, zero RT allocation, Windows + Linux CI green.

### DSP-003 — Per-Voice State-Variable Filter (SVF) & Modulation *(Per-Group Deferred to DSP-004)*
- **Objective & scope:** Implement a portable, zero-allocation **Topology-Preserving Transform (TPT) / Zero-Delay Feedback (ZDF) SVF** (Lowpass/Highpass/Bandpass) with explicit separation between per-voice and per-group filtering:
  - **Included in `DSP-003` (first filter milestone): Per-voice filter only.**
    - State: bounded `std::span<VoiceFilterState>` array sized `max_voices`, parallel to `SampleCursor` (keeping `SampleCursor` strictly at `48` bytes). Reset immediately on `VoiceId` change.
    - Signal-chain position: `Sample Interpolation → Velocity/Zone/Group Gain → Envelope → Per-Voice SVF (smoothed cutoff from base + velocity + env + key tracking) → Pan → Accumulate`.
  - **Deferred to `DSP-004`: Per-group / per-bus filter.**
    - State: fixed-capacity array of `GroupFilterState` / `BusFilterState` (one stereo SVF state pair per group/bus, pre-allocated off-RT).
    - Signal-chain position: `Voices Summed per Group/Bus → Per-Group/Bus SVF → Aux Sends → Master Sum → Master Inserts`.
    - Deferred because per-group filtering requires the separate group/bus accumulation buffers introduced in `DSP-004` rather than flat stereo summing.
- **Dependencies:** `DSP-002` (per-voice); `DSP-004` (per-group).
- **Likely affected files/APIs:**
  - New: `include/kestrel/filter_svf.hpp`, `src/filter_svf.cpp`.
  - Additive optional filter params in `include/kestrel/instrument_manifest.hpp` (schema-compatible defaults: `enabled = false`).
  - Parallel `std::span<VoiceFilterState>` passed into the block render path.
- **Risks & performance:** Denormal safety (explicit flush-to-zero threshold `|x| < 1e-30F`), frequency clamping (`[20 Hz, 0.45 × sample_rate]`), resonance stability (`Q` clamped). CPU cost scales with active voices when enabled; `0` cost when bypassed.
- **Required tests:** Impulse/frequency response against analytic 2-pole Butterworth/SVF curves, stability at extreme cutoff/resonance, velocity-cutoff modulation check, denormal/non-finite check, zero-alloc RT verification, listening A/B test.
- **Acceptance criteria:** Exact cutoff/slope verification within documented dB tolerance, zero denormals/NaNs, bypassed bit-exactness, Windows + Linux CI green.

### DSP-004 — Group → Bus → Master Routing Matrix
- **Objective & scope:** Honor `GroupDefinition::output_bus` with a fixed-capacity bus table (e.g., `kMaxBuses = 8`, pre-allocated off-RT), per-bus gain/pan/mute, optional aux sends, and master stereo sum.
- **Dependencies:** `DSP-001`–`DSP-003`.
- **Likely affected files/APIs:**
  - New: `include/kestrel/bus_mixer.hpp`, `src/bus_mixer.cpp`.
  - Additive `bus_index` mapping in `BoundedZoneSelector` / `VoiceZoneSnapshot`.
  - `src/offline_renderer.cpp` accumulates each voice into its resolved bus scratch buffer, applies per-bus DSP, then sums into master.
- **Data flow:** Voices → `bus_buffers[0..N-1]` → per-bus inserts → aux sends → master buffer → master inserts → WAV/host output.
- **Risks & performance:** Scratch memory = `num_buses × 2 × block_size × sizeof(float)` (e.g., `8 × 2 × 4096 × 4 B = 256 KiB` worst-case, bounded & pre-allocated).
- **Required tests:** Multi-bus isolation, gain/pan summing equivalence to flat stereo when all groups map to `"bus_1"`, unknown bus rejection, zero-alloc RT verification.
- **Acceptance criteria:** Bit-exact equivalence for single-bus default; bounded pre-allocated scratch; clean CI.

### DSP-005 — Parametric EQ & Dynamics Compressor
- **Objective & scope:** Portable biquad parametric EQ (low-shelf, peaking, high-shelf, HPF/LPF; up to fixed `kMaxEqBands = 4` per bus/master) and stereo-linked feed-forward compressor (threshold, ratio, attack, release, soft knee, makeup gain).
- **Dependencies:** `DSP-004`.
- **Likely affected files/APIs:**
  - New: `include/kestrel/dsp_eq.hpp`, `src/dsp_eq.cpp`.
  - New: `include/kestrel/dsp_compressor.hpp`, `src/dsp_compressor.cpp`.
- **Data flow:** Inserted per-bus and/or on master inside the `DSP-004` mixer loop. Off-RT validates parameters; RT smooths gain/coefficients.
- **Risks & performance:** Coefficient update cost if unsmoothed or recomputed every sample (use block-rate or smooth-ramp updates); compressor attack/release time-constant accuracy at block boundaries.
- **Required tests:** Analytic EQ magnitude response at center/corner frequencies, bypass bit-exactness, compressor static transfer curve (`±0.2 dB`), step attack/release timing, stereo-link preservation, zero-alloc RT test, matched-loudness listening A/B.
- **Acceptance criteria:** Correct transfer/response curves, deterministic block-partition invariance, zero RT allocations, clean CI.

### DSP-006 — Partitioned Convolution Reverb
- **Objective & scope:** Zero-allocation real-time partitioned overlap-save stereo/true-stereo convolution reverb using an internal portable radix-2 FFT (no third-party libraries). IR loading, decoding, resampling to `48 kHz`, and FFT partitioning execute **strictly off-RT** on worker/setup threads and publish immutable `BoundedArena`-backed IR spectra.
- **Dependencies:** `DSP-004`, existing FFT math reference (`src/audio_analysis.cpp`).
- **Likely affected files/APIs:**
  - New: `include/kestrel/dsp_convolution.hpp`, `src/dsp_convolution.cpp`.
  - Shared internal FFT helper extracted from `src/audio_analysis.cpp` (preserving `audio_analysis` behavior).
- **Data flow:** Off-RT loads & partitions IR → immutable spectrum buffers → RT processes uniform (or dual-stage) partitions using pre-allocated FDL (frequency delay line) and overlap scratch buffers.
- **Risks & performance:** Highest CPU and memory footprint in KSE-006. Require hard IR length & partition-count caps (e.g., max `10 s` @ `48 kHz` = `480,000` frames). Must benchmark real-time factor (`RTF << 1.0`) separately from correctness tests.
- **Required tests:** Dirac impulse IR reproduces exact unit output (within float32 tolerance); short known IR matches direct time-domain convolution; tail decay completes cleanly; bounded memory & zero-alloc RT verification; block-size invariance; listening test with synthetic exponential-decay IR (zero proprietary IRs).
- **Acceptance criteria:** Exact match vs direct convolution, zero RT allocation, bounded memory ceiling enforced, documented CPU benchmark, clean CI.

---

## 7. Testing, Performance & Listening Strategy

- **Correctness tests (CTest):** Separate from benchmarks per `AGENTS.md`. Every milestone preserves all existing KSE-001–KSE-005 suites (`15/15` baseline) and adds targeted unit/integration tests with synthetic fixtures only.
- **Golden regression preservation:** All `24` KSE-005 golden WAVs (`golden_manifest.json` SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`) remain unmodified when KSE-006 features are at their default/bypass settings.
- **Performance measurements:** Strictly **separate** from correctness unit tests (per `AGENTS.md`). Executed via a dedicated benchmark harness with **no pass/fail timing gates inside CTest**. Every recorded benchmark result **must** report:
  - Sample rate (e.g., `48,000 Hz`)
  - Block size (e.g., `128` frames)
  - Active voice count (e.g., `1`, `16`, `64`)
  - Compiler & exact version (e.g., `MSVC 19.51.36256.0`, `GCC 15.x`, `Clang 17.x`)
  - Build configuration & flags (e.g., `Release`, `/W4 /WX /permissive-` or `-O3 -Wall -Wextra -Wpedantic -Werror`)
  - Metrics: `ns/frame/voice` and `RTF` (`render_time / audio_duration`).
- **Controlled A/B listening:** Every audible DSP milestone emits matched-loudness listening pairs (`-18 dBFS` RMS target, `-1 dBFS` peak ceiling) plus native-level pairs where dynamics are under test, reviewed by the user before acceptance.
- **Zero-allocation RT verification:** Reuse scoped `operator new`/`delete` instrumentation across all RT render paths.
- **Build & CI:** Strict warnings (`/W4 /WX /permissive-` on MSVC Release, `-Wall -Wextra -Wpedantic -Werror` on Ubuntu GCC/Clang CI).

---

## 8. Risks, Assumptions & Unresolved Questions

### Key Risks
1. **CPU budget vs quality on future Android backend (`KSE-009`):** `WindowedSinc16` and convolution reverb require profiling before becoming defaults.
2. **Manifest schema evolution:** Optional filter/EQ/bus/send fields must remain backward-compatible with `schema_version = 1` manifests (or cleanly introduce `schema_version = 2` with explicit v1 loader support).
3. **Hard-cut vs de-click voice stealing:** `G10` locks hard-cut stealing as the accepted KSE-005 behavior; optional short fade-out de-clicking should be deferred to a separate opt-in policy if desired.
4. **48 kHz fixed output contract:** Multi-rate output (`44.1 kHz`, `96 kHz`) is currently out of scope for the offline contract; changing it should be explicitly scoped in `KSE-007` (live Windows host) rather than bundled into `KSE-006`.

### Unresolved Questions for Review
1. Should `DSP-001` deliver **`CubicHermite4` only** first, or **`CubicHermite4` + `WindowedSinc16`** together?
2. Should `DSP-002` velocity-to-amplitude curve remain opt-in at `Bypass` by default, or adopt a named manifest field (e.g., `velocity_sensitivity` in `[0.0, 1.0]`, default `0.0`)?
3. What hard cap should apply to `kMaxBuses` (`8` vs `16`) and maximum convolution IR length (`5 s` vs `10 s` at `48 kHz`)?
4. Should KSE-006 keep `schema_version = 1` with optional default-off fields, or bump to `schema_version = 2` with v1 compatibility?
5. Should optional fade-out de-clicking on voice steal be added as a small sub-milestone in KSE-006 or deferred to `KSE-007`?

---

**Workflow gate:** This document is **DESIGN ONLY**. No implementation PR or code changes may begin until independent review and explicit user acceptance of this plan.

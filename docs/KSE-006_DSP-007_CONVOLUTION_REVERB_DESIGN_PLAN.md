# KSE-006 DSP-007 — Partitioned Convolution Reverb Design & Architecture Plan

**Revision:** `R2` (Final Independent Review Remediation)
**Status:** `DESIGN ONLY — Proposed for Independent Review and Formal User Acceptance`
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`
**Base Branch / Commit:** `main` @ `57c8bd8dc5fc9475504a35a57303890dba3e4faa` (Merged PR `#30`, KSE-006 DSP-006)
**Design Branch:** `design/kse-006-dsp-007-convolution-reverb`
**Scope Restriction:** Strictly design and architecture audit. Zero C++ source, header, test, CMake, CI, or `ROADMAP.md` modifications. No third-party DSP/FFT dependencies. No proprietary IR or Synthage/Kontakt assets.

---

## 1. Executive Summary

DSP-006 (`IMP-001`–`IMP-003` + `LST-001`) established deterministic pre/post-fader auxiliary sends, up to `kMaxBuses = 8` total source + auxiliary buses, per-return `SVF -> EQ -> Compressor -> Gain -> Pan`, muted-return state freeze, and bounded auxiliary tail detection.

**DSP-007** adds a portable C++20 **Uniform Partitioned Overlap-Save (UPOLS) Convolution Reverb** to the auxiliary return chain:

- **Algorithm:** Uniform Partitioned Overlap-Save (`B = 512` frames, `N = 1024`-point real-to-complex FFT, `K = 513` non-redundant complex bins, fixed `B = 512`-frame / `10.67 ms` algorithmic latency at `48 kHz`) with pre-zeroed `output_fifo` for **bit-exact block-size invariance** across all `block_size ∈ [1, 4096]`.
- **FFT Foundation:** Dedicated internal real/complex radix-2 FFT (`kestrel::detail::RealFft`) with immutable off-RT `TwiddleTable` and zero RT allocations; `src/audio_analysis.cpp`'s `fft_radix2()` remains untouched.
- **Channel Topologies:** Explicit `IrChannelLayout` supporting `Mono` (`1` path), `Stereo` (`2` independent L/R paths), and `TrueStereo4` (`4` paths: `L→L`, `L→R`, `R→L`, `R→R`).
- **Aux Return Placement:** `Aux Send Accumulation -> [Convolution Reverb (optional)] -> Aux SVF -> Aux EQ -> Aux Compressor -> Aux Gain -> Aux Pan -> Master Sum`.
- **Safe Off-RT IR Registry & Retirement:** `ConvolutionIrRegistry` holds a separately owned `std::shared_ptr<RegistryState>` captured by value in each IR's custom deleter, enforcing `kMaxConvolutionIrBytes = 32 MiB` off-RT with pre-allocation reservation and failure rollback. `BusRoutingPlan` lifetime is strictly off-RT with control-thread epoch retirement so no last-owner `shared_ptr` destruction or large IR deallocation can occur on the audio callback.
- **O(1) Structural RT Preflight & Hop-Boundary Risk:** RT preflight checks structural invariants in `O(aux_bus_count)` without scanning FDL buffers; data finiteness is checked at point-of-use. Full FDL MAC work (`962,388` complex multiplies per return) executes at each `512`-frame hop boundary, so real-time safety is **not claimed** until worst-case hop-boundary timing is measured.

> [!NOTE]
> **Accepted Contracts vs. Proposed Decisions:** `[ACCEPTED]` marks existing KSE-005/DSP-006 contracts verified in `main` (`57c8bd8dc5fc9475504a35a57303890dba3e4faa`); `[PROPOSED]` marks new DSP-007 design choices awaiting formal user acceptance.

---

## 2. Verified Source Architecture (`main` @ `57c8bd8d`)

1. **`include/kestrel/bus_mixer.hpp` & `src/bus_mixer.cpp` `[ACCEPTED]`:**
   - `kMaxBuses = 8U` (`source_bus_count >= 1`, `source_bus_count + aux_bus_count <= 8`), `kMaxMixerGroups = 256U`, `kMaxMixerScratchBytes = 16 MiB`, `kMaxAuxSendDefinitions = 16U`.
   - `allocate_bus_mixer_state()` performs overflow-checked byte accounting, builds a complete local `BusMixerState candidate`, maps `std::bad_alloc` → `AllocationFailed` and `std::length_error` → `MemoryBudgetExceeded`, and commits via `noexcept` `out_state.swap(candidate)`.
   - `mix_and_process_buses()` validates plan/state before clearing outputs or mutating state, freezes state on `aux.muted == true`, and runs `master_eq` then `master_compressor`.
   - `has_pending_mixer_tail()` returns `true` if any enabled non-muted group/source/aux SVF or EQ (or master EQ) has non-zero state.
2. **`include/kestrel/offline_renderer.hpp` & `src/offline_renderer.cpp` `[ACCEPTED]`:**
   - `kDefaultRenderBlockSize = 128U`, `kMaxRenderBlockSize = 4096U`, `kMaxTailFrames = 48000 * 60` (`60 s`).
   - Splits blocks at MIDI event and tail boundaries (`chunk ∈ [1, config.block_size]`).
3. **`src/audio_analysis.cpp` `[ACCEPTED]`:** Iterative `fft_radix2()` (`kFftSize = 4096U`).
4. **`include/kestrel/wav_reader.hpp` & `src/wav_reader.cpp` `[ACCEPTED]`:** Safe RIFF/WAV parser and `decode_wav_file()`.

---

## 3. Proposed API Signatures & `BusMixerState` Integration (`[PROPOSED]`)

All DSP-007 configuration is **API-only** (consistent with DSP-006; `InstrumentManifest` schema v1 and JSON parser remain unchanged).

```cpp
namespace kestrel {

inline constexpr std::uint32_t kConvolutionSampleRate = 48000U;
inline constexpr std::size_t kConvolutionPartitionSize = 512U;
inline constexpr std::size_t kConvolutionFftSize = 1024U; // 2 * B
inline constexpr std::size_t kConvolutionComplexBins = 513U; // N / 2 + 1
inline constexpr double kMaxIrDurationSeconds = 5.0;
inline constexpr std::size_t kMaxIrFrames = 240000U; // 5.0 s * 48000 Hz
inline constexpr std::size_t kMaxConvolutionIrBytes = 32ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxConvolutionStateBytes = 32ULL * 1024ULL * 1024ULL;
inline constexpr float kMaxAuxConvolutionWetTrimDb = 24.0F;
inline constexpr std::size_t kMaxConcurrentIrPreparations = 1U;

enum class IrChannelLayout : std::uint8_t {
    Mono = 0,        // 1-channel -> 1 path (shared by L and R)
    Stereo = 1,      // 2-channel -> 2 paths (L->L, R->R)
    TrueStereo4 = 2, // 4-channel (L->L, L->R, R->L, R->R) -> 4 paths
};

enum class ConvolutionErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    FileNotFound,
    IoError,
    InvalidWav,
    UnsupportedFormat,
    InvalidSampleRate,
    InvalidChannelLayout,
    EmptyImpulseResponse,
    IrDurationExceeded,
    NonFiniteSamples,
    PeakThresholdExceeded,
    InvalidPartitionDimensions,
    FftPreparationFailed,
    MemoryBudgetExceeded,
    AllocationFailed,
};

struct ConvolutionIrSource final {
    std::filesystem::path file_path;        // Mutually exclusive with interleaved_samples
    std::vector<float> interleaved_samples; // Inline synthetic/test IR
    std::uint32_t sample_rate{kConvolutionSampleRate}; // Used only for inline samples
    std::uint16_t channel_count{0U};                   // Used only for inline samples
    IrChannelLayout layout{IrChannelLayout::Stereo};
    float max_allowed_peak{1.0F}; // Finite, (0.0F, 1.0F]; rejects |x| > max_allowed_peak
    bool allow_resample{true};
};

struct PreparedImpulseResponse; // Opaque immutable shared handle

/// Public off-RT handle owning a shared RegistryState whose lifetime extends
/// independently to cover all outstanding PreparedImpulseResponse deleters.
class ConvolutionIrRegistry final {
public:
    struct RegistryState; // Separately owned (std::mutex + capacity_bytes + reserved_bytes)

    explicit ConvolutionIrRegistry(std::size_t max_bytes = kMaxConvolutionIrBytes);
    [[nodiscard]] std::size_t capacity_bytes() const noexcept;
    [[nodiscard]] std::size_t reserved_bytes() const noexcept;

private:
    std::shared_ptr<RegistryState> state_; // Clamped to <= kMaxConvolutionIrBytes
};

struct PrepareIrResult final {
    std::shared_ptr<const PreparedImpulseResponse> ir;
    ConvolutionErrorCode error{ConvolutionErrorCode::None};
    std::string message;
    [[nodiscard]] bool ok() const noexcept { return ir != nullptr; }
};

/// Off-RT only: Validates, reserves `ir_total_bytes` in `registry` before allocating
/// persistent IR buffers (rolling back on any failure), decodes/resamples/FFTs,
/// discards temporary PCM, and returns an immutable handle whose custom deleter
/// captures `registry.state_` by value.
[[nodiscard]] PrepareIrResult prepare_impulse_response(
    const ConvolutionIrSource& source,
    ConvolutionIrRegistry& registry);

struct AuxConvolutionConfig final {
    bool enabled{false};
    std::shared_ptr<const PreparedImpulseResponse> ir; // Must be non-null when enabled
    float wet_trim_db{0.0F}; // Finite, [-24.0F, +24.0F]; validated unconditionally
};

} // namespace kestrel
```

### 3.1 `ConvolutionIrRegistry` Lifetime, Off-RT Serialization & RT Reclamation Policy (`[PROPOSED]`)

- **Separate `RegistryState` Lifetime:** `ConvolutionIrRegistry` owns `std::shared_ptr<RegistryState> state_`. The custom deleter on every `std::shared_ptr<const PreparedImpulseResponse>` captures `std::shared_ptr<RegistryState>` **by value** (never a raw reference/pointer to `ConvolutionIrRegistry`). Destroying the public `ConvolutionIrRegistry` object while IR handles remain alive is safe: `RegistryState` remains alive until the last IR handle is destroyed and returns its reservation exactly once.
- **Off-RT Serialization & Rollback:** `RegistryState::mutex` serializes `reserve(bytes)` and `release(bytes)` off-RT. `prepare_impulse_response()` reserves `ir_total_bytes` **before** allocating persistent IR arrays; any `std::bad_alloc` or FFT preparation failure triggers an explicit `release(ir_total_bytes)` rollback before returning `AllocationFailed` / `FftPreparationFailed`.
- **RT Ownership & Control-Thread Reclamation:** `BusRoutingPlan` is constructed, copied, and destroyed **strictly off-RT**. `mix_and_process_buses()` receives `const BusRoutingPlan&` and reads a stable raw `const PreparedImpulseResponse*` without touching `shared_ptr` refcounts. An active `BusRoutingPlan` cannot be mutated, replaced, or destroyed while an audio callback can access it. In future live playback, when the control thread swaps to a new plan, the retired `BusRoutingPlan` is placed on an off-RT retirement queue and destroyed only after an explicit audio-callback quiescence/epoch barrier confirms no callback can still reference it — guaranteeing zero last-owner `shared_ptr` destruction or large IR deallocation on the audio thread.

### 3.2 Complete `BusMixerState` & `BusRoutingPlan` Integration (`[PROPOSED]`)

- **`build_bus_routing_plan()`:** Unconditionally validates `aux.convolution.wet_trim_db` (finite, `[-24.0F, +24.0F]`) even when `aux.convolution.enabled == false` or `BusMixerConfig::enabled == false` (matching DSP-005/006 validation rules). When `enabled == true`, requires `aux.convolution.ir != nullptr` with valid `partition_count > 0` (`InvalidConfig` otherwise). Sets `plan.any_aux_convolution_enabled` and includes `aux.convolution.enabled` in `plan.requires_aux_processing` (so `use_legacy_fast_path` is `false` whenever any aux convolution is enabled).
- **State-Count Policy:** `BusMixerState::aux_convolver_states` has size `plan.any_aux_convolution_enabled ? plan.aux_bus_count : 0U` (matching `aux_states`, `aux_eq_states`, and `aux_comp_states`). For each aux slot `a ∈ [0, aux_bus_count)`, `aux_convolver_states[a]` allocates its FDL/FIFO/work vectors **only** if `plan.aux_buses[a].convolution_enabled == true` (otherwise its vectors remain empty `0 B` payload).
- **`allocate_bus_mixer_state()`:** Accounts `per_instance_logical_bytes` for every `a` with `convolution_enabled == true` against `kMaxConvolutionStateBytes = 32 MiB` using `detail::checked_mul` and `checked_add`, constructs `candidate.aux_convolver_states` before `out_state.swap(candidate)`, and preserves the `noexcept` commit and `AllocationFailed` / `MemoryBudgetExceeded` contracts.
- **`BusMixerState::swap()`:** Explicitly adds `aux_convolver_states.swap(other.aux_convolver_states);` while preserving `static_assert(noexcept(...swap...))`.
- **`validate_bus_routing_plan_and_state()` & `validate_enabled_mixer_filter_states()`:** Recompute `computed_aux_conv` across `plan.aux_buses`, verify `computed_aux_conv == plan.any_aux_convolution_enabled`, verify `requires_aux_processing` includes `computed_aux_conv`, validate `wet_trim_linear` and `ir != nullptr` for enabled aux returns, and check `state.aux_convolver_states.size() == (plan.any_aux_convolution_enabled ? plan.aux_bus_count : 0U)` plus exact vector sizes, `fifo_pos < B`, and `fdl_head < partition_count` for enabled slots.
- **`has_pending_mixer_tail()`:** Checks `remaining_tail_frames > 0` for non-muted convolution-enabled aux returns alongside existing `aux_states[a]` and `aux_eq_states[a]` checks.

---

## 4. FFT Architecture (`[PROPOSED]`)

`src/audio_analysis.cpp`'s `fft_radix2()` is **not** modified. Convolution uses `kestrel::detail::RealFft` (`src/dsp_fft.hpp` / `src/dsp_fft.cpp`):

- **Transform:** `N = 1024`-point real-to-complex / complex-to-real FFT via `M = N/2 = 512`-point packed complex radix-2 FFT (`float` split-complex `re[]`, `im[]`).
- **Scaling:** Forward unnormalized (`1`); inverse scaled by `1.0F / 1024.0F`.
- **Twiddle & Bit-Reversal Ownership:** Computed once in `double` inside `TwiddleTable(1024)` within `PreparedImpulseResponse` (`256 * 2 * 4` FFT twiddles + `256 * 2 * 4` unpack twiddles + `512 * 2` `uint16_t` bit-reversal = `5,120 B`).
- **FFT Butterfly Counts (separate from MACs):** One `M = 512` complex FFT = `(M/2) * log2(M) = 256 * 9 = 2,304` complex butterflies + `512` unpack/pack operations per `512`-frame hop.

---

## 5. Partitioned Convolution Algorithm (`[PROPOSED]`)

UPOLS (`B = 512`, `N = 1024`, `K = 513`, `10.67 ms` latency) is selected over UPOA and non-uniform partitioning.

### 5.1 Equations, FDL Indexing & Direct-Convolution Equivalence

Let $B = 512$, $N = 2B = 1024$, $K = N/2 + 1 = 513$, and $P = \lceil L_{\text{IR}} / B \rceil$.

1. **Initialization (Reset):** All FDL buffers (`fdl_re`, `fdl_im`), `input_fifo`, `prev_input`, `output_fifo`, `fft_time_work`, `fft_complex_work`, and `accum_spec` are zero-initialized (`0.0F`); `fifo_pos = 0`, `fdl_head = 0`, `remaining_tail_frames = 0`.
2. **Off-RT IR Spectra ($p = 0, \dots, P-1$):** Zero-pad final partition if $L_{\text{IR}} \bmod B \neq 0$, compute $H_p[k] = \operatorname{RFFT}_{N}(h_p)[k]$.
3. **Hop Processing (hop $m$, when `fifo_pos == B`):**
   - Assemble $x_m = [\text{prev\_input} \mid \text{input\_fifo}]$, compute $X_m = \operatorname{RFFT}_N(x_m)$, store in `FDL[fdl_head]`.
   - Zero-initialize `accum_spec` (`0.0F`), then accumulate for $p = 0, 1, \dots, P-1$ in ascending $p$ order (`slot = (fdl_head + p) % P`):
     $$Y_m[k] = \sum_{p=0}^{P-1} \text{FDL}[\text{slot}(p)][k] \cdot H_p[k] = \sum_{p=0}^{P-1} X_{m-p}[k] \cdot H_p[k]$$
   - Advance `fdl_head = (fdl_head == 0) ? (P - 1) : (fdl_head - 1)`.
   - Compute $y_m = \operatorname{IRFFT}_N(Y_m)$, discard aliased $y_m[0 \dots B-1]$, copy $y_m[B \dots 2B-1]$ to `output_fifo[0 \dots B-1]`, copy `input_fifo` → `prev_input`, and set `fifo_pos = 0`.
4. **Equivalence & `B`-Frame Latency:** Pre-zeroed `output_fifo` emits $B$ zeros for $n \in [0, B-1]$; thereafter each hop emits alias-free linear convolution $y_{\text{out}}[n + B] = (x * h)[n]$ for all $n \ge 0$, bit-exact across any `block_size ∈ [1, 4096]`.

### 5.2 TrueStereo4 Complex Operation Counts & FLOP Convention (`5.0 s`, `P = 469`, `K = 513`)

- **Chosen Accumulation Convention (Convention B):** Both output spectrum accumulators (`accum_spec_l`, `accum_spec_r`) are zero-initialized (`0.0F`; initialization from zero is **not** counted as a floating-point addition), and an unfused complex multiply-accumulate (`accum += FDL[slot] * H[p]`) is executed for every partition $p \in [0, P)$ and every path:
  - **Real FLOPs per complex multiplication:** `4` real muls + `2` real adds = **`6` real FLOPs**.
  - **Real FLOPs per complex addition:** `2` real adds = **`2` real FLOPs**.
  - **Unfused MAC total:** **`8` real FLOPs** per complex MAC (separate multiply and add; FMA not assumed).
- **Per-Hop & Per-Frame MAC Counts (FFT butterflies kept separate in Section 4):**
  - **1 active `TrueStereo4` return:** `4 * 469 * 513 = 962,388` complex muls, `4 * 469 * 513 = 962,388` complex adds → `6 * 962,388 + 2 * 962,388 = 7,699,104` MAC FLOPs/hop (**`15,037.3125` MAC FLOPs/frame**).
  - **4 active `TrueStereo4` returns:** `3,849,552` cmuls, `3,849,552` cadds → `30,796,416` MAC FLOPs/hop (**`60,149.2500` MAC FLOPs/frame**).
  - **7 active `TrueStereo4` returns:** `6,736,716` cmuls, `6,736,716` cadds → `53,893,728` MAC FLOPs/hop (**`105,261.1875` MAC FLOPs/frame**).

---

## 6. IR Loading, Validation & Storage (`[PROPOSED]`)

- **Authoritative Source Rules:** `file_path` and `interleaved_samples` are mutually exclusive (`InvalidConfig`). For file sources, WAV container metadata is authoritative (`source.sample_rate` must be `48000`, `source.channel_count` must be `0` or match the file). For inline sources, `source.sample_rate` and `source.channel_count` are authoritative (`interleaved_samples.size() % channel_count == 0`).
- **PCM Conversion & Discard:** `decode_wav_file()` (max `64 MiB` file cap) yields planar `AudioBuffer::channel_data(ch)` directly; inline `interleaved_samples` is de-interleaved into planar scratch. **All decoded and resampled PCM buffers are discarded before `PreparedImpulseResponse` is published** (never retained outside registry accounting).
- **Validation:** `channel_count ∈ {1, 2, 4}` matching `IrChannelLayout` (`InvalidChannelLayout`); `frame_count > 0` (`EmptyImpulseResponse`); `sample_rate ∈ [8000, 192000]` with off-RT `WindowedSinc32` resampling if `!= 48000` and `allow_resample` (`InvalidSampleRate`); post-resample `frame_count <= kMaxIrFrames` (`IrDurationExceeded`); `max_allowed_peak` finite in `(0.0F, 1.0F]` (`InvalidConfig`); all samples `std::isfinite` (`NonFiniteSamples`) and `|s| <= max_allowed_peak` (`PeakThresholdExceeded`).

---

## 7. Stereo & True-Stereo Routing Matrix (`[PROPOSED]`)

| `IrChannelLayout` | Paths | Deterministic Output Equations |
|---|---:|---|
| **`Mono`** (`1` ch) | 1 | $y_L = x_L * h_0$, $\quad y_R = x_R * h_0$ (2 FDLs sharing $H_0$) |
| **`Stereo`** (`2` ch) | 2 | $y_L = x_L * h_L$, $\quad y_R = x_R * h_R$ |
| **`TrueStereo4`** (`4` ch: `LL, LR, RL, RR`) | 4 | $y_L = (x_L * h_{LL}) + (x_R * h_{RL})$, $\quad y_R = (x_L * h_{LR}) + (x_R * h_{RR})$ |

---

## 8. Auxiliary Return Integration & Exact Tail Semantics (`[PROPOSED]`)

- **Chain Order:** `Aux Send Accumulation -> [Convolution Reverb] -> wet_trim_linear -> Aux SVF -> Aux EQ -> Aux Compressor -> Aux Gain -> Aux Pan -> Master Sum`.
- **Muted Return (`aux.muted == true`):** Emits exact silence and freezes `AuxConvolverState` (does not advance `fifo_pos`, `fdl_head`, FDL, or `remaining_tail_frames`).
- **Exact Tail Update Order (cannot double-decrement or decrement before final input):**
  1. **Inspect input samples:** Scan `f ∈ [0, frame_count)` to find the last non-zero offset `f_last` (`al != 0.0F || ar != 0.0F`).
  2. **Process block:** Feed all `frame_count` samples through the convolver (and downstream Aux SVF/EQ/Comp).
  3. **Update `remaining_tail_frames` exactly once for the elapsed block:**
     - If non-zero input occurred at `f_last`: `elapsed_in_block = (frame_count - 1U) - f_last`, and `remaining_tail_frames = max(0, (B + L_IR - 1) - elapsed_in_block)`.
     - If the block was all zero: `remaining_tail_frames = (remaining_tail_frames > frame_count) ? (remaining_tail_frames - frame_count) : 0`.
  4. **Expose pending-tail state:** `has_pending_mixer_tail()` returns `true` iff any non-muted aux return has `remaining_tail_frames > 0` or non-zero post-convolver `aux_states[a]` / `aux_eq_states[a]`.
- **Tail-Cap Exhaustion (`max_tail_frames`):** When `tail_done >= tail_budget` while `engine.active_voice_count() > 0 || mixer_tail` is still `true`, `offline_renderer` truncates the remaining tail cleanly at `tail_budget` frames and sets `RenderReport::tail_budget_exhausted = true` `[PROPOSED]`. If the tail naturally completes on the exact `tail_budget` frame (`engine.active_voice_count() == 0 && !mixer_tail`), `tail_budget_exhausted` remains `false`.

---

## 9. Memory & Bounded-Resource Architecture (`[PROPOSED]`)

### 9.1 Budget Accounting Convention

`kMaxMixerScratchBytes = 16 MiB` `[ACCEPTED]` remains dedicated to DSP-006 mixer accumulators and small IIR states. `kMaxConvolutionIrBytes = 32 MiB` and `kMaxConvolutionStateBytes = 32 MiB` are **logical payload + inline scalar metadata budgets** (consistent with `kMaxMixerScratchBytes` logical payload accounting). Fixed `std::vector` descriptor headers (`sizeof(std::vector<float>)`), `std::shared_ptr` control blocks, and heap allocator bookkeeping/alignment overhead are explicitly excluded from these logical caps. All byte calculations use `detail::checked_mul` and `checked_add`.

### 9.2 Exact Field-by-Field Memory Tables (`B = 512`, `N = 1024`, `M = 512`, `K = 513`)

1. **Persistent `PreparedImpulseResponse` (`5.0 s`, `P = 469`; `10.0 s`, `P = 938`):**
   - `TwiddleTable`: `fft_twiddles` (`2,048 B`) + `unpack_twiddles` (`2,048 B`) + `bit_reverse` (`1,024 B`) = **`5,120 B` (`5.0000 KiB`)**.
   - `ir_spectra_re` + `ir_spectra_im`: `paths * P * 513 * 2 * 4 = paths * P * 4,104 B`:
     - `5.0 s Mono` (`1` path): `1,924,776 + 5,120` = **`1,929,896 B` (`1.8405 MiB`)**.
     - `5.0 s Stereo` (`2` paths): `3,849,552 + 5,120` = **`3,854,672 B` (`3.6761 MiB`)**.
     - `5.0 s TrueStereo4` (`4` paths): `7,699,104 + 5,120` = **`7,704,224 B` (`7.3473 MiB`)**.
     - `10.0 s TrueStereo4` (`4` paths): `15,398,208 + 5,120` = **`15,403,328 B` (`14.6898 MiB`)**.

2. **Per-Instance `AuxConvolverState` (for `L` and `R` streams):**
   - `fdl_re` + `fdl_im` (`2 * P * 513 * 2 * 4`): `5.0 s` = **`3,849,552 B` (`3.6712 MiB`)**; `10.0 s` = **`7,699,104 B` (`7.3424 MiB`)**.
   - `input_fifo_l/r` (`2 * 512 * 4`): `4,096 B` (`4.0000 KiB`).
   - `prev_input_l/r` (`2 * 512 * 4`): `4,096 B` (`4.0000 KiB`).
   - `output_fifo_l/r` (`2 * 512 * 4`): `4,096 B` (`4.0000 KiB`).
   - `fft_time_work` (`1024 * 4`): `4,096 B` (`4.0000 KiB`).
   - `fft_complex_work_re/im` (`2 * 512 * 4`): `4,096 B` (`4.0000 KiB`).
   - `accum_spec_l/r_re/im` (`4 * 513 * 4`): `8,208 B` (`8.0156 KiB`).
   - Inline scalar metadata (`fifo_pos`, `fdl_head`, `remaining_tail_frames`, `partition_count`, `ir_frames`, `layout`, `wet_trim_linear`): **`48 B`**.
   - **Total logical `AuxConvolverState`:** `5.0 s` = **`3,878,288 B` (`3.6986 MiB`)**; `10.0 s` = **`7,727,840 B` (`7.3698 MiB`)**.

3. **Multi-Return Budget Examples (`5.0 s TrueStereo4`):**
   - **7 returns sharing 1 IR:** Registry IR = `7,704,224 B` (`7.3473 MiB <= 32 MiB`, counted once); Runtime State = `7 * 3,878,288 = 27,148,016 B` (`25.8904 MiB <= 32 MiB`); combined = `34,852,240 B` (`33.2377 MiB`).
   - **7 returns with 7 distinct IRs:** Registry IR = `7 * 7,704,224 = 53,929,568 B` (`51.4310 MiB > 32 MiB` → rejected off-RT with `MemoryBudgetExceeded`).

4. **Temporary Off-RT Preparation Policy (separate from persistent budgets):**
   - Preparation concurrency is bounded by `kMaxConcurrentIrPreparations = 1U` (serialized via an off-RT preparation lock/policy) so temporary peaks do not multiply across concurrent calls.
   - Peak temporary memory for one preparation: raw WAV file buffer (`<= 64 MiB` cap) + decoded planar `AudioBuffer` (`channels * src_frames * 4 B`) + optional resampled planar buffer (`<= 3.66 MiB` at `5 s` 4ch `48 kHz`) + persistent spectra being constructed (`<= 7.35 MiB` at `5 s`) + FFT prep scratch (`12,304 B`) + caller-owned inline `interleaved_samples` (if inline source).

---

## 10. Real-Time Correctness & Hop-Boundary Performance Risk (`[PROPOSED]`)

- **O(1) Structural RT Preflight:** `mix_and_process_buses()` validates structural invariants, dimensions, `fifo_pos < B`, and `fdl_head < P` in `O(aux_bus_count)` without scanning FDL buffers. Point-of-use `std::isfinite()` checks run on input samples entering `input_fifo`, `output_fifo` samples consumed/produced, and FDL/accumulator operands during hop MACs.
- **Hop-Boundary CPU Spike Risk:** `O(1)` structural preflight does **not** mean `O(1)` convolution work. At every `512`-frame hop boundary — even inside a `block_size = 1` call — the convolver executes the full FDL MAC (`962,388` cmuls for `1` return; `6,736,716` cmuls for `7` returns on `5.0 s TrueStereo4`). **Real-time safety is NOT claimed until worst-case hop-boundary callback timing is measured** on target hardware.

---

## 11. Testing, Benchmarking & Listening Plans (`[PROPOSED]`)

- **CTest Suite (deterministic, zero timing thresholds in CTest):**
  - Core DSP: Dirac (`1e-5F`), single-tap delayed gain, short/multi-partition IR vs. direct reference (`< 2e-5F`), partition boundaries, block-size invariance (`1, 64, 128, 512, 4096`), Stereo/TrueStereo4 matrix, exact tail-offset tests (`0`, `frame_count/2`, `frame_count-1` across `1, 17, 511, 512, 4096` + MIDI splits), `tail_budget_exhausted` true-on-truncation / false-on-exact-completion, muted freeze, zero RT allocations, point-of-use non-finite rejection, DSP-006/KSE-005 regressions.
  - Registry & Lifetime: `1` IR shared by `7` returns; `7` distinct IRs exceeding `32 MiB`; `2` concurrent off-RT preparation requests racing for last available capacity; reservation rollback on allocation/FFT failure; releasing an IR returns reservation exactly once; public `ConvolutionIrRegistry` destruction while IR handles remain alive; `BusRoutingPlan` destruction off-RT after callback quiescence.
- **Performance Benchmark (separate executable):**
  - Record **average**, **worst-case single-call**, **hop-boundary call**, **non-hop call**, and **MIDI-split chunk worst-case** times across `{1, 4, 7}` returns × `{Mono, Stereo, TrueStereo4}` × `{1.0 s, 2.5 s, 5.0 s}` × block sizes `{1, 17, 64, 128, 512, 4096}`, documenting compiler, flags, CPU model, clock, thread affinity, and warm/cold cache conditions. No RTF target is claimed before measurement.
- **Listening Evidence Pack (synthetic IRs only):** Dirac, short/long room, exponential decay, stereo separation, true-stereo crossfeed, multi-return, tail continuation, matched-loudness (`-20.0 dBFS`, `|dRMS| <= 0.1 dB`).

---

## 12. Implementation Decomposition (`[PROPOSED]`)

| Phase | Scope | Exit Gate |
|---|---|---|
| **DSP-007a** | `detail::RealFft` + `TwiddleTable` | DFT reference (`< 1e-5F`), zero-alloc, `audio_analysis` unchanged |
| **DSP-007b** | `ConvolutionIrRegistry` + `prepare_impulse_response()` | Validation, concurrency, rollback, lifetime, budget tests |
| **DSP-007c** | UPOLS core (`AuxConvolverState`) + `Mono`/`Stereo`/`TrueStereo4` | Direct-conv ref, block-size invariance, tail-offset tests |
| **DSP-007d** | `BusMixerState::swap()`, `allocate_bus_mixer_state()`, `O(1)` preflight, tail + `tail_budget_exhausted` | Mute freeze, EOT tail, `max_tail_frames`, DSP-006/KSE-005 regressions |
| **DSP-007e** | Benchmark suite + synthetic listening pack + `ROADMAP.md` | GCC/Clang/MSVC Release hop-boundary benchmarks & listening review |

---

## 13. Unresolved Design Decisions (Requiring Formal User Acceptance)

1. **Maximum IR Duration (`5.0 s` vs. `10.0 s` at `48 kHz`).**
2. **Partition Size (`B = 512` / `10.67 ms` vs. `B = 256` / `5.33 ms`).**
3. **API-Only Configuration vs. Manifest Schema v2.**
4. **Off-RT `WindowedSinc32` Resampling for Non-48 kHz IRs.**
5. **Convolution Placement Before Auxiliary `SVF -> EQ -> Compressor`.**

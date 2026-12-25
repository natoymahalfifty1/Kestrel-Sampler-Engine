# KSE-006 DSP-007 — Partitioned Convolution Reverb Design & Architecture Plan

**Status:** `DESIGN ONLY — Proposed for Independent Review`  
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`  
**Base Branch / Commit:** `main` @ `57c8bd8dc5fc9475504a35a57303890dba3e4faa` (Merged PR `#30`, KSE-006 DSP-006)  
**Design Branch:** `design/kse-006-dsp-007-convolution-reverb`  
**Scope Restriction:** Strictly design and architecture audit. Zero C++ source, header, test, CMake, CI, or `ROADMAP.md` modifications. No third-party DSP/FFT dependencies. No proprietary IR or Synthage/Kontakt assets.

---

## 1. Executive Summary

DSP-006 (`IMP-001`–`IMP-003` + `LST-001`) established deterministic pre/post-fader auxiliary sends, up to `kMaxBuses = 8` total source + auxiliary buses, per-return `SVF -> EQ -> Compressor -> Gain -> Pan`, muted-return state freeze, and bounded auxiliary tail detection.

**DSP-007** adds a portable C++20 **Uniform Partitioned Overlap-Save (UPOLS) Convolution Reverb** to the auxiliary return chain:

- **Algorithm:** Uniform Partitioned Overlap-Save (`B = 512` frames, `N = 1024`-point real-to-complex FFT, `513` non-redundant complex bins, `10.67 ms` fixed algorithmic latency at `48 kHz`) with pre-zeroed output FIFO for **bit-exact block-size invariance** across all `block_size ∈ [1, 4096]`.
- **FFT Foundation:** A new internal real/complex radix-2 FFT utility (`kestrel::detail::RealFft`) with precomputed immutable twiddle tables and zero RT allocations, leaving `src/audio_analysis.cpp`'s `fft_radix2()` untouched so all existing `kestrel_audio_analysis_tests` and golden outputs remain bit-exact.
- **Channel Topologies:** Explicit `IrChannelLayout` supporting `Mono` (`1` path), `Stereo` (`2` independent L/R paths), and `TrueStereo4` (`4` paths: `L→L`, `L→R`, `R→L`, `R→R`), with deterministic summation order.
- **Aux Return Placement:** `Aux Send Accumulation -> [Convolution Reverb (optional)] -> Aux SVF -> Aux EQ -> Aux Compressor -> Aux Gain -> Aux Pan -> Master Sum`.
- **Off-RT Preparation & Sharing:** `PreparedImpulseResponse` is decoded, validated, resampled (if needed) to `48 kHz`, partitioned, and transformed to immutable frequency-domain spectra off-RT, then shared immutably across multiple auxiliary returns via `std::shared_ptr<const PreparedImpulseResponse>` (never double-counted in per-instance runtime budgets).
- **Bounded Resources:** Separate explicit budgets for shared IR spectra (`kMaxConvolutionIrBytes = 32 MiB`) and per-instance runtime state (`kMaxConvolutionStateBytes = 32 MiB`) with `kMaxIrDurationFrames = 240,000` (`5.0 s` at `48 kHz`, with `10.0 s` analyzed as an explicit trade-off).

> [!NOTE]
> **Accepted Contracts vs. Proposed Decisions:** Throughout this document, `[ACCEPTED]` marks existing KSE-005/DSP-006 contracts verified in `main` (`57c8bd8dc5fc9475504a35a57303890dba3e4faa`), and `[PROPOSED]` marks new DSP-007 design choices awaiting formal user review.

---

## 2. Verified Source Architecture (`main` @ `57c8bd8d`)

Inspected files and verified invariants:

1. **`include/kestrel/bus_mixer.hpp` & `src/bus_mixer.cpp` `[ACCEPTED]`:**
   - `kMaxBuses = 8U` (`source_bus_count >= 1`, `source_bus_count + aux_bus_count <= 8`), `kMaxMixerGroups = 256U`, `kMaxMixerScratchBytes = 16 MiB`, `kMaxAuxSendDefinitions = 16U`.
   - `AuxBusDefinition` wraps `BusDefinition processing{}`.
   - `allocate_bus_mixer_state()` performs overflow-checked byte accounting (`detail::checked_mul`, `checked_add`), builds a complete local `BusMixerState candidate`, maps `std::bad_alloc` → `AllocationFailed` and `std::length_error` → `MemoryBudgetExceeded`, and commits via `noexcept` `out_state.swap(candidate)`.
   - `mix_and_process_buses()` runs 3-tier preflight before clearing outputs or mutating state, processes source buses and sends in ascending index / declaration order, processes non-muted aux returns (`SVF -> EQ -> Compressor -> gain -> pan`), freezes state on `aux.muted == true`, and runs `master_eq` then `master_compressor`.
   - `has_pending_mixer_tail()` validates plan/state and returns `true` if any enabled non-muted group/source/aux SVF or EQ (or master EQ) has non-zero state.
2. **`include/kestrel/offline_renderer.hpp` & `src/offline_renderer.cpp` `[ACCEPTED]`:**
   - `kDefaultRenderBlockSize = 128U`, `kMaxRenderBlockSize = 4096U`, `kMaxTailFrames = 48000 * 60` (`60 s`).
   - `render_midi_to_buffer()` / `render_midi_to_wav_file()` split blocks at MIDI event boundaries and tail budget boundaries, so `chunk` passed to `mix_and_process_buses()` can be **any** integer in `[1, config.block_size]`.
   - At EOT, the tail loop queries `has_pending_mixer_tail(routing_plan, mixer_state)` and stops when `(engine.active_voice_count() == 0 && !mixer_tail) || tail_done >= tail_budget`.
3. **`src/audio_analysis.cpp` `[ACCEPTED]`:**
   - `fft_radix2(std::vector<std::complex<double>>& x)` (`lines 93-127`) is an iterative in-place Cooley-Tukey radix-2 FFT (forward, unnormalized, `angle = -2π / len`, `w *= w_len` recurrence). It allocates/operates on `std::vector<std::complex<double>>` at `kFftSize = 4096U`.
4. **`include/kestrel/wav_reader.hpp` & `src/wav_reader.cpp` `[ACCEPTED]`:**
   - Safe RIFF/WAV parser supporting `Pcm16`, `Pcm24`, `Pcm32`, `Float32`, `WAVE_FORMAT_EXTENSIBLE`, bounded file size, and `decode_wav_file()` / `decode_wav_into()`.

---

## 3. Proposed API Signatures (`[PROPOSED]`)

All DSP-007 configuration is **API-only** (consistent with DSP-006 `AuxBusDefinition` / `AuxSendDefinition`; `InstrumentManifest` schema v1 and JSON parser remain unchanged).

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

enum class IrChannelLayout : std::uint8_t {
    Mono = 0,        // 1-channel WAV -> 1 path (shared L/R convolution)
    Stereo = 1,      // 2-channel WAV -> 2 paths (L->L, R->R)
    TrueStereo4 = 2, // 4-channel WAV (L->L, L->R, R->L, R->R) -> 4 paths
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
    ClippedSamples,
    InvalidPartitionDimensions,
    FftPreparationFailed,
    MemoryBudgetExceeded,
    AllocationFailed,
};

struct ConvolutionIrSource final {
    std::filesystem::path file_path; // Optional file source (mutually exclusive with inline PCM)
    std::vector<float> interleaved_samples; // Optional synthetic/inline IR for tests
    std::uint32_t sample_rate{kConvolutionSampleRate};
    std::uint16_t channel_count{0U};
    IrChannelLayout layout{IrChannelLayout::Stereo};
    float max_allowed_peak{1.0F}; // Clipped sample guard (> max_allowed_peak rejected)
    bool allow_resample{true};
};

struct PreparedImpulseResponse; // Opaque immutable shared handle

struct PrepareIrResult final {
    std::shared_ptr<const PreparedImpulseResponse> ir;
    ConvolutionErrorCode error{ConvolutionErrorCode::None};
    std::string message;
    [[nodiscard]] bool ok() const noexcept { return ir != nullptr; }
};

/// Off-RT: Loads/validates/resamples (if needed) to 48 kHz, partitions, and computes
/// immutable frequency-domain spectra + shared twiddle table.
[[nodiscard]] PrepareIrResult prepare_impulse_response(
    const ConvolutionIrSource& source,
    std::size_t max_ir_bytes = kMaxConvolutionIrBytes);

struct AuxConvolutionConfig final {
    bool enabled{false};
    std::shared_ptr<const PreparedImpulseResponse> ir; // Must be non-null when enabled
    float wet_trim_db{0.0F}; // [-24.0, +24.0] dB; applied before Aux SVF/EQ/Comp
};
```

### Integration into Existing DSP-006 Structs (`[PROPOSED]`)

- `AuxBusDefinition` gains `AuxConvolutionConfig convolution{};` (default `enabled = false`, preserving 100% of existing DSP-006 callers).
- `ResolvedBusConfig` (or `ResolvedAuxConfig`) gains:
  - `bool convolution_enabled{false};`
  - `std::shared_ptr<const PreparedImpulseResponse> convolution_ir;`
  - `float convolution_wet_trim_linear{1.0F};`
- `BusRoutingPlan` gains `bool any_aux_convolution_enabled{false};` (and `requires_aux_processing` includes `aux.convolution.enabled`).
- `BusMixerState` gains `std::vector<AuxConvolverState> aux_convolver_states;` (sized `any_aux_convolution_enabled ? aux_bus_count : 0`, each slot owning pre-allocated FDL, input/output FIFOs, and FFT scratch).
- `BusMixerErrorCode` (or mapped `RenderErrorCode`): `InvalidConfig` for missing/invalid `PreparedImpulseResponse` when `enabled == true`; `MemoryBudgetExceeded` / `AllocationFailed` when `allocate_bus_mixer_state()` exceeds `kMaxConvolutionStateBytes`.

---

## 4. FFT Architecture (`[PROPOSED]`)

### 4.1 Decision: Option B — Dedicated Internal Convolution FFT (`kestrel::detail::RealFft`)

We **do not** modify `src/audio_analysis.cpp`'s `fft_radix2()`. Instead, we create an internal `kestrel::detail::RealFft` (in `src/dsp_fft.hpp` / `src/dsp_fft.cpp`) tailored for real-time convolution:

| Dimension | `audio_analysis::fft_radix2` `[ACCEPTED]` | Convolution `detail::RealFft` `[PROPOSED]` |
|---|---|---|
| Transform type | Complex-to-complex `N = 4096` | Real-to-complex / Complex-to-real `N = 1024` (via `N/2 = 512` packed complex FFT + post/pre-unpacking) |
| Arithmetic | `double` (`std::complex<double>`) | `float` split-complex (`re[513]`, `im[513]`) |
| Scaling | Forward unnormalized (`1`); no inverse | Forward unnormalized (`1`); Inverse scaled by `1 / N` |
| Twiddle storage | Computed on the fly (`w *= w_len`) | Precomputed immutable `std::vector<float>` (`cos`/`sin` in `double`, narrowed to `float`) |
| RT allocation | Allocates `std::vector` | **Zero allocations** in `forward()` / `inverse()` (caller-owned work span) |
| `audio_analysis` risk | Untouched — 100% bit-exact preservation | Independent unit tests against DFT reference (`< 1e-5` float32 error) |

### 4.2 Mathematical Conventions & Numerical Properties

- **Forward DFT (`N = 1024`):**
  $$X[k] = \sum_{n=0}^{N-1} x[n] \, e^{-j 2\pi k n / N}, \quad k = 0, \dots, N/2$$
- **Inverse DFT (`N = 1024`):**
  $$x[n] = \frac{1}{N} \left( X[0] + (-1)^n X[N/2] + 2 \operatorname{Re} \sum_{k=1}^{N/2 - 1} X[k] \, e^{+j 2\pi k n / N} \right)$$
  *(Implemented via conjugate-symmetry packing into an `N/2 = 512` complex radix-2 IFFT, cutting butterfly work in half.)*
- **Float vs. Double:** Using `float` with precomputed `double`-precision twiddles gives ~`120–135 dB` SNR on `1024`-point FFTs (well below 24-bit / float32 noise floor), halves memory bandwidth for the FDL, and enables auto-vectorization (SSE2/AVX2/NEON) on contiguous `re[]` / `im[]` split-complex arrays without platform intrinsics.
- **Thread Safety:** `TwiddleTable` is `const`-initialized once off-RT inside `PreparedImpulseResponse` and never mutated.
- **Worst-Case Cost:** One `N/2 = 512` complex FFT = `512 * log2(512) / 2 = 2,304` complex butterflies per hop (`512` frames) ≈ `4.5` butterflies/frame.

---

## 5. Partitioned Convolution Algorithm (`[PROPOSED]`)

### 5.1 Comparison & Selection

| Algorithm | Latency | CPU Uniformity | Complexity | Verdict |
|---|---:|---|---|---|
| **Uniform Partitioned Overlap-Save (UPOLS), `B=512, N=1024`** | `B = 512` frames (`10.67 ms`) | **Constant** per `B`-frame hop | Low | **SELECTED** |
| **Uniform Partitioned Overlap-Add (UPOA), `B=512, N=1024`** | `B = 512` frames (`10.67 ms`) | Constant, but requires overlap-add buffer + extra additions | Low | Rejected (OLS avoids output overlap-add state) |
| **Non-Uniform / Dual-Stage (e.g., `64` + `512` + `4096`)** | `64` frames (`1.33 ms`) | **Spiky** (large FFTs on coarse boundaries) | High (multi-scheduler) | Rejected for DSP-007 (unnecessary risk; `10.67 ms` is natural for wet reverb) |

### 5.2 Exact UPOLS Equations

Let partition size $B = 512$, FFT size $N = 2B = 1024$, bins $K = N/2 + 1 = 513$, and IR partition count $P = \lceil L_{\text{IR}} / B \rceil$.

1. **Off-RT IR Partitioning ($p = 0, \dots, P-1$):**
   $$h_p[n] = \begin{cases} h[pB + n], & 0 \le n < B \text{ and } pB + n < L_{\text{IR}} \\ 0, & \text{otherwise} \end{cases}$$
   $$H_p[k] = \operatorname{RFFT}_{N}(h_p)[k], \quad k \in [0, K)$$
2. **Per-Hop Input Overlap-Save Window (hop $m$):**
   Concatenate previous $B$ input samples (`prev_block[0..B)`) with new $B$ input samples (`curr_block[0..B)`):
   $$x_m[n] = \begin{cases} x[(m-1)B + n], & 0 \le n < B \\ x[mB + (n - B)], & B \le n < 2B \end{cases}$$
   $$X_m[k] = \operatorname{RFFT}_{N}(x_m)[k]$$
3. **Frequency-Domain Delay Line (FDL) & Complex MAC:**
   Store $X_m$ at ring slot `fdl_head = (fdl_head + P - 1) % P` (or advancing modulo $P$):
   $$Y_m[k] = \sum_{p=0}^{P-1} X_{m-p}[k] \cdot H_p[k], \quad k \in [0, K)$$
   Summation order is strictly $p = 0, 1, \dots, P-1$ for deterministic floating-point reproducibility.
4. **Inverse FFT & Overlap-Save Discard:**
   $$y_m[n] = \operatorname{IRFFT}_{N}(Y_m)[n], \quad n \in [0, N)$$
   Discard the first $B$ aliased samples ($n \in [0, B)$) and emit the valid linear-convolution samples $y_m[B \dots 2B - 1]$.

### 5.3 Arbitrary Render Block Sizes (`1..4096`) & Bit-Exact Invariance

`mix_and_process_buses()` receives `frame_count ∈ [1, block_size]` where `block_size ∈ [1, 4096]` (and MIDI events split blocks arbitrarily). To guarantee **bit-exact block-size invariance**:

- Each `AuxConvolverState` owns:
  - `input_fifo` (`B = 512` frames per active input channel, write cursor `fifo_pos ∈ [0, B)`)
  - `output_fifo` (`B = 512` frames per output channel, **pre-filled with `B` zeros** at initialization/reset)
- For every incoming sample $f \in [0, \text{frame\_count})$:
  1. Read output sample from `output_fifo[fifo_pos]` (which is `0.0F` during the initial `B`-frame latency).
  2. Write incoming sample into `input_fifo[fifo_pos]`.
  3. Increment `fifo_pos`.
  4. When `fifo_pos == B`:
     - Execute one UPOLS hop (`prev_block` + `input_fifo` → RFFT → FDL MAC → IRFFT → `output_fifo`).
     - Copy `input_fifo` → `prev_block`, reset `fifo_pos = 0`.
- **Result:** The exact same sequence of $B$-sample hops runs at frame indices $512, 1024, 1536, \dots$ regardless of whether `block_size` is `1`, `64`, `128`, `512`, or `4096`.

```mermaid
flowchart LR
    In["Aux Send Accumulator (frame_count in 1..4096)"] --> FIFO_In["input_fifo (B=512)"]
    FIFO_In -->|"when fifo_pos == 512"| Hop["Overlap-Save Window [prev_512 | curr_512]"]
    Hop --> RFFT["RFFT (N=1024)"]
    RFFT --> FDL["FDL Ring (P partitions)"]
    IR["Immutable H_p[k]"] --> MAC["Sum p=0..P-1: X_{m-p} * H_p"]
    FDL --> MAC
    MAC --> IRFFT["IRFFT (N=1024) + Discard [0..511]"]
    IRFFT --> FIFO_Out["output_fifo (B=512, pre-zeroed)"]
    FIFO_Out --> Out["Aux SVF -> EQ -> Comp -> Gain -> Pan"]
```

---

## 6. IR Loading, Validation & Storage (`[PROPOSED]`)

### 6.1 Off-RT Pipeline (`prepare_impulse_response()`)

1. **Resolve source:** Either `file_path` (mutually exclusive with non-empty `interleaved_samples`) or inline `interleaved_samples`. Reject if both or neither are set (`InvalidConfig`).
2. **Read & validate WAV:** Bounded `read_wav_metadata_file()` / `decode_wav_file()` with max file size cap (`64 MiB`). Map `FileNotFound` / `IoError` / `InvalidWav` / `UnsupportedFormat`.
3. **Validate format & layout:**
   - `channel_count` must match `IrChannelLayout`: `1` (`Mono`), `2` (`Stereo`), `4` (`TrueStereo4`). Reject any other count (`InvalidChannelLayout`).
   - `frame_count > 0` (`EmptyImpulseResponse`).
   - `sample_rate ∈ [8000, 192000]` (`InvalidSampleRate`); if `sample_rate != 48000`: require `allow_resample == true` (offline WindowedSinc32 resampling to `48000 Hz`, else `InvalidSampleRate`).
4. **Validate duration & samples:**
   - Post-resample `frame_count <= kMaxIrFrames` (`240,000` frames = `5.0 s`; else `IrDurationExceeded`).
   - Every sample must be `std::isfinite()` (`NonFiniteSamples`) and `|x| <= max_allowed_peak` (`ClippedSamples`).
5. **Partition & FFT:**
   - Compute $P = \lceil L_{\text{IR}} / 512 \rceil$, check `paths * P * 513 * 8 <= max_ir_bytes` (`MemoryBudgetExceeded`).
   - Construct `TwiddleTable(1024)`, zero-pad final partition, compute `RFFT(1024)` for every partition and path into contiguous split-complex arrays (`re[]`, `im[]`).
6. **Publish immutable handle:** Return `std::shared_ptr<const PreparedImpulseResponse>`. No mutation is ever possible after `prepare_impulse_response()` returns.

---

## 7. Stereo & True-Stereo Routing Matrix (`[PROPOSED]`)

| `IrChannelLayout` | Paths | Exact Output Equations (Deterministic Summation Order) |
|---|---:|---|
| **`Mono`** (`1` ch) | 1 | $y_L = x_L * h_0$, $\quad y_R = x_R * h_0$ (two independent FDLs sharing $H_0$; preserves stereo separation of sends) |
| **`Stereo`** (`2` ch) | 2 | $y_L = x_L * h_L$, $\quad y_R = x_R * h_R$ (zero cross-bleed) |
| **`TrueStereo4`** (`4` ch: `0=LL, 1=LR, 2=RL, 3=RR`) | 4 | $y_L = (x_L * h_{LL}) + (x_R * h_{RL})$, $\quad y_R = (x_L * h_{LR}) + (x_R * h_{RR})$ |

For `TrueStereo4`, only **2** input FDLs ($X_L$ and $X_R$) are needed (not 4), and 4 complex MAC accumulations produce $Y_L$ and $Y_R$ (`LL + RL`, `LR + RR` in that exact order).

---

## 8. Auxiliary Return Integration & Tail Semantics (`[PROPOSED]`)

1. **Placement:** Convolution sits at the **front** of each auxiliary return's DSP chain, processing the accumulated send signal:
   `Aux Send Accumulation -> [Convolution Reverb] -> Aux SVF -> Aux EQ -> Aux Compressor -> Aux Gain -> Aux Pan -> Master Sum`.
   *(Rationale: Aux SVF/EQ/Compressor shape the wet reverb return, matching standard studio/DAW aux-return topology and preserving all DSP-006 return controls.)*
2. **Wet Trim & Gain/Pan:** `wet_trim_db` scales the convolver output before Aux SVF; `aux.linear_gain`, `aux.pan_gain_l`, `aux.pan_gain_r` remain after Aux Compressor, unchanged from DSP-006.
3. **Multiple Returns & IR Sharing:** Up to `kMaxBuses - 1 = 7` aux returns can each enable convolution, sharing the same `std::shared_ptr<const PreparedImpulseResponse>` with zero IR duplication. Each return owns its own `AuxConvolverState` (FDL + FIFOs).
4. **Muted Return (`aux.muted == true`):** Preserves DSP-006 static-mute contract: emits exact silence and **freezes** `AuxConvolverState` (does not advance FIFOs, FDL, or hop counter).
5. **Tail Detection (`has_pending_mixer_tail()`):**
   - Each non-muted active convolver tracks `remaining_tail_frames` (set to $L_{\text{IR}} + B$ whenever any non-zero input sample enters the convolver, and decremented by `frame_count` per processed block, clamped at `0`).
   - Because the convolver feeds Aux SVF and Aux EQ, both `remaining_tail_frames > 0` **and** existing `aux_states[a]` / `aux_eq_states[a]` checks apply in `has_pending_mixer_tail()`, ensuring the tail continues until both the IR tail and any post-convolver SVF/EQ ringing have finished.
   - Muted returns (`aux.muted == true`) are excluded from `has_pending_mixer_tail()`, matching DSP-006.
   - `offline_renderer.cpp` continues enforcing `config.max_tail_frames` (`kMaxTailFrames = 60 s`). On tail-cap exhaustion, `render_midi_to_buffer()` / `render_midi_to_wav_file()` terminates cleanly with `report.tail_frames == tail_budget` (no error, no truncation artifact beyond the cap).

---

## 9. Memory & Bounded-Resource Architecture (`[PROPOSED]`)

Existing `kMaxMixerScratchBytes = 16 MiB` `[ACCEPTED]` remains dedicated to block-sized mixer accumulators and small IIR states. Convolution uses **separate, checked budgets** so `16 MiB` is not silently inflated or exhausted by a single IR:

### Exact Memory Calculations (`B = 512`, `N = 1024`, `K = 513` complex bins, `8` bytes/complex bin)

| Configuration | `P` | Shared IR (`PreparedImpulseResponse`) | Per-Instance FDL (`2` streams) | Per-Instance FIFOs + Work | Total (`1` instance) | Total (`7` instances, shared IR) |
|---|---:|---:|---:|---:|---:|---:|
| **5.0 s Mono** (`240,000` fr) | `469` | `1.84 MiB` | `3.67 MiB` | `20.0 KiB` | `5.53 MiB` | `27.67 MiB` |
| **5.0 s Stereo** (`240,000` fr) | `469` | `3.67 MiB` | `3.67 MiB` | `20.0 KiB` | `7.36 MiB` | `29.51 MiB` |
| **5.0 s TrueStereo4** (`240,000` fr) | `469` | `7.34 MiB` | `3.67 MiB` | `20.0 KiB` | `11.03 MiB` | `33.18 MiB` |
| **10.0 s TrueStereo4** (`480,000` fr) | `938` | `14.68 MiB` | `7.34 MiB` | `20.0 KiB` | `22.04 MiB` | `66.22 MiB` |

*(Note: `5.0 s` TrueStereo4 with 7 instances sharing 1 IR = `33.18 MiB` total (`7.34 MiB` IR + `25.84 MiB` runtime state, fitting inside `kMaxConvolutionIrBytes = 32 MiB` + `kMaxConvolutionStateBytes = 32 MiB`). `10.0 s` TrueStereo4 across 7 instances would require `66.22 MiB`.)*

- **No Double-Counting:** `PreparedImpulseResponse` is accounted against `kMaxConvolutionIrBytes` at `prepare_impulse_response()` time; `allocate_bus_mixer_state()` accounts only `AuxConvolverState` (FDL + FIFOs + FFT work) against `kMaxConvolutionStateBytes` using `detail::checked_mul` and `checked_add`.
- **Atomic Candidate Swap:** `BusMixerState candidate` allocates all convolution vectors before `out_state.swap(candidate)` (`noexcept`), preventing partial state replacement on `bad_alloc` or `MemoryBudgetExceeded`.

---

## 10. Real-Time Correctness & Failure Behavior (`[PROPOSED]`)

- **Off-RT vs. RT Boundary:** File I/O, WAV decoding, resampling, IR FFT preparation, and all allocations happen exclusively in `prepare_impulse_response()` and `allocate_bus_mixer_state()`.
- **RT Preflight (before clearing outputs or mutating any state):**
  1. `plan.any_aux_convolution_enabled` matches `aux.convolution_enabled` across `plan.aux_buses`.
  2. Every enabled aux return has `convolution_ir != nullptr` with valid `partition_count > 0` and matching `state.aux_convolver_states.size() == plan.aux_bus_count`.
  3. Every active `AuxConvolverState` has exact FDL/FIFO/work sizes, `fifo_pos < kConvolutionPartitionSize`, `fdl_head < partition_count`, and finite FDL/FIFO samples.
  4. Input finiteness preflight on source/group buffers before clearing outputs.
- **Processing-Time Failures:** Once sample processing begins inside `mix_and_process_buses()`, non-finite output returns `BusMixerErrorCode::NonFiniteOutput` without promising rollback of already-processed samples/frames (consistent with DSP-006).

---

## 11. Testing, Benchmarking & Listening Plans (`[PROPOSED]`)

- **CTest Unit & Integration Suite (20 required test cases, zero timing thresholds in CTest):**
  1. Dirac impulse (`[1, 0, ...]`) reproduces input within `1e-5F` after `B = 512` latency.
  2. Single-tap IR with known gain (`g` at offset `d`) matches `g * x[n - d - B]`.
  3. Short IR (`< B`) vs. direct time-domain convolution reference (`max |err| < 1e-5F`).
  4. Multi-partition IR (`> 4 * B`) vs. direct time-domain reference (`max |err| < 2e-5F`).
  5. Partition-boundary (`L_IR = 512, 513, 1024`) & partial-block (`frame_count = 1, 17, 511, 513, 4096`) correctness.
  6. Bit-exact block-size invariance (`block_size = 1, 64, 128, 512, 4096` produce identical `std::bit_cast` output).
  7. Stereo isolation (`Stereo` L-only input yields `0.0F` on R) & `TrueStereo4` 4-path matrix (`LL, LR, RL, RR`).
  8. Off-RT rejection: missing file, unsupported format, invalid sample rate, invalid channel count, empty IR, `> 5.0 s` IR, non-finite/clipped IR, `MemoryBudgetExceeded`, `AllocationFailed` (preserving prior `BusMixerState`).
  9. RT safety: zero-allocation verification (`malloc`/operator `new` hook), preflight rejection without state mutation, non-finite input rejection, deterministic repeat renders.
  10. EOT tail continuation, `max_tail_frames` cap enforcement, muted aux freeze/silence, and full DSP-006 + KSE-005 golden regression pass.
- **Performance Benchmark (separate executable, not in CTest):**
  Measure `1`, `2`, `4`, `7` active convolvers across `Mono`/`Stereo`/`TrueStereo4`, `1.0 s` / `2.5 s` / `5.0 s` IRs, and `block_size ∈ {64, 128, 512}` on GCC, Clang, and MSVC Release; report CPU time, `ns/frame`, `RTF`, memory footprint, and worst-case block time (target `RTF < 0.25` for `1x 5s TrueStereo4` at `48 kHz`).
- **Listening Evidence Pack (synthetic IRs only, zero proprietary assets):**
  Dirac reference, short room (`0.4 s`), long hall (`2.5 s`), exponential decay, stereo separation, true-stereo crossfeed, multi-return comparison, tail continuation, and matched-loudness (`-20.0 dBFS`, `|dRMS| <= 0.1 dB`) pairs.

---

## 12. Implementation Decomposition (`[PROPOSED]`)

| Phase | Scope | Exit Gate |
|---|---|---|
| **DSP-007a** | `detail::RealFft` + `TwiddleTable` | Unit tests vs. DFT (`< 1e-5F`), zero-alloc RT check, `audio_analysis` unchanged |
| **DSP-007b** | `PreparedImpulseResponse` + `prepare_impulse_response()` | WAV/layout/duration/clip/resampling/budget validation tests |
| **DSP-007c** | UPOLS core (`AuxConvolverState`) + `Mono`/`Stereo`/`TrueStereo4` | Dirac, direct-convolution reference, block-size invariance (`1..4096`), zero-alloc |
| **DSP-007d** | `BusMixerConfig` / `BusRoutingPlan` / `BusMixerState` / tail integration | Preflight, mute freeze, EOT tail, `max_tail_frames`, DSP-006/KSE-005 regressions |
| **DSP-007e** | Benchmark suite + synthetic listening pack + `ROADMAP.md` | Cross-compiler Release benchmarks (GCC/Clang/MSVC) & listening pack review |

---

## 13. Risks, Trade-Offs & Unresolved Decisions (`[PROPOSED]`)

1. **Maximum IR Duration (`5.0 s` vs. `10.0 s` at `48 kHz`):** Design proposes `5.0 s` (`240,000` frames, `7.34 MiB` TrueStereo4 IR, `33.18 MiB` for 7 shared instances) vs. `10.0 s` (`480,000` frames, `14.68 MiB` IR, `66.22 MiB` for 7 shared instances). **Requires user decision.**
2. **Partition Size (`B = 512` / `10.67 ms` vs. `B = 256` / `5.33 ms`):** `B = 512` halves CPU MACs vs `B = 256` at `10.67 ms` latency. **Requires user confirmation.**
3. **API-Only vs. Manifest Schema v2:** Proposed API-only in DSP-007 (matching DSP-006). **Requires user confirmation.**
4. **Resampling of Non-48 kHz IRs:** Proposed off-RT WindowedSinc32 resampling when `allow_resample == true`. **Requires user confirmation.**
5. **Convolver Placement (`Pre-SVF` vs. `Post-EQ/Comp`):** Proposed `Convolution -> SVF -> EQ -> Comp -> Gain -> Pan`. **Requires user confirmation.**

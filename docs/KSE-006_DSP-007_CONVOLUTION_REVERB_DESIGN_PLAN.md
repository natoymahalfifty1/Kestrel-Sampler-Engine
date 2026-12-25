# KSE-006 DSP-007 — Partitioned Convolution Reverb Design & Architecture Plan

**Revision:** `R1` (Independent Review Remediation)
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
- **FFT Foundation:** A dedicated internal real/complex radix-2 FFT utility (`kestrel::detail::RealFft`) with precomputed immutable twiddle tables and zero RT allocations, leaving `src/audio_analysis.cpp`'s `fft_radix2()` untouched so all existing `kestrel_audio_analysis_tests` and golden outputs remain bit-exact.
- **Channel Topologies:** Explicit `IrChannelLayout` supporting `Mono` (`1` path), `Stereo` (`2` independent L/R paths), and `TrueStereo4` (`4` paths: `L→L`, `L→R`, `R→L`, `R→R`), with deterministic summation order.
- **Aux Return Placement:** `Aux Send Accumulation -> [Convolution Reverb (optional)] -> Aux SVF -> Aux EQ -> Aux Compressor -> Aux Gain -> Aux Pan -> Master Sum`.
- **Enforceable IR Memory Budget & Ownership:** An off-RT `ConvolutionIrRegistry` enforces an aggregate `kMaxConvolutionIrBytes = 32 MiB` cap across all live unique `PreparedImpulseResponse` objects; `BusRoutingPlan` holds `std::shared_ptr<const PreparedImpulseResponse>` strictly off-RT so the audio callback never modifies atomic reference counts or destroys IRs.
- **O(1) Structural RT Preflight:** RT preflight checks structural invariants, indices, and vector sizes in `O(aux_bus_count)` without scanning FDL buffers; data finiteness is checked at point-of-use as samples enter/exit FIFOs and during hop/MAC processing.
- **Exact Tail & Cap Reporting:** Exact block-level tail accounting (`remaining_tail_frames`) tracks the last non-zero input offset, and `RenderReport::tail_budget_exhausted` `[PROPOSED]` explicitly reports truncation when `max_tail_frames` is reached with pending tail.

> [!NOTE]
> **Accepted Contracts vs. Proposed Decisions:** `[ACCEPTED]` marks existing KSE-005/DSP-006 contracts verified in `main` (`57c8bd8dc5fc9475504a35a57303890dba3e4faa`); `[PROPOSED]` marks new DSP-007 design choices awaiting formal user acceptance.

---

## 2. Verified Source Architecture (`main` @ `57c8bd8d`)

1. **`include/kestrel/bus_mixer.hpp` & `src/bus_mixer.cpp` `[ACCEPTED]`:**
   - `kMaxBuses = 8U` (`source_bus_count >= 1`, `source_bus_count + aux_bus_count <= 8`), `kMaxMixerGroups = 256U`, `kMaxMixerScratchBytes = 16 MiB`, `kMaxAuxSendDefinitions = 16U`.
   - `AuxBusDefinition` wraps `BusDefinition processing{}`.
   - `allocate_bus_mixer_state()` performs overflow-checked byte accounting (`detail::checked_mul`, `checked_add`), constructs a complete local `BusMixerState candidate`, maps `std::bad_alloc` → `AllocationFailed` and `std::length_error` → `MemoryBudgetExceeded`, and commits via `noexcept` `out_state.swap(candidate)`.
   - `mix_and_process_buses()` validates plan/state before clearing outputs or mutating state, processes source buses and sends in ascending/declaration order, processes non-muted aux returns (`SVF -> EQ -> Compressor -> gain -> pan`), freezes state on `aux.muted == true`, and runs `master_eq` then `master_compressor`.
   - `has_pending_mixer_tail()` returns `true` if any enabled non-muted group/source/aux SVF or EQ (or master EQ) has non-zero state.
2. **`include/kestrel/offline_renderer.hpp` & `src/offline_renderer.cpp` `[ACCEPTED]`:**
   - `kDefaultRenderBlockSize = 128U`, `kMaxRenderBlockSize = 4096U`, `kMaxTailFrames = 48000 * 60` (`60 s`).
   - `render_midi_to_buffer()` / `render_midi_to_wav_file()` split blocks at MIDI event and tail boundaries, passing any `chunk ∈ [1, config.block_size]` to `mix_and_process_buses()`.
   - At EOT, the tail loop stops when `(engine.active_voice_count() == 0 && !mixer_tail) || tail_done >= tail_budget`.
3. **`src/audio_analysis.cpp` `[ACCEPTED]`:**
   - `fft_radix2(std::vector<std::complex<double>>& x)` (`lines 93-127`) is an iterative in-place Cooley-Tukey radix-2 FFT (`kFftSize = 4096U`).
4. **`include/kestrel/wav_reader.hpp` & `src/wav_reader.cpp` `[ACCEPTED]`:**
   - Safe RIFF/WAV parser supporting `Pcm16`, `Pcm24`, `Pcm32`, `Float32`, `WAVE_FORMAT_EXTENSIBLE`, and `decode_wav_file()`.

---

## 3. Proposed API Signatures (`[PROPOSED]`)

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

/// Off-RT aggregate registry enforcing kMaxConvolutionIrBytes across all live unique IRs.
class ConvolutionIrRegistry final {
public:
    explicit ConvolutionIrRegistry(std::size_t max_bytes = kMaxConvolutionIrBytes) noexcept;
    [[nodiscard]] std::size_t capacity_bytes() const noexcept;
    [[nodiscard]] std::size_t reserved_bytes() const noexcept;
};

struct PrepareIrResult final {
    std::shared_ptr<const PreparedImpulseResponse> ir;
    ConvolutionErrorCode error{ConvolutionErrorCode::None};
    std::string message;
    [[nodiscard]] bool ok() const noexcept { return ir != nullptr; }
};

/// Off-RT only: Loads/validates/resamples to 48 kHz, partitions, computes immutable
/// spectra + twiddles, and reserves memory against `registry` (clamped to <= kMaxConvolutionIrBytes).
[[nodiscard]] PrepareIrResult prepare_impulse_response(
    const ConvolutionIrSource& source,
    ConvolutionIrRegistry& registry);

struct AuxConvolutionConfig final {
    bool enabled{false};
    std::shared_ptr<const PreparedImpulseResponse> ir; // Must be non-null when enabled
    float wet_trim_db{0.0F}; // Finite, [-24.0F, +24.0F]; applied before Aux SVF/EQ/Comp
};

} // namespace kestrel
```

### Integration into Existing DSP-006 Structs (`[PROPOSED]`)

- `AuxBusDefinition` gains `AuxConvolutionConfig convolution{};` (default `enabled = false`).
- `ResolvedBusConfig` gains `bool convolution_enabled{false}`, `std::shared_ptr<const PreparedImpulseResponse> convolution_ir`, and `float convolution_wet_trim_linear{1.0F}`.
- `BusRoutingPlan` gains `bool any_aux_convolution_enabled{false}`.
- `BusMixerState` gains `std::vector<AuxConvolverState> aux_convolver_states` (sized `any_aux_convolution_enabled ? aux_bus_count : 0`).
- `RenderReport` proposes `bool tail_budget_exhausted{false}` (see Section 8.2).

---

## 4. FFT Architecture (`[PROPOSED]`)

### 4.1 Decision: Dedicated Internal Convolution FFT (`kestrel::detail::RealFft`)

`src/audio_analysis.cpp`'s `fft_radix2()` is **not** modified, guaranteeing 100% bit-exact preservation of all existing `kestrel_audio_analysis_tests` and golden outputs. Convolution uses `kestrel::detail::RealFft` (`src/dsp_fft.hpp` / `src/dsp_fft.cpp`):

- **Algorithm:** `N = 1024`-point real-to-complex / complex-to-real FFT implemented via an `M = N/2 = 512`-point packed complex radix-2 FFT (`float` split-complex arrays `re[]`, `im[]`).
- **Scaling:** Forward transform is unnormalized (`1`); inverse transform scales by `1 / N` (`1.0F / 1024.0F`).
- **Twiddle & Bit-Reversal Ownership:** Computed once in `double` during `TwiddleTable(1024)` construction inside `prepare_impulse_response()`, narrowed to `float`, and stored immutably inside `PreparedImpulseResponse`:
  - `fft_twiddles_re`, `fft_twiddles_im`: `M/2 = 256` floats each (`256 * 2 * 4 = 2,048` bytes).
  - `unpack_twiddles_re`, `unpack_twiddles_im`: `M/2 = 256` floats each (`256 * 2 * 4 = 2,048` bytes).
  - `bit_reverse`: `M = 512` `std::uint16_t` (`512 * 2 = 1,024` bytes).
  - **Total `TwiddleTable` size:** `5,120` bytes (`5.0000 KiB`).
- **RT Safety & SIMD:** Zero allocations, zero `std::cos`/`std::sin` calls in RT, thread-safe `const` sharing, contiguous `re[]`/`im[]` split-complex layout for portable auto-vectorization.
- **Worst-Case Cost:** One `M = 512` complex FFT = `(M/2) * log2(M) = 256 * 9 = 2,304` complex butterflies + `512` unpack/pack operations per `512`-frame hop.

---

## 5. Partitioned Convolution Algorithm (`[PROPOSED]`)

### 5.1 Selection: Uniform Partitioned Overlap-Save (UPOLS, `B = 512`, `N = 1024`)

UPOLS (`B = 512`, `N = 1024`, `K = 513`) is selected over UPOA (avoids output overlap-add state) and non-uniform dual-stage partitioning (avoids uneven CPU spikes and multi-scheduler complexity). A `10.67 ms` (`512 / 48000`) algorithmic latency is musically natural for wet-only auxiliary reverb returns.

### 5.2 Exact UPOLS Equations, FDL Indexing & Direct-Convolution Equivalence

Let $B = 512$, $N = 2B = 1024$, $K = N/2 + 1 = 513$, and $P = \lceil L_{\text{IR}} / B \rceil$.

1. **Initialization (Reset):** All FDL buffers (`fdl_re`, `fdl_im`), `input_fifo`, `prev_input`, `output_fifo`, `fft_time_work`, `fft_complex_work`, and `accum_spec` are zero-initialized (`0.0F`); `fifo_pos = 0`, `fdl_head = 0`, `remaining_tail_frames = 0`.
2. **Off-RT IR Spectra ($p = 0, \dots, P-1$):**
   $$h_p[n] = \begin{cases} h[pB + n], & 0 \le n < B \text{ and } pB + n < L_{\text{IR}} \\ 0, & \text{otherwise} \end{cases}, \qquad H_p[k] = \operatorname{RFFT}_{N}(h_p)[k]$$
3. **Hop Input & Ring-Head Advancement (hop $m = 0, 1, 2, \dots$):**
   At sample $n_{\text{in}} = (m + 1) B - 1$ (when `fifo_pos` reaches $B$):
   - Assemble $x_m[0 \dots B-1] = \text{prev\_input}[0 \dots B-1]$ and $x_m[B \dots 2B-1] = \text{input\_fifo}[0 \dots B-1]$.
   - Compute $X_m = \operatorname{RFFT}_N(x_m)$ and write $X_m$ into FDL slot `fdl_head`.
   - Accumulate over $p = 0, 1, \dots, P-1$ in ascending $p$ order:
     $$\text{slot}(p) = (\text{fdl\_head} + p) \bmod P$$
     $$Y_m[k] = \sum_{p=0}^{P-1} \text{FDL}[\text{slot}(p)][k] \cdot H_p[k] = \sum_{p=0}^{P-1} X_{m-p}[k] \cdot H_p[k]$$
   - Advance ring head backward modulo $P$ for the next hop:
     $$\text{fdl\_head}_{\text{next}} = (\text{fdl\_head} == 0) \;?\; (P - 1) : (\text{fdl\_head} - 1)$$
   - Compute $y_m[0 \dots N-1] = \operatorname{IRFFT}_N(Y_m)$, discard aliased $y_m[0 \dots B-1]$, copy $y_m[B \dots 2B-1]$ into `output_fifo[0 \dots B-1]`, copy `input_fifo` → `prev_input`, and reset `fifo_pos = 0`.
4. **Proof of `B`-Frame Latency & Direct-Convolution Equivalence:**
   - For $n \in [0, B-1]$ (before hop $m=0$ completes), `output_fifo` emits its pre-zeroed `B` frames: $y_{\text{out}}[n] = 0$.
   - At $n = B - 1$, hop $m=0$ computes $y_0[B + r] = \sum_{k=0}^{B-1} h_0[k] \, x[r - k]$ for $r \in [0, B-1]$, which is emitted at $y_{\text{out}}[B + r]$ during the next $B$ samples ($n \in [B, 2B-1]$).
   - By induction, at hop $m$, circular convolution of $2B$-sample $x_m$ with zero-padded $h_p$ is alias-free in $[B, 2B-1]$, summing all $P$ partitions to:
     $$y_{\text{out}}[mB + B + r] = y_m[B + r] = \sum_{k=0}^{L_{\text{IR}}-1} h[k] \, x[mB + r - k], \quad r \in [0, B-1]$$
     Thus $y_{\text{out}}[n + B] = (x * h)[n]$ for every sample $n \ge 0$, independent of render `block_size ∈ [1, 4096]`.

```mermaid
flowchart LR
    In["Aux Send Accumulator (frame_count in 1..4096)"] -->|"isfinite check"| FIFO_In["input_fifo (B=512)"]
    FIFO_In -->|"when fifo_pos == 512"| Hop["Assemble [prev_input | input_fifo]"]
    Hop --> RFFT["RFFT (N=1024)"]
    RFFT --> FDL["FDL Ring slot=fdl_head (P partitions)"]
    IR["Immutable H_p[k]"] --> MAC["Sum p=0..P-1: FDL[(head+p)%P] * H_p"]
    FDL --> MAC
    MAC --> IRFFT["IRFFT (N=1024) + Discard [0..511]"]
    IRFFT -->|"isfinite check"| FIFO_Out["output_fifo (B=512, pre-zeroed)"]
    FIFO_Out -->|"isfinite check"| Out["wet_trim -> Aux SVF -> EQ -> Comp -> Gain -> Pan"]
```

---

## 6. IR Loading, Validation & Storage (`[PROPOSED]`)

1. **Authoritative Source Rules:**
   - `file_path` and non-empty `interleaved_samples` are mutually exclusive (`InvalidConfig` if both or neither).
   - For **file-based** sources (`file_path` non-empty): WAV container metadata (`sample_rate`, `channel_count`, `frame_count`) is **authoritative**; `source.sample_rate` must be default (`48000`) and `source.channel_count` must be `0` (or match the file, else `InvalidConfig`).
   - For **inline** sources (`interleaved_samples` non-empty): `source.sample_rate` and `source.channel_count` are authoritative and `interleaved_samples.size() % channel_count == 0` is required.
2. **Decode & Channel Conversion:**
   - File path uses `decode_wav_file()` (max `64 MiB` file cap), which already returns planar float `AudioBuffer::channel_data(ch)` — no intermediate interleave buffer is needed.
   - Inline `interleaved_samples` is de-interleaved into planar channel buffers during validation.
3. **Validation Rules:**
   - `channel_count` must match `IrChannelLayout`: `1` (`Mono`), `2` (`Stereo`), `4` (`TrueStereo4`) → else `InvalidChannelLayout`.
   - `frame_count > 0` → else `EmptyImpulseResponse`.
   - `sample_rate ∈ [8000, 192000]` → else `InvalidSampleRate`; if `sample_rate != 48000`, require `allow_resample == true` (off-RT `WindowedSinc32` resampling to `48,000 Hz`, else `InvalidSampleRate`).
   - Post-resample `frame_count <= kMaxIrFrames` (`240,000` frames) → else `IrDurationExceeded`.
   - `max_allowed_peak` must be finite and in `(0.0F, 1.0F]` (`InvalidConfig`).
   - Every IR sample must satisfy `std::isfinite(s)` (`NonFiniteSamples`) and `std::fabs(s) <= max_allowed_peak` (`PeakThresholdExceeded`).
   - `wet_trim_db` in `AuxConvolutionConfig` must be finite and in `[-24.0F, +24.0F]` (`InvalidConfig`).
4. **Budget Reservation & Publication:**
   - `ConvolutionIrRegistry` clamps any requested cap to `<= kMaxConvolutionIrBytes` (`32 MiB`) so callers cannot bypass the ceiling.
   - `prepare_impulse_response()` reserves `ir_total_bytes` in `registry` off-RT; the returned `std::shared_ptr<const PreparedImpulseResponse>` carries a custom deleter that releases `ir_total_bytes` back to `registry` when the last off-RT owner is destroyed.

---

## 7. Stereo & True-Stereo Routing Matrix (`[PROPOSED]`)

| `IrChannelLayout` | Paths | Exact Output Equations (Deterministic Summation Order) |
|---|---:|---|
| **`Mono`** (`1` ch) | 1 | $y_L = x_L * h_0$, $\quad y_R = x_R * h_0$ (2 independent FDLs sharing $H_0$) |
| **`Stereo`** (`2` ch) | 2 | $y_L = x_L * h_L$, $\quad y_R = x_R * h_R$ (zero cross-bleed) |
| **`TrueStereo4`** (`4` ch: `0=LL, 1=LR, 2=RL, 3=RR`) | 4 | $y_L = (x_L * h_{LL}) + (x_R * h_{RL})$, $\quad y_R = (x_L * h_{LR}) + (x_R * h_{RR})$ |

---

## 8. Auxiliary Return Integration & Exact Tail Semantics (`[PROPOSED]`)

### 8.1 Chain Placement, Mute & Ownership Lifetime

- **Chain Order:** `Aux Send Accumulation -> [Convolution Reverb] -> wet_trim_linear -> Aux SVF -> Aux EQ -> Aux Compressor -> Aux Gain -> Aux Pan -> Master Sum`.
- **Muted Return (`aux.muted == true`):** Emits exact silence and **freezes** `AuxConvolverState` (does not advance `fifo_pos`, `fdl_head`, FDL, or `remaining_tail_frames`).
- **RT Ownership Lifetime:** `BusRoutingPlan` owns `std::shared_ptr<const PreparedImpulseResponse>` strictly off-RT. `mix_and_process_buses()` receives `const BusRoutingPlan&`, reading raw `const PreparedImpulseResponse*` without copying, resetting, or decrementing `shared_ptr` refcounts on the audio thread.

### 8.2 Exact Tail Accounting & Tail-Cap Reporting

Let each non-muted active convolver maintain `std::uint64_t remaining_tail_frames{0U}`.
Because an impulse at sample $f$ inside a block of `frame_count` frames produces its final non-zero convolution output at $B + L_{\text{IR}} - 1$ frames **after** sample $f$, the block-level update rule is:

1. Scan the block's incoming stereo send samples $f \in [0, \text{frame\_count})$ to find the **last** non-zero offset $f_{\text{last}}$ where `al != 0.0F || ar != 0.0F`.
2. **If at least one non-zero input sample occurred at $f_{\text{last}}$:**
   `elapsed_in_block = (frame_count - 1U) - f_last` frames have already passed after $f_{\text{last}}$ within this same block, so:
   $$\text{remaining\_tail\_frames} = \begin{cases} (B + L_{\text{IR}} - 1) - \text{elapsed\_in\_block}, & \text{if } (B + L_{\text{IR}} - 1) > \text{elapsed\_in\_block} \\ 0, & \text{otherwise} \end{cases}$$
3. **If the entire block is zero input:**
   $$\text{remaining\_tail\_frames} = (\text{remaining\_tail\_frames} > \text{frame\_count}) \;?\; (\text{remaining\_tail\_frames} - \text{frame\_count}) : 0$$
4. **Equivalence:** This is bit-identical to setting `remaining_tail_frames = B + L_IR - 1` on every non-zero sample and decrementing by `1` on every zero sample. During EOT tail rendering, the convolver continues processing `0.0F` input blocks until `remaining_tail_frames == 0`.
5. **`has_pending_mixer_tail()`:** Returns `true` if any non-muted aux return has `remaining_tail_frames > 0` **or** non-zero post-convolver `aux_states[a]` / `aux_eq_states[a]`. Muted returns are excluded.
6. **Tail-Cap Exhaustion (`max_tail_frames`):** When `tail_done >= tail_budget` while `engine.active_voice_count() > 0 || mixer_tail`, `offline_renderer` **truncates** the remaining tail cleanly at `tail_budget` frames. `[PROPOSED]` Add `bool tail_budget_exhausted{false}` to `RenderReport` (default `false`, preserving existing `RenderReport` semantics) so callers can detect cap truncation explicitly.

---

## 9. Memory & Bounded-Resource Architecture (`[PROPOSED]`)

Existing `kMaxMixerScratchBytes = 16 MiB` `[ACCEPTED]` remains dedicated to block-sized mixer accumulators and small IIR states. Convolution uses separate checked budgets (`detail::checked_mul`, `checked_add`): `kMaxConvolutionIrBytes = 32 MiB` (registry-wide) and `kMaxConvolutionStateBytes = 32 MiB` (per `BusMixerState`).

### 9.1 Exact Field-by-Field Memory Accounting (`B = 512`, `N = 1024`, `M = 512`, `K = 513`)

1. **Persistent `PreparedImpulseResponse` (`5.0 s`, `P = 469`; `10.0 s`, `P = 938`):**
   - `TwiddleTable`: `fft_twiddles` (`256 * 2 * 4 = 2,048 B`) + `unpack_twiddles` (`256 * 2 * 4 = 2,048 B`) + `bit_reverse` (`512 * 2 = 1,024 B`) = **`5,120 B` (`5.0000 KiB`)**.
   - `ir_spectra_re` + `ir_spectra_im`: `paths * P * 513 * 2 * 4 = paths * P * 4,104 B`:
     - `5.0 s Mono` (`1` path): `1 * 469 * 4,104 = 1,924,776 B` + `5,120 B` = **`1,929,896 B` (`1.8405 MiB`)**.
     - `5.0 s Stereo` (`2` paths): `2 * 469 * 4,104 = 3,849,552 B` + `5,120 B` = **`3,854,672 B` (`3.6761 MiB`)**.
     - `5.0 s TrueStereo4` (`4` paths): `4 * 469 * 4,104 = 7,699,104 B` + `5,120 B` = **`7,704,224 B` (`7.3473 MiB`)**.
     - `10.0 s TrueStereo4` (`4` paths): `4 * 938 * 4,104 = 15,398,208 B` + `5,120 B` = **`15,403,328 B` (`14.6898 MiB`)**.

2. **Per-Instance `AuxConvolverState` (for `L` and `R` streams):**
   - `fdl_re` + `fdl_im` (`2` input streams): `2 * P * 513 * 2 * 4 = P * 8,208 B`:
     - `5.0 s` (`P = 469`): **`3,849,552 B` (`3.6712 MiB`)**.
     - `10.0 s` (`P = 938`): **`7,699,104 B` (`7.3424 MiB`)**.
   - `input_fifo_l`, `input_fifo_r`: `2 * 512 * 4` = `4,096 B` (`4.0000 KiB`).
   - `prev_input_l`, `prev_input_r`: `2 * 512 * 4` = `4,096 B` (`4.0000 KiB`).
   - `output_fifo_l`, `output_fifo_r`: `2 * 512 * 4` = `4,096 B` (`4.0000 KiB`).
   - `fft_time_work`: `1024 * 4` = `4,096 B` (`4.0000 KiB`).
   - `fft_complex_work_re`, `fft_complex_work_im`: `2 * 512 * 4` = `4,096 B` (`4.0000 KiB`).
   - `accum_spec_l_re`, `accum_spec_l_im`, `accum_spec_r_re`, `accum_spec_r_im`: `4 * 513 * 4` = `8,208 B` (`8.0156 KiB`).
   - **Total FIFOs + work scratch:** `4,096 * 5 + 8,208 = 28,688 B` (`28.0156 KiB`, plus `48 B` inline scalar metadata).
   - **Total per-instance `AuxConvolverState`:** `5.0 s` = **`3,878,240 B` (`3.6986 MiB`)**; `10.0 s` = **`7,727,792 B` (`7.3698 MiB`)**.

3. **Multi-Return Budget Examples (`5.0 s TrueStereo4`):**
   - **7 returns sharing 1 IR:** Registry IR = `7.3473 MiB` (`<= 32 MiB`, counted **once**); Runtime State = `7 * 3.6986 MiB = 25.8902 MiB` (`<= 32 MiB`); combined = **`33.2374 MiB`**.
   - **7 returns with 7 distinct IRs:** Registry IR = `7 * 7.3473 MiB = 51.4310 MiB` (`> 32 MiB` → rejected off-RT with `MemoryBudgetExceeded`).

4. **Temporary Off-RT Peak Memory (`prepare_impulse_response`):**
   - Raw WAV file buffer (up to `64 MiB` cap) + decoded planar `AudioBuffer` (`channels * src_frames * 4 B`) + optional resampled planar buffer (`channels * dst_frames * 4 B`, max `3.66 MiB` at `5 s` 4ch `48 kHz`) + partition FFT scratch (`12,304 B`).

---

## 10. Real-Time Correctness & Failure Behavior (`[PROPOSED]`)

1. **O(1) Structural RT Preflight (before clearing outputs or mutating state):**
   - `mix_and_process_buses()` validates only structural invariants (`O(aux_bus_count)`): `any_aux_convolution_enabled` consistency, non-null `convolution_ir`, `partition_count > 0`, `aux_convolver_states.size() == aux_bus_count`, exact FDL/FIFO/work vector lengths, `fifo_pos < B`, and `fdl_head < partition_count`.
   - **Why full FDL preflight scanning is prohibited:** For a `5.0 s TrueStereo4` IR (`P = 469`, `K = 513`), the FDL holds `2 * 469 * 513 * 2 = 962,388` floats. Scanning all `962,388` floats on every `mix_and_process_buses()` call would impose `O(P * K)` cost per call — catastrophic for `block_size = 1` (`962,388` checks for 1 frame) and `block_size = 128` (`7,518` checks/frame), and still wasteful at `block_size = 4096`.
   - **Point-of-Use Finiteness Checks:**
     - `block_size = 1` / `128`: Checks only `2` input + `2` output FIFO samples per frame (`0` FDL scans on non-hop frames).
     - `block_size = 4096`: Executes `8` hops; FDL operands and `accum_spec` are checked as they are already loaded during the hop/MAC loop (`O(1)` extra work per MAC), and `output_fifo` values are checked after IRFFT.
2. **Error Semantics:** Invalid structural state at preflight returns `BusMixerErrorCode::InvalidBufferSize` with zero state/output mutation. Non-finite samples encountered during processing return `BusMixerErrorCode::NonFiniteOutput` without promising rollback of already-processed samples/frames (consistent with DSP-006).

---

## 11. Testing, Benchmarking & Listening Plans (`[PROPOSED]`)

- **CTest Suite (20 deterministic tests, zero timing thresholds in CTest):**
  1. Dirac impulse (`[1, 0, ...]`) & single-tap delayed gain (`g * x[n - d - B]`, tolerance `1e-5F`).
  2. Short IR (`< B`) and multi-partition IR (`> 4B`) vs. direct time-domain reference (`< 2e-5F`).
  3. Partition boundaries (`L_IR = 512, 513, 1024`) & partial blocks (`1, 17, 511, 513, 4096`).
  4. **Block-size invariance:** `block_size = 1, 64, 128, 512, 4096` produce bitwise identical (`std::bit_cast`) output.
  5. **Exact tail offset tests:** Non-zero input at first (`0`), middle (`frame_count / 2`), and last (`frame_count - 1`) sample across block sizes `1, 17, 511, 512, 4096` (including MIDI event splits), proving identical complete tail duration and zero early truncation.
  6. Stereo isolation & `TrueStereo4` 4-path matrix (`LL, LR, RL, RR`).
  7. Off-RT rejection: missing file, invalid WAV, invalid rate, invalid channel count, empty IR, `> 5.0 s`, non-finite, `PeakThresholdExceeded`, `MemoryBudgetExceeded` (shared vs. distinct), `AllocationFailed` (preserving prior `BusMixerState`).
  8. RT safety: zero-allocation verification, `O(1)` structural preflight rejection without mutation, point-of-use non-finite rejection, deterministic repeat renders, `max_tail_frames` truncation + `tail_budget_exhausted`, muted freeze, and DSP-006 + KSE-005 golden regressions.

- **Performance Benchmark (separate executable, not in CTest):**
  - **Worst-Case Operation Counts (`5.0 s TrueStereo4`, `B = 512`, `N = 1024`, `P = 469`, `K = 513`):**
    - Per hop (`512` frames) per active return: `2` forward RFFTs (`4,608` butterflies + `1,024` unpacks) + `4 * 469 * 513 = 962,388` complex multiplies + `4 * 468 * 513 = 960,336` complex adds (`7,699,104` MAC FLOPs = `15,037.31` MAC FLOPs/frame) + `2` inverse IRFFTs (`4,608` butterflies + `1,024` packs + `2,048` `1/N` scales).
    - `1x` return: `962,388` cmuls/hop (`15,037.31` MAC FLOPs/frame); `4x` returns: `3,849,552` cmuls/hop (`60,149.25` FLOPs/frame); `7x` returns: `6,736,716` cmuls/hop (`105,261.19` FLOPs/frame).
  - **Benchmark Matrix:** Active returns `{1, 4, 7}` × layouts `{Mono, Stereo, TrueStereo4}` × IR durations `{1.0 s, 2.5 s, 5.0 s}` × block sizes `{1, 17, 64, 128, 512, 4096}` on GCC, Clang, and MSVC Release (single-threaded affinity, warm cache, CPU model/clock recorded; no RTF claim before measurement).

- **Listening Evidence Pack (synthetic IRs only):** Dirac, short room (`0.4 s`), long hall (`2.5 s`), exponential decay, stereo separation, true-stereo crossfeed, multi-return, tail continuation, and matched-loudness (`-20.0 dBFS`, `|dRMS| <= 0.1 dB`) pairs.

---

## 12. Implementation Decomposition (`[PROPOSED]`)

| Phase | Scope | Exit Gate |
|---|---|---|
| **DSP-007a** | `detail::RealFft` + `TwiddleTable` | Unit tests vs. DFT (`< 1e-5F`), zero-alloc RT check, `audio_analysis` unchanged |
| **DSP-007b** | `ConvolutionIrRegistry` + `prepare_impulse_response()` | WAV/layout/duration/peak/resampling/budget validation tests |
| **DSP-007c** | UPOLS core (`AuxConvolverState`) + `Mono`/`Stereo`/`TrueStereo4` | Dirac, direct-convolution ref, block-size invariance (`1..4096`), tail-offset tests |
| **DSP-007d** | `BusMixerConfig`/`Plan`/`State`, `O(1)` preflight, tail + `tail_budget_exhausted` | Mute freeze, EOT tail, `max_tail_frames`, DSP-006/KSE-005 regressions |
| **DSP-007e** | Benchmark suite + synthetic listening pack + `ROADMAP.md` | Cross-compiler Release benchmarks (GCC/Clang/MSVC) & listening pack review |

---

## 13. Unresolved Design Decisions (Requiring Formal User Acceptance)

1. **Maximum IR Duration (`5.0 s` vs. `10.0 s` at `48 kHz`):** Proposed `5.0 s` (`240,000` frames) vs. `10.0 s` (`480,000` frames).
2. **Partition Size (`B = 512` / `10.67 ms` vs. `B = 256` / `5.33 ms`):** Proposed `B = 512` (`N = 1024`) vs. `B = 256` (`N = 512`).
3. **API-Only Configuration vs. Manifest Schema v2:** Proposed API-only in DSP-007 (matching DSP-006).
4. **Off-RT `WindowedSinc32` Resampling for Non-48 kHz IRs:** Proposed off-RT resampling when `allow_resample == true`.
5. **Convolution Placement Before Auxiliary `SVF -> EQ -> Compressor`:** Proposed `Convolution -> SVF -> EQ -> Compressor -> Gain -> Pan`.

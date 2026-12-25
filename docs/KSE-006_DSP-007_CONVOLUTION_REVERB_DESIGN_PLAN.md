# KSE-006 DSP-007 — Partitioned Convolution Reverb Design & Architecture Plan

**Revision:** `R4` (Final Tail Boundary and Preparation Safety Clarification)
**Status:** `FORMALLY ACCEPTED — DESIGN/ARCHITECTURE ONLY (2026-12-25); IMPLEMENTATION NOT AUTHORIZED`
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
- **Single Engine-Wide IR Budget Domain & Exactly-Once Release:** One shared `RegistryState` per Kestrel engine instance enforces `kMaxConvolutionIrBytes = 32 MiB` across all registry handles for that engine. A single-owner RAII `ReservationToken` transfers ownership to the `std::shared_ptr` custom deleter with exactly one release path on every failure or normal destruction.
- **Pre-Decode Metadata Bounding:** WAV metadata (`read_wav_metadata_file()`) and inline dimensions are validated **before** allocating decoded PCM, bounding temporary preparation memory before any large buffer allocation.
- **O(1) Structural RT Preflight & Hop-Boundary Risk:** RT preflight checks structural invariants in `O(aux_bus_count)` without scanning FDL buffers; data finiteness is checked at point-of-use. Full FDL MAC work (`962,388` complex multiplies per return) executes at each `512`-frame hop boundary, so real-time safety is **not claimed** until worst-case hop-boundary timing is measured.

> [!NOTE]
> **Acceptance Legend:** `[ACCEPTED]` marks existing KSE-005/DSP-006 contracts verified in `main` (`57c8bd8dc5fc9475504a35a57303890dba3e4faa`). The DSP-007 architecture and five design decisions in Section 13 were formally accepted by the user on **2026-12-25**. This is design/architecture acceptance only; implementation remains unauthorized.

---

## 2. Verified Source Architecture (`main` @ `57c8bd8d`)

1. **`include/kestrel/bus_mixer.hpp` & `src/bus_mixer.cpp` `[ACCEPTED]`:**
   - `kMaxBuses = 8U` (`source_bus_count >= 1`, `source_bus_count + aux_bus_count <= 8`), `kMaxMixerGroups = 256U`, `kMaxMixerScratchBytes = 16 MiB`, `kMaxAuxSendDefinitions = 16U`.
   - `AuxBusDefinition` wraps `BusDefinition processing{}`.
   - `allocate_bus_mixer_state()` performs overflow-checked byte accounting, builds a complete local `BusMixerState candidate`, maps `std::bad_alloc` → `AllocationFailed` and `std::length_error` → `MemoryBudgetExceeded`, and commits via `noexcept` `out_state.swap(candidate)`.
   - `mix_and_process_buses()` validates plan/state before clearing outputs or mutating state, freezes state on `aux.muted == true`, and runs `master_eq` then `master_compressor`.
   - `has_pending_mixer_tail()` returns `true` if any enabled non-muted group/source/aux SVF or EQ (or master EQ) has non-zero state.
2. **`include/kestrel/offline_renderer.hpp` & `src/offline_renderer.cpp` `[ACCEPTED]`:**
   - `kDefaultRenderBlockSize = 128U`, `kMaxRenderBlockSize = 4096U`, `kMaxTailFrames = 48000 * 60` (`60 s`).
   - Splits blocks at MIDI event and tail boundaries (`chunk ∈ [1, config.block_size]`).
3. **`src/audio_analysis.cpp` `[ACCEPTED]`:** Iterative `fft_radix2()` (`kFftSize = 4096U`).
4. **`include/kestrel/wav_reader.hpp` & `src/wav_reader.cpp` `[ACCEPTED]`:** Safe RIFF/WAV parser, `read_wav_metadata_file()`, and `decode_wav_file()`.

---

## 3. Proposed API Signatures, Registry Domain & `BusMixerState` Integration (`[PROPOSED]`)

All DSP-007 configuration is **API-only** (consistent with DSP-006; `InstrumentManifest` schema v1 and JSON parser remain unchanged).

```cpp
namespace kestrel {

inline constexpr std::uint32_t kConvolutionSampleRate = 48000U;
inline constexpr std::uint32_t kMinIrSampleRate = 8000U;
inline constexpr std::uint32_t kMaxIrSampleRate = 192000U;
inline constexpr std::size_t kConvolutionPartitionSize = 512U;
inline constexpr std::size_t kConvolutionFftSize = 1024U; // 2 * B
inline constexpr std::size_t kConvolutionComplexBins = 513U; // N / 2 + 1
inline constexpr double kMaxIrDurationSeconds = 5.0; // Proposed; 10.0 s is unresolved alternative
inline constexpr std::size_t kMaxIrFrames =
    static_cast<std::size_t>(kMaxIrDurationSeconds * static_cast<double>(kConvolutionSampleRate)); // 240,000
inline constexpr std::size_t kMaxIrWavFileBytes = 16ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxConvolutionIrBytes = 32ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxConvolutionStateBytes = 32ULL * 1024ULL * 1024ULL;
inline constexpr float kMaxAuxConvolutionWetTrimDb = 24.0F;
inline constexpr std::size_t kMaxConcurrentIrPreparations = 1U; // Per engine instance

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
    std::uint32_t sample_rate{kConvolutionSampleRate}; // Authoritative for inline; must match/default for file
    std::uint16_t channel_count{0U};                   // Authoritative for inline; 0 or match for file
    IrChannelLayout layout{IrChannelLayout::Stereo};
    float max_allowed_peak{1.0F}; // Finite, (0.0F, 1.0F]; rejects |x| > max_allowed_peak
    bool allow_resample{true};
};

struct PreparedImpulseResponse; // Opaque immutable shared handle
struct PrepareIrResult;

/// Off-RT handle to an engine-wide aggregate IR budget domain.
/// Copyable/movable handles created from the same engine share the same RegistryState.
class ConvolutionIrRegistry final {
public:
    struct RegistryState; // Separately owned (prep_mutex + budget_mutex + capacity_bytes + reserved_bytes)

    /// Creates a new independent engine-level budget domain (clamped to <= kMaxConvolutionIrBytes).
    explicit ConvolutionIrRegistry(std::size_t max_bytes = kMaxConvolutionIrBytes);
    ConvolutionIrRegistry(const ConvolutionIrRegistry&) noexcept = default;
    ConvolutionIrRegistry& operator=(const ConvolutionIrRegistry&) noexcept = default;
    ConvolutionIrRegistry(ConvolutionIrRegistry&&) noexcept = default;
    ConvolutionIrRegistry& operator=(ConvolutionIrRegistry&&) noexcept = default;

    [[nodiscard]] std::size_t capacity_bytes() const noexcept;
    [[nodiscard]] std::size_t reserved_bytes() const noexcept;

private:
    friend PrepareIrResult prepare_impulse_response(
        const ConvolutionIrSource& source,
        ConvolutionIrRegistry& registry);

    std::shared_ptr<RegistryState> state_;
};

struct PrepareIrResult final {
    std::shared_ptr<const PreparedImpulseResponse> ir;
    ConvolutionErrorCode error{ConvolutionErrorCode::None};
    std::string message;
    [[nodiscard]] bool ok() const noexcept { return ir != nullptr; }
};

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

### 3.1 Single Engine-Wide Budget Domain, Encapsulation & Exactly-Once Release (`[PROPOSED]`)

- **One Aggregate Budget Domain per Engine:** Each Kestrel engine instance owns one root `ConvolutionIrRegistry` (holding `std::shared_ptr<RegistryState>`). Any additional `ConvolutionIrRegistry` handles for that engine are copied from the engine's root handle and **share the exact same `RegistryState`**, so creating another handle never grants a second `32 MiB` allowance. Separate engine instances get separate budget domains only when explicitly constructed with their own root `ConvolutionIrRegistry(max_bytes)`.
- **Encapsulation (`friend` declaration):** `prepare_impulse_response()` is declared `friend` of `ConvolutionIrRegistry` so external callers cannot access `state_`, mutate `reserved_bytes`, or bypass `kMaxConvolutionIrBytes`.
- **Single-Owner RAII `ReservationToken` & Exactly-Once Release:**
  1. `prepare_impulse_response()` acquires `state_->prep_mutex` (bounding `kMaxConcurrentIrPreparations = 1U` per engine instance).
  2. After pre-decode validation, decoding, optional resampling, and sample validation, it locks `state_->budget_mutex` and constructs a non-copyable, movable `ReservationToken` reserving `ir_total_bytes` (`reserved_bytes += ir_total_bytes`, failing with `MemoryBudgetExceeded` if `reserved_bytes + ir_total_bytes > capacity_bytes`).
  3. **Failure before/during IR allocation or FFT preparation:** Hold the partially constructed `PreparedImpulseResponse` under `std::unique_ptr<PreparedImpulseResponse> candidate`. If `candidate` allocation or FFT preparation fails (`std::bad_alloc`, `FftPreparationFailed`), `candidate` destroys all partially allocated IR buffers and `ReservationToken`'s destructor releases `ir_total_bytes` **once**.
  4. **Ownership transfer to `std::shared_ptr`:** After successful preparation, transfer both the raw object and reservation ownership atomically via `std::shared_ptr<const PreparedImpulseResponse>(candidate.release(), IrDeleter{token.release_state(), token.release_bytes()})` **with no manual `catch` release**. If `std::shared_ptr` control-block allocation throws `std::bad_alloc`, the `std::shared_ptr` constructor invokes `IrDeleter(raw_ptr)` once during unwind (destroying the object and releasing `ir_total_bytes` once). On normal final destruction, `IrDeleter` runs once. Thus there is **exactly one release path** in all scenarios.
- **Shutdown & Off-RT Plan Reclamation:** Destroying the engine's public `ConvolutionIrRegistry` handle does not invalidate outstanding IR handles (`IrDeleter` holds `std::shared_ptr<RegistryState>` by value). `BusRoutingPlan` shared IR ownership is created, copied, and destroyed strictly off-RT; `mix_and_process_buses()` reads only a stable raw `const PreparedImpulseResponse*`. Retired live plans are reclaimed on the control thread only after an audio-callback quiescence/epoch barrier.

### 3.2 Complete `BusMixerState` & `BusRoutingPlan` Integration (`[PROPOSED]`)

- **`build_bus_routing_plan()`:** Unconditionally validates `aux.convolution.wet_trim_db` (finite, `[-24.0F, +24.0F]`) even when `aux.convolution.enabled == false` or `BusMixerConfig::enabled == false`. When `enabled == true`, requires `aux.convolution.ir != nullptr` with valid `partition_count > 0`. Sets `plan.any_aux_convolution_enabled` and includes `aux.convolution.enabled` in `plan.requires_aux_processing` (disabling `use_legacy_fast_path`).
- **State-Count Policy:** `BusMixerState::aux_convolver_states` has size `plan.any_aux_convolution_enabled ? plan.aux_bus_count : 0U` (matching `aux_states`, `aux_eq_states`, `aux_comp_states`), allocating FDL/FIFO/work vectors **only** for slots where `plan.aux_buses[a].convolution_enabled == true`.
- **`allocate_bus_mixer_state()`, `BusMixerState::swap()`, Preflight & Tail:** Accounts every enabled `AuxConvolverState` against `kMaxConvolutionStateBytes = 32 MiB`, swaps `aux_convolver_states` inside `noexcept` `BusMixerState::swap()`, validates `aux_convolver_states` dimensions/indices in `validate_bus_routing_plan_and_state()` and `validate_enabled_mixer_filter_states()`, checks `remaining_tail_frames > 0` in `has_pending_mixer_tail()`, and exposes `[[nodiscard]] std::uint64_t max_pending_convolution_tail_frames(const BusRoutingPlan& plan, const BusMixerState& state) noexcept;` (allocation-free, RT-safe).

---

## 4. FFT Architecture (`[PROPOSED]`)

`src/audio_analysis.cpp`'s `fft_radix2()` is **not** modified. Convolution uses `kestrel::detail::RealFft` (`src/dsp_fft.hpp` / `src/dsp_fft.cpp`):

- **Transform:** `N = 1024`-point real-to-complex / complex-to-real FFT via `M = N/2 = 512`-point packed complex radix-2 FFT (`float` split-complex `re[]`, `im[]`).
- **Scaling:** Forward unnormalized (`1`); inverse scaled by `1.0F / 1024.0F`.
- **Twiddle & Bit-Reversal Ownership:** Computed once in `double` inside `TwiddleTable(1024)` within `PreparedImpulseResponse` (`256 * 2 * 4` FFT twiddles + `256 * 2 * 4` unpack twiddles + `512 * 2` `uint16_t` bit-reversal = `5,120 B`).
- **FFT Butterfly Counts (separate from MACs):** One `M = 512` complex FFT = `(M/2) * log2(M) = 256 * 9 = 2,304` complex butterflies + `512` unpack/pack operations per `512`-frame hop.

---

## 5. Partitioned Convolution Algorithm & FLOP Counts (`[PROPOSED]`)

UPOLS (`B = 512`, `N = 1024`, `K = 513`, `10.67 ms` latency) is selected over UPOA and non-uniform partitioning.

- **Initialization, Hop Indexing & Equivalence:** All FDL/FIFO/work arrays zero-initialized (`0.0F`), `fifo_pos = 0`, `fdl_head = 0`, `remaining_tail_frames = 0`. At each `512`-frame hop, `FDL[fdl_head] = RFFT([prev_input | input_fifo])`, `accum_spec` sums `p = 0..P-1` using `slot = (fdl_head + p) % P`, `fdl_head = (fdl_head == 0) ? (P - 1) : (fdl_head - 1)`, and `IRFFT` emits `[B..2B-1]` into `output_fifo`, yielding $y_{\text{out}}[n + B] = (x * h)[n]$ across all `block_size ∈ [1, 4096]`.
- **Convention B Complex MAC & FLOP Counts (`5.0 s TrueStereo4`, `P = 469`, `K = 513`):**
  Accumulators are zero-initialized (`0.0F`, not counted as an add); unfused complex MAC = `6` real FLOPs/cmul + `2` real FLOPs/cadd = `8` real FLOPs/MAC (FFT butterflies kept separate in Section 4):
  - **1 return:** `962,388` cmuls, `962,388` cadds → `7,699,104` MAC FLOPs/hop (**`15,037.3125` FLOPs/frame**).
  - **4 returns:** `3,849,552` cmuls, `3,849,552` cadds → `30,796,416` MAC FLOPs/hop (**`60,149.2500` FLOPs/frame**).
  - **7 returns:** `6,736,716` cmuls, `6,736,716` cadds → `53,893,728` MAC FLOPs/hop (**`105,261.1875` FLOPs/frame**).

---

## 6. Bounded Pre-Decode IR Loading & Validation (`[PROPOSED]`)

### 6.1 Exact 10-Step Preparation Sequence (Bound Before Decoding)

1. **Read bounded WAV metadata (Pass 1):** For file sources, call `read_wav_metadata_file(path, kMaxIrWavFileBytes)` (`16 MiB` explicit cap) without decoding PCM.
2. **Validate container dimensions:** Check `channel_count ∈ {1, 2, 4}` matching `IrChannelLayout`, `sample_rate ∈ [8000, 192000]` (and `allow_resample` if `!= 48000`), `frame_count > 0`, and `frame_count * 1000000ULL` / duration within `kMaxIrDurationSeconds`.
3. **Exact checked post-resample frame bound (no floating-point `ceil`):** Compute `dst_frames = (frame_count * kConvolutionSampleRate + sample_rate - 1U) / sample_rate` using `detail::checked_mul(frame_count, kConvolutionSampleRate, prod)` and `checked_add(prod, sample_rate - 1U, num)` (rejecting overflow or `dst_frames > kMaxIrFrames` with `IrDurationExceeded`). Off-RT `WindowedSinc32` resampling uses the exact same `dst_frames` integer ceiling convention and `phase_increment = static_cast<double>(sample_rate) / 48000.0`, guaranteeing zero off-by-one discrepancy.
4. **Reject oversized source BEFORE decoded PCM allocation:** Never allocate `AudioBuffer` for an oversized or invalid IR. (For inline sources: check `interleaved_samples.size()`, `channel_count`, `frame_count`, and rational post-resample bound before allocating planar scratch; caller-owned `interleaved_samples` remains separate from preparation-owned temporary memory.)
5. **Decode with explicit cap & revalidate metadata (Pass 2):** Call `decode_wav_file(path, kMaxIrWavFileBytes)` (explicitly passing `kMaxIrWavFileBytes`, never relying on the `256 MiB` default). Revalidate decoded `WavMetadata` (`sample_rate`, `channel_count`, `frame_count`, `format`, `bits_per_sample`, `data_size`) against Pass 1 metadata; if the file changed between Pass 1 and Pass 2, reject immediately with `InvalidWav` before reserving budget or publishing any IR.
6. **Resample if allowed:** Off-RT `WindowedSinc32` resampling to `48,000 Hz` (`dst_frames` output frames).
7. **Validate samples:** `std::isfinite(s)` (`NonFiniteSamples`), `|s| <= max_allowed_peak` (`PeakThresholdExceeded`).
8. **Reserve persistent IR bytes:** Acquire `ReservationToken` from `registry` (`kMaxConvolutionIrBytes`).
9. **Allocate & prepare persistent spectra:** Hold partially constructed object under `std::unique_ptr`, construct `TwiddleTable` + `ir_spectra_re/im` + `32 B` scalar metadata, then transfer to `std::shared_ptr` via `IrDeleter`.
10. **Discard temporary PCM before publication:** Release all decoded and resampled PCM buffers before returning `std::shared_ptr<const PreparedImpulseResponse>`.

---

## 7. Stereo & True-Stereo Routing Matrix (`[PROPOSED]`)

| `IrChannelLayout` | Paths | Deterministic Output Equations |
|---|---:|---|
| **`Mono`** (`1` ch) | 1 | $y_L = x_L * h_0$, $\quad y_R = x_R * h_0$ (2 FDLs sharing $H_0$) |
| **`Stereo`** (`2` ch) | 2 | $y_L = x_L * h_L$, $\quad y_R = x_R * h_R$ |
| **`TrueStereo4`** (`4` ch: `LL, LR, RL, RR`) | 4 | $y_L = (x_L * h_{LL}) + (x_R * h_{RL})$, $\quad y_R = (x_L * h_{LR}) + (x_R * h_{RR})$ |

---

## 8. Auxiliary Return Integration & Exact Tail Semantics (`[PROPOSED]`)

- **Chain Order:** `Aux Send Accumulation -> [Convolution Reverb] -> wet_trim_linear -> Aux SVF -> Aux EQ -> Aux Compressor -> Aux Gain -> Aux Pan -> Master Sum`. Muted returns emit exact silence and freeze `AuxConvolverState`.
- **Exact 4-Step Tail Update Order:** (1) Inspect input block for last non-zero offset `f_last`; (2) process block through convolver; (3) update `remaining_tail_frames` **once** (`max(0, B + L_IR - 1 - ((frame_count - 1) - f_last))`, or decrement by `frame_count` on all-zero blocks); (4) expose `remaining_tail_frames > 0` (plus post-convolver `aux_states`/`aux_eq_states`) in `has_pending_mixer_tail()`.
- **Tail-Cap Exhaustion & Renderer Tail-Boundary Clamping:**
  - In `src/offline_renderer.cpp`, when `eot_handled == true` and `engine.active_voice_count() == 0U` (no more source voices can feed the convolver), query `conv_tail = max_pending_convolution_tail_frames(routing_plan, mixer_state)`. If `conv_tail > 0U`, clamp `chunk_u64 = std::min(chunk_u64, conv_tail)` while preserving arbitrary MIDI event splits before EOT.
  - **Example (`B = 512`, `L_IR = 1`, `block_size = 128`, non-zero input at frame `0`):** After processing frames `384..511`, `conv_tail == 1` (last possible output at frame `512`). Without clamping, the next chunk processes `512..639` (`127` trailing silent frames). With clamping, `chunk_u64` is clamped to `1`, rendering frame `512` and stopping cleanly with zero trailing silent frames.
  - **Downstream IIR Limitation & `RenderReport::tail_frames` Contract:** Downstream DSP-006 IIR tails (`Aux SVF`, `Aux EQ`, `group/bus SVF/EQ`, `master_eq`) remain block-granularity per the accepted DSP-006 contract. When no downstream IIR tail is active, `RenderReport::tail_frames` has zero trailing silent block padding and exact complete-render duration invariance across all `block_size ∈ [1, 4096]`. When downstream IIR tails are active, `RenderReport::tail_frames` may include up to `block_size - 1` trailing settled/silent frames; exact complete-render duration invariance is **not** claimed in that case.
  - `RenderReport::tail_budget_exhausted` (`[PROPOSED]`, default `false`) becomes `true` **only** when `tail_done >= tail_budget && (engine.active_voice_count() > 0 || mixer_tail)`.

---

## 9. Exact Metadata Layout, Memory Tables & Preparation Bounds (`[PROPOSED]`)

### 9.1 Budget Accounting Convention & Exact Inline Metadata Proofs (64-bit)

`kMaxConvolutionIrBytes = 32 MiB` and `kMaxConvolutionStateBytes = 32 MiB` are **logical payload + inline scalar metadata budgets** (consistent with `kMaxMixerScratchBytes = 16 MiB`). Fixed `std::vector` descriptor headers, `std::shared_ptr` control blocks, and heap allocator bookkeeping/alignment overhead are explicitly excluded.

- **`PreparedImpulseResponse` Inline Scalar Metadata = `32 B`:**
  `std::size_t ir_frames` (`8 B`, `@0`) + `std::size_t partition_count` (`8 B`, `@8`) + `std::size_t logical_bytes` (`8 B`, `@16`) + `std::uint32_t sample_rate` (`4 B`, `@24`) + `IrChannelLayout layout` (`1 B`, `@28`) + `std::uint8_t path_count` (`1 B`, `@29`) + `2 B` trailing padding (`@30..31`) = **`32 B`**.
- **`AuxConvolverState` Inline Scalar Metadata = `48 B`:**
  `std::uint64_t remaining_tail_frames` (`8 B`, `@0`) + `std::size_t fifo_pos` (`8 B`, `@8`) + `std::size_t fdl_head` (`8 B`, `@16`) + `std::size_t partition_count` (`8 B`, `@24`) + `std::size_t ir_frames` (`8 B`, `@32`) + `float wet_trim_linear` (`4 B`, `@40`) + `IrChannelLayout layout` (`1 B`, `@44`) + `3 B` trailing padding (`@45..47`) = **`48 B`**.

### 9.2 Persistent IR & Runtime State Memory Tables (`B = 512`, `N = 1024`, `K = 513`)

| Item | Formula / Breakdown | `5.0 s` (`P = 469`) | `10.0 s` (`P = 938`) |
|---|---|---:|---:|
| **`PreparedImpulseResponse` (Mono)** | `1*P*513*8 + 5,120 + 32` | `1,929,928 B` (`1.8405 MiB`) | `3,854,704 B` (`3.6761 MiB`) |
| **`PreparedImpulseResponse` (Stereo)** | `2*P*513*8 + 5,120 + 32` | `3,854,704 B` (`3.6761 MiB`) | `7,704,256 B` (`7.3474 MiB`) |
| **`PreparedImpulseResponse` (TrueStereo4)** | `4*P*513*8 + 5,120 + 32` | `7,704,256 B` (`7.3474 MiB`) | `15,403,360 B` (`14.6898 MiB`) |
| **`AuxConvolverState` (per instance)** | `2*P*513*8` FDL + `28,688 B` FIFOs/work + `48 B` meta | `3,878,288 B` (`3.6986 MiB`) | `7,727,840 B` (`7.3698 MiB`) |
| **7 Returns Sharing 1 TrueStereo4 IR** | `1 * IR + 7 * State` | `34,852,272 B` (`33.2377 MiB`) | `69,498,240 B` (`66.2787 MiB`) |
| **7 Returns with 7 Distinct TrueStereo4 IRs** | `7 * IR` (registry rejects `> 32 MiB`) | `53,929,792 B` (`51.4315 MiB`) | `107,823,520 B` (`102.8285 MiB`) |

### 9.3 Bounded Temporary Preparation Memory (`5.0 s`, `4 ch`, `Float32`)

`kMaxConcurrentIrPreparations = 1U` is **per engine instance** (serialized via `RegistryState::prep_mutex`), separate from persistent budgets.
- **Exact FFT Preparation Scratch Breakdown (`12,296 B` = `12.0078 KiB`, separate from persistent `ir_spectra_re/im`, `TwiddleTable`, and decoded/resampled PCM):**
  - `fft_time_work`: `1,024` `float`s (`1,024 * 4 = 4,096 B`) — zero-padded `2B` time-domain partition input.
  - `fft_complex_work_re` + `fft_complex_work_im`: `2 * 512` `float`s (`1,024 * 4 = 4,096 B`) — packed `N/2`-point radix-2 FFT scratch.
  - `spec_scratch_re` + `spec_scratch_im`: `2 * 513` `float`s (`1,026 * 4 = 4,104 B`) — single-partition complex spectrum staging buffer.
  - **Total FFT preparation scratch:** `4,096 + 4,096 + 4,104 = 12,296 B`.
- **`ResamplerTable` Lifetime (`163,840 B` / `160 KiB`):** Allocated via `ResamplerTable::create()` **only** when `effective_rate != 48000` during Stage 3 resampling and destroyed immediately at the end of the resampling block before Stage 4 persistent spectrum allocation.
- **Stage-by-Stage Live Memory (`192 kHz`, `960,000` src frames → `240,000` dst frames, `4 ch`, `Float32`):**
  1. **Stage 1 (Pass 1 Metadata):** Header-only inspection (`~44 B`–`4 KiB`, no PCM).
  2. **Stage 2 (Pass 2 Decode):** Raw WAV (`15,360,044 B`) + decoded `192 kHz` planar `AudioBuffer` (`15,360,000 B`) = `30,720,044 B` (`29.2969 MiB`) during decode (and `planar_channels` copy before `dec_res` scope exit); raw WAV and `dec_res.buffer` are freed at the end of Stage 2.
  3. **Stage 3 (Resampling, non-48 kHz only):** Decoded `192 kHz` `planar_channels` (`15,360,000 B`) + `ResamplerTable` (`163,840 B`) + 1 channel resampled staging (`960,000 B`) = **`16,483,840 B` (`15.7202 MiB`)** peak, ending with `3,840,000 B` (`48 kHz` planar PCM) when `ResamplerTable` is freed.
  4. **Stage 4 (Spectrum Preparation):** Resampled `48 kHz` PCM (`3,840,000 B`) + `PreparedImpulseResponse` candidate (`7,704,256 B`) + FFT prep scratch (`12,296 B`) = **`11,556,552 B` (`11.0212 MiB`)**. (`ResamplerTable` and `192 kHz` PCM are already freed.)
  5. **Stage 5 (Publication):** Resampled PCM and FFT scratch are freed before returning `std::shared_ptr<const PreparedImpulseResponse>` (`7,704,256 B`).
- **Conservative Aggregate Sum vs. Simultaneous Peak:** The conservative aggregate sum of all stage buffers (`15,360,044 B` raw WAV + `15,360,000 B` decoded PCM + `163,840 B` `ResamplerTable` + `3,840,000 B` resampled PCM + `7,704,256 B` spectra + `12,296 B` FFT scratch) is **`42,440,436 B` (`40.4744 MiB`)**. Because raw WAV, `192 kHz` PCM, `ResamplerTable`, and `PreparedImpulseResponse` spectra do not all coexist simultaneously, `42,440,436 B` is a **conservative upper-bound sum**, not an actual simultaneous peak.
- **Native `48 kHz` (`240,000` frames, no `ResamplerTable`):** Raw WAV (`3,840,044 B`) + decoded planar (`3,840,000 B`) + spectra (`7,704,256 B`) + FFT prep scratch (`12,296 B`) = **`15,396,596 B` (`14.6833 MiB`)** conservative sum.

---

## 10. Real-Time Correctness & Hop-Boundary Performance Risk (`[PROPOSED]`)

- **O(1) Structural RT Preflight & Point-of-Use Finiteness:** `mix_and_process_buses()` validates structural invariants in `O(aux_bus_count)` without scanning FDL buffers; finiteness is checked on FIFO ingress/egress and inline during hop MACs.
- **Hop-Boundary CPU Spike Risk:** At every `512`-frame hop boundary (even inside a `block_size = 1` call), the convolver executes `962,388` cmuls/return (`6,736,716` cmuls for `7` returns). **Real-time safety is NOT claimed until worst-case hop-boundary callback timing is measured.**

---

## 11. Testing, Benchmarking & Listening Plans (`[PROPOSED]`)

- **CTest Suite (deterministic, zero timing thresholds in CTest):**
  - Core DSP: Dirac (`1e-5F`), single-tap, short/multi-partition IR vs. direct reference (`< 2e-5F`), partition boundaries, **block-size invariance** (`1, 64, 128, 512, 4096`: exact equal output length and bitwise equality when only convolution tail is active; common-prefix bitwise equality + `<= block_size - 1` settled tail bound when downstream IIR tails are active), Stereo/TrueStereo4 matrix, tail-offset tests (`0`, `frame_count/2`, `frame_count-1` across `1, 17, 511, 512, 4096` + MIDI splits), **`B=512, L_IR=1, block_size=128` exact frame-512 tail clamping test (0 trailing silent frames)**, `tail_budget_exhausted`, muted freeze, zero RT allocations, point-of-use non-finite rejection, DSP-006/KSE-005 regressions.
  - Pre-decode, Resampling & Registry/Lifetime: oversized WAV rejected before PCM decode; `decode_wav_file()` enforces `kMaxIrWavFileBytes`; Pass 1/Pass 2 WAV metadata mismatch (TOCTOU) rejected; exact duration boundaries (`240,000` @ `48 kHz`, `960,000` @ `192 kHz`, `220,500` @ `44.1 kHz`) and awkward sample rates (`44,100`, `88,200`, `96,000`, `11,025`, `47,999 Hz`) with zero off-by-one mismatch; inline dimension rejection before copy; `2` registry handles sharing `1` budget state; multiple preparations across handles capped by common limit; separate engine domains only when explicitly constructed; `1` IR shared by `7` returns; `7` distinct IRs rejected; `2` concurrent prep requests serialized/capped; `std::unique_ptr` partial-IR cleanup + `ReservationToken` rollback on allocation, FFT, and `shared_ptr` control-block `bad_alloc` (no leaked reservation, no double release, no underflow); release returns reservation once; public registry destruction leaves IR handles valid; off-RT plan destruction after callback quiescence.
- **Performance Benchmark (separate executable):** Average, worst-case single-call, hop-boundary call, non-hop call, and MIDI-split chunk worst-case times across `{1, 4, 7}` returns × `{Mono, Stereo, TrueStereo4}` × `{1.0 s, 2.5 s, 5.0 s}` × `{1, 17, 64, 128, 512, 4096}` on GCC/Clang/MSVC Release (CPU model, clock, affinity, warm/cold cache recorded; no RTF claimed before measurement).
- **Listening Evidence Pack (synthetic IRs only):** Dirac, short/long room, exponential decay, stereo separation, true-stereo crossfeed, multi-return, tail continuation, matched-loudness (`-20.0 dBFS`, `|dRMS| <= 0.1 dB`).

---

## 12. Implementation Decomposition (`[PROPOSED]`)

| Phase | Scope | Exit Gate |
|---|---|---|
| **DSP-007a** | `detail::RealFft` + `TwiddleTable` | DFT reference (`< 1e-5F`), zero-alloc, `audio_analysis` unchanged |
| **DSP-007b** | `ConvolutionIrRegistry`, `ReservationToken`, `prepare_impulse_response()` | Pre-decode bounds, concurrency, rollback, lifetime, budget tests |
| **DSP-007c** | UPOLS core (`AuxConvolverState`) + `Mono`/`Stereo`/`TrueStereo4` | Direct-conv ref, block-size invariance, tail-offset tests |
| **DSP-007d** | `BusMixerState::swap()`, `allocate_bus_mixer_state()`, `O(1)` preflight, tail + `tail_budget_exhausted` | Mute freeze, EOT tail, `max_tail_frames`, DSP-006/KSE-005 regressions |
| **DSP-007e** | Benchmark suite + synthetic listening pack + `ROADMAP.md` | GCC/Clang/MSVC Release hop-boundary benchmarks & listening review |

---

## 13. Formal Design Acceptance Record (2026-12-25)

The user formally accepted the DSP-007 design and the following five decisions on **2026-12-25**. These decisions are the accepted architecture baseline for future implementation planning:

1. **Maximum IR Duration — ACCEPTED: 5.0 seconds** at 48 kHz (`240,000` frames). The 10.0-second alternative is not part of the accepted DSP-007 scope.
2. **Partition Size — ACCEPTED: B = 512** (`N = 1024`, fixed algorithmic latency of approximately `10.67 ms`). The B = 256 alternative is not part of the accepted DSP-007 scope.
3. **Configuration — ACCEPTED: API-only.** Keep Manifest Schema v1 and its JSON parser unchanged; Manifest Schema v2 is deferred.
4. **IR Resampling — ACCEPTED: allow off-RT WindowedSinc32 resampling** for supported non-48 kHz sources, using the bounded preparation and exact output-frame rules in Section 6.
5. **Auxiliary Chain Placement — ACCEPTED: convolution before Aux SVF -> EQ -> Compressor**, followed by Aux Gain and Pan.

### Acceptance Boundary

- This is **formal design/architecture acceptance only**. It approves the documented contracts and decisions as the DSP-007 design baseline.
- It does **not** authorize C++ implementation, test implementation, CMake/CI changes, or any runtime modification.
- DSP-007 implementation has **not started** and remains unauthorized until the user gives a separate, explicit implementation authorization.
- All real-time performance claims remain subject to the benchmark and verification gates in Section 11; real-time safety is not yet established.
- The five accepted decisions above supersede the earlier unresolved alternatives. Other implementation-level details must conform to this accepted document and be reviewed through the planned milestone gates.

---

## 14. Phase-Specific Implementation Authorization Addendum (2026-12-25)

- **Authorized Phases:** **DSP-007a** (merged into `main` at `77223155fef0c9b91a9466b2915ef10fed9498d1`) and **DSP-007b** (authorized by the user on **2026-12-25**).
- **DSP-007b Authorized Scope:** `ConvolutionIrRegistry`, `RegistryState`, `ReservationToken`, `PreparedImpulseResponse`, `prepare_impulse_response()`, bounded WAV loading with Pass 1/Pass 2 revalidation, off-RT `WindowedSinc32` resampling, `RealFft` partition spectrum preparation, `kestrel_convolution_ir_tests`, and necessary `CMakeLists.txt` registration. `src/audio_analysis.cpp` and `include/kestrel/audio_analysis.hpp` remain untouched.
- **Unauthorized Phases:** **DSP-007c, DSP-007d, and DSP-007e remain unauthorized** until separately approved by the user.
- **Accepted Architecture Preserved:** The five accepted DSP-007 architecture decisions in Section 13 remain unchanged.


---

## 15. DSP-007a Formal Implementation Acceptance and DSP-007b Authorization (2026-12-25)

### DSP-007a Completion Acceptance

The user formally accepted DSP-007a — Internal Real FFT and TwiddleTable — on **2026-12-25**, following independent implementation review.

Accepted evidence:
- `TwiddleTable` is exactly 5,120 bytes and is not copy-assignable or move-assignable.
- `RealFft` implements 1024-point real-to-complex and complex-to-real transforms through the packed 512-point radix-2 FFT, with unnormalized forward and (1/1024)-normalized inverse scaling.
- The dedicated tests use an independent double-precision direct DFT/IDFT reference, cover impulses, DC, Nyquist, bin-centered and mixed-frequency signals, verify deterministic repeated transforms, and check zero dynamic allocations.
- Reported maximum normalized DFT error: `2.92572e-08`.
- Reported maximum round-trip error: `4.17233e-07`.
- Reported allocation count: zero across 32 repeated forward/inverse iterations.
- Reported local Release CTest: 23/23 on MSVC, GCC, and Clang.
- GitHub Actions PR CI run #147 completed successfully.

Acceptance is limited to DSP-007a. It does not imply acceptance of any later implementation phase.

### DSP-007b Implementation Authorization

The user explicitly authorized continuation into **DSP-007b only** on **2026-12-25**.

Authorized scope:
- `ConvolutionIrRegistry` and its shared engine-level `RegistryState`.
- `ReservationToken` and exactly-once IR budget release.
- `PreparedImpulseResponse` immutable prepared-data representation.
- `prepare_impulse_response()`, including bounded pre-decode WAV validation, bounded decode, optional off-RT WindowedSinc32 resampling, sample validation, FFT spectrum preparation, and safe publication.
- Dedicated DSP-007b tests and necessary CMake registration.
- Necessary documentation of this phase's implementation status.

All implementation must preserve the five accepted DSP-007 architecture decisions in Section 13 and use the already accepted DSP-007a `RealFft` API.

Explicit exclusions:
- No UPOLS runtime convolution or `AuxConvolverState` implementation (DSP-007c).
- No `BusMixerState`, `BusRoutingPlan`, mixer preflight, or offline-renderer tail changes (DSP-007d).
- No benchmark suite, synthetic listening pack, or roadmap completion update (DSP-007e).
- No changes to Manifest Schema v1 or its JSON parser.
- No proprietary IR, Synthage/Kontakt assets, third-party FFT dependency, or unrelated DSP-006 changes.

DSP-007c, DSP-007d, and DSP-007e remain unauthorized and require separate user authorization.

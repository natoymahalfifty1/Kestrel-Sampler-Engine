# KSE-005 Offline MIDI Renderer & Golden References Specification

**Status:** Accepted design baseline v14; production implementation in progress. Design acceptance does not mean the full KSE-005 renderer is complete.  
**Tracking Issue:** #5  
**Base Commit:** `41ac9747e12179b9c7fc83be98747add423a1a92`  
**Prior v13 Commit:** `f47ba5177b01b64a1062ce91fb5fc40f170837da`  
**Prototype and implementation status:** Pre-v13 C++20 scratch prototype independently reviewed as `PROTOTYPE PASS` (GCC 14.2 and Clang 17 independently passed all 5 translation units including ASan/UBSan; MSVC 19.51.36256 passed per user-supplied execution report). This prototype evidence is distinct from production implementation evidence. Production implementation has started: IMP-001 through IMP-010 are merged into `main` (including PR #16 WAV writer `955a577dbde62ddc8a15380ed1ab499651434826`, PR #18 offline renderer `4775fdbc42345276485b8734891dfc077e074753`, and PR #20 audio analysis/FFT report `c890aa417c2905eed9a17a2ca6bc8d5abb787854`). IMP-011 (controlled golden-reference renders and matched-loudness listening package) is implemented on a feature branch pending independent review and user listening.

---

## Resolution Matrix

### Review #13 Findings (Resolved in v14)
| Finding | v14 Resolution | Specification Section |
|---|---|---|
| R13-9 — Decode ownership handoff | Established one explicit ownership-transfer point immediately after `BoundedArena::create()` succeeds and **before** decoded-sample allocation and `decode_wav_into()`; placement-move-constructs handle into `raw_handle_slot(i)`, increments `constructed_sample_arena_count_`, then allocates `std::span<float>` via `live_handle_slot(i)->allocate_array<float>(sample_count)` and decodes into it; reconciled all 9 failure-cleanup rows | Sections 4.2, 8.2 & 9 |
| R13-10 — Incomplete trait validation | Added complete internal `ZonePathRef` declaration (`src/sample_bank.cpp` scope) and explicit per-record `static_assert`s (trivial default/copy/dtor, `std::is_aggregate_v` for struct records, and `alignof(T) <= BoundedArena::kMaxAlignment`) for `StringRef`, `StringSlice` (inside `SampleBank`), `BoundedSampleAsset`, `ZoneAssetBinding`, `ZonePathRef`, `BoundedGroup`, `BoundedZone`, and `std::uint32_t` bucket/sort arrays; added direct `#include <type_traits>` to `sample_bank.hpp` and `zone_selector.hpp`; retained generic `allocate_array<T>()` guards | Sections 4.2, 5.1, 8.2, 8.6, 8.6.1 & 9 |
| R13-11 — Understated string bounds | Corrected `SampleBank` string storage to exact `12,583,168 bytes` (`12 MiB + 256 B`, rounded up `<= 12.01 MiB`) and selector string storage to exact `4,259,840 bytes` (`4.0625 MiB` = `4 MiB + 64 KiB`); recalculated all dependent aligned metadata, selector, construction-peak, and retained working-set totals using exact byte arithmetic (rounding upward for presentation) | Sections 4.2, 5.1 & 8.6.1 |

### Review #12 & Prototype Follow-Up Findings (Previously Resolved in v13)
| Finding | v13 Resolution | Specification Section |
|---|---|---|
| R12-1 — `std::string_view` in arena arrays | Replaced `std::string_view` in `BoundedGroup`, `BoundedZone`, and `ZonePathRef` with trivial aggregate `StringRef { const char* data; std::size_t size; }` + `as_string_view()` helper; removed all breaking default member initializers; added explicit `static_assert` validation for every arena record type and included `ZonePathRef` in the lifetime table and dedup accounting | Sections 4.2, 5.1, 8.6 & 8.6.1 |
| R12-2 — `std::memset` semantic initialization | Replaced `std::memset` + unnecessary `std::launder` in `BoundedArena::allocate_array<T>()` with standard non-allocating placement array-new `T* elements = ::new (raw) T[count]{};` (zero array-allocation overhead under C++20 `[expr.new]` / CWG 2382 / P1969R0); updated direct includes (`<new>`, `<type_traits>`, `<limits>`, `<span>`, removed `<cstring>`) | Sections 8.6 & 8.6.1 |
| R12-3 — Raw slot / live-object lifetime | Split `SampleBank` handle access explicitly into `raw_handle_slot()` (pure `std::byte*` arithmetic, `index < sample_arena_capacity_`, no `std::launder`) and `live_handle_slot()` (`index < constructed_sample_arena_count_`, `std::launder` only on already-live objects); reverse-order `std::destroy_at` and count decrement only for live handles | Sections 4.2, 8.2 & 8.6.1 |
| R13-3 — Backing alignment guarantee | Replaced `new (std::nothrow) std::byte[]` with matched C++20 aligned allocation/deallocation pair (`::operator new(capacity_bytes, std::align_val_t{kMaxAlignment}, std::nothrow)` / `::operator delete(ptr, std::align_val_t{kMaxAlignment})`) owned by `std::unique_ptr<std::byte, AlignedDeleter>`; enforced `kMaxAlignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__` (fallback `alignof(std::max_align_t)`) and cited N4861 `[basic.stc.dynamic.allocation]` 3.1 and `[new.delete.single]` 14 & 24 | Sections 8.6 & 9 |
| R13-4 — Actual `SampleBank` lifecycle | Reconciled `SampleBank` ownership, failure cleanup, custom move ctor, move assignment, and destructor with the validated actual-`BoundedArena` prototype (`sample_arena_storage_`, `sample_arena_capacity_`, `constructed_sample_arena_count_`) | Sections 4.2, 8.2 & 9 |
| R13-5 — Direct `<utility>` include | Added direct `#include <utility>` requirement to `bounded_arena.hpp` (for `std::move`) and direct-include contract across all proposed headers | Sections 8.6 & 8.8 |
| R13-6 — Clang instrumentation compatibility | Prototype removed sized-aligned global delete replacement so Clang 17 compiles and passes cleanly under default C++20 flags while keeping `BoundedArena::AlignedDeleter` unsized-aligned delete intercepted | Section 9 |
| R13-7 — Missing direct includes | Audited all proposed headers and test translation units for direct includes (`<memory>`, `<type_traits>`, `<new>`, `<utility>`, `<span>`, `<limits>`, etc.) | Sections 8.2, 8.6 & 8.8 |
| R13-8 — Genuine allocation failure & move ordering | Added required validation tests for injected aligned `nothrow` failure inside `BoundedArena::create()` and explicit reverse-order destination handle + metadata-last release verification during move assignment | Section 9 |

### Review #11 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R11-1 | Added `constructed_sample_arena_count_` and `sample_arena_capacity_`, single authoritative cleanup owner (local `SampleBank`, no competing guard), 7-step failure cleanup table, and step-by-step custom move ctor / move assignment / reverse-order destructor | Sections 4.2 & 8.2 |
| R11-2 | Removed default member initializers from trivial arena records so `allocate_array<T>()` satisfies `is_trivially_default_constructible_v && is_trivially_copyable_v && is_trivially_destructible_v`; replaced `std::span<BoundedArena>` with `std::byte* sample_arena_storage_` + `std::construct_at` / `std::launder` / `std::destroy_at` (zero array-cookie UB, zero typed pointer arithmetic on non-trivial handles); added full arena-backed span table and `BoundedArena` safety contract | Sections 8.2 & 8.6 |

### Review #10 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R10-1 | Removed `std::vector<BoundedArena> sample_arenas_` from `SampleBank`; placed `std::span<BoundedArena>` handle array inside `metadata_arena_` (`unique_assets * sizeof(BoundedArena)` + alignment), with explicit `std::construct_at`/`std::destroy` lifecycle, move stability, and failure cleanup | Sections 4.2 & 8.2 |
| R10-2A | Added direct `#include "kestrel/bounded_arena.hpp"`, `<span>`, `<string_view>`, `<memory>` to `sample_bank.hpp` and removed `std::vector` | Section 8.2 |
| R10-2B | Added direct `#include`s and complete merged `zone_selector.hpp` preserving every accepted KSE-003 member (`group_count()`, `zone_count()`, private storage) with `MemoryLimitExceeded` appended once | Section 8.6 |
| R10-2C | Provided complete inline header definition of `BoundedArena::allocate_array<T>()` (triviality `static_assert`, overflow check, alignment/padding, value initialization, failure contract) | Section 8.6 |
| R10-2D | Added standalone header compilation, C++20, KSE-001..004 source-compatibility, move-stability, and zero-partial-object checklist | Section 8.8 |
| R10-Mem | Separated all 8 memory categories and explicitly labeled ordinary `std::vector` allocations (`VoiceEngine`, writer/renderer STL scratch) as planning estimates distinct from hard `BoundedArena` ceilings | Section 5.1 |

### Review #9 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R9-1 | Replaced `std::vector`/`std::string` in `BoundedZoneSelector` with a fixed-capacity `BoundedArena` (no upstream allocator, alignment-padded, high-water tracked, non-owning `std::string_view` backed by arena char bytes) | Sections 5.1, 5.2 & 8.6 |
| R9-2 | Replaced `std::vector` / `AudioBuffer` in `SampleBank` with `BoundedArena`-backed metadata/dedup/sample storage + additive `decode_wav_into(bytes, span<float>)`; separated raw-WAV and decoded limits and defined ceilings as program-requested allocation bytes (not OS process RSS) | Sections 4.2, 5.1, 8.2 & 8.7 |
| R9-3 | Added complete compilable declarations for `BoundedArena`, `ZoneSelectorLimits`, `ZoneSelectorErrorCode::MemoryLimitExceeded`, `BoundedZoneSelector`, `ZoneSelector::create_bounded()`, and `VoiceEngine::note_on(BoundedZoneSelector, ...)` in their proper header sections | Sections 8.4, 8.6 & 8.7 |

### Review #8 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R8-1 | Audited `src/zone_selector.cpp` (`group_map`, `zone_ids`, `temp_buckets` 2x growth, `bucket_indices_` coexistence); documented non-portable STL slack limitation and proposed additive backwards-compatible `ZoneSelector::create_bounded()` (sorted index uniqueness + 2-pass flat bucket build + hard byte cap) | Sections 5.1, 5.2 & 8.4 |
| R8-2 | Replaced `SampleBank` per-string heap allocations and hash-map dedup with sorted `ZonePathRef` dedup (`<= 384 KiB`) + single flat `string_arena_` (`<= 12 MiB`); accounted for actual allocated capacities and overlapping raw-WAV + decoded + arena + dedup RAM | Sections 4.2, 5.1 & 8.2 |
| R8-Note | Labeled `sizeof(VoiceSnapshot)` (`~176 B` on 64-bit) as a target-ABI planning estimate to be `static_assert`/verified in code, and separated all 6 required memory report categories for default vs. maximum configs | Section 5.1 |

### Review #7 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R7-1 | Declared `kMaxSampleBankMetadataBytes` (`16 MiB`), `SampleBankConfig::max_metadata_bytes`, per-string ceilings for all `SampleBank`/`ZoneSelector` fields, pre-allocation cumulative accounting, and caller-vs-engine ownership boundaries | Sections 4.2, 5.1 & 8.2 |
| R7-2 | Separated steady-state render-loop scratch from `ZoneSelector`/`VoiceEngine` setup & construction-peak memory (including `16,384 * 128 = 2,097,152` bucket indices), declared complete `SampleCursor` layout (`48 B`), and listed exclusions | Sections 5.1 & 6.1 |

### Review #6 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R6-1 | Added `max_block_frames` to `WavFloat32StreamWriter::open()`, `staging_bytes_` / `max_block_frames_` members, and explicit append limit | Sections 7 & 8.3 |
| R6-2 | Corrected scratch-memory accounting using `sizeof` formulas, included `eot_snapshots` (`max_voices * sizeof(VoiceSnapshot)`), and distinguished default vs. max configs | Section 5.1 |
| R6-3 | Added explicit `SampleBankConfig` metadata/zone/group/path ceilings and single-read in-memory `parse_wav_metadata` -> budget check -> `decode_wav` (no TOCTOU gap) | Sections 4.2 & 8.2 |
| R6-4 | Defined `SampleBank` / `InstrumentManifest` exact identity compatibility (`instrument_id`, `zone_id[i]`, `sample_path[i]`, and bounds) checked before rendering | Sections 4.3, 8.2 & 8.4 |

### Review #5 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R5-1 | Added ITU-R BS.2088-1 `fact` chunk (`dwSampleLength`, 56-byte pre-data header, offsets `4`/`44`/`52`, RIFF `48 + data_bytes`) & raw header validation | Sections 7, 8.3 & 9 |
| R5-2 | Defined pre-decode projected-size check and peak preflight RAM bound (`max_decoded_bytes + max_wav_file_bytes + metadata`) | Section 4.2 |
| R5-3 | Defined render-block scratch memory bounds explicitly as a function of `block_size` and `max_voices` | Sections 5.1 & 7 |

### Review #4 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R4-1 | Narrowed `divmod_u128_u64` to `0 < d <= 32,767,000,000` and removed incorrect `r_msb` branch | Section 3.2 |
| R4-2 | Defined mono (`channel_count == 1`) combined loudness metrics and rejected `channel_count == 0` / `> 2` | Section 8.5 |
| R4-3 | Defined host-independent IEEE-754 binary32 little-endian byte serialization (`std::bit_cast<uint32_t>`) | Sections 7 & 8.3 |

### Review #3 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R3-1 | Forward-declared `SampleBankLoadResult` before `class SampleBank` | Section 8.2 |
| R3-2 | Reordered `WavStreamOpenResult` forward declaration after complete `WavFloat32StreamWriter` | Section 8.3 |
| R3-3 | Corrected max-bounds remainder to `14,000,000` and required asserting both quotient & remainder | Section 3.2 |
| R3-4 | Declared `DivModResult`, explicit preconditions (`d > 0`, `n.hi < d`), and loop invariant (`0 <= r < d`) | Section 3.2 |
| R3-5 | Defined explicit case-insensitive Windows / case-sensitive POSIX path-component comparison | Section 4.1 |
| R3-6 | Defined combined L/R `ChannelLoudnessMetrics` formulas and `spectral_centroid_hz` formula | Section 8.5 |
| R3-7 | Enforced hard resource ceilings (reject out-of-range config with `InvalidConfig`) | Sections 3.1 & 8.4 |

### Review #2 Findings (Previously Resolved)
| Finding | Summary | Specification Section |
|---|---|---|
| R2-1 | Concrete `SampleBank` storage, move-only semantics, and ownership | Section 8.2 |
| R2-2 | Complete `WavFloat32StreamWriter` API & fixed 48 kHz output contract | Sections 7 & 8.3 |
| R2-3 | Added missing `MidiErrorCode::InvalidTimeDivision` | Section 8.1 |
| R2-4 | Fixed tempo-change test vector (`50` vs `40`), constant `den`, and unchanged remainder carry | Section 3.2 |
| R2-5 | Enforced `voice_config.sample_rate == 48000.0` & explicit `trigger_release_articulation` policy | Section 8.4 |
| R2-P1 | Component-wise `std::filesystem::path` containment (prevents `C:\assets-evil` prefix bug) | Section 4.1 |
| R2-P2 | Non-finite decoded sample rejection & `RenderErrorCode::NonFiniteOutput` | Sections 4.2, 6.3, 8.4 |
| R2-P3 | Exact C++20 pseudocode and overflow proof for `mul_u64`, `add_u64`, and `divmod_u128_u64` | Section 3.2 |

### Review #1 Findings (Previously Resolved)

| Finding | Summary | Specification Section |
|---|---|---|
| 1 | Complete public APIs, structs, ownership, lifetimes & failure modes | Section 8 (and Sections 2, 4, 7) |
| 2 | Portable C++20 two-limb 128-bit arithmetic (`UInt128`) & test vectors | Section 3.2 |
| 3 | Event-at-frame semantics, multi-tick quantization & `max_render_frames` | Section 3.3 |
| 4 | EOT release-articulation policy matching KSE-004 (`set_sustain(ch,0)` + `note_off`) | Section 3.4 |
| 5 | Output memory cap (`max_buffer_render_frames`) & bounded-block streaming WAV writer | Sections 7 & 8 |
| 6 | Sample-exact `advance_slot_envelope` semantics & `advance(1)` equivalence | Section 5.2 |
| 7 | Voice-steal audio behavior (explicit hard cut; de-clicking deferred to KSE-006) | Section 6.4 |
| 8 | Filesystem link/junction containment under `asset_root` | Section 4.1 |
| 9 | Bounded `O(1)` loop wrapping via `std::fmod` | Section 6.2 |
| 10 | Format-0 `track_count == 1`, post-EOT bytes, FFT normalization, per-channel metrics, report template & limitations | Sections 2, 8.5, 9, 10 |

---

## 1. Purpose, Scope & Non-Goals

KSE-005 defines a deterministic, platform-independent offline MIDI-to-WAV renderer and golden-reference analysis suite built on the accepted KSE-001 through KSE-004 components.

**In scope:**
- Safe Standard MIDI File (SMF) Format 0 / Format 1 parser.
- Deterministic tempo map and overflow-safe portable 128-bit rational tick-to-48kHz-frame scheduler.
- Offline sample asset preflight, filesystem-link-safe path containment, deduplication, and bounded memory decoding.
- Proposed narrow `VoiceEngine` block-envelope extension (`slot_voice_id` + `advance_slot_envelope`).
- Per-voice `SampleCursor`, pitch ratio, linear interpolation, `O(1)` forward loops, and explicit mono/stereo pan & gain staging.
- Bounded-block streaming little-endian 32-bit `WAVE_FORMAT_IEEE_FLOAT` stereo 48,000 Hz WAV writer.
- Offline golden-reference tests and deterministic FFT spectral/loudness analysis.

**Explicit non-goals:**
- Live MIDI device I/O, WASAPI, Oboe, Android, UI, or real-time host.
- Convolution/reverb, EQ, compressor/limiter, bus routing graph, modulation, or broad DSP (KSE-006).
- Band-limited/polyphase resampling research and voice-steal de-clicking crossfades (KSE-006).
- Disk streaming cache / async prefetch (offline preflight decode under a bounded memory budget is used here).
- Proprietary Synthage/Kontakt assets (synthetic test fixtures only).

---

## 2. Standard MIDI File (SMF) Parser (`include/kestrel/midi_file.hpp`)

### 2.1 Format, Track Count & Time Division Policy
- **Supported formats:** SMF Format `0` (must have `track_count == 1`; `track_count != 1` rejected as `MidiErrorCode::InvalidHeader`) and Format `1` (`1 <= track_count <= 256`).
- **Rejected formats:** Format `2` (`MidiErrorCode::UnsupportedFormat`).
- **Time division:**
  - Bit 15 == `0`: PPQN (`1..32767`); `0` rejected as `MidiErrorCode::InvalidTimeDivision`.
  - Bit 15 == `1`: SMPTE time division — **explicitly rejected** (`MidiErrorCode::UnsupportedTimeDivision`).

### 2.2 Resource Limits & Parser Safety
- `kMaxMidiFileBytes = 16ULL * 1024ULL * 1024ULL` (16 MiB)
- `kMaxMidiTracks = 256U`
- `kMaxMidiEvents = 2'000'000U`
- `kMaxMidiMetaOrSysExBytes = 65536U` (64 KiB per meta/SysEx payload)
- `kMaxMidiTick = 1'000'000'000ULL`
- **Chunk & EOT rules:**
  - `MThd` length must equal `6`.
  - `MTrk` count must match `track_count`; each chunk length is bounds-checked against remaining bytes. Non-`MTrk` unknown chunks are skipped safely within bounds.
  - Every `MTrk` must contain `0xFF 0x2F 0x00` (End-of-Track); missing EOT → `MissingEndOfTrack`. Any bytes remaining inside the `MTrk` chunk after `0xFF 0x2F 0x00` are ignored and the parser advances to `chunk_end`.
- **VLQ & Running Status:**
  - VLQ is strictly 1–4 bytes (`InvalidVlq` if truncated or > 4 bytes).
  - Absolute tick accumulation uses checked `uint64_t` addition capped at `kMaxMidiTick` (`TickOverflow`).
  - Running status is tracked per `MTrk`, cleared on Meta (`0xFF`) and SysEx (`0xF0`/`0xF7`), and rejected if a data byte appears with no active channel status (`InvalidRunningStatus`).
- **Channel Messages:**
  - `0x90..0x9F` Note On: `vel > 0` → `MidiEventType::NoteOn`; `vel == 0` → normalized to `MidiEventType::NoteOff`.
  - `0x80..0x8F` Note Off → `MidiEventType::NoteOff`.
  - `0xB0..0xBF` Control Change: `cc == 64` → `MidiEventType::SustainPedal`; all other CCs (`!= 64`) are safely ignored and counted in `MidiFileStats::ignored_channel_events`.
  - Other channel messages (`0xA0`, `0xC0`, `0xD0`, `0xE0`): exact data-byte lengths (1 or 2) are consumed, validated `< 0x80`, and safely ignored.
- **Meta & SysEx:**
  - `0xFF 0x51 0x03 <3-byte BE>`: Set Tempo (`1..16777215` µs/quarter note; `0` rejected as `InvalidTempo`).
  - Other Meta & SysEx (`0xF0`/`0xF7`): bounded by `kMaxMidiMetaOrSysExBytes` and safely skipped.

### 2.3 Tempo Map & Deterministic Event Ordering
- Default tempo: `500,000` µs/quarter note (`120.0 BPM`) at tick `0` if no tempo event exists at tick `0`.
- Tempo events across all tracks are sorted by `(tick, track_index, sequence_in_track)`; same-tick tempo conflicts resolve to the **last** event in that order, collapsing into a strictly increasing `tick` tempo table.
- Channel events across all tracks are deterministically sorted by:
  1. `tick` (ascending)
  2. `type_priority`: `SustainPedal` (`0`) → `NoteOff` (`1`) → `NoteOn` (`2`)
  3. `track_index` (ascending)
  4. `sequence_in_track` (ascending)

---

## 3. Tick-to-48kHz-Frame Conversion & End-of-Track Policy

### 3.1 Fixed Rate & Hard Resource Ceilings
- Fixed output sample rate: `48,000 Hz` (`kOfflineOutputSampleRate = 48000U`).
- `kMaxRenderFrames = 48000ULL * 3600ULL` (1 hour total = `172,800,000` frames).
- `kMaxTailFrames = 48000ULL * 60ULL` (60 seconds tail = `2,880,000` frames).
- `kMaxBufferRenderFrames = 48000ULL * 300ULL` (5 minutes = `14,400,000` frames, `~115.2 MB` stereo float).
- **Hard ceiling enforcement:** Caller-supplied `OfflineRenderConfig` limits above these published ceilings (`block_size == 0 || block_size > kMaxRenderBlockSize`, `max_render_frames == 0 || max_render_frames > kMaxRenderFrames`, `max_buffer_render_frames == 0 || max_buffer_render_frames > kMaxBufferRenderFrames`, `max_tail_frames > kMaxTailFrames`) are **rejected** with `RenderErrorCode::InvalidConfig` (never silently clamped or bypassed).

### 3.2 Portable C++20 Two-Limb 128-Bit Arithmetic
Because C++20 has no standard 128-bit integer and `delta_ticks * 48000 * tempo_us` can reach `10^9 * 48000 * 16777215 ≈ 8.05e20` (exceeding `UINT64_MAX ≈ 1.84e19`), tick-to-frame conversion uses an explicit, standard C++20 two-limb unsigned integer:
- `inline constexpr std::uint64_t kMaxTickToFrameDenominator = 32767000000ULL;` (`1,000,000 * 32,767`)
- `struct UInt128 { std::uint64_t hi{0U}; std::uint64_t lo{0U}; };`
- `struct DivModResult { std::uint64_t quotient{0U}; std::uint64_t remainder{0U}; };`
- **Preconditions & overflow proof:**
  - `divmod_u128_u64(n, d)` is specialized strictly for KSE-005 tick-to-frame denominators: `0 < d && d <= kMaxTickToFrameDenominator` and `n.hi < d` (guaranteeing the quotient fits in `std::uint64_t`).
  - Within KSE-005 bounds: `delta_ticks <= 10^9`, `num = 48000 * tempo_us <= 8.053e11`, `carried_rem < den = 10^6 * ppqn <= 3.2767e10`. Thus `delta_ticks * num + carried_rem <= 8.053e20 < 2^70 << 2^128`, `n.hi <= 43,659 < 1,000,000 <= den`, and `quotient <= 8.053e14 < 2^50 << 2^64`.
- **Loop invariant:** At the start and end of every bit iteration in `divmod_u128_u64`, `0 <= r < d <= 32,767,000,000 < 2^35`. Therefore `2 * r + n_bit < 2^36 << 2^64`, so `(r << 1U) | n_bit` never overflows 64 bits and no 65-bit carry branch is needed.
- **Portable pseudocode:**
  ```cpp
  UInt128 mul_u64(std::uint64_t a, std::uint64_t b) noexcept {
      const std::uint64_t a_lo = a & 0xFFFFFFFFULL, a_hi = a >> 32U;
      const std::uint64_t b_lo = b & 0xFFFFFFFFULL, b_hi = b >> 32U;
      const std::uint64_t p00 = a_lo * b_lo;
      const std::uint64_t p01 = a_lo * b_hi;
      const std::uint64_t p10 = a_hi * b_lo;
      const std::uint64_t p11 = a_hi * b_hi;
      const std::uint64_t mid = (p00 >> 32U) + (p01 & 0xFFFFFFFFULL) + (p10 & 0xFFFFFFFFULL);
      const std::uint64_t lo = (p00 & 0xFFFFFFFFULL) | (mid << 32U);
      const std::uint64_t hi = p11 + (p01 >> 32U) + (p10 >> 32U) + (mid >> 32U);
      return {hi, lo};
  }

  UInt128 add_u64(UInt128 x, std::uint64_t y) noexcept {
      const std::uint64_t lo = x.lo + y;
      const std::uint64_t hi = x.hi + (lo < x.lo ? 1ULL : 0ULL);
      return {hi, lo};
  }

  // Precondition: 0 < d <= kMaxTickToFrameDenominator && n.hi < d
  DivModResult divmod_u128_u64(UInt128 n, std::uint64_t d) noexcept {
      std::uint64_t q = 0ULL, r = 0ULL;
      for (int bit = 127; bit >= 0; --bit) {
          const std::uint64_t n_bit = (bit >= 64) ? ((n.hi >> (bit - 64)) & 1ULL)
                                                  : ((n.lo >> bit) & 1ULL);
          r = (r << 1U) | n_bit;
          q <<= 1U;
          if (r >= d) {
              r -= d;
              q |= 1ULL;
          }
      }
      return {q, r};
  }
  ```
- **Accumulation across tempo segments:** Because `ppqn` is fixed for the entire `MidiSequence`, `den = 1,000,000ULL * static_cast<std::uint64_t>(ppqn)` is **identical across every tempo segment**. `carried_remainder` (`< den`) is therefore carried **unchanged** across tempo changes (no rescaling needed).
- **Required test vectors:**
  1. **Max bounds:** `ppqn = 32767`, `tempo_us = 16777215`, `delta_ticks = 1,000,000,000` (`num = 805,306,320,000`, `den = 32,767,000,000`): `10^9 * num / den` yields exact `quotient = 24,576,748,558` and exact `remainder = 14,000,000` (test must assert both exact `quotient` and `remainder` directly on the `UInt128` helper, as well as `DurationLimitExceeded` against `kMaxRenderFrames` in the renderer).
  2. **Carried remainder across tempo change:** `ppqn = 480` (`den = 480,000,000`):
     - Segment 1 (`tick 0 -> 1`, `tempo_us = 333,333`, `num = 15,999,984,000`): `q1 = 33` frames, `rem1 = 159,984,000` (`33.3333` frames/tick).
     - Segment 2 (`tick 1 -> 2`, `tempo_us = 666,667`, `num = 32,000,016,000`): `1 * num + rem1 = 32,160,000,000`; `q2 = 67` frames, `rem2 = 0`. Total at tick 2 = `33 + 67 = 100` frames (exact `33.3333 + 66.6667 = 100.0000`, zero drift).

### 3.3 Event-at-Frame Semantics & Duration Bounds
- **Pre-sample application:** All events quantized to output frame `N` are applied to `VoiceEngine` **before** rendering sample `N`.
- **Multiple distinct ticks quantizing to the same frame `N`:** Because events are sorted by `(tick, type_priority, track_index, sequence_in_track)` and `tick_to_frame` is monotonic, events from earlier ticks are applied before later ticks at frame `N`.
- **Total frame budget:** `max_render_frames` caps the **total** output (`eot_frame + tail_frames <= max_render_frames`). If `eot_frame > config.max_render_frames`, rendering fails immediately with `RenderErrorCode::DurationLimitExceeded`.

### 3.4 End-of-Track (EOT) Policy (Consistent with KSE-004)
- `end_tick` = maximum `EndOfTrack` tick across all tracks; `eot_frame = tick_to_frame(end_tick)`.
- Inspected `src/voice_engine.cpp`: `VoiceEngine::all_notes_off()` clears sustain and moves eligible voices into `Release` **without** spawning auxiliary one-shot `Release` voices (which are spawned only by `note_off()` and `set_sustain()` pedal-up).
- **Exact KSE-005 EOT sequence (when `auto_all_notes_off_at_eot == true`):**
  1. For each channel `0..15` where `engine.is_sustain_down(ch)` is `true`, call `engine.set_sustain(ch, 0U)` so sustain-deferred voices release and spawn their preselected auxiliary `Release` voices.
  2. Copy active snapshots once (`copy_active_snapshots`) and for every remaining held non-releasing, non-one-shot voice (`stage != Idle && stage != Release && !is_one_shot`), call `engine.note_off(snap.channel, snap.midi_key)` so it also spawns its auxiliary `Release` voice if configured.
  3. Call `engine.all_notes_off()` as a final sweep to guarantee no channel sustain remains down.
- Tail rendering then continues until `engine.active_voice_count() == 0` or `tail_frames == min(config.max_tail_frames, config.max_render_frames - eot_frame)`.

---

## 4. Sample Asset Preflight & Ownership (`include/kestrel/sample_bank.hpp`)

### 4.1 Filesystem-Link-Safe Path Containment
- `asset_root` must exist and be a directory; compute `canon_root = std::filesystem::weakly_canonical(asset_root)` (removing any trailing empty path component if present).
- Every `zone.sample_path` must pass `is_safe_relative_asset_path(zone.sample_path)` (rejecting empty, leading/trailing slashes, drive letters, UNC paths, `.` / `..` segments, and control chars).
- Resolve `candidate = asset_root / std::filesystem::path(zone.sample_path)`:
  - Walk every path component from `asset_root` down to `candidate` checking `std::filesystem::symlink_status(p).type() != std::filesystem::file_type::symlink` (and rejecting reparse points/junctions).
  - Compute `canon_candidate = std::filesystem::weakly_canonical(candidate)` and verify containment via **path-component comparison** (never raw string prefix): iterate `canon_root` and `canon_candidate` component-by-component (`canon_root` must be a strict component-wise prefix of `canon_candidate`, with `canon_candidate` having at least one additional file component). Component equality is **ordinal case-insensitive on Windows** (`_WIN32`, without relying on `weakly_canonical` for case folding) and **case-sensitive on POSIX**, preventing false matches such as `C:\assets` vs `C:\assets-evil\file.wav`.
  - Any symlink, junction, or out-of-root resolution fails with `SampleBankErrorCode::UnsafeAssetPath`.

### 4.2 Bounded-Arena Metadata, Deduplication, Single-Read Decode & Peak Memory
- **Definition of memory ceilings:** All hard ceilings (`max_metadata_bytes`, `max_wav_file_bytes`, `max_decoded_bytes`, `max_selector_bytes`) govern **program-requested allocation bytes** (including alignment padding inside `BoundedArena`), **not** total OS process RSS (OS page tables, CRT heap headers, and OS fragmentation are outside the portable C++ contract).
- **Hard metadata & string ceilings (`SampleBankConfig` & Renderer Preflight):**
  - `manifest.groups.size() <= config.max_groups <= kMaxSampleBankGroups` (`256U`)
  - `manifest.zones.size() <= config.max_zones <= kMaxSampleBankZones` (`16,384U`)
  - `unique_assets <= config.max_assets <= kMaxSampleBankAssets` (`16,384U`)
  - Per-string byte ceilings (enforced directly on `InstrumentManifest` regardless of whether constructed via JSON or C++ code):
    - `manifest.instrument.id.size() <= kMaxInstrumentIdBytes` (`256U`)
    - `group.id.size() <= kMaxGroupIdBytes` (`256U`), `group.name.size() <= kMaxGroupNameBytes` (`256U`), `group.output_bus.size() <= kMaxOutputBusBytes` (`128U`)
    - `zone.id.size() <= kMaxZoneIdBytes` (`256U`), `zone.group_id.size() <= kMaxGroupIdBytes` (`256U`), `zone.sample_path.size() <= kMaxSamplePathBytes` (`512U`), `zone.sha256.size() <= kMaxZoneSha256Bytes` (`64U`)
  - `config.max_wav_file_bytes` in `[1, kMaxAllowedWavFileBytes]` (`256 MiB`)
  - `config.max_decoded_bytes` in `[1, kMaxAllowedDecodedBytes]` (`512 MiB`)
  - `config.max_metadata_bytes` in `[1, kMaxSampleBankMetadataBytes]` (`16 MiB`)
- **Bounded-Arena Storage Architecture (zero `std::vector` capacity slack, zero per-string heap allocations):**
  - **`dedup_arena` (temporary, scoped to `load_sample_bank()`):** One `BoundedArena` sized to `manifest.zones.size() * sizeof(ZonePathRef)` (`<= 16,384 * sizeof(ZonePathRef)`; `384 KiB` on 64-bit LP64/LLP64 where `sizeof(ZonePathRef) == 24`, `alignof(ZonePathRef) == 8`). Holds trivial aggregate `ZonePathRef { StringRef path; std::size_t zone_index; }` (pointing into the caller's live `InstrumentManifest` strings during `load_sample_bank()` only) sorted in-place in `O(N log N)` to deduplicate paths without hash nodes or `std::vector` growth. Freed before `load_sample_bank()` returns.
  - **`metadata_arena_` (retained by `SampleBank`, zero `std::vector`s):** One `BoundedArena` sized to the exact aligned sum (including `alignof(T)` padding) of:
    - `char` bytes for `instrument_id`, `zone_ids`, and unique `asset_paths`:
      `256 + (16,384 × 256) + (16,384 × 512) = 12,583,168 bytes` (`12 MiB + 256 B`, conservatively `<= 12.01 MiB`)
    - `StringSlice[]`: `(16,384 + 16,384) × sizeof(StringSlice)` = `262,144 B` on 64-bit LP64/LLP64 (aligned to `alignof(StringSlice) == 4`)
    - `ZoneAssetBinding[]`: `16,384 × sizeof(ZoneAssetBinding)` = `786,432 B` on 64-bit LP64/LLP64 (aligned to `alignof(ZoneAssetBinding) == 8`)
    - `BoundedSampleAsset[]`: `16,384 × sizeof(BoundedSampleAsset)` = `524,288 B` on 64-bit LP64/LLP64 (aligned to `alignof(BoundedSampleAsset) == 8`)
    - `BoundedArena` raw handle slots: `16,384 × sizeof(BoundedArena)` = `655,360 B` on 64-bit LP64/LLP64 (`BackingPtr` EBO for empty `AlignedDeleter` → `sizeof == 40`, `alignof == 8`)
    - **Exact aligned maximum (64-bit LP64/LLP64):** `14,811,392 bytes` (`14.125244 MiB`, rounded up `<= 14.13 MiB`; `1,965,824 B` headroom below `16 MiB = 16,777,216 B` `kMaxSampleBankMetadataBytes` cap).
    If `exact_metadata_bytes > config.max_metadata_bytes` (or any `BoundedArena::allocate_*` fails), `load_sample_bank()` immediately returns `SampleBankErrorCode::MetadataLimitExceeded` with `bank == std::nullopt`.
  - **Single authoritative ownership & exact lifecycle of `BoundedArena` handles inside `metadata_arena_`:**
    - `SampleBank` stores `std::byte* sample_arena_storage_{nullptr};`, `std::size_t sample_arena_capacity_{0U};`, and `std::size_t constructed_sample_arena_count_{0U};`. We **do not** form a `std::span<BoundedArena>` or perform typed `BoundedArena*` pointer arithmetic over raw storage (avoiding C++20 array-cookie/provenance UB for non-trivially destructible types).
    - **Class invariant (always holds):** `0 <= constructed_sample_arena_count_ <= sample_arena_capacity_`. Only slots `0..constructed_sample_arena_count_-1` are live `BoundedArena` objects.
    - **Separate raw-slot vs. live-slot accessors (R12-3):**
      - `raw_handle_slot(index)`: pure `std::byte*` arithmetic (`sample_arena_storage_ + index * sizeof(BoundedArena)`), validates `sample_arena_storage_ != nullptr && index < sample_arena_capacity_`, **never** calls `std::launder`, **never** performs typed pointer arithmetic.
      - `live_handle_slot(index)`: validates `sample_arena_storage_ != nullptr && index < constructed_sample_arena_count_`, returns `std::launder(reinterpret_cast<BoundedArena*>(sample_arena_storage_ + index * sizeof(BoundedArena)))` **only** for an already-constructed object. Never returns a typed pointer to an unconstructed slot.
    - **Single owner:** The local `SampleBank bank;` in `load_sample_bank()` is the **sole** cleanup owner throughout construction. There is **no** separate RAII guard that could double-destroy handles.
    - **Construction & increment rule:** Obtain `void* raw = bank.raw_handle_slot(i)`, placement-construct `BoundedArena` into `raw` (e.g., `::new (raw) BoundedArena(std::move(*sample_arena))`), and increment `constructed_sample_arena_count_` from `i` to `i + 1` **only immediately after** successful construction (`noexcept`). Never increment on failed allocation or before object lifetime begins; it can never exceed `sample_arena_capacity_`.
    - **Ownership handoff & failure cleanup table (R13-9 — `bank` is the sole authoritative cleanup owner once a handle is transferred into it; no competing guard):**

      | # | Failure Point | Backing Owner | Slot `i` Live? | `constructed_sample_arena_count_` | Cleanup Owner & Destruction Order |
      |---|---|---|---|---|---|
      | 1 | Before `metadata_arena_` allocation | None | No | `0` | `~SampleBank()` is a no-op |
      | 2 | After `metadata_arena_` allocation, before first handle | `bank.metadata_arena_` | No | `0` | `~SampleBank()` destroys 0 handles, releases `metadata_arena_` |
      | 3 | `BoundedArena::create()` fails for asset `i` (before handle construction) | None for `i`; `bank` owns `[0, i)` | No | `i` | `~SampleBank()` destroys `[0, i)` reverse order, then `metadata_arena_` |
      | 4 | Failure after first handle is constructed (index `0`) | `bank` | Yes (`0`) | `1` | `~SampleBank()` destroys slot `0`, then `metadata_arena_` |
      | 5 | Failure after several handles are constructed (`0..k-1`) | `bank` | Yes (`0..k-1`) | `k` | `~SampleBank()` destroys `k-1` down to `0`, then `metadata_arena_` |
      | 6 | `live_handle_slot(i)->allocate_array<float>(sample_count)` fails | `bank` (already transferred) | Yes (`i`) | `i + 1` | `~SampleBank()` destroys `i` down to `0` (releasing `i`'s empty/unallocated arena too), then `metadata_arena_` |
      | 7 | `decode_wav_into()` fails after handle transfer and float-array allocation | `bank` (already transferred) | Yes (`i`) | `i + 1` | `~SampleBank()` destroys `i` down to `0` (releasing `i`'s arena), then `metadata_arena_` |
      | 8 | Failure loading a later asset after earlier assets succeeded | `bank` | Yes (all created) | `constructed` | `~SampleBank()` destroys `[0, constructed)` reverse order, then `metadata_arena_` |
      | 9 | Failure populating metadata records | `bank` | Yes (all created) | `constructed` | `~SampleBank()` destroys `[0, constructed)` reverse order, then `metadata_arena_` |

      Every case guarantees zero double destruction and zero leaks because the temporary returned by `BoundedArena::create()` transfers ownership once via move-construction into `raw_handle_slot(i)`, leaving the moved-from temporary with null backing and zero counters.
    - **Custom `~SampleBank()`:** Destroys `i = constructed_sample_arena_count_` down to `1` via `std::destroy_at(live_handle_slot(i - 1))`, decrements `constructed_sample_arena_count_` once per destruction, clears `sample_arena_storage_ = nullptr`, `sample_arena_capacity_ = 0`, and all spans, then lets `metadata_arena_` release its aligned backing storage through `AlignedDeleter` **only after** all live sample-arena handles have been destroyed.
    - **Custom move constructor `SampleBank(SampleBank&& other) noexcept`:** Transfers `metadata_arena_` (aligned backing pointer does not relocate, preserving all interior pointers/spans and `BoundedSampleAsset::planar_samples`), transfers all spans, `sample_arena_storage_`, `sample_arena_capacity_`, `constructed_sample_arena_count_`, and `total_decoded_bytes_`; then clears `other` (`sample_arena_storage_ = nullptr`, `sample_arena_capacity_ = 0`, `constructed_sample_arena_count_ = 0`, empty spans, `total_decoded_bytes_ = 0`).
    - **Custom move assignment `SampleBank& operator=(SampleBank&& other) noexcept`:** Guards `if (this == &other) return *this;`. First destroys `*this`'s live handles in reverse order via `release_live_handles()`, clears `*this`'s spans/pointers/counts, and releases `*this`'s old `metadata_arena_` backing; then transfers `other`'s `metadata_arena_` and all views/counts, preserving interior pointer validity, and clears `other` so destroying a moved-from source releases nothing.
- **Ownership distinction:**
  - Caller-owned `InstrumentManifest` is **excluded** from `SampleBank` and renderer budgets.
  - `SampleBank`-owned `metadata_arena_` is bounded by `config.max_metadata_bytes <= 16 MiB` (`dedup_arena <= 384 KiB` is temporary during `load_sample_bank()`).
- **Single-read elimination of TOCTOU gap & `decode_wav_into`:**
  - For each unique asset:
    1. Open `candidate` once (`std::ifstream` binary), verify `file_size <= config.max_wav_file_bytes`, and read into a scoped `raw_arena` (`BoundedArena` of exact `file_size <= config.max_wav_file_bytes`).
    2. Call KSE-002 `parse_wav_metadata(raw_bytes)` on those exact in-memory bytes; validate `channel_count` (`1` or `2` only; `> 2` → `UnsupportedChannelCount`), `frame_count > 0`, and manifest metadata match.
    3. Compute `sample_count = channel_count * frame_count` and `exact_bytes = sample_count * sizeof(float)`, plus `projected_decoded_bytes = total_decoded_bytes + exact_bytes`, using overflow-safe `uint64_t` arithmetic. If overflow occurs or `projected_decoded_bytes > config.max_decoded_bytes`, abort immediately with `SampleBankErrorCode::MemoryBudgetExceeded` **before** calling `BoundedArena::create()` (`bank` destroys `[0, i)` in reverse order, then `metadata_arena_`).
    4. Call `auto created = BoundedArena::create(exact_bytes)`. If `!created.has_value()`, return `SampleBankErrorCode::MemoryBudgetExceeded`; slot `i` is not constructed and `constructed_sample_arena_count_` remains `i`.
    5. Obtain `void* raw = bank.raw_handle_slot(i)`, placement-move-construct `::new (raw) BoundedArena(std::move(*created))` (`created` is now empty with null backing), and immediately increment `constructed_sample_arena_count_` to `i + 1`. From this exact point forward, `bank` is the sole owner of asset `i`'s arena.
    6. Obtain `BoundedArena* handle = bank.live_handle_slot(i)` and allocate decoded sample storage via `std::span<float> out_planar = handle->allocate_array<float>(sample_count)` (uses standard non-allocating placement array-new `::new (raw) float[sample_count]{}`, establishing valid C++20 `float` array lifetime before `decode_wav_into()` writes to it). If `out_planar.empty()`, return an error; `~SampleBank()` destroys `[0, i + 1)` including handle `i`.
    7. Call additive KSE-002 `decode_wav_into(raw_bytes, out_planar)` (zero `AudioBuffer::samples_` `std::vector`, zero `assign()` capacity slack). If decoding fails or any decoded sample is non-finite (`!std::isfinite`), return an error; `~SampleBank()` destroys `[0, i + 1)` including handle `i`.
    8. Populate `assets_[i].planar_samples = out_planar.data()` (and scalar metadata) **only after** both allocation and decoding succeed, then immediately release `raw_arena` before reading the next file.
  - **Enforceable `SampleBank` construction peak (program-requested bytes, 64-bit LP64/LLP64):**
    - `max_decoded_bytes + max_wav_file_bytes + exact_max_metadata_bytes + dedup_arena`
      `= 536,870,912 + 268,435,456 + 14,811,392 + 393,216 = 820,510,976 bytes` (`782.500244 MiB`, rounded up `<= 782.51 MiB`).
    - Retained after `dedup_arena` and `raw_arena` are freed:
      `536,870,912 + 14,811,392 = 551,682,304 bytes` (`526.125244 MiB`, rounded up `<= 526.13 MiB`).

### 4.3 `SampleBank` / `InstrumentManifest` Identity Compatibility
- `SampleBank` stores `instrument_id_` (`manifest.instrument.id`), per-zone `zone_ids_` (`manifest.zones[i].id`), and `zone_bindings_` (referencing `assets_[asset_index].sample_path`).
- Before rendering, `render_midi_to_buffer` and `render_midi_to_wav_file` verify `samples.matches_manifest(manifest)`:
  1. `samples.instrument_id() == manifest.instrument.id`
  2. `samples.zone_count() == manifest.zones.size()`
  3. For every `i` in `0..manifest.zones.size() - 1`: `samples.zone_id(i) == manifest.zones[i].id` and `samples.asset_path(samples.zone_binding(i)->asset_index) == manifest.zones[i].sample_path` (plus `sample_start`, `effective_end`, and `loop` fields match).
- Any mismatch (reordered zones, swapped manifest, or modified zone path/ID) fails immediately with `RenderErrorCode::SampleBankMismatch`.
- Optional manifest `sample_rate`, `channel_count`, and `frame_count` must match decoded WAV metadata (`MetadataMismatch`).
- `sample_start < decoded_frames`, `effective_end = sample_end.value_or(decoded_frames) <= decoded_frames`, `sample_start < effective_end`; if `loop.enabled`, `loop_start_frame >= sample_start`, `loop_end_frame <= effective_end`, `loop_start_frame < loop_end_frame`.

---

## 5. `VoiceEngine` Integration & Proposed Narrow KSE-004 Extension

### 5.1 Complete Memory Report & `ZoneSelector` Construction Accounting

#### A. Audit of Accepted `ZoneSelector::create()` (`src/zone_selector.cpp`)
In accepted KSE-003 (`41ac9747e12179b9c7fc83be98747add423a1a92`), `ZoneSelector::create(manifest)` allocates all of the following simultaneously live structures:
1. `selector.groups_` (`std::vector<GroupDefinition>`, `reserve(N_g)`): `<= 256` entries + copied `id`/`name`/`output_bus` strings.
2. `selector.zones_` (`std::vector<ZoneEntry>`, `reserve(N_z)`): `<= 16,384` entries + copied `id`/`group_id`/`sample_path`/`sha256` strings.
3. `group_map` (`std::unordered_map<std::string, std::size_t>`, `reserve(N_g)`): `N_g` heap hash nodes (each copying `group.id`) + bucket pointer array.
4. `zone_ids` (`std::unordered_set<std::string>`, `reserve(N_z)`): up to `16,384` heap hash nodes (each copying `zone.id` up to `256 B`, `~4.75 MiB` payload+nodes) + bucket pointer array (`~256 KiB`).
5. `temp_buckets` (`std::array<std::array<std::vector<std::size_t>, 128>, 4>` = 512 vectors grown via `push_back()`): logical `size()` up to `16,384 * 128 = 2,097,152` `std::size_t` indices (`16.0 MiB`), **allocated `capacity()` up to `~2x` = `~32.0 MiB`** under standard geometric growth.
6. `selector.bucket_indices_` (`std::vector<std::size_t>`, `reserve(total_indices)`): coexists with `temp_buckets`, `group_map`, and `zone_ids` during construction (`>= 16.0 MiB`).

**Explicit Limitation:** Because `std::unordered_map`, `std::unordered_set`, `std::string`, and `push_back()`-grown `std::vector` capacities are implementation-defined in the C++ standard library, the existing `ZoneSelector::create(manifest)` does **not** guarantee a portable hard compile-time byte cap (toolchain planning estimate on 64-bit MSVC/libstdc++: **`~76 MiB`** construction peak at `16,384` full-range zones).

#### B. Proposed Additive Backwards-Compatible `BoundedZoneSelector` (`ZoneSelector::create_bounded`)
To provide a **genuinely enforceable, portable hard ceiling** without modifying KSE-003's existing `ZoneSelector::create(manifest)` or `select(...)` semantics, KSE-005 adds `ZoneSelector::create_bounded(const InstrumentManifest& manifest, const ZoneSelectorLimits& limits)` returning `BoundedZoneSelectorBuildResult` (with `BoundedZoneSelector`, Section 8.6):
- **Single `BoundedArena` backing (zero `std::vector`, zero `std::string`, no upstream allocator):**
  - Pre-computes exact aligned byte sizes (including `alignof(T)` padding) for:
    1. `BoundedGroup` array (`N_g * sizeof(BoundedGroup)`): stores `ArticulationType`, `gain_db`, `pan`, `StringRef id` (pointing into arena string bytes; `sizeof(BoundedGroup) == 32`, `alignof(BoundedGroup) == 8` on 64-bit LP64/LLP64).
    2. `BoundedZone` array (`N_z * sizeof(BoundedZone)`): stores all scalar/optional fields of `ZoneDefinition` + `StringRef id` (in arena; `sizeof(BoundedZone) == 120`, `alignof(BoundedZone) == 8` on 64-bit LP64/LLP64) — zero `std::string`s, zero `std::string_view`s.
    3. `bucket_indices` (`total_indices * sizeof(std::uint32_t)`): since `N_z <= 16,384`, `uint32_t` holds every zone index (`<= 2,097,152 * 4 B = 8.0 MiB`!).
    4. Arena string bytes: `sum(group.id.size()) + sum(zone.id.size()) <= (256 × 256) + (16,384 × 256) = 65,536 + 4,194,304 = 4,259,840 bytes` (`4.0625 MiB` = `4 MiB + 64 KiB`).
    5. Temporary `sort_scratch`: `max(N_g, N_z) × sizeof(std::uint32_t) <= 16,384 × 4 = 65,536 bytes` (`64 KiB`, allocated inside a scoped `scratch_arena`).
    - **Exact aligned maximum (64-bit LP64/LLP64):** retained `8,192 + 1,966,080 + 8,388,608 + 4,259,840 = 14,622,720 bytes` (`13.9453125 MiB`, rounded up `<= 13.95 MiB`); peak with `sort_scratch` = `14,688,256 bytes` (`14.0078125 MiB`, rounded up `<= 14.01 MiB`; `10,477,568 B` headroom below `24 MiB = 25,165,824 B` cap).
  - **Hard ceiling check before allocation:** If `required_bytes > limits.max_selector_bytes` (`kDefaultMaxSelectorBytes = 24 MiB`), returns `ZoneSelectorErrorCode::MemoryLimitExceeded` with `selector == std::nullopt` (zero partial allocation).
  - **Two-pass flat build:** Sorted index uniqueness + binary-search `group_id` lookup + two-pass prefix-sum bucket population directly into `bucket_indices` (zero `temp_buckets`, zero hash maps/sets).

#### C. Complete v14 Memory Report (Program-Requested Allocation Bytes)
*(Distinguishes **Enforced `BoundedArena` Ceilings** from **Ordinary STL Planning Estimates**. All figures are program-requested bytes, excluding OS process RSS, page tables, and CRT heap headers. `sizeof` values are qualified to **64-bit LP64/LLP64 ABIs**: `StringRef == 16`, `StringSlice == 8`, `BoundedSampleAsset == 32`, `ZoneAssetBinding == 48`, `BoundedGroup == 32`, `BoundedZone == 120`, `ZonePathRef == 24`, `BoundedArena == 40` with empty-deleter EBO; verified via `static_assert`/test. Other ABIs must recompute from `sizeof`/`alignof`. `sizeof(VoiceSnapshot) ≈ 176 B` is a 64-bit planning estimate. All rounded-for-presentation upper bounds round **upward**. Note: `MiB = 1,048,576 B`, `MB = 1,000,000 B`.)*

| # | Category | Backing Type & Enforcement | Typical / Default (`1,584` zones, `128` block, `64` voices, `16 MiB` samples) | Absolute Maximum (`16,384` full-range zones, `16,384` unique assets, `4096` block, `512` voices) |
|---|---|---|---|---|
| **1** | **`SampleBank` metadata** (`metadata_arena_`, incl. raw `BoundedArena` handle slots) | `BoundedArena` (**Enforced hard cap**) | `~72 KiB` (`high_water == capacity`) | `14,811,392 B` (`<= 14.13 MiB`; under `16 MiB` `kMaxSampleBankMetadataBytes` cap) |
| **2** | **`SampleBank` decoded samples** (individual `BoundedArena` handles) | `BoundedArena` (**Enforced hard cap**) | `16.0 MiB` | `<= 512.0 MiB` (`536,870,912 B`, `kMaxAllowedDecodedBytes` cap) |
| **3** | **Deduplication scratch** (`dedup_arena`, `ZonePathRef[]`, temporary) | `BoundedArena` (**Enforced hard cap**) | `~38 KiB` (`1,584 × sizeof(ZonePathRef)`) | `393,216 B` (`384 KiB`, `16,384 × 24 B`) |
| **4** | **Raw WAV input** (`raw_arena`, temporary, 1 file at a time) | `BoundedArena` (**Enforced hard cap**) | `<= 1 MiB` | `<= 256.0 MiB` (`268,435,456 B`, `kMaxAllowedWavFileBytes` cap) |
| **5** | **`BoundedZoneSelector` arena** (retained + `64 KiB` sort scratch) | `BoundedArena` (**Enforced hard cap**) | `~145 KiB` peak (`~139 KiB` retained) | `14,688,256 B` (`<= 14.01 MiB`) peak / `14,622,720 B` (`<= 13.95 MiB`) retained (under `24 MiB` cap) |
| **6** | **`VoiceEngine` pools** (`voices_`, `pending_releases_` — accepted KSE-004 `std::vector`) | Ordinary STL (**Planning estimate only**) | `~25.6 KiB` (`64 * (sizeof(VoiceSlot) + sizeof(PendingRelease))`) | `~200 KiB` (`512 * (sizeof(VoiceSlot) + sizeof(PendingRelease))`) |
| **7** | **Steady-state render-loop scratch** (`env_scratch`, `block_stereo_buffer`, `staging_bytes_`, `cursors`, `eot_snapshots`) | Ordinary STL (**Planning estimate only**) | File: `~16.5 KiB`; Buffer: `~15.5 KiB` | File: `~192 KiB`; Buffer: `~160 KiB` |
| **8** | **Final in-memory output buffer** (`render_midi_to_buffer` only) | `AudioBuffer` (`std::vector<float>`, **Capped by frame limit**) | `<= 115.2 MB` (`max_buffer_render_frames * 8 B`, 5 min cap) | `<= 115.2 MB` (`14,400,000 * 8 B`) |

- **Totals (combining hard-capped arenas + STL planning estimates, rounded upward):**
  - `SampleBank` construction peak (1+2+3+4): `~17.1 MiB` typical; `820,510,976 B` (`<= 782.51 MiB`) max (`551,682,304 B`, `<= 526.13 MiB` retained after 3 & 4 free).
  - Renderer setup peak (5+6): `~171 KiB` typical; `<= 14.21 MiB` max (excl. caller `SampleBank`/`Manifest`).
  - Total retained working set during block loop (1+2+5+6+7): `~16.3 MiB` typical; `<= 540.47 MiB` max.
- **Explicit exclusions:** Caller-owned `InstrumentManifest` and `MidiSequence`, and OS/CRT process RSS overhead.

### 5.2 Proposed Narrow `VoiceEngine` Extension (Sample-Exact Contract)
During KSE-005 implementation (not modified before design acceptance), add two `noexcept`, allocation-free methods to `kestrel::VoiceEngine`:

```cpp
/// Returns active VoiceId at slot_index, or 0 if inactive/out-of-range. O(1).
[[nodiscard]] VoiceId slot_voice_id(std::size_t slot_index) const noexcept;

/// Advances slot_index by out_levels.size() samples and writes per-sample
/// envelope levels into out_levels.
/// Exact contract: out_levels[f] is the slot's envelope_level AFTER advancing
/// sample f (identical to calling advance(1) + voice_snapshot_at_slot(slot_index)->envelope_level
/// for each sample f). Once the slot reaches Idle, remaining out_levels[k..N-1] are 0.0F.
/// Returns false if slot_index >= max_voices() or inactive at block start (zero-filling out_levels).
bool advance_slot_envelope(
    std::size_t slot_index,
    std::span<float> out_levels) noexcept;
```

- **Renderer rule:** The renderer calls `advance_slot_envelope(i, sub_span)` **once per active slot** per sub-block and **never** calls `VoiceEngine::advance()` separately.
- **Compatibility:** Existing `VoiceEngine::advance(frames)` and all KSE-004 APIs remain unchanged.
- **Required equivalence tests:** Compare `advance_slot_envelope` sample-by-sample against `advance(1)` + `voice_snapshot_at_slot()` across ADSR (`Attack -> Decay -> Sustain -> Release -> Idle`) and one-shot (`Attack -> Release -> Idle`) stage boundaries and arbitrary block partitions.

---

## 6. Per-Voice `SampleCursor`, Pitch Tracking, Loops & Steal Policy

### 6.1 `SampleCursor` Layout & Initialization
```cpp
struct SampleCursor final {
    VoiceId voice_id{0U};        // 8 B
    std::size_t zone_index{0U};  // 8 B (64-bit)
    std::size_t asset_index{0U}; // 8 B (64-bit)
    double position_frames{0.0}; // 8 B
    double phase_increment{0.0}; // 8 B
    float linear_gain{1.0F};     // 4 B
    float pan{0.0F};             // 4 B
}; // exact sizeof(SampleCursor) == 48 bytes on 64-bit
```
When `engine.slot_voice_id(i) != cursor[i].voice_id`:
- `cursor[i]` is immediately initialized from `engine.voice_snapshot_at_slot(i)`:
  - `voice_id = snap.voice_id`, `zone_index = snap.zone.zone_index`, `asset_index = binding.asset_index`
  - `position_frames = static_cast<double>(snap.zone.sample_start)`
  - `phase_increment = (static_cast<double>(asset.sample_rate) / 48000.0) * std::exp2((static_cast<double>(snap.zone.semitone_offset) + static_cast<double>(snap.zone.tuning_cents) / 100.0) / 12.0)`
  - `linear_gain = std::pow(10.0F, (snap.zone.zone_gain_db + snap.zone.group_gain_db) / 20.0F)`
  - `pan = std::clamp(snap.zone.zone_pan + snap.zone.group_pan, -1.0F, 1.0F)`

### 6.2 Bounded `O(1)` Loop Wrapping & Interpolation
- **Constant-time loop wrap (when `loop_enabled`):**
  ```cpp
  const double loop_start = static_cast<double>(binding.loop_start_frame);
  const double loop_end = static_cast<double>(binding.loop_end_frame);
  const double loop_len = loop_end - loop_start; // guaranteed >= 1.0
  if (pos >= loop_end) {
      pos = loop_start + std::fmod(pos - loop_start, loop_len);
  }
  ```
  Strictly `O(1)` regardless of transposition or loop length. Continues looping during `Release` until envelope reaches `Idle`.
- **Linear interpolation:** For frame `idx0 = static_cast<std::size_t>(pos)`, `frac = pos - idx0`:
  - If `loop_enabled`: `idx1 = (idx0 + 1 < loop_end_frame) ? idx0 + 1 : loop_start_frame`.
  - If `!loop_enabled`: if `pos >= effective_end`, output `0.0F`; else `idx1 = (idx0 + 1 < effective_end) ? idx0 + 1 : idx0`.

### 6.3 Pan & Accumulation Policy
- **Mono:** Constant-power pan: `angle = (pan + 1.0) * (pi / 4.0)`, `L = s * cos(angle)`, `R = s * sin(angle)`.
- **Stereo:** Linear balance (unity at `pan == 0.0`): `L = sL * std::min(1.0F, 1.0F - pan)`, `R = sR * std::min(1.0F, 1.0F + pan)`.
- Summed in ascending `slot_index` order (`0..max_voices-1`). No implicit limiter; samples with `|x| > 1.0F` are preserved in float32 and counted in `RenderReport::clipped_sample_count`.
- **Non-finite guard:** Every accumulated stereo output sample is checked with `std::isfinite(val)` before buffering or writing to disk; any non-finite intermediate/output fails deterministically with `RenderErrorCode::NonFiniteOutput` (and `render_midi_to_wav_file` removes any partial output file).

### 6.4 Voice-Steal Audio Behavior
- **Explicit policy (hard cut):** When a slot is stolen (`slot_voice_id(i)` changes to the new `VoiceId`), the previous voice's `SampleCursor` is **immediately replaced** with zero residual tail from the stolen sample. De-clicking crossfades on stolen voices are explicitly deferred to KSE-006.

---

## 7. Output WAV Format & Bounded-Block Streaming Writer (`include/kestrel/wav_writer.hpp`)

- **Format (ITU-R BS.2088-1 compliant):** Little-endian `RIFF`/`WAVE`, `WAVE_FORMAT_IEEE_FLOAT` (`0x0003`), `2` channels, `48,000 Hz`, `32-bit` float (`block_align = 8`, `byte_rate = 384,000`), including the required `fact` chunk (`dwSampleLength` = frames per channel). Round-trip verified compatible with KSE-002 `decode_wav_file()`.
- **Exact 56-byte pre-data header layout & finalization offsets:**
  - `0..3`: `"RIFF"` (4 bytes)
  - `4..7`: `riff_size` (`uint32_t` LE) — placeholder `0`, finalized at offset `4` to `48U + data_bytes` (`4` `"WAVE"` + `24` `"fmt "` + `12` `"fact"` + `8` `"data"` header + `data_bytes`)
  - `8..11`: `"WAVE"` (4 bytes)
  - `12..35`: `"fmt "` chunk (`24` bytes: ID `"fmt "`, `chunk_size = 16`, `wFormatTag = 0x0003`, `nChannels`, `nSamplesPerSec`, `nAvgBytesPerSec`, `nBlockAlign`, `wBitsPerSample = 32`)
  - `36..47`: `"fact"` chunk (`12` bytes: ID `"fact"`, `chunk_size = 4`, `dwSampleLength` placeholder `0` finalized at tracked offset `fact_sample_length_offset_ = 44` to `frames_written`)
  - `48..55`: `"data"` chunk header (`8` bytes: ID `"data"`, `data_size` placeholder `0` finalized at tracked offset `data_size_offset_ = 52` to `data_bytes`)
  - `56..`: interleaved little-endian binary32 float sample payload (`data_bytes = frames_written * channel_count * 4`).
- **RIFF & sample-length bounds:** Enforces `48ULL + data_bytes <= UINT32_MAX` and `frames_written <= UINT32_MAX` (`OutputTooLarge` if exceeded).
- **Host-independent IEEE-754 binary32 little-endian serialization:** Requires `static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4)`. Every `float` sample is serialized via `std::bit_cast<std::uint32_t>(sample)` and emitted as 4 little-endian bytes (`b0 = u & 0xFF`, `b1 = (u >> 8) & 0xFF`, `b2 = (u >> 16) & 0xFF`, `b3 = (u >> 24) & 0xFF`) into a preallocated `block_size * channel_count * 4` staging byte buffer — never via raw native-memory pointer writes. All 56-byte header integers are likewise serialized explicitly in little-endian byte order.
- **File rendering (`render_midi_to_wav_file`):** Opens `WavFloat32StreamWriter::open(output_wav_path, kOfflineOutputSampleRate, 2U, config.block_size)` (staging buffer `config.block_size * 2 * 4` bytes = `1 KiB` at `128`, `32 KiB` at `4096`; never allocates a full-song `AudioBuffer`), streams each block directly to disk, then seeks to `4`, `fact_sample_length_offset_` (`44`), and `data_size_offset_` (`52`) to finalize `riff_size`, `dwSampleLength`, and `data_size`. On any I/O error or `UINT32_MAX` overflow, closes and deletes the partial file (`std::filesystem::remove`) and returns `RenderErrorCode::OutputWriteFailed` / `OutputTooLarge`.
- **Buffer rendering (`render_midi_to_buffer`):** Enforces `max_buffer_render_frames` (default `14,400,000` frames = 5 minutes ≈ `115.2 MB`). Exceeding it returns `RenderErrorCode::MemoryBudgetExceeded`.

---

## 8. Complete Public API Signatures

### 8.1 `include/kestrel/midi_file.hpp`
```cpp
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kestrel {

inline constexpr std::size_t kMaxMidiFileBytes = 16ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxMidiTracks = 256U;
inline constexpr std::size_t kMaxMidiEvents = 2000000U;
inline constexpr std::size_t kMaxMidiMetaOrSysExBytes = 65536U;
inline constexpr std::uint64_t kMaxMidiTick = 1000000000ULL;

enum class MidiEventType : std::uint8_t { NoteOn = 0, NoteOff, SustainPedal };

enum class MidiErrorCode : std::uint8_t {
    None = 0, IoError, FileTooLarge, InvalidHeader, UnsupportedFormat,
    InvalidTimeDivision, UnsupportedTimeDivision, TruncatedChunk, InvalidVlq,
    InvalidRunningStatus, InvalidMidiData, InvalidTempo, MissingEndOfTrack,
    TooManyTracks, TooManyEvents, PayloadTooLarge, TickOverflow,
};

struct MidiError final {
    MidiErrorCode code{MidiErrorCode::None};
    std::string message;
};

struct MidiTempoEvent final {
    std::uint64_t tick{0U};
    std::uint32_t microseconds_per_quarter{500000U};
};

struct MidiEvent final {
    std::uint64_t tick{0U};
    std::uint16_t track_index{0U};
    std::uint64_t sequence_in_track{0U};
    MidiEventType type{MidiEventType::NoteOn};
    std::uint8_t channel{0U};
    std::uint8_t data1{0U}; // midi_key or cc_number (64)
    std::uint8_t data2{0U}; // velocity or cc_value
};

struct MidiFileStats final {
    std::uint16_t format{0U};
    std::uint16_t track_count{0U};
    std::size_t event_count{0U};
    std::size_t tempo_event_count{0U};
    std::size_t ignored_channel_events{0U};
    std::uint64_t end_tick{0U};
};

struct MidiSequence final {
    std::uint16_t ppqn{480U};
    std::uint64_t end_tick{0U};
    std::vector<MidiTempoEvent> tempo_events;
    std::vector<MidiEvent> events;
};

struct MidiLoadResult final {
    std::optional<MidiSequence> sequence;
    MidiFileStats stats{};
    MidiError error;
    [[nodiscard]] bool ok() const noexcept { return sequence.has_value(); }
};

[[nodiscard]] MidiLoadResult parse_midi_bytes(std::span<const std::uint8_t> bytes);
[[nodiscard]] MidiLoadResult load_midi_file(
    const std::filesystem::path& path,
    std::size_t max_file_bytes = kMaxMidiFileBytes);

} // namespace kestrel
```

### 8.2 `include/kestrel/sample_bank.hpp`
```cpp
#pragma once
#include "kestrel/bounded_arena.hpp"
#include "kestrel/instrument_manifest.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace kestrel {

inline constexpr std::size_t kMaxSampleBankGroups = 256U;
inline constexpr std::size_t kMaxSampleBankZones = 16384U;
inline constexpr std::size_t kMaxSampleBankAssets = 16384U;
inline constexpr std::size_t kMaxInstrumentIdBytes = 256U;
inline constexpr std::size_t kMaxGroupIdBytes = 256U;
inline constexpr std::size_t kMaxGroupNameBytes = 256U;
inline constexpr std::size_t kMaxOutputBusBytes = 128U;
inline constexpr std::size_t kMaxZoneIdBytes = 256U;
inline constexpr std::size_t kMaxSamplePathBytes = 512U;
inline constexpr std::size_t kMaxZoneSha256Bytes = 64U;
inline constexpr std::size_t kMaxAllowedWavFileBytes = 256ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxAllowedDecodedBytes = 512ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxSampleBankMetadataBytes = 16ULL * 1024ULL * 1024ULL;

enum class SampleBankErrorCode : std::uint8_t {
    None = 0, InvalidConfig, InvalidAssetRoot, UnsafeAssetPath, WavLoadFailed,
    UnsupportedChannelCount, MemoryBudgetExceeded, MetadataLimitExceeded,
    MetadataMismatch, InvalidSampleBounds,
};

struct SampleBankError final {
    SampleBankErrorCode code{SampleBankErrorCode::None};
    std::string message;
};

struct SampleBankConfig final {
    std::size_t max_groups{kMaxSampleBankGroups};
    std::size_t max_zones{kMaxSampleBankZones};
    std::size_t max_assets{kMaxSampleBankAssets};
    std::size_t max_wav_file_bytes{kMaxAllowedWavFileBytes};
    std::size_t max_decoded_bytes{kMaxAllowedDecodedBytes};
    std::size_t max_metadata_bytes{kMaxSampleBankMetadataBytes};
};

struct BoundedSampleAsset final {
    std::uint32_t sample_rate;
    std::uint16_t channel_count;
    std::uint64_t frame_count;
    std::size_t sample_count;
    float* planar_samples; // points into live sample arena handle at asset_index
};

struct ZoneAssetBinding final {
    std::size_t asset_index;
    std::uint64_t sample_start;
    std::uint64_t effective_end;
    bool loop_enabled;
    std::uint64_t loop_start_frame;
    std::uint64_t loop_end_frame;
};

static_assert(std::is_trivially_default_constructible_v<BoundedSampleAsset>);
static_assert(std::is_trivially_copyable_v<BoundedSampleAsset>);
static_assert(std::is_trivially_destructible_v<BoundedSampleAsset>);
static_assert(std::is_aggregate_v<BoundedSampleAsset>);
static_assert(alignof(BoundedSampleAsset) <= BoundedArena::kMaxAlignment);

static_assert(std::is_trivially_default_constructible_v<ZoneAssetBinding>);
static_assert(std::is_trivially_copyable_v<ZoneAssetBinding>);
static_assert(std::is_trivially_destructible_v<ZoneAssetBinding>);
static_assert(std::is_aggregate_v<ZoneAssetBinding>);
static_assert(alignof(ZoneAssetBinding) <= BoundedArena::kMaxAlignment);

struct SampleBankLoadResult;

/// Immutable offline decoded sample store owned by caller for the render duration.
/// Retains all metadata, BoundedArena handle slots, and decoded samples in BoundedArena
/// storage (zero std::vector members). Move-only; custom move/dtor guarantee exact lifetime.
class SampleBank final {
public:
    SampleBank(SampleBank&& other) noexcept;
    SampleBank& operator=(SampleBank&& other) noexcept;
    SampleBank(const SampleBank&) = delete;
    SampleBank& operator=(const SampleBank&) = delete;
    ~SampleBank();

    [[nodiscard]] std::string_view instrument_id() const noexcept;
    [[nodiscard]] std::size_t asset_count() const noexcept;
    [[nodiscard]] std::size_t zone_count() const noexcept;
    [[nodiscard]] std::size_t total_decoded_bytes() const noexcept;
    [[nodiscard]] std::size_t total_metadata_bytes() const noexcept;
    [[nodiscard]] std::size_t metadata_high_water_bytes() const noexcept;
    [[nodiscard]] const BoundedSampleAsset* asset(std::size_t asset_index) const noexcept;
    [[nodiscard]] const float* asset_channel_data(std::size_t asset_index, std::size_t channel) const noexcept;
    [[nodiscard]] std::string_view asset_path(std::size_t asset_index) const noexcept;
    [[nodiscard]] const ZoneAssetBinding* zone_binding(std::size_t zone_index) const noexcept;
    [[nodiscard]] std::string_view zone_id(std::size_t zone_index) const noexcept;
    [[nodiscard]] bool matches_manifest(const InstrumentManifest& manifest) const noexcept;

private:
    friend SampleBankLoadResult load_sample_bank(
        const InstrumentManifest& manifest,
        const std::filesystem::path& asset_root,
        const SampleBankConfig& config);

    struct StringSlice final {
        std::uint32_t offset;
        std::uint32_t length;
    };
    static_assert(std::is_trivially_default_constructible_v<StringSlice>);
    static_assert(std::is_trivially_copyable_v<StringSlice>);
    static_assert(std::is_trivially_destructible_v<StringSlice>);
    static_assert(std::is_aggregate_v<StringSlice>);
    static_assert(alignof(StringSlice) <= BoundedArena::kMaxAlignment);

    SampleBank() = default;
    [[nodiscard]] void* raw_handle_slot(std::size_t index) noexcept;
    [[nodiscard]] BoundedArena* live_handle_slot(std::size_t index) noexcept;
    void release_live_handles() noexcept;
    void clear_owning_view() noexcept;

    BoundedArena metadata_arena_;
    StringSlice instrument_id_{0U, 0U};
    std::span<StringSlice> zone_id_slices_;
    std::span<StringSlice> asset_path_slices_;
    std::span<BoundedSampleAsset> assets_;
    std::span<ZoneAssetBinding> zone_bindings_;
    std::byte* sample_arena_storage_{nullptr};
    std::size_t sample_arena_capacity_{0U};
    std::size_t constructed_sample_arena_count_{0U}; // invariant: 0 <= count <= capacity
    std::size_t total_decoded_bytes_{0U};
};

struct SampleBankLoadResult final {
    std::optional<SampleBank> bank;
    SampleBankError error;
    [[nodiscard]] bool ok() const noexcept { return bank.has_value(); }
};

[[nodiscard]] SampleBankLoadResult load_sample_bank(
    const InstrumentManifest& manifest,
    const std::filesystem::path& asset_root,
    const SampleBankConfig& config = {});

} // namespace kestrel
```

```cpp
// Internal implementation scope only (src/sample_bank.cpp — NOT exposed in public headers):
struct ZonePathRef final {
    kestrel::StringRef path;
    std::size_t zone_index;
};

static_assert(std::is_trivially_default_constructible_v<ZonePathRef>);
static_assert(std::is_trivially_copyable_v<ZonePathRef>);
static_assert(std::is_trivially_destructible_v<ZonePathRef>);
static_assert(std::is_aggregate_v<ZonePathRef>);
static_assert(alignof(ZonePathRef) <= kestrel::BoundedArena::kMaxAlignment);
```

### 8.3 `include/kestrel/wav_writer.hpp`
```cpp
#pragma once
#include "kestrel/audio_buffer.hpp"
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>

namespace kestrel {

enum class WavWriteErrorCode : std::uint8_t {
    None = 0, IoError, InvalidBuffer, OutputTooLarge, AlreadyFinalized,
};

struct WavWriteError final {
    WavWriteErrorCode code{WavWriteErrorCode::None};
    std::string message;
};

struct WavWriteResult final {
    bool success{false};
    std::uint64_t frames_written{0U};
    WavWriteError error;
    [[nodiscard]] bool ok() const noexcept { return success; }
};

struct WavStreamOpenResult;

inline constexpr std::size_t kMaxWavStreamBlockFrames = 4096U;

/// Bounded-block streaming 32-bit IEEE float WAV writer.
/// Preallocates staging_bytes_ once in open() sized to max_block_frames * channel_count * 4.
/// Destructor calls abort_and_remove() if opened and not finalized.
class WavFloat32StreamWriter final {
public:
    WavFloat32StreamWriter(WavFloat32StreamWriter&&) noexcept;
    WavFloat32StreamWriter& operator=(WavFloat32StreamWriter&&) noexcept;
    WavFloat32StreamWriter(const WavFloat32StreamWriter&) = delete;
    WavFloat32StreamWriter& operator=(const WavFloat32StreamWriter&) = delete;
    ~WavFloat32StreamWriter();

    /// Requires channel_count in {1, 2}, sample_rate > 0, and
    /// max_block_frames in [1, kMaxWavStreamBlockFrames].
    [[nodiscard]] static WavStreamOpenResult open(
        const std::filesystem::path& path,
        std::uint32_t sample_rate = 48000U,
        std::uint16_t channel_count = 2U,
        std::size_t max_block_frames = kMaxWavStreamBlockFrames);

    /// Appends interleaved float32 samples.
    /// Rejects (InvalidBuffer) if interleaved_samples.size() % channel_count != 0
    /// or frame_count > max_block_frames_. Enforces 4 GiB RIFF limit; aborts on error.
    [[nodiscard]] WavWriteResult append_interleaved_block(
        std::span<const float> interleaved_samples);

    /// Seeks to tracked header offsets (4, fact_sample_length_offset_, data_size_offset_)
    /// to finalize RIFF size, fact dwSampleLength, and data size, then flushes and closes.
    [[nodiscard]] WavWriteResult finalize();

    void abort_and_remove() noexcept;

    [[nodiscard]] std::uint64_t frames_written() const noexcept { return frames_written_; }
    [[nodiscard]] std::size_t max_block_frames() const noexcept { return max_block_frames_; }
    [[nodiscard]] std::size_t staging_capacity_bytes() const noexcept { return staging_bytes_.size(); }

private:
    WavFloat32StreamWriter() = default;
    std::filesystem::path path_;
    std::ofstream stream_;
    std::uint32_t sample_rate_{48000U};
    std::uint16_t channel_count_{2U};
    std::size_t max_block_frames_{0U};
    std::vector<std::uint8_t> staging_bytes_;
    std::uint64_t frames_written_{0U};
    std::uint64_t fact_sample_length_offset_{44U};
    std::uint64_t data_size_offset_{52U};
    bool open_{false};
    bool finalized_{false};
};

struct WavStreamOpenResult final {
    std::optional<WavFloat32StreamWriter> writer;
    WavWriteError error;
    [[nodiscard]] bool ok() const noexcept { return writer.has_value(); }
};

[[nodiscard]] WavWriteResult write_wav_float32_file(
    const std::filesystem::path& path,
    const AudioBuffer& buffer,
    std::uint32_t sample_rate = 48000U);

} // namespace kestrel
```
- `render_midi_to_wav_file()` always opens `WavFloat32StreamWriter::open(output_wav_path, kOfflineOutputSampleRate, 2U, config.block_size)` (fixed `48,000 Hz`, `2` channels).

### 8.4 `include/kestrel/offline_renderer.hpp`
```cpp
#pragma once
#include "kestrel/audio_buffer.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/voice_engine.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace kestrel {

inline constexpr std::uint32_t kOfflineOutputSampleRate = 48000U;
inline constexpr std::size_t kDefaultRenderBlockSize = 128U;
inline constexpr std::size_t kMaxRenderBlockSize = 4096U;
inline constexpr std::uint64_t kMaxRenderFrames = 48000ULL * 3600ULL;
inline constexpr std::uint64_t kMaxBufferRenderFrames = 48000ULL * 300ULL;
inline constexpr std::uint64_t kMaxTailFrames = 48000ULL * 60ULL;

enum class RenderErrorCode : std::uint8_t {
    None = 0, InvalidConfig, EngineCreateFailed, SelectorBuildFailed,
    SampleBankMismatch, VoiceEventFailed, DurationLimitExceeded,
    MemoryBudgetExceeded, NonFiniteOutput, OutputTooLarge, OutputWriteFailed,
};

struct RenderError final {
    RenderErrorCode code{RenderErrorCode::None};
    std::string message;
};

struct OfflineRenderConfig final {
    std::size_t block_size{kDefaultRenderBlockSize};
    std::uint64_t max_render_frames{kMaxRenderFrames};
    std::uint64_t max_buffer_render_frames{kMaxBufferRenderFrames};
    std::uint64_t max_tail_frames{kMaxTailFrames};
    bool auto_all_notes_off_at_eot{true};
    bool fail_on_missing_or_ambiguous_zone{true};
    ZoneSelectorLimits selector_limits{};
    VoiceEngineConfig voice_config{};
};

struct RenderReport final {
    std::uint64_t rendered_frames{0U};
    std::uint64_t eot_frame{0U};
    std::uint64_t tail_frames{0U};
    std::size_t peak_active_voices{0U};
    std::uint64_t stolen_voice_count{0U};
    std::uint64_t clipped_sample_count{0U};
    std::uint64_t no_zone_match_count{0U};
    std::uint64_t ambiguous_zone_count{0U};
    std::uint64_t voice_id_exhausted_count{0U};
};

struct OfflineRenderResult final {
    std::optional<AudioBuffer> buffer;
    std::optional<RenderReport> report;
    RenderError error;
    [[nodiscard]] bool ok() const noexcept { return buffer.has_value() && report.has_value(); }
};

struct OfflineRenderFileResult final {
    std::optional<RenderReport> report;
    RenderError error;
    [[nodiscard]] bool ok() const noexcept { return report.has_value(); }
};

/// Offline-only render to an in-memory stereo 48 kHz AudioBuffer (capped at max_buffer_render_frames).
[[nodiscard]] OfflineRenderResult render_midi_to_buffer(
    const InstrumentManifest& manifest,
    const SampleBank& samples,
    const MidiSequence& midi,
    const OfflineRenderConfig& config = {});

/// Offline-only render streamed in bounded blocks directly to a 32-bit float stereo 48 kHz WAV file.
[[nodiscard]] OfflineRenderFileResult render_midi_to_wav_file(
    const InstrumentManifest& manifest,
    const SampleBank& samples,
    const MidiSequence& midi,
    const std::filesystem::path& output_wav_path,
    const OfflineRenderConfig& config = {});

} // namespace kestrel
```
- **Clock, Ceiling & Release-Articulation Policy (`OfflineRenderConfig`):**
  - `config.voice_config.sample_rate` **must** equal `static_cast<double>(kOfflineOutputSampleRate)` (`48000.0`). Any other value fails immediately with `RenderErrorCode::InvalidConfig`.
  - `config.block_size` must be in `[1, kMaxRenderBlockSize]`, `config.max_render_frames` in `[1, kMaxRenderFrames]`, `config.max_buffer_render_frames` in `[1, kMaxBufferRenderFrames]`, and `config.max_tail_frames` in `[0, kMaxTailFrames]`; any out-of-range ceiling fails immediately with `RenderErrorCode::InvalidConfig`.
  - `config.voice_config.trigger_release_articulation` respects the caller's explicit setting (`false` by default in `VoiceEngineConfig`, no silent override); golden tests for EOT/note-off Release-zone rendering explicitly set it to `true`.

### 8.5 `include/kestrel/audio_analysis.hpp` (Offline Analysis Only)
```cpp
#pragma once
#include "kestrel/audio_buffer.hpp"
#include <array>
#include <cstddef>
#include <cstdint>

namespace kestrel {

struct ChannelLoudnessMetrics final {
    float peak_linear{0.0F};
    float peak_dbfs{-144.0F};
    float rms_linear{0.0F};
    float rms_dbfs{-144.0F};
    float crest_factor_db{0.0F};
    std::uint64_t clipped_sample_count{0U};
};

struct SpectralBandReport final {
    float low_hz{0.0F};
    float high_hz{0.0F};
    float energy_linear{0.0F};
    float energy_dbfs{-144.0F};
};

struct RenderAnalysisReport final {
    bool valid{false};
    std::uint32_t sample_rate{48000U};
    std::uint16_t channel_count{0U};
    std::uint64_t frame_count{0U};
    double duration_seconds{0.0};
    ChannelLoudnessMetrics left{};
    ChannelLoudnessMetrics right{};
    ChannelLoudnessMetrics combined{};
    std::size_t fft_size{4096U};
    std::size_t hop_size{2048U};
    std::size_t fft_frames_analyzed{0U};
    double spectral_centroid_hz{0.0};
    std::array<SpectralBandReport, 6> bands{}; // 20-80, 80-250, 250-1k, 1k-4k, 4k-12k, 12k-24k Hz
};

[[nodiscard]] RenderAnalysisReport analyze_audio_buffer(
    const AudioBuffer& buffer,
    std::uint32_t sample_rate = 48000U);

} // namespace kestrel
```

### 8.6 `include/kestrel/bounded_arena.hpp` & Complete Merged `include/kestrel/zone_selector.hpp`
```cpp
// include/kestrel/bounded_arena.hpp
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

namespace kestrel {

/// Trivial aggregate pointer-plus-length view for bounded arena-backed records (R12-1).
/// Must point into an owning arena or another explicitly valid owner for the duration of use.
struct StringRef final {
    const char* data;
    std::size_t size;
};

[[nodiscard]] constexpr std::string_view as_string_view(
    const StringRef value) noexcept {
    return value.data == nullptr
        ? std::string_view{}
        : std::string_view{value.data, value.size};
}

static_assert(std::is_trivially_default_constructible_v<StringRef>);
static_assert(std::is_trivially_copyable_v<StringRef>);
static_assert(std::is_trivially_destructible_v<StringRef>);
static_assert(std::is_aggregate_v<StringRef>);

/// Fixed-capacity, non-copyable, movable arena with no upstream fallback allocator,
/// standards-backed aligned backing storage, overflow-safe bounds, and high-water tracking.
///
/// Alignment guarantee (R13-3, C++20 N4861 [basic.stc.dynamic.allocation] 3.1,
/// [new.delete.single] 14 & 24):
/// - Backing storage is allocated with:
///     ::operator new(capacity_bytes, std::align_val_t{kMaxAlignment}, std::nothrow)
///   and released by AlignedDeleter with the matching:
///     ::operator delete(ptr, std::align_val_t{kMaxAlignment})
/// - Guarantees kMaxAlignment alignment for every non-zero capacity, including very small
///   allocations (1, 2, 4, 8 bytes), without relying on incidental malloc alignment.
/// - Does NOT automatically destroy non-trivial objects stored inside backing_;
///   higher-level owners (e.g., SampleBank) must destroy them before releasing or
///   replacing backing storage.
class BoundedArena final {
public:
#if defined(__STDCPP_DEFAULT_NEW_ALIGNMENT__)
    static constexpr std::size_t kMaxAlignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
    static constexpr std::size_t kMaxAlignment = alignof(std::max_align_t);
#endif

    static_assert(kMaxAlignment != 0U && (kMaxAlignment & (kMaxAlignment - 1U)) == 0U,
                  "kMaxAlignment must be a non-zero power of two");

    struct AlignedDeleter final {
        void operator()(std::byte* ptr) const noexcept {
            if (ptr != nullptr) {
                ::operator delete(ptr, std::align_val_t{kMaxAlignment});
            }
        }
    };

    using BackingPtr = std::unique_ptr<std::byte, AlignedDeleter>;

    BoundedArena() noexcept = default;
    BoundedArena(const BoundedArena&) = delete;
    BoundedArena& operator=(const BoundedArena&) = delete;

    BoundedArena(BoundedArena&& other) noexcept
        : backing_(std::move(other.backing_)),
          capacity_bytes_(other.capacity_bytes_),
          offset_(other.offset_),
          high_water_bytes_(other.high_water_bytes_),
          failed_allocations_(other.failed_allocations_) {
        other.reset_counters_to_empty();
    }

    BoundedArena& operator=(BoundedArena&& other) noexcept {
        if (this == &other) {
            return *this;
        }
        backing_ = std::move(other.backing_);
        capacity_bytes_ = other.capacity_bytes_;
        offset_ = other.offset_;
        high_water_bytes_ = other.high_water_bytes_;
        failed_allocations_ = other.failed_allocations_;
        other.reset_counters_to_empty();
        return *this;
    }

    ~BoundedArena() noexcept = default;

    [[nodiscard]] static constexpr bool is_supported_alignment(const std::size_t align) noexcept {
        return align != 0U && (align & (align - 1U)) == 0U && align <= kMaxAlignment;
    }

    [[nodiscard]] static std::optional<BoundedArena> create(
        const std::size_t capacity_bytes) noexcept {
        BoundedArena arena;
        if (capacity_bytes > 0U) {
            void* raw = ::operator new(
                capacity_bytes, std::align_val_t{kMaxAlignment}, std::nothrow);
            if (raw == nullptr) {
                return std::nullopt;
            }
            arena.backing_.reset(static_cast<std::byte*>(raw));
        }
        arena.capacity_bytes_ = capacity_bytes;
        return arena;
    }

    /// Alignment must be a nonzero power of 2 and <= kMaxAlignment.
    /// Validates alignment before checking bytes == 0.
    /// If bytes == 0 with valid alignment: leaves offset_/high_water_bytes_/failed_allocations_
    /// unchanged and returns nullptr.
    /// Non-zero allocation on a null backing fails and increments failed_allocations_.
    /// Overflow-safe alignment: rem = offset_ % alignment; pad = rem == 0 ? 0 : alignment - rem.
    /// On invalid alignment, overflow, or insufficient capacity: leaves offset_/high_water_bytes_
    /// unchanged, increments failed_allocations_, and returns nullptr (no fallback, no rollback).
    [[nodiscard]] void* allocate_bytes(
        const std::size_t bytes,
        const std::size_t alignment) noexcept {
        if (!is_supported_alignment(alignment)) {
            ++failed_allocations_;
            return nullptr;
        }
        if (bytes == 0U) {
            return nullptr;
        }
        if (!backing_) {
            ++failed_allocations_;
            return nullptr;
        }
        const std::size_t rem = offset_ % alignment;
        const std::size_t pad = (rem == 0U) ? 0U : (alignment - rem);
        if (pad > capacity_bytes_ - offset_) {
            ++failed_allocations_;
            return nullptr;
        }
        const std::size_t aligned_offset = offset_ + pad;
        if (bytes > capacity_bytes_ - aligned_offset) {
            ++failed_allocations_;
            return nullptr;
        }
        void* ptr = backing_.get() + aligned_offset;
        offset_ = aligned_offset + bytes;
        high_water_bytes_ = std::max(high_water_bytes_, offset_);
        return ptr;
    }

    /// Allocates and value-initializes count elements of trivial T using standard
    /// non-allocating placement array-new (R12-2).
    /// Per C++20 [expr.new] (CWG 2382 / P1969R0), operator new[](std::size_t, void*)
    /// has zero array-allocation overhead, and the returned pointer points directly to
    /// the first element (no redundant std::launder).
    /// Returns empty span on count == 0, overflow, or insufficient capacity.
    template <typename T>
    [[nodiscard]] std::span<T> allocate_array(const std::size_t count) noexcept {
        static_assert(std::is_trivially_default_constructible_v<T> &&
                          std::is_trivially_copyable_v<T> &&
                          std::is_trivially_destructible_v<T>,
                      "allocate_array<T> requires trivial default-constructible, copyable, destructible T");
        static_assert(alignof(T) <= kMaxAlignment,
                      "T alignment exceeds BoundedArena::kMaxAlignment");
        if (count == 0U) {
            return {};
        }
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
            ++failed_allocations_;
            return {};
        }
        void* raw = allocate_bytes(count * sizeof(T), alignof(T));
        if (raw == nullptr) {
            return {};
        }
        T* elements = ::new (raw) T[count]{};
        return std::span<T>(elements, count);
    }

    [[nodiscard]] const std::byte* data() const noexcept { return backing_.get(); }
    [[nodiscard]] std::size_t capacity_bytes() const noexcept { return capacity_bytes_; }
    [[nodiscard]] std::size_t used_bytes() const noexcept { return offset_; }
    [[nodiscard]] std::size_t high_water_bytes() const noexcept { return high_water_bytes_; }
    [[nodiscard]] std::size_t failed_allocations() const noexcept { return failed_allocations_; }

private:
    void reset_counters_to_empty() noexcept {
        capacity_bytes_ = 0U;
        offset_ = 0U;
        high_water_bytes_ = 0U;
        failed_allocations_ = 0U;
    }

    BackingPtr backing_;
    std::size_t capacity_bytes_{0U};
    std::size_t offset_{0U};
    std::size_t high_water_bytes_{0U};
    std::size_t failed_allocations_{0U};
};

static_assert(alignof(StringRef) <= BoundedArena::kMaxAlignment);

} // namespace kestrel
```

```cpp
// Complete merged include/kestrel/zone_selector.hpp (all accepted KSE-003 members preserved)
#pragma once

#include "kestrel/bounded_arena.hpp"
#include "kestrel/instrument_manifest.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace kestrel {

inline constexpr std::size_t kDefaultMaxSelectorBytes = 24ULL * 1024ULL * 1024ULL;

enum class ZoneSelectionStatus : std::uint8_t {
    Matched = 0,
    NoMatch,
    Ambiguous,
    InvalidInput,
};

enum class ZoneSelectorErrorCode : std::uint8_t {
    None = 0,
    DuplicateIdentifier,
    UnknownGroupReference,
    InvalidKeyRange,
    InvalidVelocityRange,
    InvalidRootKey,
    InvalidTuning,
    InvalidArticulation,
    MemoryLimitExceeded,
};

struct ZoneSelectorError final {
    ZoneSelectorErrorCode code{ZoneSelectorErrorCode::None};
    std::string message;
};

struct SelectedZone final {
    std::size_t zone_index{0U};
    std::size_t group_index{0U};
    const ZoneDefinition* zone{nullptr};
    const GroupDefinition* group{nullptr};
    std::int16_t semitone_offset{0};
};

struct ZoneSelectionResult final {
    ZoneSelectionStatus status{ZoneSelectionStatus::NoMatch};
    std::size_t match_count{0U};
    std::optional<SelectedZone> selected;
};

struct ZoneSelectorLimits final {
    std::size_t max_selector_bytes{kDefaultMaxSelectorBytes};
};

struct BoundedGroup final {
    StringRef id; // points into BoundedZoneSelector::arena_; use as_string_view(id)
    ArticulationType articulation;
    float gain_db;
    float pan;
};

struct BoundedZone final {
    StringRef id; // points into BoundedZoneSelector::arena_; use as_string_view(id)
    std::size_t group_index;
    std::uint8_t key_low;
    std::uint8_t key_high;
    std::uint8_t root_key;
    std::uint8_t velocity_low;
    std::uint8_t velocity_high;
    float gain_db;
    float tuning_cents;
    float pan;
    bool has_sample_rate;
    std::uint32_t sample_rate;
    bool has_channel_count;
    std::uint16_t channel_count;
    bool has_frame_count;
    std::uint64_t frame_count;
    std::uint64_t sample_start;
    bool has_sample_end;
    std::uint64_t sample_end;
    bool loop_enabled;
    std::uint64_t loop_start_frame;
    std::uint64_t loop_end_frame;
};

static_assert(std::is_trivially_default_constructible_v<BoundedGroup>);
static_assert(std::is_trivially_copyable_v<BoundedGroup>);
static_assert(std::is_trivially_destructible_v<BoundedGroup>);
static_assert(std::is_aggregate_v<BoundedGroup>);
static_assert(alignof(BoundedGroup) <= BoundedArena::kMaxAlignment);

static_assert(std::is_trivially_default_constructible_v<BoundedZone>);
static_assert(std::is_trivially_copyable_v<BoundedZone>);
static_assert(std::is_trivially_destructible_v<BoundedZone>);
static_assert(std::is_aggregate_v<BoundedZone>);
static_assert(alignof(BoundedZone) <= BoundedArena::kMaxAlignment);

// Bucket index and sort scratch element type validation
static_assert(std::is_trivially_default_constructible_v<std::uint32_t>);
static_assert(std::is_trivially_copyable_v<std::uint32_t>);
static_assert(std::is_trivially_destructible_v<std::uint32_t>);
static_assert(alignof(std::uint32_t) <= BoundedArena::kMaxAlignment);

struct BoundedSelectedZone final {
    std::size_t zone_index{0U};
    std::size_t group_index{0U};
    const BoundedZone* zone{nullptr};
    const BoundedGroup* group{nullptr};
    std::int16_t semitone_offset{0};
};

struct BoundedZoneSelectionResult final {
    ZoneSelectionStatus status{ZoneSelectionStatus::NoMatch};
    std::size_t match_count{0U};
    std::optional<BoundedSelectedZone> selected;
};

struct ZoneSelectorBuildResult;
struct BoundedZoneSelectorBuildResult;

/// Self-contained, arena-backed immutable zone selector.
/// Owns its BoundedArena; independent of caller's InstrumentManifest lifetime.
class BoundedZoneSelector final {
public:
    [[nodiscard]] BoundedZoneSelectionResult select(
        std::uint8_t midi_key,
        std::uint8_t midi_velocity,
        ArticulationType articulation) const noexcept;

    [[nodiscard]] std::size_t group_count() const noexcept { return groups_.size(); }
    [[nodiscard]] std::size_t zone_count() const noexcept { return zones_.size(); }
    [[nodiscard]] std::size_t allocated_bytes() const noexcept { return arena_.capacity_bytes(); }
    [[nodiscard]] std::size_t high_water_bytes() const noexcept { return arena_.high_water_bytes(); }

private:
    friend class ZoneSelector;
    struct BucketRange final { std::size_t offset{0U}; std::size_t count{0U}; };

    BoundedArena arena_;
    std::span<BoundedGroup> groups_;
    std::span<BoundedZone> zones_;
    std::span<std::uint32_t> bucket_indices_;
    std::array<std::array<BucketRange, 128U>, 4U> buckets_{};
};

struct BoundedZoneSelectorBuildResult final {
    std::optional<BoundedZoneSelector> selector;
    ZoneSelectorError error;
    [[nodiscard]] bool ok() const noexcept { return selector.has_value(); }
};

/// Immutable, deterministic multisample zone selector.
/// Construct via create() or create_bounded() off the real-time audio thread;
/// select() is allocation-free, lock-free, and noexcept.
class ZoneSelector final {
public:
    [[nodiscard]] static ZoneSelectorBuildResult create(const InstrumentManifest& manifest);

    [[nodiscard]] static BoundedZoneSelectorBuildResult create_bounded(
        const InstrumentManifest& manifest,
        const ZoneSelectorLimits& limits = {});

    [[nodiscard]] ZoneSelectionResult select(
        std::uint8_t midi_key,
        std::uint8_t midi_velocity,
        ArticulationType articulation) const noexcept;

    [[nodiscard]] std::size_t group_count() const noexcept { return groups_.size(); }
    [[nodiscard]] std::size_t zone_count() const noexcept { return zones_.size(); }

private:
    struct BucketRange final {
        std::size_t offset{0U};
        std::size_t count{0U};
    };

    struct ZoneEntry final {
        ZoneDefinition zone;
        std::size_t group_index{0U};
    };

    static constexpr std::size_t kArticulationCount = 4U;
    static constexpr std::size_t kMidiKeyCount = 128U;

    std::vector<GroupDefinition> groups_;
    std::vector<ZoneEntry> zones_;
    std::vector<std::size_t> bucket_indices_;
    std::array<std::array<BucketRange, kMidiKeyCount>, kArticulationCount> buckets_{};
};

struct ZoneSelectorBuildResult final {
    std::optional<ZoneSelector> selector;
    ZoneSelectorError error;

    [[nodiscard]] bool ok() const noexcept { return selector.has_value(); }
};

} // namespace kestrel
```
- **Renderer call path:** `render_midi_to_*` validates `config.selector_limits` and calls `ZoneSelector::create_bounded(manifest, config.selector_limits)` (failing with `RenderErrorCode::SelectorBuildFailed` if `!ok()`), then passes the `BoundedZoneSelector` into `VoiceEngine::note_on(const BoundedZoneSelector&, ...)`.

### 8.6.1 Complete Arena-Backed Storage & C++20 Lifetime Table

All concrete arena-array record types (`StringRef`, `StringSlice`, `BoundedSampleAsset`, `ZoneAssetBinding`, `ZonePathRef`, `BoundedGroup`, `BoundedZone`, `std::uint32_t`) must satisfy `std::is_trivially_default_constructible_v<T>`, `std::is_trivially_copyable_v<T>`, `std::is_trivially_destructible_v<T>`, and `alignof(T) <= BoundedArena::kMaxAlignment`; all struct records above additionally satisfy `std::is_aggregate_v<T>`. `BoundedArena` is safely movable while objects live inside it because moving `std::unique_ptr<std::byte, AlignedDeleter>` transfers pointer ownership without relocating the backing bytes. `BoundedArena` itself does **not** destroy non-trivial objects stored inside it; the owning `SampleBank` destroys live handles before releasing or replacing `metadata_arena_`.

| Member / Storage | Owning Arena | Allocation / Lifetime Begin | Lifetime End / Destruction | Alignment / Accounting | `std::launder` Required? |
|---|---|---|---|---|---|
| `char` string bytes | `metadata_arena_` / `selector.arena_` | `allocate_array<char>(total_bytes)` (`::new (raw) char[N]{}`) | Trivial (arena frees backing) | `alignof(char) == 1`, exact byte count | No (returned by placement array-new) |
| `StringRef` | embedded in `BoundedGroup`, `BoundedZone`, `ZonePathRef` | Value-initialized as member of containing array | Trivial | `alignof(StringRef) == 8` (`sizeof == 16` on 64-bit) | No |
| `StringSlice[]` | `metadata_arena_` | `allocate_array<StringSlice>(N)` (`::new (raw) StringSlice[N]{}`) | Trivial | `alignof(StringSlice) == 4` (`sizeof == 8`) + padding | No |
| `BoundedSampleAsset[]` | `metadata_arena_` | `allocate_array<BoundedSampleAsset>(N)` (`::new (raw) BoundedSampleAsset[N]{}`) | Trivial | `alignof(BoundedSampleAsset) == 8` (`sizeof == 32`) + padding | No |
| `ZoneAssetBinding[]` | `metadata_arena_` | `allocate_array<ZoneAssetBinding>(N)` (`::new (raw) ZoneAssetBinding[N]{}`) | Trivial | `alignof(ZoneAssetBinding) == 8` (`sizeof == 48`) + padding | No |
| `ZonePathRef[]` (`{ StringRef path; std::size_t zone_index; }`) | scoped `dedup_arena` | `allocate_array<ZonePathRef>(N)` (`::new (raw) ZonePathRef[N]{}`) | Trivial (`dedup_arena` freed at end of `load_sample_bank()`) | `alignof(ZonePathRef) == 8` (`sizeof == 24`, `<= 384 KiB`) + padding | No |
| `BoundedArena` raw handle slots (**no** `std::span<BoundedArena>`) | `metadata_arena_` | `allocate_bytes(N * sizeof(BoundedArena), alignof(BoundedArena))` + per-slot `::new (raw_handle_slot(i)) BoundedArena(...)` | Reverse-order `std::destroy_at(live_handle_slot(i))` for `[0, constructed_sample_arena_count_)` | `alignof(BoundedArena) == 8` (`sizeof == 40` on 64-bit) + padding | **Yes** — only in `live_handle_slot()` for already-live objects (`index < constructed_sample_arena_count_`); **never** in `raw_handle_slot()` |
| `BoundedGroup[]` | `selector.arena_` | `allocate_array<BoundedGroup>(N)` (`::new (raw) BoundedGroup[N]{}`) | Trivial | `alignof(BoundedGroup) == 8` (`sizeof == 32`) + padding | No |
| `BoundedZone[]` | `selector.arena_` | `allocate_array<BoundedZone>(N)` (`::new (raw) BoundedZone[N]{}`) | Trivial | `alignof(BoundedZone) == 8` (`sizeof == 120`) + padding | No |
| `bucket_indices` (`std::uint32_t[]`) | `selector.arena_` | `allocate_array<std::uint32_t>(total_indices)` (`::new (raw) std::uint32_t[N]{}`) | Trivial | `alignof(std::uint32_t) == 4` + padding | No |
| `sort_scratch` (`std::uint32_t[]`) | scoped `BoundedArena` | `allocate_array<std::uint32_t>(max(N_g, N_z))` (`::new (raw) std::uint32_t[N]{}`) | Trivial | `alignof(std::uint32_t) == 4` + padding | No |

### 8.7 Additive Extensions to `wav_reader.hpp` & `voice_engine.hpp`
```cpp
// Added to include/kestrel/wav_reader.hpp (existing parse_wav_metadata & decode_wav unchanged):
struct WavDecodeSpanResult final {
    std::optional<WavMetadata> metadata;
    WavError error;
    [[nodiscard]] bool ok() const noexcept { return metadata.has_value(); }
};

/// Decodes WAV bytes directly into caller-provided planar float storage
/// (out_planar_samples.size() must equal meta.channel_count * meta.frame_count).
[[nodiscard]] WavDecodeSpanResult decode_wav_into(
    std::span<const std::uint8_t> bytes,
    std::span<float> out_planar_samples) noexcept;

// Added to include/kestrel/voice_engine.hpp (existing note_on(ZoneSelector, ...) & advance unchanged):
[[nodiscard]] NoteOnResult note_on(
    const BoundedZoneSelector& selector,
    std::uint8_t channel,
    std::uint8_t midi_key,
    std::uint8_t midi_velocity,
    std::optional<ArticulationType> articulation_override = std::nullopt) noexcept;
```
- **Supported Channel Counts & Combined Loudness Metrics:**
  - `channel_count == 0 || channel_count > 2 || sample_rate == 0`: **rejected** (`report.valid = false`, all metrics remain at zero/default `-144.0 dBFS`).
  - `channel_count == 1` (mono): `left` holds channel 0 metrics, `right` remains default/zeroed, and `combined` **equals `left`** (`combined.rms_linear = std::sqrt(sum_sq_0 / frame_count)`, never divided by 2).
  - `channel_count == 2` (stereo):
    - `combined.peak_linear = std::max(left.peak_linear, right.peak_linear)`
    - `combined.rms_linear = std::sqrt(0.5 * (sum_sq_L + sum_sq_R) / frame_count)` (`0.0F` if `frame_count == 0`)
    - `combined.clipped_sample_count = left.clipped_sample_count + right.clipped_sample_count` (`|x| > 1.0F`)
  - For both mono and stereo:
    - `peak_dbfs = 20.0F * std::log10(std::max(peak_linear, 1.0e-7F))` (floored at `-144.0F`)
    - `rms_dbfs = 20.0F * std::log10(std::max(rms_linear, 1.0e-7F))` (floored at `-144.0F`)
    - `crest_factor_db = (rms_linear > 0.0F) ? (peak_dbfs - rms_dbfs) : 0.0F`
- **FFT Normalization, Units & Spectral Centroid:** Radix-2 Cooley-Tukey FFT (`N = 4096`, `hop = 2048`) on the stereo mid signal `(L + R) * 0.5F` (or mono channel 0 if `channel_count == 1`). Each frame is multiplied by a Hann window `w[n] = 0.5 * (1 - cos(2*pi*n / (N-1)))` and scaled by coherent gain `2.0 / sum(w)` so a unit-amplitude sine wave yields `0.0 dBFS`. Let `P[k]` be the averaged squared magnitude at bin `k` (`1 <= k <= N/2`, `f_k = k * sample_rate / N`):
  - Band power sums `P[k]` for `f_k` in `[low_hz, high_hz)` with `energy_dbfs = 10 * log10(max(energy_linear, 1e-14))`.
  - `spectral_centroid_hz = (sum_{k=1}^{N/2} f_k * P[k]) / (sum_{k=1}^{N/2} P[k])` (excluding DC bin `k = 0`; `0.0` if total power `<= 1.0e-20`).
- **Short buffers (`frame_count < 4096`):** If `frame_count > 0`, zero-pad to `4096` for 1 Hann-windowed frame (`fft_frames_analyzed = 1`). If `frame_count == 0`, `fft_frames_analyzed = 0`, `spectral_centroid_hz = 0.0`, all bands `-144.0 dBFS`.

### 8.8 Header Compilation & Compatibility Checklist
1. Every new/updated public header (`bounded_arena.hpp`, `midi_file.hpp`, `sample_bank.hpp`, `wav_writer.hpp`, `offline_renderer.hpp`, `audio_analysis.hpp`, `zone_selector.hpp`, `wav_reader.hpp`, `voice_engine.hpp`) compiles standalone in its own `.cpp` translation unit under C++20 (`/W4 /WX` and `-Wall -Wextra -Wpedantic -Werror`).
2. Existing KSE-001 through KSE-004 public signatures, `ZoneSelector::create()`, and `ZoneSelector::select()` semantics remain 100% source- and behavior-compatible.
3. `SampleBank` move construction, move assignment, and destruction preserve `assets_`, raw handle-slot ownership (`sample_arena_storage_`, `sample_arena_capacity_`, `constructed_sample_arena_count_`), and `BoundedSampleAsset::planar_samples` pointer validity with zero double-destruction or dangling spans.
4. All allocation failures return defined error results with `std::nullopt` and zero partially constructed objects.

---

## 9. Golden Reference & Validation Plan

1. **Standalone Header & Compatibility Checks:** Compile-only TU checks verifying each public header includes its own dependencies directly under C++20, plus full existing KSE-001..004 CTest regression compatibility.
2. **`BoundedArena` Tests (`tests/bounded_arena_tests.cpp` or in `sample_bank_tests.cpp`):**
   - Backing-address alignment itself (`reinterpret_cast<std::uintptr_t>(arena.data()) % BoundedArena::kMaxAlignment == 0`), not only suballocation addresses, for capacities `1, 2, 4, 8, 9, 15, 16, 17, 31, 32, 64` and normal capacities.
   - Zero-capacity `create(0U)`, `allocate_bytes(0, align)` with valid vs. invalid alignment, rejection of `0`, non-power-of-two, and `> kMaxAlignment` alignments.
   - Exact-capacity success and 1-byte-over-capacity failure (`nullptr` + `failed_allocations()` incremented, usage/high-water unchanged), mixed-alignment padding and high-water tracking.
   - Custom move construction (empty and populated), custom move assignment (into populated destination and from moved-from source), self-move assignment, `allocate_bytes()` returning `nullptr` safely on moved-from arena, interior pointer stability, repeated create/destroy cycles, and zero upstream fallback.
   - `allocate_array<T>()` static trait checks (`is_trivially_default_constructible_v`, `is_trivially_copyable_v`, `is_trivially_destructible_v`, `is_aggregate_v` for structs, `alignof(T) <= kMaxAlignment`) for `StringRef`, `StringSlice`, `BoundedSampleAsset`, `ZoneAssetBinding`, `ZonePathRef`, `BoundedGroup`, `BoundedZone`, `std::uint32_t` bucket indices, and `std::uint32_t` sort scratch.
   - Value-initialization via `::new (raw) T[count]{}` on poisoned memory (semantic null pointers and zero scalars), returned pointer equality, `count == 0`, count multiplication overflow, alignment, and insufficient-capacity failure.
3. **SMF Parser Tests (`tests/midi_file_tests.cpp`):** Format 0 (`track_count == 1` valid; `track_count == 2` rejected), Format 1 valid, Format 2 & SMPTE rejected, 4-byte VLQ & overflow, running status, Note-On vel 0 -> Note-Off, ignored CCs/channel messages, tempo changes & same-tick conflict, cross-track same-tick ordering (`Sustain -> NoteOff -> NoteOn`), missing EOT, post-EOT bytes ignored, truncated/oversized inputs.
4. **Sample Bank & Preflight Tests (`tests/sample_bank_tests.cpp`):**
   - Uses actual `BoundedArena` for `metadata_arena_`, every placement-constructed sample arena handle slot, and decoded sample storage (zero `std::vector` allocations in the bounded `SampleBank` path).
   - Maximum unique assets (`16,384`) and maximum decoded-byte budget (`512 MiB` or configured limit), `metadata_arena_` exhaustion (`MetadataLimitExceeded`), `sample_arena` decoded exhaustion (`MemoryBudgetExceeded`), and 1-byte-over-limit failures.
   - Failure & lifecycle tests with aligned `operator new`/`operator delete` trace instrumentation (avoiding sized-aligned global delete overload for Clang 17 compatibility; unsized aligned delete intercepts `BoundedArena::AlignedDeleter`):
     - Genuine aligned `nothrow` allocation failure injected immediately before `BoundedArena::create()` (verifying flag consumption, `std::nullopt` return, prior handles freed in reverse order, metadata freed last, exact 1:1 allocation/deallocation).
     - Failure before metadata allocation, after metadata allocation before handles, after the first handle, after several handles, decode failure after sample allocation, failure loading a later asset, and destruction after every failure point.
     - Move construction of fully populated and partially populated (`0 < constructed < capacity`) banks; move assignment into a populated destination verifying reverse-order destruction of destination handles strictly before destination metadata backing inside the move-assignment window; move assignment from a moved-from source; self-move assignment; moved-from destructor releasing zero allocations; `planar_samples` and metadata pointer stability; zero destruction of unconstructed handle slots; zero double destruction or leaks; repeated reconstruction/destruction cycles.
   - Lexical traversal, symlink/junction containment rejection, deduplication (`16,384` path-dedup entries), >2 channel rejection, metadata/zone/string-length ceilings (`256`/`512`-byte IDs/paths), `decode_wav_into` equivalence with `decode_wav`, manifest-vs-WAV metadata mismatch, sample/loop bounds validation, and `SampleBank`/`InstrumentManifest` identity mismatch (`SampleBankMismatch`).
4. **`BoundedZoneSelector`, `VoiceEngine` Extension & Offline Renderer Tests (`tests/offline_renderer_tests.cpp`):**
   - `ZoneSelector::create_bounded()` with `16,384` full-range (`0..127`) zones (`2,097,152` bucket indices), maximum group/zone identifier lengths, arena exhaustion (`MemoryLimitExceeded`, returning `selector == std::nullopt` with no partial state), and behavioral equivalence to `ZoneSelector::create()`.
   - Existing KSE-001 through KSE-004 regression suite compatibility (all 5 existing CTest suites continue passing unchanged).
   - `advance_slot_envelope` sample-by-sample equivalence against `advance(1)` + `voice_snapshot_at_slot()` across ADSR & one-shot stage boundaries.
   - Portable `UInt128` tick-to-frame test vectors (max PPQN/tempo/tick + carried remainder across tempo changes).
   - Synthetic golden cases: impulse/ramp, mono-to-stereo pan, stereo unity, pitch/root-key (`+12` = `2x` phase), velocity-zone selection, note-off/release alignment, CC64 sustain, overlapping polyphony, EOT held + sustain-deferred Release-articulation spawning, hard-cut voice stealing, `O(1)` 2-frame short loop at high transposition, tempo changes, cross-track same-tick order.
   - Bounded-block streaming WAV round-trip via KSE-002 `decode_wav_file()` plus raw 56-byte header inspection verifying `"RIFF"`, `riff_size == 48 + data_bytes`, `"WAVE"`, `"fmt "`, `"fact"` (`chunk_size == 4`, `dwSampleLength == frames_written`), `"data"` (`data_size == data_bytes`), partial-file cleanup on write error, `max_buffer_render_frames` limit enforcement, repeat-render bit-exactness (`0.0F` diff), and `analyze_audio_buffer` per-channel/combined loudness + spectral centroid checks (`±15 Hz`).

---

## 10. Validation Report Template & Known Limitations

### Validation Report Template (`docs/KSE-005_COMPLETION_REPORT.md`)
- Commit SHA, base commit, and changed files list.
- Clean Windows Release configure/build/CTest output (`MSVC`, `CMake/CTest`).
- Linux GitHub Actions CI run link and job step summary.
- Golden render summary table: case name, frame count, peak dBFS (L/R), RMS dBFS (combined), crest factor dB, spectral centroid Hz, clipped sample count, repeat-render max diff (`0.0F`).

### Explicit Known Limitations (KSE-005)
1. **Linear interpolation only:** Higher-order/band-limited resampling is deferred to KSE-006; high upward transpositions will exhibit aliasing above Nyquist.
2. **Hard-cut voice stealing:** Stolen voices are cut immediately without crossfade de-clicking (deferred to KSE-006).
3. **Dry playback only:** No EQ, filter, compressor, convolution reverb, or bus routing (deferred to KSE-006).
4. **Offline preflight decode:** All referenced WAVs are decoded into `SampleBank` memory up front (capped by `max_decoded_bytes`); disk streaming is deferred.
5. **No Kontakt parity claim:** Gain/pan/envelope curves are explicit Kestrel baselines, not claimed equivalent to Kontakt/Synthage.

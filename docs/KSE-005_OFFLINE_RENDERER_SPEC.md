# KSE-005 Offline MIDI Renderer & Golden References Specification

**Status:** Revised Proposal v8 (Design Only — awaiting independent review and acceptance)  
**Tracking Issue:** #5  
**Base Commit:** `41ac9747e12179b9c7fc83be98747add423a1a92`  

---

## Resolution Matrix

### Review #7 Findings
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

### 4.2 Metadata Ceilings, Cumulative Accounting, Single-Read Preflight & Ownership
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
  - Out-of-range `SampleBankConfig` values or exceeded manifest/string ceilings fail immediately with `SampleBankErrorCode::InvalidConfig` / `MetadataLimitExceeded` (and `RenderErrorCode::InvalidConfig` in the renderer).
- **Overflow-safe cumulative `SampleBank` metadata accounting:**
  - Before copying or allocating each `instrument_id_`, `zone_ids_[i]`, `zone_bindings_[i]`, or `assets_[k]`, `load_sample_bank()` computes the projected byte increment (`sizeof(std::string) + str.size()` for each retained string, `sizeof(ZoneAssetBinding)` per zone, `sizeof(DecodedSampleAsset) + sample_path.size()` per unique asset) using checked `uint64_t` addition and rejects with `SampleBankErrorCode::MetadataLimitExceeded` if `projected_metadata_bytes > config.max_metadata_bytes`.
  - Worst-case `SampleBank` metadata at maximum ceilings (`16,384` zones + `16,384` unique assets with max-length strings): `~15.08 MiB < 16 MiB` (`kMaxSampleBankMetadataBytes`).
- **Ownership distinction:**
  - Caller-owned `InstrumentManifest` is **excluded** from `SampleBank` and renderer memory budgets.
  - `SampleBank`-owned metadata (`instrument_id_`, `zone_ids_`, `zone_bindings_`, `assets_` headers) is bounded by `config.max_metadata_bytes <= kMaxSampleBankMetadataBytes` (`16 MiB`).
  - `ZoneSelector`-owned metadata and bucket memory are accounted separately in Section 5.1.
- **Single-read elimination of TOCTOU gap:**
  - Shared `sample_path` strings are deduplicated so each unique asset is read **once** offline.
  - For each unique asset:
    1. Open `candidate` once (`std::ifstream` binary), verify file size `<= config.max_wav_file_bytes`, and read the exact bytes **once** into a single scoped `std::vector<std::uint8_t> raw_bytes`.
    2. Call KSE-002 `parse_wav_metadata(raw_bytes)` on those exact in-memory bytes; validate `channel_count` (`1` or `2` only; `> 2` → `UnsupportedChannelCount`), `frame_count > 0`, and manifest metadata match.
    3. Compute `projected_bytes = total_decoded_bytes + (channel_count * frame_count * sizeof(float))` using overflow-safe `uint64_t` arithmetic. If `projected_bytes > config.max_decoded_bytes`, abort immediately with `SampleBankErrorCode::MemoryBudgetExceeded` **before** allocating the decoded `AudioBuffer`.
    4. Call KSE-002 `decode_wav(raw_bytes)` on those **exact same** `raw_bytes`, verify all decoded samples are finite (`std::isfinite`), store the asset, and immediately release `raw_bytes` before reading the next file.
- **Enforceable peak preflight working-set bound:** Peak RAM during `load_sample_bank` is provably bounded by:
  `max_decoded_bytes + max_wav_file_bytes + max_metadata_bytes`
  (`512 MiB + 256 MiB + 16 MiB = 784 MiB` worst-case at maximum ceilings).

### 4.3 `SampleBank` / `InstrumentManifest` Identity Compatibility
- `SampleBank` stores `instrument_id_` (`manifest.instrument.id`), per-zone `zone_ids_` (`manifest.zones[i].id`), and `zone_bindings_` (referencing `assets_[asset_index].sample_path`).
- Before rendering, `render_midi_to_buffer` and `render_midi_to_wav_file` verify `samples.matches_manifest(manifest)`:
  1. `samples.instrument_id() == manifest.instrument.id`
  2. `samples.zone_count() == manifest.zones.size()`
  3. For every `i` in `0..manifest.zones.size() - 1`: `samples.zone_id(i) == manifest.zones[i].id` and `samples.asset(samples.zone_binding(i)->asset_index)->sample_path == manifest.zones[i].sample_path` (plus `sample_start`, `effective_end`, and `loop` fields match).
- Any mismatch (reordered zones, swapped manifest, or modified zone path/ID) fails immediately with `RenderErrorCode::SampleBankMismatch`.
- Optional manifest `sample_rate`, `channel_count`, and `frame_count` must match decoded WAV metadata (`MetadataMismatch`).
- `sample_start < decoded_frames`, `effective_end = sample_end.value_or(decoded_frames) <= decoded_frames`, `sample_start < effective_end`; if `loop.enabled`, `loop_start_frame >= sample_start`, `loop_end_frame <= effective_end`, `loop_start_frame < loop_end_frame`.

---

## 5. `VoiceEngine` Integration & Proposed Narrow KSE-004 Extension

### 5.1 Render-Loop Scratch vs. Setup & Peak Working-Set Memory
Renderer memory is accounted in two distinct phases:

#### A. Steady-State Render-Loop Scratch Memory
Preallocated once before the block loop; strictly `O(block_size + max_voices)` and independent of song length:
- `env_scratch`: `block_size * sizeof(float)` (`512 B` at `128`; `16,384 B` at `4096`).
- `block_stereo_buffer`: `block_size * 2 * sizeof(float)` (`1,024 B` at `128`; `32,768 B` at `4096`).
- `staging_bytes_` (in `WavFloat32StreamWriter` for `render_midi_to_wav_file`): `block_size * 2 * 4` (`1,024 B` at `128`; `32,768 B` at `4096`).
- `cursors`: `max_voices * sizeof(SampleCursor)` (`sizeof(SampleCursor) == 48 B` on 64-bit; see Section 6.1).
- `eot_snapshots` (for `copy_active_snapshots`): `max_voices * sizeof(VoiceSnapshot)` (`sizeof(VoiceSnapshot) ≈ 176 B` on 64-bit).
- **Exact symbolic render-loop scratch:**
  - File rendering: `block_size * 20 + max_voices * (sizeof(SampleCursor) + sizeof(VoiceSnapshot))` bytes.
  - Buffer rendering: `block_size * 12 + max_voices * (sizeof(SampleCursor) + sizeof(VoiceSnapshot))` bytes.
  - **Default (`block_size = 128`, `max_voices = 64`):** `2,560 + 64 * (48 + 176) = 16,896 B` (`16.5 KiB`).
  - **Maximum (`block_size = 4096`, `max_voices = 512`):** `81,920 + 512 * (48 + 176) = 196,608 B` (`192 KiB`).

#### B. Setup, Construction-Peak & Total Renderer Working-Set Memory
Before rendering, `render_midi_to_*` enforces the Section 4.2 string/count ceilings on `manifest`, then constructs:
1. **`VoiceEngine` (`VoiceEngine::create`):** `voices_` (`max_voices * sizeof(VoiceSlot)`) + `pending_releases_` (`max_voices * sizeof(PendingRelease)`): `~25.6 KiB` at `64` voices, `~200 KiB` at `512` voices.
2. **`ZoneSelector` (`ZoneSelector::create`):**
   - `groups_`: up to `256` `GroupDefinition`s (`<= ~192 KiB`).
   - `zones_`: up to `16,384` `ZoneEntry`s (`<= ~22.4 MiB` at max string lengths; `~3 MiB` typical).
   - `bucket_indices_`: each zone belongs to 1 articulation and covers up to `128` MIDI keys, so at most `16,384 * 128 = 2,097,152` `std::size_t` indices (`16.0 MiB` on 64-bit).
   - **Construction peak:** During `ZoneSelector::create()`, `temp_buckets` (holding up to `2,097,152` indices = `16.0 MiB` + `512` vector headers `12 KiB`) **coexists** with `bucket_indices_` (`16.0 MiB`) before `temp_buckets` is destroyed, yielding a worst-case setup peak of `~54.6 MiB` (`~38.6 MiB` steady-state after `create()` returns). For a typical 88-key 9-layer piano (`1,584` single-key zones), `bucket_indices_` is `12.4 KiB` and `ZoneSelector` total is `~500 KiB`.
- **Total renderer working-set peak:**
  - **Typical default (`1,584` zones, `block_size = 128`, `max_voices = 64`):** `~0.55 MiB`.
  - **Absolute worst-case (`16,384` full-range zones with max-length strings, `block_size = 4096`, `max_voices = 512`):** `~55.0 MiB`.
- **Explicit exclusions:** Caller-owned `InstrumentManifest`, `SampleBank`, and `MidiSequence` (passed by `const&`), and the final output `AudioBuffer` in `render_midi_to_buffer()` (separately capped at `max_buffer_render_frames * 8 B <= 115.2 MB`).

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
#include "kestrel/audio_buffer.hpp"
#include "kestrel/instrument_manifest.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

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

struct DecodedSampleAsset final {
    std::string sample_path;
    std::uint32_t sample_rate{0U};
    std::uint16_t channel_count{0U};
    std::uint64_t frame_count{0U};
    AudioBuffer buffer;
};

struct ZoneAssetBinding final {
    std::size_t asset_index{0U};
    std::uint64_t sample_start{0U};
    std::uint64_t effective_end{0U};
    bool loop_enabled{false};
    std::uint64_t loop_start_frame{0U};
    std::uint64_t loop_end_frame{0U};
};

struct SampleBankLoadResult;

/// Immutable offline decoded sample store owned by caller for the render duration.
/// Move-only to avoid accidental copies of large decoded AudioBuffers.
class SampleBank final {
public:
    SampleBank(SampleBank&&) noexcept = default;
    SampleBank& operator=(SampleBank&&) noexcept = default;
    SampleBank(const SampleBank&) = delete;
    SampleBank& operator=(const SampleBank&) = delete;

    [[nodiscard]] const std::string& instrument_id() const noexcept;
    [[nodiscard]] std::size_t asset_count() const noexcept;
    [[nodiscard]] std::size_t zone_count() const noexcept;
    [[nodiscard]] std::size_t total_decoded_bytes() const noexcept;
    [[nodiscard]] const DecodedSampleAsset* asset(std::size_t asset_index) const noexcept;
    [[nodiscard]] const ZoneAssetBinding* zone_binding(std::size_t zone_index) const noexcept;
    [[nodiscard]] std::string_view zone_id(std::size_t zone_index) const noexcept;
    [[nodiscard]] bool matches_manifest(const InstrumentManifest& manifest) const noexcept;

private:
    friend SampleBankLoadResult load_sample_bank(
        const InstrumentManifest& manifest,
        const std::filesystem::path& asset_root,
        const SampleBankConfig& config);

    SampleBank() = default;

    std::string instrument_id_;
    std::vector<std::string> zone_ids_;
    std::vector<DecodedSampleAsset> assets_;
    std::vector<ZoneAssetBinding> zone_bindings_;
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

---

## 9. Golden Reference & Validation Plan

1. **SMF Parser Tests (`tests/midi_file_tests.cpp`):** Format 0 (`track_count == 1` valid; `track_count == 2` rejected), Format 1 valid, Format 2 & SMPTE rejected, 4-byte VLQ & overflow, running status, Note-On vel 0 -> Note-Off, ignored CCs/channel messages, tempo changes & same-tick conflict, cross-track same-tick ordering (`Sustain -> NoteOff -> NoteOn`), missing EOT, post-EOT bytes ignored, truncated/oversized inputs.
2. **Sample Bank & Preflight Tests (`tests/sample_bank_tests.cpp`):** Lexical traversal, symlink/junction containment rejection, deduplication, >2 channel rejection, metadata/zone ceilings, pre-decode projected memory budget enforcement, manifest-vs-WAV metadata mismatch, sample/loop bounds validation, and `SampleBank`/`InstrumentManifest` identity mismatch (`SampleBankMismatch`).
3. **`VoiceEngine` Extension & Offline Renderer Tests (`tests/offline_renderer_tests.cpp`):**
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

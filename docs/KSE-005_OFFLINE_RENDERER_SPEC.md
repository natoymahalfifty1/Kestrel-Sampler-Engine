# KSE-005 Offline MIDI Renderer & Golden References Specification

**Status:** Proposed (Design Only — awaiting independent review and acceptance)  
**Tracking Issue:** #5  
**Base Commit:** `41ac9747e12179b9c7fc83be98747add423a1a92`  

---

## 1. Purpose, Scope & Non-Goals

KSE-005 defines a deterministic, platform-independent offline MIDI-to-WAV renderer and golden-reference analysis suite built on the accepted KSE-001 through KSE-004 components.

**In scope:**
- Safe Standard MIDI File (SMF) Format 0 / Format 1 parser.
- Deterministic tempo map and overflow-safe integer/rational tick-to-48kHz-frame scheduler.
- Offline sample asset preflight, path-traversal protection, deduplication, and bounded memory decoding.
- Proposed narrow `VoiceEngine` block-envelope extension (`slot_voice_id` + `advance_slot_envelope`) for zero-allocation, non-wasteful block rendering.
- Per-voice `SampleCursor`, pitch ratio, linear interpolation, forward loops, and explicit mono/stereo pan & gain staging.
- Little-endian 32-bit `WAVE_FORMAT_IEEE_FLOAT` stereo 48,000 Hz WAV writer.
- Offline golden-reference tests and deterministic FFT spectral/loudness analysis.

**Explicit non-goals:**
- Live MIDI device I/O, WASAPI, Oboe, Android, UI, or real-time host.
- Convolution/reverb, EQ, compressor/limiter, bus routing graph, modulation, or broad DSP (KSE-006).
- Band-limited/polyphase resampling research (KSE-006); KSE-005 uses explicit linear interpolation.
- Disk streaming cache / async prefetch (offline preflight decode under a bounded memory budget is used here).
- Proprietary Synthage/Kontakt assets (synthetic test fixtures only).

---

## 2. Standard MIDI File (SMF) Parser (`include/kestrel/midi_file.hpp`)

### 2.1 Format & Time Division Policy
- **Supported formats:** SMF Format `0` (single track) and Format `1` (multi-track synchronous).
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
- **Chunk validation:**
  - `MThd` must be 6 bytes; declares `format` and `track_count` (`1..256`).
  - `MTrk` count must match `track_count`; each chunk length is bounds-checked against remaining bytes. Non-`MTrk` unknown chunks are skipped safely within bounds.
- **VLQ & Running Status:**
  - Variable-length quantities are strictly 1–4 bytes (`InvalidVlq` if truncated or > 4 bytes).
  - Absolute tick accumulation uses checked `uint64_t` addition capped at `kMaxMidiTick` (`TickOverflow`).
  - Running status is tracked per `MTrk`, cleared on Meta (`0xFF`) and SysEx (`0xF0`/`0xF7`), and rejected if a data byte appears with no active channel status (`InvalidRunningStatus`).
- **Channel Messages:**
  - `0x90..0x9F` Note On: `vel > 0` → `MidiEventType::NoteOn`; `vel == 0` → normalized to `MidiEventType::NoteOff`.
  - `0x80..0x8F` Note Off → `MidiEventType::NoteOff`.
  - `0xB0..0xBF` Control Change: `cc == 64` → `MidiEventType::SustainPedal`; all other CCs (`!= 64`) are safely ignored and counted in `MidiFileStats::ignored_channel_events`.
  - Other channel messages (`0xA0`, `0xC0`, `0xD0`, `0xE0`): exact data-byte lengths (1 or 2) are consumed, validated `< 0x80`, and safely ignored.
- **Meta & SysEx:**
  - `0xFF 0x51 0x03 <3-byte BE>`: Set Tempo (`1..16777215` µs/quarter note; `0` rejected as `InvalidTempo`).
  - `0xFF 0x2F 0x00`: End-of-Track (required at end of every `MTrk`; missing EOT → `MissingEndOfTrack`).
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

- **Fixed output sample rate:** `48,000 Hz` (`kOfflineOutputSampleRate = 48000U`).
- **Exact rational conversion (zero floating-point drift):**
  - Within each tempo segment `(tempo_us, ppqn)`:
    - `num = 48000ULL * static_cast<std::uint64_t>(tempo_us)`
    - `den = 1000000ULL * static_cast<std::uint64_t>(ppqn)`
  - A portable C++20 128-bit unsigned helper (`u128_mul_add_divmod(delta_ticks, num, den, carried_remainder)`) computes exact integer frames and carries `remainder < den` across ticks and tempo segments.
  - This guarantees monotonic, drift-free, bit-exact tick-to-frame mapping on all platforms.
- **Duration limits:**
  - `kMaxRenderFrames = 48000ULL * 3600ULL` (1 hour = `172,800,000` frames).
  - `kMaxTailFrames = 48000ULL * 60ULL` (60 seconds = `2,880,000` frames).
- **End-of-Track (EOT) & Tail:**
  - `end_tick` = maximum `EndOfTrack` tick across all tracks; `end_frame = tick_to_frame(end_tick)`.
  - At `end_frame`, if `config.auto_all_notes_off_at_eot == true` (default), `VoiceEngine::all_notes_off()` is issued so held/sustained voices enter `Release`.
  - Rendering continues in blocks until `engine.active_voice_count() == 0` or `tail_frames == config.max_tail_frames`.

---

## 4. Sample Asset Preflight & Ownership (`include/kestrel/sample_bank.hpp`)

- **Path safety:** Every `zone.sample_path` is validated with `is_safe_relative_asset_path()` and resolved strictly under `asset_root` (rejecting any path that escapes `asset_root` -> `SampleBankErrorCode::UnsafeAssetPath`).
- **Deduplication & Offline Decode:** Shared `sample_path` strings are decoded **once** before rendering via KSE-002 `decode_wav_file(path, config.max_wav_file_bytes)` and indexed by `zone_index -> asset_index`.
- **Supported layouts:** Mono (`1` channel) and stereo (`2` channels) only (`> 2` channels -> `UnsupportedChannelCount`).
- **Memory budget:** Configurable `max_decoded_bytes` (default `512 MiB`). Tracks total `channel_count * frame_count * sizeof(float)` and aborts if exceeded (`MemoryBudgetExceeded`).
- **Metadata & bounds validation:**
  - If `zone.sample_rate`, `zone.channel_count`, or `zone.frame_count` is present in the manifest, it must match the decoded WAV metadata (`MetadataMismatch`).
  - `zone.sample_start < decoded_frames`, `effective_end = zone.sample_end.value_or(decoded_frames) <= decoded_frames`, `sample_start < effective_end`.
  - If `zone.loop.enabled`: `loop_start_frame >= sample_start`, `loop_end_frame <= effective_end`, `loop_start_frame < loop_end_frame`.

---

## 5. `VoiceEngine` Integration & Proposed Narrow KSE-004 Extension

### 5.1 Why `advance(1)` + Repeated `copy_active_snapshots` Is Rejected
Calling `advance(1)` and `copy_active_snapshots()` on every single sample (48,000 times/sec) would copy up to `max_voices` full `VoiceSnapshot` structs per sample (~3M struct copies/sec). Instead, KSE-005 uses a **block-oriented** render loop (default block size `128` frames, split only at exact MIDI event frames).

### 5.2 Proposed Narrow `VoiceEngine` Extension (Compatibility-Preserving)
During KSE-005 implementation (not modified before design acceptance), add two `noexcept`, allocation-free methods to `kestrel::VoiceEngine`:

```cpp
/// Returns the active VoiceId at slot_index, or 0 if inactive/out-of-range. O(1).
[[nodiscard]] VoiceId slot_voice_id(std::size_t slot_index) const noexcept;

/// Advances a single slot by out_levels.size() frames and writes the exact
/// per-sample envelope level (matching advance(1) sample-for-sample) into out_levels.
/// Writes 0.0F for any remaining frames after the voice transitions to Idle.
/// Returns false if slot_index is out of range or inactive at block start.
bool advance_slot_envelope(
    std::size_t slot_index,
    std::span<float> out_levels) noexcept;
```

- **Compatibility:** Existing `advance(std::uint64_t frames)` and all KSE-004 APIs remain 100% unchanged and continue to pass all KSE-004 tests.
- **Efficiency:** The renderer preallocates a single scratch buffer `std::vector<float> env_scratch(block_size)` (e.g. 512 bytes) once before rendering. For each slot `i`, it checks `slot_voice_id(i)` in `O(1)`; only when `id != cursor[i].voice_id` does it fetch `voice_snapshot_at_slot(i)` to initialize `SampleCursor[i]`.

---

## 6. Per-Voice `SampleCursor`, Pitch Tracking, Loops & Pan/Gain

- **Cursor initialization:** Triggered when `slot_voice_id(i) != cursor[i].voice_id` (covers both new notes and stolen slots):
  - `cursor.voice_id = id`
  - `cursor.position_frames = static_cast<double>(snap.zone.sample_start)`
  - `cursor.phase_increment = (static_cast<double>(asset.sample_rate) / 48000.0) * std::exp2((static_cast<double>(snap.zone.semitone_offset) + static_cast<double>(snap.zone.tuning_cents) / 100.0) / 12.0)`
  - `cursor.linear_gain = std::pow(10.0F, (snap.zone.zone_gain_db + snap.zone.group_gain_db) / 20.0F)`
  - `cursor.pan = std::clamp(snap.zone.zone_pan + snap.zone.group_pan, -1.0F, 1.0F)`
- **Interpolation (KSE-005 baseline):** Linear interpolation between `idx0 = floor(pos)` and `idx1 = idx0 + 1` (clamped or wrapped at `loop_end_frame` -> `loop_start_frame`; `0.0F` beyond `effective_end - 1` when non-looping).
- **Loop & Release behavior:**
  - Loop wraps `while (pos >= loop_end)` -> `pos = loop_start + (pos - loop_end)` and continues looping during `Release` until the envelope reaches `Idle`.
  - Non-looping voices that reach `effective_end` output `0.0F` until their envelope reaches `Idle`.
- **Explicit Pan Policy (no Kontakt parity claimed):**
  - **Mono source:** Constant-power pan: `angle = (pan + 1.0) * (pi / 4.0)`, `L = s * cos(angle)`, `R = s * sin(angle)`.
  - **Stereo source:** Linear balance (unity at `pan == 0.0`): `L = sL * std::min(1.0F, 1.0F - pan)`, `R = sR * std::min(1.0F, 1.0F + pan)`.
- **Accumulation & Clipping:** Summed deterministically in ascending `slot_index` order (`0..max_voices-1`) into stereo float output. No implicit limiter/compressor in KSE-005; out-of-range samples (`|x| > 1.0F`) are preserved in float output and counted in `RenderReport::clipped_sample_count`.

---

## 7. Output WAV Format & File Writer (`include/kestrel/wav_writer.hpp`)

- **Format:** Little-endian `RIFF`/`WAVE`, `WAVE_FORMAT_IEEE_FLOAT` (`0x0003`), `2` channels, `48,000 Hz`, `32-bit` float (`block_align = 8`, `byte_rate = 384,000`), round-trip verified with KSE-002 `decode_wav_file()`.
- **Bounds & Cleanup:** Checks `12 + 24 + 8 + frames * 8 <= UINT32_MAX` before writing; removes any partial output file on write failure (`RenderErrorCode::OutputWriteFailed`).

---

## 8. Public API Signatures (`include/kestrel/offline_renderer.hpp`, `audio_analysis.hpp`)

```cpp
// midi_file.hpp
enum class MidiEventType : std::uint8_t { NoteOn = 0, NoteOff, SustainPedal };
enum class MidiErrorCode : std::uint8_t {
    None = 0, IoError, FileTooLarge, InvalidHeader, UnsupportedFormat,
    UnsupportedTimeDivision, TruncatedChunk, InvalidVlq, InvalidRunningStatus,
    InvalidMidiData, InvalidTempo, MissingEndOfTrack, TooManyTracks,
    TooManyEvents, PayloadTooLarge, TickOverflow,
};
struct MidiLoadResult { /* std::optional<MidiSequence>, MidiFileStats, MidiError */ };
[[nodiscard]] MidiLoadResult parse_midi_bytes(std::span<const std::uint8_t> bytes);
[[nodiscard]] MidiLoadResult load_midi_file(const std::filesystem::path& path);

// sample_bank.hpp
enum class SampleBankErrorCode : std::uint8_t {
    None = 0, UnsafeAssetPath, WavLoadFailed, UnsupportedChannelCount,
    MemoryBudgetExceeded, MetadataMismatch, InvalidSampleBounds,
};
struct SampleBankConfig {
    std::size_t max_wav_file_bytes{256ULL * 1024ULL * 1024ULL};
    std::size_t max_decoded_bytes{512ULL * 1024ULL * 1024ULL};
};
[[nodiscard]] SampleBankLoadResult load_sample_bank(
    const InstrumentManifest& manifest,
    const std::filesystem::path& asset_root,
    const SampleBankConfig& config = {});

// offline_renderer.hpp
enum class RenderErrorCode : std::uint8_t {
    None = 0, EngineCreateFailed, SelectorBuildFailed, DurationLimitExceeded,
    OutputTooLarge, OutputWriteFailed,
};
struct OfflineRenderConfig {
    std::size_t block_size{128U};
    std::uint64_t max_render_frames{48000ULL * 3600ULL};
    std::uint64_t max_tail_frames{48000ULL * 60ULL};
    bool auto_all_notes_off_at_eot{true};
    VoiceEngineConfig voice_config{};
};
[[nodiscard]] OfflineRenderResult render_midi_to_buffer(
    const InstrumentManifest& manifest,
    const SampleBank& samples,
    const MidiSequence& midi,
    const OfflineRenderConfig& config = {});
[[nodiscard]] OfflineRenderFileResult render_midi_to_wav_file(
    const InstrumentManifest& manifest,
    const SampleBank& samples,
    const MidiSequence& midi,
    const std::filesystem::path& output_wav_path,
    const OfflineRenderConfig& config = {});

// audio_analysis.hpp (offline analysis only)
struct SpectralBandReport { float low_hz; float high_hz; float energy_dbfs; };
struct RenderAnalysisReport {
    std::uint32_t sample_rate{48000U};
    std::uint16_t channel_count{2U};
    std::uint64_t frame_count{0U};
    double duration_seconds{0.0};
    float peak_linear{0.0F};
    float peak_dbfs{-144.0F};
    float rms_linear{0.0F};
    float rms_dbfs{-144.0F};
    float crest_factor_db{0.0F};
    std::uint64_t clipped_sample_count{0U};
    double spectral_centroid_hz{0.0};
    std::array<SpectralBandReport, 6> bands{}; // 20-80, 80-250, 250-1k, 1k-4k, 4k-12k, 12k-24k Hz
};
[[nodiscard]] RenderAnalysisReport analyze_audio_buffer(const AudioBuffer& buffer);
```

- **Spectral Analysis Method:** Pure C++20 Radix-2 Cooley-Tukey FFT (`N = 4096`, hop `= 2048`, Hann window) averaged over complete frames on the stereo mid signal `(L + R) * 0.5F` (with per-channel peak/RMS checks available). Strictly offline analysis, never playback DSP.

---

## 9. Golden Reference & Validation Plan

1. **SMF Parser Tests (`tests/midi_file_tests.cpp`):** Format 0/1 valid, Format 2 & SMPTE rejected, 4-byte VLQ & overflow, running status, Note-On vel 0 -> Note-Off, ignored CCs & other channel messages, tempo changes & same-tick conflict resolution, cross-track same-tick ordering (`Sustain -> NoteOff -> NoteOn`), missing EOT, truncated/oversized inputs.
2. **Sample Bank & Preflight Tests (`tests/sample_bank_tests.cpp`):** Path traversal rejection, deduplication, >2 channel rejection, memory budget enforcement, manifest-vs-WAV metadata mismatch, sample/loop bounds validation.
3. **Offline Renderer & Golden Tests (`tests/offline_renderer_tests.cpp`):**
   - Synthetic fixtures only: impulse/ramp, mono-to-stereo pan, stereo unity, pitch/root-key (`+12` semitones = `2x` phase increment), velocity-zone selection, note-off/release envelope alignment, CC64 sustain deferral, overlapping polyphony, one-shot Release articulation, forward loop wrap, tempo-change timing, cross-track same-tick ordering, EOT tail completion.
   - Output WAV round-trip via KSE-002 `decode_wav_file()` verifying `48,000 Hz`, `2` channels, `Float32`.
   - Repeat-render determinism: bit-exact (`0.0F` max difference) across repeated runs.
   - Spectral & loudness sanity: `analyze_audio_buffer` on synthetic sine waves (verifying peak/RMS/crest factor and dominant spectral band/centroid within `±15 Hz`).
4. **Build Gates:** Clean Windows Release configure/build/CTest and Linux GitHub Actions CI with zero warnings/errors.

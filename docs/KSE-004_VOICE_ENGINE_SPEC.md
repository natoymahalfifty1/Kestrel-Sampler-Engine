# KSE-004 Polyphonic Voice Engine & Note Lifecycle Specification

**Status:** Revised Proposal (Design Only — awaiting independent review and acceptance)  
**Tracking Issue:** #4  
**Base Commit:** `b6f18045f417d5fa3222311696dc52a2085a744a`  

---

## 1. Purpose, Scope & Non-Goals

KSE-004 defines a portable, deterministic, real-time-safe polyphonic voice lifecycle manager (`VoiceEngine`) that consumes validated zone selections from KSE-003 (`ZoneSelector`).

**In scope:**
- Preallocated fixed-size voice pool with configurable maximum polyphony.
- Unique nonzero monotonic `VoiceId` identity (no reuse, no silent wraparound).
- Repeated same-pitch `note_on` handling and deterministic FIFO `note_off` matching per MIDI channel.
- Per-channel sustain pedal (CC64) deferral and two-pass pedal-up release.
- Sample-rate-aware, block-partition-independent linear ADSR envelope with `O(1)`-per-voice frame-delta advancement.
- Deterministic voice-stealing total order.
- `channel_all_notes_off`, `all_notes_off`, and immediate `panic`.
- Explicit articulation rules for `Normal`, `Damper`, and `Release` (with preselected Release zones at `note_on`).
- Allocation-free snapshot inspection APIs with explicit single-thread ownership.

**Explicit non-goals:**
- Sample decoding, disk streaming, or sample cache management.
- Audio waveform rendering, interpolation, resampling, or DSP effects.
- De-clicking crossfades on stolen voices (deferred to renderer milestones).
- Live MIDI device I/O, WASAPI/Oboe/Android backends, or UI.
- `RoundRobin` cycling state machine (explicitly rejected by KSE-004 rather than silently remapped).

---

## 2. Complete Public API Design (`include/kestrel/voice_engine.hpp`)

```cpp
#pragma once

#include "kestrel/instrument_manifest.hpp"
#include "kestrel/zone_selector.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kestrel {

inline constexpr std::size_t kMidiChannelCount = 16U;
inline constexpr std::size_t kDefaultMaxVoices = 64U;
inline constexpr std::size_t kMaxConfiguredVoices = 512U;
inline constexpr double kMinVoiceSampleRate = 1.0;
inline constexpr double kMaxVoiceSampleRate = 384000.0;
inline constexpr float kMaxEnvelopeStageMs = 600000.0F; // 10 minutes
inline constexpr std::uint64_t kMaxEnvelopeStageSamples = 230400000ULL; // 600s * 384kHz

using VoiceId = std::uint64_t; // 0 is reserved as invalid/empty sentinel

enum class EnvelopeStage : std::uint8_t {
    Idle = 0,
    Attack,
    Decay,
    Sustain,
    Release,
};

enum class VoiceEngineErrorCode : std::uint8_t {
    None = 0,
    InvalidSampleRate,
    InvalidMaxVoices,
    InvalidEnvelopeParameters,
};

enum class VoiceEventStatus : std::uint8_t {
    Ok = 0,
    InvalidInput,
    NoZoneMatch,
    AmbiguousZone,
    VoiceIdExhausted,
};

struct EnvelopeParameters final {
    float attack_ms{0.0F};     // finite, [0.0, kMaxEnvelopeStageMs]
    float decay_ms{0.0F};      // finite, [0.0, kMaxEnvelopeStageMs]
    float sustain_level{1.0F}; // finite, [0.0, 1.0]
    float release_ms{10.0F};   // finite, [0.0, kMaxEnvelopeStageMs]
};

struct VoiceEngineConfig final {
    double sample_rate{48000.0};                  // finite, [kMinVoiceSampleRate, kMaxVoiceSampleRate]
    std::size_t max_voices{kDefaultMaxVoices};    // [1, kMaxConfiguredVoices]
    EnvelopeParameters default_envelope{};
    bool use_damper_when_sustain_down{false};
    bool trigger_release_articulation{false};
    EnvelopeParameters release_articulation_envelope{};
};

struct VoiceEngineError final {
    VoiceEngineErrorCode code{VoiceEngineErrorCode::None};
    std::string message;
};

/// Bounded, trivially copyable snapshot of zone/group metadata.
/// Contains NO strings, NO filesystem paths, and NO raw pointers or references.
struct VoiceZoneSnapshot final {
    std::size_t zone_index{0U};
    std::size_t group_index{0U};
    std::uint8_t root_key{60U};
    std::int16_t semitone_offset{0};
    float zone_gain_db{0.0F};
    float group_gain_db{0.0F};
    float tuning_cents{0.0F};
    float zone_pan{0.0F};
    float group_pan{0.0F};
    ArticulationType articulation{ArticulationType::Normal};
    bool has_sample_rate{false};
    std::uint32_t sample_rate{0U};
    bool has_channel_count{false};
    std::uint16_t channel_count{0U};
    bool has_frame_count{false};
    std::uint64_t frame_count{0U};
    std::uint64_t sample_start{0U};
    bool has_sample_end{false};
    std::uint64_t sample_end{0U};
    bool loop_enabled{false};
    std::uint64_t loop_start_frame{0U};
    std::uint64_t loop_end_frame{0U};
};

struct VoiceStealInfo final {
    VoiceId stolen_voice_id{0U};
    std::uint8_t channel{0U};
    std::uint8_t midi_key{0U};
};

struct NoteOnResult final {
    VoiceEventStatus status{VoiceEventStatus::Ok};
    VoiceId voice_id{0U};
    std::size_t slot_index{0U};
    std::optional<VoiceStealInfo> stolen;
    /// Populated when trigger_release_articulation is enabled for Normal/Damper note-on.
    /// Non-Matched outcomes suppress the auxiliary Release voice without failing note_on.
    std::optional<ZoneSelectionStatus> release_zone_status;
};

struct NoteOffResult final {
    VoiceEventStatus status{VoiceEventStatus::Ok};
    VoiceId released_voice_id{0U};
    bool deferred_by_sustain{false};
    std::optional<VoiceId> release_trigger_voice_id;
    std::optional<VoiceStealInfo> release_trigger_stolen;
    bool release_trigger_id_exhausted{false};
};

struct SustainResult final {
    VoiceEventStatus status{VoiceEventStatus::Ok};
    std::size_t released_count{0U};
    std::size_t release_trigger_spawned_count{0U};
    bool release_trigger_id_exhausted{false};
};

struct AllNotesOffResult final {
    VoiceEventStatus status{VoiceEventStatus::Ok};
    std::size_t affected_count{0U};
};

struct VoiceSnapshot final {
    bool active{false};
    VoiceId voice_id{0U};
    std::size_t slot_index{0U};
    std::uint8_t channel{0U};
    std::uint8_t midi_key{0U};
    std::uint8_t note_on_velocity{0U};
    bool sustain_deferred{false};
    bool has_release_zone{false};
    EnvelopeStage stage{EnvelopeStage::Idle};
    float envelope_level{0.0F};
    VoiceZoneSnapshot zone{};
};

struct VoiceEngineCreateResult;

class VoiceEngine final {
public:
    /// Off-RT factory. Allocates the fixed voice pool once and validates config.
    [[nodiscard]] static VoiceEngineCreateResult create(const VoiceEngineConfig& config);

    /// Real-time safe (no allocation, no locks, bounded O(zones_at_key + max_voices)).
    [[nodiscard]] NoteOnResult note_on(
        const ZoneSelector& selector,
        std::uint8_t channel,
        std::uint8_t midi_key,
        std::uint8_t midi_velocity,
        std::optional<ArticulationType> articulation_override = std::nullopt) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] NoteOffResult note_off(
        std::uint8_t channel,
        std::uint8_t midi_key,
        std::uint8_t release_velocity = 0U) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] SustainResult set_sustain(
        std::uint8_t channel,
        std::uint8_t cc64_value) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] AllNotesOffResult channel_all_notes_off(std::uint8_t channel) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] std::size_t all_notes_off() noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] std::size_t panic() noexcept;

    /// Real-time safe (no allocation, no locks, strictly O(max_voices) regardless of frames).
    void advance(std::uint64_t frames) noexcept;

    // Single-threaded, allocation-free, noexcept inspection APIs:
    [[nodiscard]] std::size_t max_voices() const noexcept;
    [[nodiscard]] std::size_t active_voice_count() const noexcept;
    [[nodiscard]] std::size_t sustain_pending_count() const noexcept;
    [[nodiscard]] bool is_sustain_down(std::uint8_t channel) const noexcept;
    [[nodiscard]] std::optional<VoiceSnapshot> voice_snapshot_by_id(VoiceId id) const noexcept;
    [[nodiscard]] std::optional<VoiceSnapshot> voice_snapshot_at_slot(std::size_t slot_index) const noexcept;
    [[nodiscard]] std::size_t copy_active_snapshots(std::span<VoiceSnapshot> out) const noexcept;
};

struct VoiceEngineCreateResult final {
    std::optional<VoiceEngine> engine;
    VoiceEngineError error;

    [[nodiscard]] bool ok() const noexcept { return engine.has_value(); }
};

} // namespace kestrel
```

---

## 3. Resolution of Required Design Decisions

### 3.1 Release-Articulation Trigger Contract
- **Preselection at `note_on`:** When `config.trigger_release_articulation == true` and the resolved `note_on` articulation is `Normal` or `Damper`, `note_on` synchronously performs:
  `selector.select(midi_key, midi_velocity, ArticulationType::Release)`
  using the **original `note_on` velocity (`1..127`)**.
- **Storage:** If that lookup returns `ZoneSelectionStatus::Matched`, its `VoiceZoneSnapshot` is copied into the voice slot's `release_zone` (`has_release_zone = true`).
- **Missing or ambiguous Release zone:** If the lookup returns `NoMatch`, `Ambiguous`, or `InvalidInput`, the auxiliary Release voice is **suppressed** (`has_release_zone = false`), the status is recorded in `NoteOnResult::release_zone_status`, and the main voice still triggers normally and enters its normal Release envelope on `note_off` / pedal-up.
- **No selector needed after `note_on`:** Neither `note_off()` nor `set_sustain()` accepts or retains a `ZoneSelector` pointer. Zero velocity-0 ambiguity occurs because the lookup velocity is always the original positive `note_on_velocity`.
- **Non-recursion & note-off exclusion:** Any voice whose `zone.articulation == ArticulationType::Release` (whether spawned from `note_on` override or auxiliary release trigger):
  - Always has `has_release_zone = false` (never triggers another Release voice).
  - Always uses `config.release_articulation_envelope`.
  - Is excluded from `note_off` candidate matching (a subsequent `note_off` cannot release or defer it).

### 3.2 Voice-Zone Snapshot & Lifetime Contract
- `VoiceZoneSnapshot` (listed field-by-field in Section 2) copies only bounded scalar/enum values.
- `std::optional` metadata from `ZoneDefinition` (`sample_rate`, `channel_count`, `frame_count`, `sample_end`) is flattened into explicit `bool has_*` + value fields.
- **Explicitly excluded:** `id`, `group_id`, `name`, `output_bus`, `sample_path`, `sha256` (all `std::string`), filesystem paths, and all raw pointers/references (`const ZoneDefinition*`, `const GroupDefinition*`, `const ZoneSelector*`).
- **Synchronous copy lifetime rule:** The caller must guarantee that the `ZoneSelector` passed to `note_on()` and the `SelectedZone` pointers it returns remain valid and unmoved for the synchronous duration of `note_on()`. No pointer or reference survives after `note_on()` returns; destroying, moving, or replacing `ZoneSelector` / `InstrumentManifest` afterwards cannot create dangling pointers.

### 3.3 ADSR Sample-Count & Exact Boundary Rules
- **Valid ranges (checked in `VoiceEngine::create()`):**
  - `sample_rate`: finite, `[1.0, 384000.0]`.
  - `attack_ms`, `decay_ms`, `release_ms`: finite, `[0.0F, 600000.0F]`.
  - `sustain_level`: finite, `[0.0F, 1.0F]`.
- **Milliseconds-to-samples conversion (computed once at `create()`):**
  ```cpp
  stage_samples = (duration_ms == 0.0F)
      ? 0ULL
      : static_cast<std::uint64_t>(std::llround(
            static_cast<double>(duration_ms) * 0.001 * sample_rate));
  ```
  If `stage_samples > kMaxEnvelopeStageSamples` (`230,400,000`), `create()` fails with `VoiceEngineErrorCode::InvalidEnvelopeParameters`.
- **Exact stage start/interior/end values (`pos = stage_sample_pos`, `dur = stage_samples`):**
  - **On trigger (`note_on`):** `pos = 0`.
    - If `attack_samples > 0`: enter `Attack`, `level = 0.0F`.
    - Else if `decay_samples > 0`: enter `Decay`, `level = 1.0F`.
    - Else: enter `Sustain`, `level = sustain_level`.
  - **`Attack` (`dur > 0`):** start `0.0F`; for `0 < pos < dur`, `level = static_cast<float>(static_cast<double>(pos) / static_cast<double>(dur))`; at `pos == dur`, reset `pos = 0` and transition: if `decay_samples > 0` -> `Decay` (`level = 1.0F`), else -> `Sustain` (`level = sustain_level`).
  - **`Decay` (`dur > 0`):** start `1.0F`; for `0 < pos < dur`, `level = static_cast<float>(1.0 + (static_cast<double>(sustain_level) - 1.0) * (static_cast<double>(pos) / static_cast<double>(dur)))`; at `pos == dur`, reset `pos = 0` and transition to `Sustain` (`level = sustain_level`).
  - **`Sustain`:** constant `level = sustain_level`.
  - **On release trigger:** capture `release_start_level = level`, `pos = 0`.
    - If `release_samples == 0`: immediately set `level = 0.0F`, `stage = Idle`, `active = false`, `sustain_deferred = false`.
    - Else: enter `Release` (level remains `release_start_level` until frames advance).
  - **`Release` (`dur > 0`):** start `release_start_level`; for `0 < pos < dur`, `level = static_cast<float>(static_cast<double>(release_start_level) * (1.0 - static_cast<double>(pos) / static_cast<double>(dur)))`; at `pos == dur`, set `level = 0.0F`, `stage = Idle`, `active = false`, `sustain_deferred = false`.
  - **`Idle`:** `level = 0.0F`, slot is free.
- **Result:** All levels are guaranteed finite and within `[0.0F, 1.0F]`.

### 3.4 Bounded `advance(std::uint64_t frames)`
- `advance(frames)` consumes `remaining = frames` per active voice using **integer stage subtraction**, never looping once per frame:
  - At each active stage (`Attack`, `Decay`, `Release`), compute `stage_remaining = stage_samples - stage_sample_pos` (guaranteed no underflow since `stage_sample_pos < stage_samples`).
  - If `remaining < stage_remaining`: add `remaining` to `stage_sample_pos`, recompute `level`, set `remaining = 0`.
  - Else: subtract `stage_remaining` from `remaining`, transition to the next stage with `stage_sample_pos = 0` (chaining directly through `Decay -> Sustain` or `Release -> Idle`).
  - `Sustain` and `Idle` absorb any remaining frames immediately.
- **Hard bound:** At most 3 stage transitions per voice regardless of `frames` (even for `frames == UINT64_MAX`, with zero integer overflow). Total complexity is strictly **`O(max_voices)`**.
- **Block-partition determinism:** `advance(a); advance(b)` produces bit-identical stage, `stage_sample_pos`, and `envelope_level` to `advance(a + b)` for all `a, b >= 0`.

### 3.5 Snapshot & Thread-Affinity Contract
- **Zero-allocation snapshots:** No snapshot method returns a `std::vector`. Callers use either single-voice lookup (`voice_snapshot_by_id`, `voice_snapshot_at_slot`) or caller-provided storage (`copy_active_snapshots(std::span<VoiceSnapshot> out)`).
- **Thread affinity:** `VoiceEngine` is **single-owner, not concurrently thread-safe**. All mutating methods and snapshot reads must run on the single owning event/audio thread (or under external synchronization provided by the host). "Lock-free" means `VoiceEngine` contains no internal mutexes or blocking waits; concurrent unsynchronized calls are unsupported and forbidden.

### 3.6 Deterministic Identity & Counter Exhaustion
- **Single monotonic counter:** Both `start_sequence` and slot `generation` are omitted in favor of the single unique monotonic `VoiceId` (`std::uint64_t`, initialized to `1U`, `0U` invalid).
- **Overflow policy:** Before allocating a voice, check `if (next_voice_id_ == std::numeric_limits<std::uint64_t>::max())` -> refuse allocation and return `VoiceEventStatus::VoiceIdExhausted` without stealing or mutating existing voices.
- **`panic()` policy:** `panic()` clears all voices and sustain flags but **never** resets `next_voice_id_`. Previously issued `VoiceId` values are never reused for the lifetime of the `VoiceEngine`.

### 3.7 Articulation Policy Boundaries
- **Observed vs. engine policy:** Separate `Normal`, `Damper`, and `Release` groups are observed requirements from `docs/FORENSIC_FINDINGS.md` and `docs/KSP_BEHAVIOR_MAP.md`. Exact Kontakt/KSP trigger rules are not inferred or copied.
- **`use_damper_when_sustain_down` (default `false`):** Affects **only new `note_on` events** received while `sustain_down[channel] == true`. It never modifies existing sounding voices.
- **`articulation_override` precedence:**
  1. If `articulation_override.has_value()`:
     - Allowed: `Normal`, `Damper`, `Release`.
     - Rejected with `VoiceEventStatus::InvalidInput`: `RoundRobin` and any unsupported/cast enum value (never silently mapped to `Normal`).
  2. Else if `config.use_damper_when_sustain_down && sustain_down[channel]`: use `Damper`.
  3. Else: use `Normal`.

### 3.8 Voice-Steal Comparison & Release-Trigger Ordering
- **Steal total order (lower key = stolen first):**
  1. Tier 0: `stage == EnvelopeStage::Release`
  2. Tier 1: `sustain_deferred == true`
  3. Tier 2: held (`Attack`, `Decay`, `Sustain`)
  4. Within tier: lowest `envelope_level` (defensive guard: treat any non-finite value as `0.0F` so ordering remains strict weak).
  5. Tie-break: smallest `voice_id` (strictly unique).
- **Failed `note_on` lookups:** `InvalidInput`, `NoZoneMatch`, `AmbiguousZone`, and `VoiceIdExhausted` never steal a voice or mutate state.
- **Exact order of operations for `note_off` with `trigger_release_articulation`:**
  1. Transition the matched main voice to `Release` (or immediately `Idle` if `release_samples == 0`, freeing its slot).
  2. If `main_voice.has_release_zone == true`:
     - If `next_voice_id_ == UINT64_MAX`, set `release_trigger_id_exhausted = true` and skip spawning (main voice stays released).
     - Otherwise, acquire a free (`Idle`) slot (reusing the main voice's slot if `release_samples == 0`).
     - If the pool is full, run the exact same uniform steal rule across all slots (no special-casing) and record `release_trigger_stolen`.
     - Initialize the new `Release` voice with `config.release_articulation_envelope`, `has_release_zone = false`, and the copied `release_zone` snapshot.
- **Exact order of operations for `set_sustain` pedal-up (`true -> false`):**
  - **Pass 1 (slots `0..max_voices-1` ascending):** For every active voice on `channel` with `sustain_deferred == true`, clear `sustain_deferred`, set `pending_release_spawn = voice.has_release_zone` (saving its `release_zone` snapshot in-place or via a preallocated `std::vector<PendingRelease>` sized to `max_voices` during `create()`!), and transition the voice to `Release` (or `Idle` if `release_samples == 0`).
  - **Pass 2 (index `0..pending_count-1` ascending):** For each saved `PendingRelease` entry, attempt to spawn the auxiliary `Release` voice using the exact same ID-exhaustion and uniform free-slot/steal rules above.
  - Because `pending_releases_` is preallocated to `max_voices` in `VoiceEngine::create()`, two-pass pedal-up performs **zero heap allocations** and prevents a spawned Release voice in slot `j > i` from overwriting an unprocessed deferred voice's metadata!

---

## 4. Exact Bounded-Work & Real-Time Safety Summary

- All heap allocation occurs once in `VoiceEngine::create()` (`voices_` and `pending_releases_`, each sized to `max_voices`).
- All event, advance, and snapshot methods are `noexcept`, lock-free (no internal mutexes), allocation-free, I/O-free, and exception-free.
- Worst-case time bounds:
  - `note_on`: `O(zones_at_key + max_voices)`
  - `note_off`: `O(max_voices)`
  - `set_sustain`: `O(max_voices)`
  - `channel_all_notes_off` / `all_notes_off` / `panic`: `O(max_voices)`
  - `advance(frames)`: **`O(max_voices)`** (at most 3 stage transitions per voice, independent of `frames`)
  - `copy_active_snapshots` / `voice_snapshot_by_id`: `O(max_voices)`
  - `voice_snapshot_at_slot`: `O(1)`
- Verification plan: unit tests will include a test-binary-local scoped `operator new`/`delete` allocation counter proving `0` allocations across every real-time method.

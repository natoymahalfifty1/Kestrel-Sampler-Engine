# KSE-004 Polyphonic Voice Engine & Note Lifecycle Specification

**Status:** Revised Proposal v4 (Design Only — awaiting independent review and acceptance)  
**Tracking Issue:** #4  
**Base Commit:** `b6f18045f417d5fa3222311696dc52a2085a744a`  

---

## 1. Purpose, Scope & Non-Goals

KSE-004 defines a portable, deterministic, real-time-safe polyphonic voice lifecycle manager (`VoiceEngine`) that consumes validated zone selections from KSE-003 (`ZoneSelector`).

**In scope:**
- Preallocated fixed-size voice pool with configurable maximum polyphony.
- Unique nonzero monotonic `VoiceId` identity covering the full `1..UINT64_MAX` range (no reuse, no silent wraparound).
- Repeated same-pitch `note_on` handling and deterministic FIFO `note_off` matching per MIDI channel.
- Strict MIDI input validation (`channel`, `key`, `velocity`, `cc64`).
- Per-channel sustain pedal (CC64) deferral and two-pass pedal-up release.
- Sample-rate-aware, block-partition-independent linear ADSR envelope with `O(1)`-per-voice frame-delta advancement.
- Deterministic voice-stealing total order.
- Explicit `channel_all_notes_off`, `all_notes_off`, and immediate `panic` contracts.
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

using VoiceId = std::uint64_t; // 0 is reserved as invalid/empty sentinel; valid IDs are 1..UINT64_MAX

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

/// Dedicated finite one-shot envelope for internally spawned auxiliary Release voices.
/// Never enters Decay or Sustain; guaranteed to reach Idle without a MIDI note_off.
struct OneShotEnvelopeParameters final {
    float attack_ms{0.0F};   // finite, [0.0, kMaxEnvelopeStageMs]
    float release_ms{10.0F}; // finite, [0.0, kMaxEnvelopeStageMs]
};

struct VoiceEngineConfig final {
    double sample_rate{48000.0};                  // finite, [kMinVoiceSampleRate, kMaxVoiceSampleRate]
    std::size_t max_voices{kDefaultMaxVoices};    // [1, kMaxConfiguredVoices]
    EnvelopeParameters default_envelope{};
    bool use_damper_when_sustain_down{false};
    bool trigger_release_articulation{false};
    OneShotEnvelopeParameters release_articulation_envelope{};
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
    /// 0 when no matching held voice existed (successful idempotent no-op).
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
    bool is_one_shot{false};
    EnvelopeStage stage{EnvelopeStage::Idle};
    float envelope_level{0.0F};
    VoiceZoneSnapshot zone{};
};

/// Internal bounded POD record stored in preallocated pending_releases_ during pedal-up
/// and passed directly to the shared spawn helper for both note_off() and set_sustain().
struct PendingRelease final {
    std::uint8_t channel{0U};
    std::uint8_t midi_key{0U};
    std::uint8_t note_on_velocity{0U};
    VoiceZoneSnapshot release_zone{};
};

struct VoiceEngineCreateResult;

class VoiceEngine final {
public:
    /// Off-RT factory. Allocates the fixed voice and pending-release pools once and validates config.
    [[nodiscard]] static VoiceEngineCreateResult create(const VoiceEngineConfig& config);

    /// Real-time safe (no allocation, no locks, bounded O(zones_at_key + max_voices)).
    [[nodiscard]] NoteOnResult note_on(
        const ZoneSelector& selector,
        std::uint8_t channel,
        std::uint8_t midi_key,
        std::uint8_t midi_velocity,
        std::optional<ArticulationType> articulation_override = std::nullopt) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    /// Release-articulation lookup uses the original note_on velocity preselected at note_on;
    /// therefore release_velocity is intentionally omitted from KSE-004 note_off().
    [[nodiscard]] NoteOffResult note_off(
        std::uint8_t channel,
        std::uint8_t midi_key) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    [[nodiscard]] SustainResult set_sustain(
        std::uint8_t channel,
        std::uint8_t cc64_value) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    /// Does NOT spawn auxiliary Release-articulation voices.
    [[nodiscard]] AllNotesOffResult channel_all_notes_off(std::uint8_t channel) noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    /// Does NOT spawn auxiliary Release-articulation voices.
    [[nodiscard]] std::size_t all_notes_off() noexcept;

    /// Real-time safe (no allocation, no locks, bounded O(max_voices)).
    /// Immediately clears all slots and sustain flags without spawning Release voices
    /// and without resetting VoiceId exhaustion state.
    [[nodiscard]] std::size_t panic() noexcept;

    /// Real-time safe (no allocation, no locks, strictly O(max_voices) regardless of frames).
    void advance(std::uint64_t frames) noexcept;

    // Single-threaded, allocation-free, noexcept inspection APIs:
    [[nodiscard]] std::size_t max_voices() const noexcept;
    [[nodiscard]] std::size_t active_voice_count() const noexcept;
    [[nodiscard]] std::size_t sustain_pending_count() const noexcept;
    /// Returns false if channel >= kMidiChannelCount (no out-of-bounds read).
    [[nodiscard]] bool is_sustain_down(std::uint8_t channel) const noexcept;
    [[nodiscard]] std::optional<VoiceSnapshot> voice_snapshot_by_id(VoiceId id) const noexcept;
    [[nodiscard]] std::optional<VoiceSnapshot> voice_snapshot_at_slot(std::size_t slot_index) const noexcept;
    /// Scans slots 0..max_voices-1 ascending and copies active voices into out
    /// until all slots are visited or out.size() is reached. Returns number copied.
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

## 3. Exact Behavioral Contracts & Edge Cases

### 3.1 MIDI Input Validation & CC64 Sustain Semantics
- **Valid input ranges:**
  - `channel`: `0..15` (`channel >= 16` returns `VoiceEventStatus::InvalidInput`).
  - `midi_key`: `0..127` (`midi_key > 127` returns `VoiceEventStatus::InvalidInput`).
  - `midi_velocity` (`note_on`): `1..127` (`0` or `> 127` returns `VoiceEventStatus::InvalidInput`).
  - `cc64_value` (`set_sustain`): `0..127` (`> 127` returns `VoiceEventStatus::InvalidInput`).
- **Invalid `is_sustain_down(channel)`:** Returns `false` for `channel >= 16`.
- **CC64 threshold & state transitions:**
  - Initial state: `sustain_down[0..15] = false` (pedal up).
  - `cc64_value >= 64` -> pedal **down** (`true`).
  - `cc64_value <= 63` -> pedal **up** (`false`).
  - `false -> true`: sets `sustain_down[ch] = true`; returns `SustainResult{Ok, 0, 0, false}`.
  - `true -> true`: idempotent no-op; returns `SustainResult{Ok, 0, 0, false}`.
  - `false -> false`: idempotent no-op; returns `SustainResult{Ok, 0, 0, false}`.
  - `true -> false`: sets `sustain_down[ch] = false` and performs the two-pass pedal-up release on deferred voices belonging to `channel` only (other channels are untouched).
- **Edge-case example:**
  - Pedal down (`cc64 = 64`), `note_on(ch=0, key=60, vel=80)` -> Voice 1.
  - `note_off(ch=0, key=60)` -> Voice 1 becomes `sustain_deferred = true` (no Release yet).
  - Repeated `set_sustain(ch=0, 127)` -> no-op, Voice 1 stays deferred.
  - `set_sustain(ch=0, 63)` -> pedal-up releases Voice 1 (and spawns its preselected Release voice if enabled).
  - Repeated `set_sustain(ch=0, 0)` -> no-op, does not spawn a duplicate Release voice.

### 3.2 VoiceId Identity & Exhaustion (Full `1..UINT64_MAX` Range)
- `VoiceEngine` maintains two fields:
  - `VoiceId next_voice_id_{1U};` (`0U` is reserved as invalid/empty sentinel).
  - `bool voice_id_exhausted_{false};`
- Usable ID range is the **full** `[1, UINT64_MAX]`.
- Allocation helper (used identically for ordinary `note_on` and auxiliary Release-voice creation):
  ```cpp
  VoiceId allocate_voice_id() noexcept {
      if (voice_id_exhausted_) {
          return 0U;
      }
      const VoiceId id = next_voice_id_;
      if (next_voice_id_ == std::numeric_limits<std::uint64_t>::max()) {
          voice_id_exhausted_ = true; // never increment/wrap
      } else {
          ++next_voice_id_;
      }
      return id;
  }
  ```
- **Edge-case example:**
  - If `next_voice_id_ == UINT64_MAX - 1` and `voice_id_exhausted_ == false`:
    1. Call 1 issues `UINT64_MAX - 1`; `next_voice_id_` becomes `UINT64_MAX`; `voice_id_exhausted_` stays `false`.
    2. Call 2 issues `UINT64_MAX`; `voice_id_exhausted_` becomes `true`; `next_voice_id_` stays `UINT64_MAX`.
    3. Call 3 fails with `VoiceEventStatus::VoiceIdExhausted` (ordinary `note_on` steals no voice and mutates no state; auxiliary Release trigger sets `release_trigger_id_exhausted = true` while the main voice remains released).
- `panic()` **never** resets `next_voice_id_` or `voice_id_exhausted_`.

### 3.3 Repeated Same-Pitch Notes & FIFO `note_off` Matching
- Repeated same-pitch `note_on(ch, key, vel)` always allocates a new independent voice (unless the pool is full and stealing triggers, or `VoiceId` is exhausted).
- **`note_off(channel, midi_key)` exact candidate predicate:**
  - `slot.active == true`
  - `slot.channel == channel`
  - `slot.midi_key == midi_key`
  - `slot.sustain_deferred == false`
  - `slot.stage != EnvelopeStage::Idle && slot.stage != EnvelopeStage::Release`
  - `slot.zone.articulation != ArticulationType::Release`
- **Selection rule:** Choose the candidate with the **smallest `slot.voice_id`** (FIFO — oldest creation order).
- **Unmatched `note_off`:** If no candidate matches, return `NoteOffResult{VoiceEventStatus::Ok, 0U, false, std::nullopt, std::nullopt, false}` (successful idempotent no-op).
- **`release_velocity`:** Intentionally omitted from KSE-004 `note_off()` because Release-articulation zones are preselected at `note_on` using the original positive `note_on` velocity (`1..127`).
- **Edge-case example:**
  - `note_on(0, 60, 50)` -> Voice 1; `note_on(0, 60, 90)` -> Voice 2.
  - `note_off(0, 60)` -> matches Voice 1 (smallest `VoiceId`); Voice 2 remains held.
  - `note_off(0, 60)` -> matches Voice 2.
  - `note_off(0, 60)` -> no candidate; returns `status = Ok`, `released_voice_id = 0`.

### 3.4 Release-Articulation Trigger & Finite One-Shot Lifecycle
- **Preselection at `note_on`:** When `config.trigger_release_articulation == true` and the resolved `note_on` articulation is `Normal` or `Damper`, `note_on` synchronously calls:
  `selector.select(midi_key, midi_velocity, ArticulationType::Release)`
  using the original positive `note_on` velocity (`1..127`).
- **Matched Release zone:** Copied into `slot.release_zone` (`slot.has_release_zone = true`).
- **Missing or ambiguous Release zone:** Sets `slot.has_release_zone = false`, records the selector status in `NoteOnResult::release_zone_status`, and suppresses only the auxiliary Release voice. The main voice still triggers and runs its normal Release envelope later.
- **No selector dependency after `note_on`:** Neither `note_off()` nor `set_sustain()` accepts or stores a `ZoneSelector*`.
- **Finite one-shot lifetime (never enters `Sustain`):**
  - Auxiliary Release voices use `OneShotEnvelopeParameters` (`attack_ms`, `release_ms`), converted once in `create()` to `attack_samples` and `release_samples` using the same `llround` rule and `kMaxEnvelopeStageSamples` cap (zero-after-rounding applies identically).
  - **On spawn:**
    - If `attack_samples > 0`: enter `Attack` (`pos = 0`, `level = 0.0F`, `is_one_shot = true`).
    - Else (`attack_samples == 0`, including zero-after-rounding): skip `Attack` immediately; if `release_samples > 0`, enter `Release` directly (`pos = 0`, `release_start_level = 1.0F`, `level = 1.0F`, `is_one_shot = true`); else (`release_samples == 0`) the one-shot has zero total duration and completes immediately without occupying a slot or consuming a `VoiceId` (`release_trigger_voice_id = std::nullopt`, `release_trigger_spawned_count` not incremented).
  - **One-shot `Attack` (`attack_samples > 0`):**
    - Start (`pos == 0`): `level = 0.0F`.
    - Interior (`0 < pos < attack_samples`): `level = static_cast<float>(static_cast<double>(pos) / static_cast<double>(attack_samples))`.
    - Completion (`pos == attack_samples`): `level` reaches `1.0F` before transitioning: if `release_samples > 0`, reset `pos = 0`, set `release_start_level = 1.0F`, `level = 1.0F`, and enter `Release`; else (`release_samples == 0`) immediately transition to `Idle` (`level = 0.0F`, `active = false`).
  - **One-shot `Release` (`release_samples > 0`):**
    - Start (`pos == 0`): `release_start_level = 1.0F`, `level = 1.0F`.
    - Interior (`0 < pos < release_samples`): `level = static_cast<float>(1.0 - static_cast<double>(pos) / static_cast<double>(release_samples))`.
    - Completion (`pos == release_samples`): `level = 0.0F`, `stage = Idle`, `active = false`.
  - **Large-frame `advance(frames)`:** At most **2** stage transitions (`Attack -> Release -> Idle`), overflow-safe even for `frames == UINT64_MAX`, with zero reliance on any sample renderer or MIDI `note_off`.
- **Non-recursion & note-off exclusion:** Auxiliary Release voices always have `zone.articulation == ArticulationType::Release`, `has_release_zone = false`, `is_one_shot = true`, and are excluded from `note_off` candidate matching.
- **Note on `channel_all_notes_off` / `all_notes_off` / `panic`:** One-shot Release voices already have a finite countdown, so `channel_all_notes_off` and `all_notes_off` leave them undisturbed (and they remain Tier 0 stealable). `panic()` immediately resets them to `Idle`.

### 3.5 Voice-Zone Snapshot & Lifetime Contract
- `VoiceZoneSnapshot` (listed field-by-field in Section 2) copies only bounded scalar/enum values; `std::optional` fields are flattened into explicit `bool has_*` + value fields.
- **Explicitly excluded:** `std::string` fields (`id`, `group_id`, `name`, `output_bus`, `sample_path`, `sha256`), filesystem paths, and all raw pointers/references (`const ZoneDefinition*`, `const GroupDefinition*`, `const ZoneSelector*`).
- **Lifetime rule:** `ZoneSelector` and its returned `SelectedZone` pointers must remain valid and unmoved for the synchronous duration of `note_on()`. No pointer survives after `note_on()` returns.

### 3.6 ADSR Sample-Count, Zero-After-Rounding & Exact Boundary Rules
- **Valid ranges (checked in `VoiceEngine::create()`):**
  - `sample_rate`: finite, `[1.0, 384000.0]`.
  - `attack_ms`, `decay_ms`, `release_ms`: finite, `[0.0F, 600000.0F]`.
  - `sustain_level`: finite, `[0.0F, 1.0F]`.
- **Conversion (computed once in `create()`):**
  ```cpp
  stage_samples = (duration_ms == 0.0F)
      ? 0ULL
      : static_cast<std::uint64_t>(std::llround(
            static_cast<double>(duration_ms) * 0.001 * sample_rate));
  ```
  If `stage_samples > kMaxEnvelopeStageSamples` (`230,400,000`), `create()` fails with `VoiceEngineErrorCode::InvalidEnvelopeParameters`.
- **Zero-after-rounding rule:** Any nonzero `duration_ms` that rounds to `stage_samples == 0ULL` (e.g., `attack_ms = 0.1F` at `sample_rate = 1.0` -> `0.0001` samples -> `llround` = `0`) is treated **identically** to an explicit `0.0F` duration stage and skipped immediately.
- **Exact stage start/interior/end values (`pos = stage_sample_pos`, `dur = stage_samples`):**
  - **On trigger (`note_on`):** `pos = 0`. If `attack_samples > 0` -> `Attack` (`0.0F`); else if `decay_samples > 0` -> `Decay` (`1.0F`); else -> `Sustain` (`sustain_level`).
  - **`Attack` (`dur > 0`):** start `0.0F`; interior `static_cast<float>(double(pos) / double(dur))`; at `pos == dur` -> `pos = 0`, transition to `Decay` (`1.0F`) if `decay_samples > 0`, else `Sustain` (`sustain_level`).
  - **`Decay` (`dur > 0`):** start `1.0F`; interior `static_cast<float>(1.0 + (double(sustain_level) - 1.0) * (double(pos) / double(dur)))`; at `pos == dur` -> `pos = 0`, transition to `Sustain` (`sustain_level`).
  - **`Sustain`:** constant `sustain_level`.
  - **On release trigger:** capture `release_start_level = level`, `pos = 0`. If `release_samples == 0` -> immediately `level = 0.0F`, `stage = Idle`, `active = false`, `sustain_deferred = false`; else enter `Release`.
  - **`Release` (`dur > 0`):** start `release_start_level`; interior `static_cast<float>(double(release_start_level) * (1.0 - double(pos) / double(dur)))`; at `pos == dur` -> `level = 0.0F`, `stage = Idle`, `active = false`, `sustain_deferred = false`.
  - **`Idle`:** `level = 0.0F`, slot free.

### 3.7 Bounded `advance(std::uint64_t frames)`
- Consumes `remaining = frames` per active voice via **integer stage subtraction** (`stage_remaining = stage_samples - stage_sample_pos`).
- Never loops per frame and never adds `stage_sample_pos + remaining` (overflow-safe even for `frames == UINT64_MAX`).
- At most 3 stage transitions per voice; total complexity is strictly **`O(max_voices)`**.
- Block-partition determinism: `advance(a); advance(b)` produces bit-identical stage, `stage_sample_pos`, and `envelope_level` to `advance(a + b)`.

### 3.8 All-Notes-Off, Channel All-Notes-Off & Panic
- **`channel_all_notes_off(channel)` & `all_notes_off()`:**
  - `channel_all_notes_off`: returns `AllNotesOffResult{InvalidInput, 0}` if `channel >= 16`.
  - Clears `sustain_down` on the affected channel(s).
  - Does **NOT** spawn auxiliary `Release`-articulation voices (keeps bulk cleanup single-pass, avoids steal cascades, and never depends on `VoiceId` availability).
  - Target set: every active voice on affected channel(s) with `stage != Idle && stage != Release && zone.articulation != ArticulationType::Release` (**includes** both held and previously `sustain_deferred` voices). Clears `sustain_deferred` and triggers normal `Release` (or immediate `Idle` if `release_samples == 0`).
  - Existing auxiliary one-shot `Release` voices already have a finite countdown and continue running their `OneShotEnvelopeParameters` undisturbed.
  - `affected_count`: exact count of voices transitioned into `Release` (or immediate `Idle`).
- **`panic()`:**
  - Clears `sustain_down[0..15] = false`.
  - Immediately resets **all** active slots (including `sustain_deferred` and `Release`-articulation voices) to `Idle` (`active = false`, `sustain_deferred = false`, `envelope_level = 0.0F`).
  - Does **NOT** spawn auxiliary `Release`-articulation voices.
  - Does **NOT** reset `next_voice_id_` or `voice_id_exhausted_`.
  - Returns the exact count of previously active voices terminated.

### 3.9 Articulation Policy Boundaries
- **Observed vs. engine policy:** Separate `Normal`, `Damper`, and `Release` groups are observed requirements from `docs/FORENSIC_FINDINGS.md` and `docs/KSP_BEHAVIOR_MAP.md`. Exact Kontakt/KSP trigger rules are not inferred or copied.
- **`use_damper_when_sustain_down` (default `false`):** Applies **only to new `note_on` events** received while `sustain_down[channel] == true`. Never modifies existing voices.
- **`articulation_override` precedence & allowed values:**
  1. If `articulation_override.has_value()`:
     - **Allowed:** `ArticulationType::Normal` and `ArticulationType::Damper` **only**.
     - **Rejected with `VoiceEventStatus::InvalidInput`:** `ArticulationType::Release` (reserved strictly for internally spawned one-shot Release voices), `ArticulationType::RoundRobin`, and any unsupported/cast enum value. Never silently mapped to `Normal`.
     - On rejection, `note_on()` returns immediately: **no primary `ZoneSelector::select` call, no Release preselection lookup, no `VoiceId` consumption, no steal, and no state mutation**.
  2. Else if `config.use_damper_when_sustain_down && sustain_down[channel]`: `Damper`.
  3. Else: `Normal`.

### 3.10 Voice-Steal Comparison, `PendingRelease` & Release-Trigger Ordering
- **Steal total order (lower key = stolen first):**
  1. Tier 0: `stage == EnvelopeStage::Release`
  2. Tier 1: `sustain_deferred == true`
  3. Tier 2: held (`Attack`, `Decay`, `Sustain`)
  4. Within tier: lowest `envelope_level` (defensive guard: non-finite treated as `0.0F`).
  5. Tie-break: smallest `voice_id` (strictly unique).
- **Failed `note_on` lookups:** `InvalidInput`, `NoZoneMatch`, `AmbiguousZone`, and `VoiceIdExhausted` never steal a voice or mutate state.
- **Shared initialization contract for auxiliary Release voices (`spawn_release_voice(const PendingRelease&)`):**
  - If both `release_articulation_envelope` `attack_samples == 0` and `release_samples == 0`: return immediately (no slot occupied, no `VoiceId` consumed).
  - Allocate via `allocate_voice_id()`; if exhausted, abort spawn and flag `release_trigger_id_exhausted = true`.
  - Select first free (`Idle`) slot; if pool is full, steal using the uniform total order above and record `VoiceStealInfo`.
  - Initialize slot fields:
    - `active = true`, `voice_id = allocated_id`, `slot_index = chosen_slot`
    - `channel = pending.channel`, `midi_key = pending.midi_key`, `note_on_velocity = pending.note_on_velocity`
    - `sustain_deferred = false`, `has_release_zone = false`, `is_one_shot = true`
    - `zone = pending.release_zone` (`zone.articulation == ArticulationType::Release`)
    - Envelope initialized from `config.release_articulation_envelope` per Section 3.4.
- **`note_off` with `trigger_release_articulation`:**
  1. Copy `PendingRelease{slot.channel, slot.midi_key, slot.note_on_velocity, slot.release_zone}` if `slot.has_release_zone`.
  2. Transition the matched main voice to `Release` (or immediate `Idle` if `release_samples == 0`).
  3. If `has_release_zone`, call `spawn_release_voice(pending)`.
- **`set_sustain` pedal-up (`true -> false`):**
  - **Pass 1 (slots `0..max_voices-1` ascending):** For every deferred voice on `channel`, if `slot.has_release_zone`, push `PendingRelease{slot.channel, slot.midi_key, slot.note_on_velocity, slot.release_zone}` into preallocated `pending_releases_` (sized to `max_voices` in `create()`). Then clear `sustain_deferred` and transition the voice to `Release` (or `Idle` if `release_samples == 0`).
  - **Pass 2 (`0..pending_count-1` ascending):** For each `PendingRelease` entry, call `spawn_release_voice(pending)`. Because all `PendingRelease` records are copied out in Pass 1 before Pass 2 mutates any slot, Pass 2 can never overwrite unprocessed source metadata.

### 3.11 Snapshot Buffer Semantics & Thread-Affinity Contract
- **`copy_active_snapshots(std::span<VoiceSnapshot> out)`:**
  - Scans slots in ascending `slot_index` order (`0..max_voices-1`).
  - Writes active snapshots to `out[0..written-1]` and stops when all slots are scanned or `written == out.size()`.
  - Never writes past `out.size()`.
  - Returns `written` = `std::min(active_voice_count(), out.size())`.
  - **Example:** If 5 voices are active in slots `{0, 2, 3, 5, 7}` and `out.size() == 3`, copies slots `{0, 2, 3}` into `out[0..2]` and returns `3`.
- **Thread affinity:** Single-owner, single-threaded contract. All mutating methods and snapshot reads must run on the single owning event/audio thread (or under external host synchronization). "Lock-free" means zero internal mutexes or blocking waits, not concurrent unsynchronized access.

---

## 4. Exact Bounded-Work & Real-Time Safety Summary

- All heap allocation occurs once in `VoiceEngine::create()` (`voices_` and `pending_releases_`, each sized to `max_voices`).
- All event, advance, and snapshot methods are `noexcept`, lock-free, allocation-free, I/O-free, and exception-free.
- Worst-case time bounds:
  - `note_on`: `O(zones_at_key + max_voices)`
  - `note_off`: `O(max_voices)`
  - `set_sustain`: `O(max_voices)`
  - `channel_all_notes_off` / `all_notes_off` / `panic`: `O(max_voices)`
  - `advance(frames)`: **`O(max_voices)`** (at most 3 stage transitions per ADSR voice, at most 2 per one-shot voice, independent of `frames`)
  - `copy_active_snapshots` / `voice_snapshot_by_id`: `O(max_voices)`
  - `voice_snapshot_at_slot`: `O(1)`

---

## 5. Testing & Real-Time Allocation Verification Plan

1. **Zero-allocation proof:** `tests/voice_engine_tests.cpp` will include a test-binary-local scoped `operator new` / `operator delete` allocation counter toggled around every real-time call (`note_on`, `note_off`, `set_sustain`, `channel_all_notes_off`, `all_notes_off`, `panic`, `advance`, and all snapshot APIs), asserting `allocations == 0`.
2. **Required unit test coverage:**
   - One-shot auxiliary `Release` lifetime & envelope:
     - `Attack -> Release -> Idle` with exact start (`0.0F`), interior (`0 < pos < attack_samples` via `float(double(pos) / double(attack_samples))`), and completion (`1.0F` on transition to `Release`).
     - Zero-duration `Attack` (`attack_samples == 0`, including zero-after-rounding) skips `Attack` immediately and starts `Release` at `1.0F`.
     - `release == 0` after `Attack` transitions directly to `Idle` (`0.0F`), and `attack == 0 && release == 0` is an immediate no-op (no slot/ID consumed).
     - Block-partition determinism (`advance(a); advance(b) == advance(a + b)`) for one-shot envelopes, large `advance(UINT64_MAX)` reaches `Idle`, never enters `Sustain`, non-recursive, excluded from `note_off`.
   - `articulation_override` policy: `Normal` and `Damper` accepted; `Release`, `RoundRobin`, and invalid cast enum rejected with `InvalidInput` with zero selector calls, zero Release preselection, and zero state mutation.
   - Pedal-up multi-release handling: multiple deferred voices on one channel spawn auxiliary `Release` voices in Pass 2 preserving every source voice's `channel`, `midi_key`, `note_on_velocity`, and `release_zone`, without overwriting unprocessed metadata when the pool is full, and leaving other channels unaffected.
   - `UINT64_MAX` identity exhaustion: full range `1..UINT64_MAX` issuable (tested via internal/friend test hook or deterministic seam), subsequent `note_on` and auxiliary Release trigger fail with `VoiceIdExhausted`, and `panic()` never resets `next_voice_id_` or `voice_id_exhausted_`.
   - Repeated same-pitch FIFO `note_off` matching, unmatched `note_off` no-op (`Ok`, `released_voice_id == 0`), channel isolation, CC64 threshold/idempotency, invalid inputs (`channel >= 16`, `key > 127`, `velocity == 0 || > 127`, `cc64 > 127`, `is_sustain_down(16) == false`).
   - ADSR sample-boundary accuracy, zero-duration and zero-after-rounding stage skipping, block-partition determinism (`advance(a); advance(b)` == `advance(a + b)`).
   - Steal priority total order (Tier 0 -> Tier 1 -> Tier 2, lowest `envelope_level`, smallest `voice_id`) and no-steal on failed `note_on`.
   - `channel_all_notes_off`, `all_notes_off` (no auxiliary Release spawn, `affected_count`), and `panic()` immediate reset.
   - `copy_active_snapshots(std::span<VoiceSnapshot>)` ascending slot order and truncation without overrun.

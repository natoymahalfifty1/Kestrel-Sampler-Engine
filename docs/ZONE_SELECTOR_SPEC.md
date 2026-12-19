# KSE-003 Zone Selector Specification

## Overview
`ZoneSelector` provides deterministic, platform-independent multisample zone lookup over a validated `InstrumentManifest`. All indexing and validation happen once during `ZoneSelector::create(manifest)` off the real-time audio thread; the resulting `ZoneSelector` is immutable and its `select(...)` method is `noexcept`, allocation-free, lock-free, and `O(zones_at_key)`.

## API Surface (`include/kestrel/zone_selector.hpp`)
- `ZoneSelector::create(const InstrumentManifest& manifest) -> ZoneSelectorBuildResult`
  - Validates groups, unique IDs, `group_id` references, valid `ArticulationType` values, key/velocity ranges (`0..127`, `low <= high`), `root_key` (`0..127`), and `tuning_cents` (finite, `[-1200.0f, 1200.0f]`).
  - Pre-computes immutable `ResolvedZone` entries and `(ArticulationType, midi_key)` bucket slices using non-wrapping `std::size_t` key indexing (`0..127`).
- `ZoneSelector::select(std::uint8_t midi_key, std::uint8_t midi_velocity, ArticulationType articulation) const noexcept -> ZoneSelectionResult`
  - Returns `ZoneSelectionStatus`:
    - `Matched`: exactly 1 zone matched; populates `SelectedZone` (`zone`, `group`, `semitone_offset`).
    - `NoMatch`: 0 zones matched for `(midi_key, midi_velocity, articulation)`.
    - `Ambiguous`: 2 or more zones matched; populates `match_count` and never silently selects the first overlapping zone.
    - `InvalidInput`: `midi_key > 127`, `midi_velocity == 0`, `midi_velocity > 127`, or unsupported `ArticulationType` (never falls back to `Normal`).

## Matching Policy
1. **Inclusive Boundaries:** A zone matches if and only if:
   - `group.articulation == articulation`
   - `zone.key_low <= midi_key && midi_key <= zone.key_high`
   - `zone.velocity_low <= midi_velocity && midi_velocity <= zone.velocity_high`
2. **Velocity Semantics:** Note-on selection requires positive MIDI velocity (`1..127`). Velocity `0` is treated as note-off in MIDI and returns `ZoneSelectionStatus::InvalidInput`.
3. **Articulation Lookup:** Each zone resolves its `GroupDefinition` via `zone.group_id` during `ZoneSelector::create()`. Normal and Damper (as well as Release and RoundRobin) articulations are indexed independently.
4. **Ambiguity Policy:** Multiple matching zones for the same `(midi_key, midi_velocity, articulation)` always return `ZoneSelectionStatus::Ambiguous` with `match_count >= 2` and `selected == std::nullopt`.
5. **Root Key & Tuning Constraints:**
   - `root_key` must be in `[0, 127]`.
   - `tuning_cents` must be finite and within `[-1200.0f, +1200.0f]` (±1 octave). Invalid values are rejected at both manifest parse time and `ZoneSelector::create()` without silent clamping.
   - `semitone_offset` is computed as `static_cast<std::int16_t>(midi_key) - static_cast<std::int16_t>(zone.root_key)`.

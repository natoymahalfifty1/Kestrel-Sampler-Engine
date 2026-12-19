# Reference KSP Behavior Map

## Purpose
Translate observed behavior into requirements for an independent engine. This is not a port of the original script and does not reproduce its code or opaque identifiers.

| Reference behavior | Observed mechanism | Kestrel subsystem | Status |
|---|---|---|---|
| Note input | Note callback intercepts events | MIDI event router | Required |
| Internal playback | Script launches mapped notes through internal playback calls | Zone selector + voice manager | Required |
| Velocity shaping | Multiple per-note velocity tables and clamps | Velocity response curves | Required |
| Sustain pedal | CC64 state plus deferred note-off tracking | Sustain state machine | Required |
| Note release | Release callback computes note duration and releases tracked voices | Voice lifecycle / release triggers | Required |
| Group selection | Group lookup, gating and per-note state | Articulation/zone selector | Required |
| Voice cleanup | Event marks and fade-out handling | Voice stealing and release policy | Required |
| Effects control | Engine parameter changes for EQ/filter/compressor/send/delay | DSP parameter model | Required |
| IR selection | Dynamic impulse-response loading for buses/sends | Convolution asset manager | Required |
| UI automation | Named controls for velocity, transpose, EQ, sends and compressor | UI-to-engine command layer | Later |

## Design translation

### MIDI lifecycle
Represent every incoming event with timestamp, channel, note/controller, value and stable event token. Note-on allocates a voice from the selected zone(s); note-off releases the corresponding voice token. Sustain defers release until CC64 falls below the threshold. Handle repeated same-pitch notes independently.

### Velocity
Keep raw MIDI velocity separate from:
1. zone-selection velocity;
2. amplitude velocity curve;
3. filter/modulation velocity;
4. optional articulation/trigger velocity.

Do not collapse these into one adjusted velocity. The reference script appears to compute multiple velocity-adjusted values; Kestrel should make each path explicit and testable.

### Sustain and damper
Maintain a per-channel sustain state and a bounded set of held voice tokens. On pedal-down, note-offs transition to deferred release. On pedal-up, release all deferred voices for that channel. Damper samples and release-trigger samples remain separate articulations selected by the instrument manifest.

### Group and articulation selection
Resolve candidate zones by key range, velocity range, articulation, trigger and optional round-robin group. Ensure boundary tests cover every layer edge. No overlapping zones unless the manifest explicitly declares layered playback.

### Effects
UI controls must send typed parameter commands to the engine. Audio code must not read UI widgets. Each DSP node owns a stable parameter schema and reports its effective configuration for test capture.

## Unknowns and validation
The script is obfuscated/large and some mappings are unresolved. Do not infer exact proprietary DSP behavior from parameter names alone. Build equivalent, well-documented components and validate with the user's own local references.

# Kestrel Architecture

## Product direction

Kestrel is a standalone instrument application backed by a portable C++ sampler core. The first executable proof is a deterministic offline renderer; the first live-device proof is a Windows desktop host. Mobile audio backends come after the core is stable.

## Logical signal path

```text
MIDI / UI Commands
       |
       v
Event Router ----> Sustain / CC / Pitch / Modulation State
       |
       v
Zone Selector (key + velocity + articulation)
       |
       v
Voice Manager ----> Sample Playback / Interpolation / Envelopes
       |
       v
Group Processing
       |
       v
Instrument Bus Router
       |
       +----> Bus A: inserts / sends / return
       +----> Bus B: inserts / sends / return
       +----> Bus C: inserts / sends / return
       +----> Bus D: inserts / sends / return
       |
       v
Instrument Processing (limiter / master gain)
       |
       v
Output Adapter (WASAPI first; later Android Oboe / iOS CoreAudio)
```

The diagram is a target design, not a claim that every stage is implemented.

## Core modules

- **Instrument model:** immutable manifest, groups, zones, articulations and routing definitions.
- **Sample decoder:** WAV container validation and PCM/float decoding away from the audio callback.
- **Sample cache:** bounded memory cache with explicit ownership and worker-thread loading.
- **Zone selector:** deterministic key/velocity matching, release-trigger and round-robin policies.
- **Voice manager:** polyphony, note lifecycle, sustain deferral, voice stealing and release.
- **Renderer:** same block-render routine for offline and real-time modes.
- **DSP graph:** explicit group, bus, send/return and instrument stages.
- **Host adapters:** device audio, MIDI input, file access and UI are platform-specific boundaries.

## Real-time safety

The audio callback must not:
- allocate or free memory;
- wait on a mutex or condition variable;
- decode files, access storage or perform logging;
- perform unbounded zone searches or cache eviction;
- call UI code.

The callback may only read prevalidated immutable data, consume bounded event queues, advance active voices, render DSP and write the output block.

## Sample streaming

Large sample libraries must not be fully decoded into RAM. The loader parses and validates metadata, then workers prefetch required sample pages into a bounded cache. Voice start must have a defined cache-miss policy (pre-roll/prefetch, bounded fallback, or explicit voice rejection); it must never block the audio callback on disk I/O.

## Mapping model

A zone contains at least:
- sample asset identifier/path;
- key low/high and root key;
- velocity low/high;
- sample rate, channel count, encoding and frame count;
- gain in dB, tuning offset and pan;
- optional sample start/end and loop definition;
- articulation/trigger class (normal, damper, release, round-robin, etc.).

Selection must be deterministic and tested at every boundary.

## DSP order

The initial graph supports the conceptual order observed in the reference instrument: group insert processing, bus routing and inserts, instrument inserts, sends/returns, and master output. Exact ordering and send tap points must be explicit in code and documented; do not assume Kontakt's proprietary internal order is replicated merely by using the same effect names.

## Reference and parity strategy

- Use legally accessible local sample files only.
- Create fixed MIDI test sequences and deterministic offline renders.
- Compare sample selection, note timing, envelope, spectrum, stereo image, peak/RMS and release tails.
- Do not use undocumented assumptions as ground truth; distinguish verified UI values, KSP code behavior and unresolved behavior.

# Synthage CFX Premium — Forensic Findings

This document records observations made from the user's local Synthage 1.4 Kontakt instrument, its visible Kontakt controls, exported mapping metadata and KSP text. It is a behavioral reference only. It does not include the third-party KSP source or sample content.

## Sample topology

- CFX Premium normal group: 792 zones.
- CFX Premium Damper group: 792 zones.
- Normal group covers 88 keys (MIDI 21–108) with 9 velocity layers.
- The observed velocity layer boundaries are 1–24, 25–48, 49–61, 62–72, 73–83, 84–94, 95–105, 106–116 and 117–127.
- The normal CFX WAVs inspected are stereo, 16-bit PCM at 11,025 Hz.
- The separate Damper sample set was observed at 22,050 Hz.
- These source sample rates impose a bandwidth limit. Upsampling does not recreate missing source harmonics.

## Visible CFX group processing

Observed on both CFX Premium and CFX Premium Damper groups:
- Source mode: DFD.
- Group amplifier: -6.0 dB, center pan, output Bus 1.
- Group Insert FX visual chain: EQ2, EQ3, LP2, two empty slots, LP2, EQ3, EQ3.

Observed EQ2 values:
- Band 1: 20 Hz, bandwidth 2.6 octaves, +4.6 dB.
- Band 2: 20 kHz, bandwidth 3.0 octaves, +2.7 dB.

Observed EQ3 values:
- 250 Hz / 0.50 oct / 0.0 dB.
- 2.0 kHz / 0.33 oct / -1.8 dB.
- 7.5 kHz / 0.50 oct / 0.0 dB.

Observed first Legacy LP2:
- 500 Hz base cutoff, 0% resonance.
- Active Velocity → Cutoff modulation. Exact modulation curve/depth not yet decoded.

Observed second Legacy LP2:
- 5.0 kHz base cutoff, 0% resonance.
- AHDSR envelope → Cutoff modulation.
- Visible Cutoff envelope: Curve 0%, Attack 0 ms, Hold 15,000 ms, Decay 25,000 ms, Sustain 0.0 dB, Release 300 ms.
- The same visible envelope values were shown on the Damper group.

## Instrument and bus processing

Observed instrument Insert FX:
- Limiter.
- Input Gain 0.0 dB, Release 10.0 ms, Output 0.0 dB.

Observed instrument Send FX:
- Delay: 333.3 ms, Damping 50%, Pan 25%, Feedback 49%, Return shown as approximately 0.0.
- Convolution IR: `HD Plate Medium.NCW`, 16-bit, 6.55 seconds, stereo; Predelay 0 ms, IR Size 100%, Highpass 20 Hz, Lowpass 20 kHz, Auto Gain enabled, Late selected; Return displayed -2.7.

Observed Bus 1 (the CFX groups' visible output target):
- Compressor Pro Mode: Threshold -6.0 dB, Ratio 1:2.3, Attack 30.0 ms, Release 123.3 ms, Output approximately 0 dB.
- Rotator was visible but appeared bypassed; Speed slow, Balance 50%, Distance 30%, Wet 0 dB, Output 0 dB. Confirm bypass state before attempting to model it.
- Legacy LP2: Cutoff 21.8 kHz, Resonance 0%.
- Solid 6-EQ: HP 30 Hz, LF 198 Hz, LMF 707 Hz, HMF 1.0 kHz, HF 8.0 kHz, LP 50.0 kHz; visible band gains near 0 dB.
- Convolution IR: `dru.NCW`, 16-bit, 100 ms, stereo.
- Bus Sends display: Delay L at -infinity; Convolve at -18.2 dB.
- Bus amplifier: 0 dB, center, output Inserts.

Observed Instrument Main FX: all visible slots empty.

## KSP behavior observations

The loaded script is named SYNTHAGE and begins by loading `HD Plate Medium.ncw` as an instrument send IR. Inspection of the user's local KSP text shows:
- `on note`, `on release` and `on controller` callbacks.
- Note events are intercepted and re-triggered through internal `play_note()` calls.
- Several distinct velocity adjustment tables are computed and clamped to MIDI 1–127 before later selection/playback logic.
- Sustain state reads CC64 and defers or issues note-off behavior for tracked internal note events.
- Group selection and voice management use group lookup, group gating, event marks, fade-out and per-note arrays.
- Effects controls are sent to Kontakt via `set_engine_par()`, including effect bypass/type, insert output gain, compressor ratio/threshold/decay, cutoff, send levels and delay parameters.
- The script loads and configures different IRs/effect types dynamically for multiple instrument buses.
- The custom interface exposes EQ, delay/reverb sends, compressor, velocity and transpose controls.

The script is substantial and uses opaque/generated identifiers. This repository must store our independently written behavior map, not the full script or proprietary source.

## Confidence labels

- **Observed:** directly visible in the Kontakt UI or explicit in the provided mapping metadata/KSP text.
- **Inferred:** plausible explanation of an observed signal path, not yet proven through controlled isolation.
- **Unknown:** requires additional instrumentation, isolated A/B rendering or deeper analysis.

## Open questions

1. Exact velocity-to-LP2 cutoff modulation curve/depth.
2. Exact AHDSR modulation amount and how Kontakt interprets the displayed envelope values.
3. Whether every visible group FX is enabled in the current preset state.
4. Exact Bus 1 convolution role and the IR file's impulse-response characteristics.
5. Exact voice/group selection logic for each CFX articulation and release/damper behavior.
6. The actual sound contribution of the KSP-controlled module system during CFX piano playback.

# Kestrel Test Plan

## Test layers
1. Unit tests for buffers, parsing, zone selection, velocity mapping, envelopes and MIDI state.
2. Integration tests for manifest → sample load → voice → offline WAV output.
3. Deterministic render tests using fixed event sequences and fixed render rate.
4. Real-time tests for callback duration, underruns, cache misses and maximum polyphony.
5. Listening tests against the user's locally available Kontakt/Synthage reference.

## Required reference tests
- Single C4 note at velocities 25, 60, 78, 100 and 127.
- Notes at all 88 mapped key roots and at octave boundaries.
- Velocity values immediately below, at and above all 9 layer boundaries.
- C-major chord and repeated same-pitch note overlap.
- CC64 down → note-off → pedal-up sequence.
- Short and long note durations.
- Separate normal and damper articulation checks.
- Stereo channel polarity/correlation and pitch accuracy.

## Metrics
For each render capture:
- sample rate, channels, bit depth/format and duration;
- peak and RMS dBFS;
- crest factor;
- per-note onset and release measurements;
- spectral energy by band;
- stereo correlation;
- render time and peak active voice count.

## Acceptance principles
- Compare at matched loudness.
- Record exact sample manifest/version and DSP parameter snapshot.
- Keep golden renders immutable; create new baselines only with written rationale.
- A subjective "sounds better" report is useful but does not replace mapping, timing and clipping tests.

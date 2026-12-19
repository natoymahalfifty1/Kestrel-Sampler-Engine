# Engine Requirements

## Functional requirements
- [ ] Load a versioned JSON instrument manifest.
- [ ] Parse WAV RIFF headers safely with overflow and bounds checks.
- [ ] Decode PCM 16/24/32-bit and IEEE float32 WAV samples.
- [ ] Preserve source sample rate metadata; resample only through an explicit high-quality stage.
- [ ] Select zones by MIDI key and velocity with deterministic boundary behavior.
- [ ] Support root-key pitch tracking, tuning offsets, gain and stereo samples.
- [ ] Support separate normal, damper, release-trigger and round-robin articulations.
- [ ] Support polyphony, repeated same-pitch notes and per-channel MIDI state.
- [ ] Support CC64 sustain and predictable pedal-up release.
- [ ] Support sample start/end and loop metadata when present.
- [ ] Provide configurable voice release and safe voice stealing.
- [ ] Provide an offline MIDI-to-WAV renderer using the same engine render path.
- [ ] Provide real-time audio and MIDI through platform adapters.

## Real-time / performance requirements
- No disk I/O, decoding, allocation, logging or blocking locks in the audio callback.
- Preallocate voices, block buffers and command/event queues.
- Bounded zone lookup and voice processing cost.
- Streaming cache with explicit byte budget and ownership.
- No audible clicks on voice start/stop, loop transitions or cache misses.
- Track peak, RMS, active voices, cache misses, underruns and render time.

## Audio quality requirements
- Correct stereo channel handling and pitch ratio.
- Click-free interpolation and envelope transitions.
- Velocity layers must switch at correct boundaries without gaps or unintended overlaps.
- Gain staging must preserve headroom without masking source dynamics.
- Compare at matched loudness; do not judge only by louder-is-better.
- Convolution/reverb and compressor stages are introduced only after dry playback is correct.
- Document the bandwidth limitation of low-rate source recordings; never claim upsampling restores missing high frequencies.

## Validation gates
1. WAV metadata and decode tests.
2. Zone-selection boundary tests.
3. Single-note pitch and stereo tests.
4. Velocity-layer transition tests.
5. Note-off, sustain and damper tests.
6. Chord/polyphony and voice-steal tests.
7. Offline deterministic render tests.
8. Live audio latency/underrun tests.
9. Reference A/B listening and spectral comparison.

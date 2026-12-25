# KSE-006 DSP-007 Convolution Reverb — Listening Instructions

## Before Listening
Use a fixed playback device, operating-system volume, and monitoring position for the whole session. Start quietly: `_native.wav` files are native engine renders without post-render normalization. `_matched.wav` files use a uniform post-render gain targeting `-20.0 dBFS` over the active pre-EOT program window (`|dRMS| <= 0.1 dB`). The synthetic stereo source (`tone.wav`) applies an identical `5 ms` (`240`-frame) raised-cosine fade-in on both channels so sample `0` is exactly silent and note-on attacks are free of onset discontinuities while preserving stereo phase, frequencies, and exponential decay. Read `dsp007_convolution_listening_manifest.json` for exact frame counts, layouts, seeds, RMS/peak levels, tail frames, and SHA-256 hashes.

## Listening Order
1. **01 — Dirac / Identity (`01_dirac_native.wav` vs `01_dirac_expected_full_mix_native.wav`):**
   - **Important:** `01_dirac_native.wav` is **not** a zero-latency dry pass-through; it sums the direct dry `bus_1` signal with the `B = 512` frames (`10.67 ms` at `48 kHz`) delayed wet Dirac return (`wet_trim_db = -6.0`).
   - Compare `01_dirac_native.wav` against `01_dirac_expected_full_mix_native.wav` (the expected full-mix reference constructed by adding the dry control render to a `512`-frame-delayed, `-6.0 dB` scaled copy of itself) to verify exact full-mix agreement without unexpected coloration or distortion.
2. **02 & 03 — Short vs Long Room (`02_short_room_matched.wav` vs `03_long_room_matched.wav` vs `00_dry_control_matched.wav`):** Compare room size, density, and decay time at matched loudness (`-20.0 dBFS`).
3. **04 — Exponential Decay (`04_exp_decay_matched.wav` vs `00_dry_control_matched.wav`):** Listen for smooth, grain-free exponential reverb tail decay.
4. **05 — Stereo Separation (`05_stereo_separation_matched.wav`):** Listen for distinct left/right reflection patterns and stereo width using an uncoupled `Stereo` IR (`L->L` and `R->R` only, where the right channel has a `0.1` early tap and faster `exp(-1.5 * t)` damping than the left channel).
5. **06 — TrueStereo4 Crossfeed (`06_truestereo4_crossfeed_matched.wav` vs `05_stereo_separation_matched.wav`):**
   - **TrueStereo4 4-path mapping:** Interleaved 4-channel IR maps `ch0 = L->L`, `ch1 = L->R`, `ch2 = R->L`, `ch3 = R->R`, computing `out_L = in_L * h_LL + in_R * h_RL` and `out_R = in_L * h_LR + in_R * h_RR`.
   - Unlike `05_stereo_separation` (uncoupled `L->L`/`R->R`), `06_truestereo4_crossfeed` includes explicit cross-channel `L->R` and `R->L` paths (`0.6x` crossfeed amplitude and `0.2` cross-channel early taps) producing true stereo crossfeed envelopment.
6. **07 — Multi-Return Convolution (`07_multi_return_native.wav`):** Listen for two simultaneous convolution returns (short room panned `-0.5` left, long room panned `+0.5` right) summing cleanly.
7. **08 — Tail Continuation (`08_tail_continuation_native.wav`):** A `1.0 s` note ends at `1.0 s` EOT (`48,000` frames); verify the `3.0 s` convolution tail continues smoothly after input ends and decays without clicks or premature truncation.

The response template remains available for any later subjective playback notes. Automated checks establish reproducibility and objective signal metrics only; they are not a human playback audition. For DSP-007 formal acceptance on 2026-12-25, the user explicitly accepted the independent objective PCM signal-quality review as the acceptance basis. **No human playback audition was performed or claimed.**

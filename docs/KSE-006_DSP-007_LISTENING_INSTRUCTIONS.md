# KSE-006 DSP-007 Convolution Reverb — Listening Instructions

## Before Listening
Use a fixed playback device, operating-system volume, and monitoring position for the whole session. Start quietly: `_native.wav` files are native engine renders without post-render normalization. `_matched.wav` files use a uniform post-render gain targeting `-20.0 dBFS` over the active pre-EOT program window (`|dRMS| <= 0.1 dB`). Read `dsp007_convolution_listening_manifest.json` for exact frame counts, layouts, seeds, RMS/peak levels, tail frames, and SHA-256 hashes.

## Listening Order
1. **01 — Dirac / Identity (`01_dirac_native.wav` vs `00_dry_control_matched.wav`):** Verify clean impulse-delayed wet signal without coloration or distortion (note `B = 512` / `10.67 ms` algorithmic latency on the wet return).
2. **02 & 03 — Short vs Long Room (`02_short_room_matched.wav` vs `03_long_room_matched.wav` vs `00_dry_control_matched.wav`):** Compare room size, density, and decay time at matched loudness (`-20.0 dBFS`).
3. **04 — Exponential Decay (`04_exp_decay_matched.wav` vs `00_dry_control_matched.wav`):** Listen for smooth, grain-free exponential reverb tail decay.
4. **05 — Stereo Separation (`05_stereo_separation_matched.wav`):** Listen for distinct left/right reflection patterns and stereo width.
5. **06 — TrueStereo4 Crossfeed (`06_truestereo4_crossfeed_matched.wav` vs `05_stereo_separation_matched.wav`):** Listen for cross-channel (`L->R`, `R->L`) spatial crossfeed envelopment.
6. **07 — Multi-Return Convolution (`07_multi_return_native.wav`):** Listen for two simultaneous convolution returns (short room panned left, long room panned right) summing cleanly.
7. **08 — Tail Continuation (`08_tail_continuation_native.wav`):** A short `0.5 s` note ends at `1.0 s` EOT; verify the `3.0 s` convolution tail continues smoothly after input ends and decays without clicks or premature truncation.

Complete [KSE-006_DSP-007_LISTENING_RESPONSE_TEMPLATE.md](KSE-006_DSP-007_LISTENING_RESPONSE_TEMPLATE.md) after listening. Automated checks establish reproducibility and objective signal metrics only, not human sound-quality acceptance.

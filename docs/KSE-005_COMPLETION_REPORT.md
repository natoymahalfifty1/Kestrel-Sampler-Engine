# KSE-005 Completion Report — IMP-011 Golden Reference Renders & Matched-Loudness Listening Package

**Status:** Implemented on feature branch (`codex/kse-005-imp-011-golden-reference-renders`); **human listening PASS; pending formal acceptance and PR #21 merge**.
**Base commit (`main`):** `c890aa417c2905eed9a17a2ca6bc8d5abb787854`
**Specification:** `docs/KSE-005_OFFLINE_RENDERER_SPEC.md` v14 Sections 9 & 10

## Scope & Changed Files

1. `tests/golden_reference_tests.cpp` — 14th CTest suite generating and verifying all 18 original golden renders (`G01`–`G13`), 6 matched-loudness normalized listening copies (`listening_normalized/`), dependency-free SHA-256 hashing, and 3 mandatory metadata files (`golden_manifest.json`, `analysis_summary.md`, `LISTENING_INSTRUCTIONS.md`). Supports `KESTREL_GOLDEN_OUT_DIR` env override.
2. `tests/extended_listening_tests.cpp` — 15th CTest suite generating and verifying 11 listening-only extended WAV fixtures (`listening_extended/`, Pairs 3–7 including the Option A monophonic hard-cut demo `G10_voice_stealing_monophonic_cut_extended.wav`), plus `extended_listening_manifest.json` and `LISTENING_INSTRUCTIONS.md`. Supports `KESTREL_EXTENDED_LISTENING_DIR` env override.
3. `CMakeLists.txt` — registered `kestrel_golden_reference_tests` and `kestrel_extended_listening_tests` under strict warnings (`/W4 /WX /permissive-` and `-Wall -Wextra -Wpedantic -Werror`).
4. `.github/workflows/ci.yml` — runs both suites to populate `golden-artifacts/` (`27` original entries) and `golden-artifacts/listening_extended/` (`13` extended entries) and uploads `kse-005-imp-011-golden-audio-${{ github.run_number }}` via `actions/upload-artifact@v4` (`retention-days: 30`).
5. `docs/ROADMAP.md` — marked IMP-010 merged (`c890aa417c2905eed9a17a2ca6bc8d5abb787854`) and IMP-011 pending review & acceptance *(unchanged during the final NB-1/NB-2/documentation cleanup commits)*.
6. `docs/KSE-005_OFFLINE_RENDERER_SPEC.md` — updated status paragraph (IMP-001 through IMP-010 merged; IMP-011 pending review & acceptance) *(unchanged during the final NB-1/NB-2/documentation cleanup commits)*.
7. `docs/KSE-005_COMPLETION_REPORT.md` — this report.

## Actual Golden-Reference Results (18 Originals, Windows Release)

| Case | File | Frames | Peak L (dBFS) | Peak R (dBFS) | RMS Comb (dBFS) | Crest (dB) | Centroid (Hz) | Clipped | Repeat Diff |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| G01 | `original/G01_impulse_ramp.wav` | 128 | -3.010 | -3.010 | -19.496 | 16.486 | 7558.787 | 0 | 0.000 |
| G02 | `original/G02_mono_pan_lcr.wav` | 12288 | 0.000 | 0.000 | -6.021 | 6.021 | 1171.800 | 0 | 0.000 |
| G03 | `original/G03_stereo_unity.wav` | 4096 | -6.000 | -12.000 | -11.047 | 5.047 | 1407.141 | 0 | 0.000 |
| G04 | `original/G04_pitch_root.wav` | 4096 | -3.010 | -3.010 | -6.021 | 3.010 | 750.000 | 0 | 0.000 |
| G04 | `original/G04_pitch_oct.wav` | 4096 | -3.010 | -3.010 | -6.021 | 3.010 | 1500.000 | 0 | 0.000 |
| G05 | `original/G05_velocity_layers.wav` | 6144 | -3.925 | -3.925 | -7.368 | 3.442 | 22.617 | 0 | 0.000 |
| G06 | `original/G06_note_off_release.wav` | 960 | -3.010 | -3.010 | -4.775 | 1.764 | 27.416 | 0 | 0.000 |
| G07 | `original/G07_sustain_cc64.wav` | 960 | -3.010 | -3.010 | -6.210 | 3.200 | 31.792 | 0 | 0.000 |
| G08 | `original/G08_single_ref.wav` | 4096 | -10.969 | -10.969 | -13.979 | 3.010 | 1171.875 | 0 | 0.000 |
| G08 | `original/G08_polyphony_chord.wav` | 4096 | -1.726 | -1.726 | -9.208 | 7.483 | 1226.563 | 0 | 0.000 |
| G09 | `original/G09_eot_held.wav` | 528 | -7.630 | -7.630 | -11.078 | 3.448 | 634.829 | 0 | 0.000 |
| G09 | `original/G09_eot_deferred.wav` | 528 | -7.630 | -7.630 | -11.078 | 3.448 | 634.829 | 0 | 0.000 |
| G09 | `original/G09_eot_combined.wav` | 528 | -1.610 | -1.610 | -5.058 | 3.448 | 634.829 | 0 | 0.000 |
| G10 | `original/G10_voice_steal_hard_cut.wav` | 1024 | 1.072 | 1.072 | -1.788 | 2.860 | 120.976 | 1024 | 0.000 |
| G11 | `original/G11_short_loop_48st.wav` | 4096 | -15.051 | -15.051 | -15.051 | 0.000 | 11.719 | 0 | 0.000 |
| G11 | `original/G11_short_loop_37st.wav` | 4096 | -5.510 | -5.510 | -8.684 | 3.174 | 2297.113 | 0 | 0.000 |
| G12 | `original/G12_tempo_change.wav` | 256 | -3.925 | -3.925 | -5.496 | 1.571 | 325.493 | 0 | 0.000 |
| G13 | `original/G13_cross_track_same_tick.wav` | 256 | -4.948 | -4.948 | -5.376 | 0.428 | 321.816 | 0 | 0.000 |

### G10 Intentional Over-Scale Explanation

Intentional test-fixture over-scale (+1.072 dBFS pre-steal float32 sum): Verifies that KSE-005 applies no implicit limiter/clamping and accurately counts samples with |x| > 1.0F. Not an unexpected renderer defect.

## Exact Artifact Inventory & SHA-256 Hashes

- **18 originals:** `52,272` frames
- **6 normalized listening copies:** `17,440` frames
- **Total:** **24 WAV files**, **`69,712` frames**, **`557,696` payload bytes**, **`1,344` header bytes**, **`559,040` total WAV bytes**
- **Metadata files (3):** `golden_manifest.json`, `analysis_summary.md`, `LISTENING_INSTRUCTIONS.md`
- **Local Windows output:** `%LOCALAPPDATA%\Kestrel\IMP-011-golden\`

| # | Filename | Frames | Gain (dB) | SHA-256 |
|---|---|---:|---:|---|
| 1 | `original/G01_impulse_ramp.wav` | 128 | 0.000000 | `2b427f7028b2c9af3fb94f7633b9b3ceab8c2a89b9a32c2684bc85b387208568` |
| 2 | `original/G02_mono_pan_lcr.wav` | 12288 | 0.000000 | `0df34592f7729bd13340efa5c0496a48bc6a704718aa5ce56e3606ebbbbda383` |
| 3 | `original/G03_stereo_unity.wav` | 4096 | 0.000000 | `9bf805864262a11aaec37fe67ecdbefa5f28954318b84ee58bd15939ae8fa173` |
| 4 | `original/G04_pitch_root.wav` | 4096 | 0.000000 | `4dd68a28c6f7b1328f32577905549a04f31aea30b42f7efabb271df01a122bbe` |
| 5 | `original/G04_pitch_oct.wav` | 4096 | 0.000000 | `32f615dc3199f1eba2d4a10df9f7315488c66229b6ea45aced80bcc5f5f29207` |
| 6 | `original/G05_velocity_layers.wav` | 6144 | 0.000000 | `22de72cdcafa9fbb95642631fb46edf07b03635187b10eebef1c465bed2674cc` |
| 7 | `original/G06_note_off_release.wav` | 960 | 0.000000 | `36c9b60fe353658a7bc183f2d676afbe89f551bb6eb3851bd6ae146874ac8281` |
| 8 | `original/G07_sustain_cc64.wav` | 960 | 0.000000 | `822c432c5560092562f14a8cb886652197d81dd0f1d56de35fdad7d0c4907a12` |
| 9 | `original/G08_single_ref.wav` | 4096 | 0.000000 | `d95b9d2ccb4c993c94abe928f5a2ec85d26fb2a54ebd00c3384448978c2d59fd` |
| 10 | `original/G08_polyphony_chord.wav` | 4096 | 0.000000 | `896eae1a08793eb73c71f19846e4d934af598c9669ecd59ed8d92fecbdb9c68b` |
| 11 | `original/G09_eot_held.wav` | 528 | 0.000000 | `6aad04fdd4c3359f973f7a2f6beb6650b9fe9939c1206d8cae064abf1ba86f1a` |
| 12 | `original/G09_eot_deferred.wav` | 528 | 0.000000 | `6aad04fdd4c3359f973f7a2f6beb6650b9fe9939c1206d8cae064abf1ba86f1a` |
| 13 | `original/G09_eot_combined.wav` | 528 | 0.000000 | `18eccddb616930d9f5b35df52896dc33763afdc9890c890637f1bb1a700c6d4a` |
| 14 | `original/G10_voice_steal_hard_cut.wav` | 1024 | 0.000000 | `145c321fd8dba7f26c549bf7612a204e5b2f6fc0b391cee6fddd4de8683d1f62` |
| 15 | `original/G11_short_loop_48st.wav` | 4096 | 0.000000 | `55c74f527612fd4b0f0e14d92f6f4b41d00152724eda04fd9797dde270279a01` |
| 16 | `original/G11_short_loop_37st.wav` | 4096 | 0.000000 | `05af4fc459d5ddb306278b9d605b5c32fcf353dfaa839541994f6391ea680315` |
| 17 | `original/G12_tempo_change.wav` | 256 | 0.000000 | `3c86854726f9387507bee0d225048d28d29d3ec0b526cfb42e07dc3c0eb61a78` |
| 18 | `original/G13_cross_track_same_tick.wav` | 256 | 0.000000 | `a4ecc97de2b0f8a0ff4d3951c51918cb5e7a0728fb4dfc0d201326b4ec4ec857` |
| 19 | `listening_normalized/G04_pitch_root_norm.wav` | 4096 | -11.979400 | `db6101792677487b1a6649cb7877438f68454cd689901a60936a4e8aec15658c` |
| 20 | `listening_normalized/G04_pitch_oct_norm.wav` | 4096 | -11.979400 | `15b64421e7d764ca3d029d2202d3d0edd68ede3d441150626ac6b99f264dc6d9` |
| 21 | `listening_normalized/G08_single_ref_norm.wav` | 4096 | -4.020599 | `f9e580c8bab62381077503f74fb549913065fded7978586b5ee35322a68c2d41` |
| 22 | `listening_normalized/G08_polyphony_chord_norm.wav` | 4096 | -8.791813 | `5f4875010a208a7238b2aa57a90ffba5e75a7799765eff5d653d9a3fc88bf744` |
| 23 | `listening_normalized/G09_eot_held_norm.wav` | 528 | -6.921644 | `133916ac4b4646042e4bf738bb35f07403d7120c1b1d1c6de2744ede7b25926b` |
| 24 | `listening_normalized/G09_eot_deferred_norm.wav` | 528 | -6.921644 | `133916ac4b4646042e4bf738bb35f07403d7120c1b1d1c6de2744ede7b25926b` |

## PR #21 Review Remediation (R1 & R2)

- **R1 — Corrected `G07` CC64 event timing:** Updated `G07_sustain_cc64` to use `ppqn = 480`, `tempo_us = 10,000` (`1` frame/tick exact): `CC64=127` & `note_on` at frame `0`, `note_off` at frame `100` (deferred), `CC64=0` at frame `300`, 480-frame linear release `[300, 780)` reaching `0.0F` at frame `779`, and silence `[780, 960)`. Added explicit assertions for all four segments and updated `LISTENING_INSTRUCTIONS.md` Pair 4. Verified `G06` (`-4.775 dBFS` RMS, SHA-256 `36c9b60fe353658a7bc183f2d676afbe89f551bb6eb3851bd6ae146874ac8281`) and `G07` (`-6.210 dBFS` RMS, SHA-256 `822c432c5560092562f14a8cb886652197d81dd0f1d56de35fdad7d0c4907a12`) are now distinct in both samples and hashes.
- **R2 — Real Format 1 SMF parser test for `G13`:** Replaced direct `MidiSequence` construction in `G13_cross_track_same_tick` with a synthetic 2-track Format 1 SMF byte sequence (Track 0: tempo `320,000 µs`, `NoteOn(0)`, `NoteOn(1)`, EOT `8`; Track 1: `CC64=127` at tick `1`, `NoteOff` at tick `1`, EOT `8`), parsed directly through production `parse_midi_bytes()` with no manual pre-sorting. Directly asserted parsed order (`Sustain(trk1) -> NoteOff(trk1) -> NoteOn(trk0)`), then rendered and verified `peak_active_voices == 2` and sample overlap.

### Remediation Local Validation Evidence (Historical R1 Checkpoint — Windows Release)

> Earlier checkpoint captured at commit `8bfe8fd` prior to adding the 15th CTest suite (`kestrel_extended_listening_tests`). Final test result is **`15/15`** under *Local Windows Release Evidence* below.

- **Compiler:** `MSVC 19.51.36256.0` (`Visual Studio 18 2026`, Windows SDK `10.0.26100.0`), `/W4 /WX /permissive-`
- **Build directory:** `%LOCALAPPDATA%\Temp\kse-build-imp-011-r1`
- **Warnings:** 0 project warnings (only MSBuild `MSB8029` due to building under `Temp`).
- **CTest result (earlier checkpoint):** `100% tests passed out of 14` (`1.08 sec`), `kestrel_golden_reference_tests` passed in `0.12 sec`.

## Extended Listening-Only Fixtures (11 WAVs, Pairs 3–7)

Generated by `tests/extended_listening_tests.cpp` into `listening_extended/` (48,000 Hz, Stereo, `IEEE_FLOAT32`; total `2,323,200` frames, `18,586,216` bytes) without modifying any of the 24 original golden WAVs (`golden_manifest.json` SHA-256 `972BB8234068145467753852DA158278AEFCBF9BE286DAACEFB275AFF0E0A721`):

| Pair | File | Mode | Gain (dB) | Frames | Peak (dBFS) | RMS (dBFS) | Clipped | SHA-256 |
|---|---|---|---:|---:|---:|---:|---:|---|
| Pair 3 | `G05_velocity_layers_extended.wav` | native | 0.000 | 259200 | -3.925 | -10.880 | 0 | `54ac0c10df03d80cd27edb97a84515b76766255bd9fd1b43af12f2a1f6b730d2` |
| Pair 4 | `G06_note_off_release_extended.wav` | native | 0.000 | 240000 | -4.948 | -11.945 | 0 | `f5f7c78569127ad0e35e92af97a037557d93fcec1e2154284d196553a3c6fa9c` |
| Pair 4 | `G07_sustain_cc64_extended.wav` | native | 0.000 | 240000 | -4.948 | -9.512 | 0 | `3ce2a1318670ba8e42a20c9b4d8d7b2c734db8e84a1c591a0dec978316ad2d41` |
| Pair 5 | `G09_eot_held_extended.wav` | native | 0.000 | 216000 | -7.450 | -14.357 | 0 | `9242bd0f1d23f20369de57b11fcda15b244204b75aaff0343cb6894dcd04bd93` |
| Pair 5 | `G09_eot_deferred_extended.wav` | native | 0.000 | 216000 | -7.450 | -14.357 | 0 | `9242bd0f1d23f20369de57b11fcda15b244204b75aaff0343cb6894dcd04bd93` |
| Pair 6A | `G08_single_ref_matched_extended.wav` | matched_loudness | -3.832 | 192000 | -14.801 | -18.000 | 0 | `eb383c47605f356e26bf09cc7d0e0d7f5668bb4f50ba7e3afcc263b0e6361717` |
| Pair 6A | `G08_polyphony_chord_matched_extended.wav` | matched_loudness | -8.602 | 192000 | -10.463 | -18.000 | 0 | `ce6ee71af30189a172d7e77ca47f23ecfcd62a9a1211050558b93c50ea73c361` |
| Pair 6B | `G08_single_ref_native_extended.wav` | native | 0.000 | 192000 | -10.969 | -14.168 | 0 | `11b3914630f7d26cc72980805b6e18984d6d33e531267501e6fc9d54df93f80b` |
| Pair 6B | `G08_polyphony_chord_native_extended.wav` | native | 0.000 | 192000 | -1.861 | -9.398 | 0 | `10beb7426bac75db987d7f646d732a90a30e646706af21c5294bfa67d84efbe8` |
| Pair 7 | `G10_voice_steal_hard_cut_extended.wav` | native | 0.000 | 192000 | +1.072 | -3.653 | 60800 | `e34d3effcf354b32ffb99db20276f8742e56a400673351276e559678352be01d` |
| Pair 7 (Mono Cut) | `G10_voice_stealing_monophonic_cut_extended.wav` | native | 0.000 | 192000 | -4.948 | -9.537 | 0 | `fbb3f570466781a217686313fc80732cf6269dd87648f8cbee4c8f4d5d9fc40c` |

## Local Windows Release Evidence

- **Compiler:** `MSVC 19.51.36256.0` (`Visual Studio 18 2026`, Windows SDK `10.0.26100.0`)
- **Flags:** `/W4 /WX /permissive-`
- **Build directory:** `%LOCALAPPDATA%\Temp\kse-build-imp-011-optA`
- **Warnings:** 0 project warnings (only MSBuild `MSB8029` due to building under `Temp`).
- **CTest result:** **`100% tests passed out of 15`** (`1.88 sec`), `kestrel_golden_reference_tests` passed in `0.17 sec`, `kestrel_extended_listening_tests` passed in `0.69 sec`.

## Linux GitHub Actions CI Evidence

Latest documentation-cleanup run (`b5a2f42732abd3930a1ce28c8ea30d27394fcb95`, #75):
- **Run:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50606258479 (`completed` / `success`)
- **Job:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50606258479/job/156152134971 (`build-and-test`, `completed` / `success`)
- **Artifact:** `kse-005-imp-011-golden-audio-75` (ID `17357618991`, `1,333,008` bytes, `40` zip entries = `27` original + `13` extended)
- **Download:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50606258479/artifacts/17357618991

Prior remediation run (`972b626b4a2b46d1485c9182a76f41044ff30c4d`, NB-1 & NB-2, #74):
- **Run:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50604596582 (`completed` / `success`)
- **Job:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50604596582/job/156146982292 (`build-and-test`, `completed` / `success`)
- **Artifact:** `kse-005-imp-011-golden-audio-74` (ID `17356409166`, `1,333,008` bytes, `40` zip entries = `27` original + `13` extended)
- **Download:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50604596582/artifacts/17356409166

Prior Option A audio-generation run (`769325ad2f50b8b0d481b7730804a9fd55d639c2`, #73):
- **Run:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50597539244 (`completed` / `success`)
- **Job:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50597539244/job/156124896915 (`build-and-test`, `completed` / `success`)
- **Artifact:** `kse-005-imp-011-golden-audio-73` (ID `17354880011`, `1,332,991` bytes, `40` zip entries = `27` original + `13` extended)
- **Download:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/actions/runs/50597539244/artifacts/17354880011

## Listening Results

| Pair | Test | Result |
|---|---|---|
| Pair 3 | Velocity Layers (`G05_velocity_layers_extended.wav`) | **PASS** |
| Pair 4 | Note Release vs CC64 Sustain (`G06` vs `G07` extended) | **PASS** |
| Pair 5 | EOT Equivalence (`G09` held vs deferred extended) | **PASS** |
| Pair 6A | Matched Loudness (`G08` single vs chord matched extended) | **PASS** |
| Pair 6B | Native Loudness (`G08` single vs chord native extended) | **PASS** |
| Pair 7 | Monophonic Hard Cut (`G10_voice_stealing_monophonic_cut_extended.wav`) | **PASS** (abrupt termination of 400 Hz and entry of 600 Hz clearly heard) |

For the 2-voice over-scale `G10` fixture (`+1.072 dBFS` peak), playback instructions require **at least `8 dB` of playback attenuation** (providing approximately `6 dB` of digital headroom below `0 dBFS` full scale).

## Known Limitations (KSE-005)

1. Linear interpolation only (higher-order/band-limited resampling deferred to KSE-006; aliasing expected on upward transposition).
2. Hard-cut voice stealing (de-clicking crossfades deferred to KSE-006; demonstrated by `G10`).
3. Dry playback only (no EQ, filter, compressor, reverb, or bus routing).
4. Offline preflight decode into `SampleBank` memory (disk streaming deferred).
5. No Kontakt/Synthage parity claim.

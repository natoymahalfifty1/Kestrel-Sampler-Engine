# KSE Phase 1 — Full Sample-Library and Instrument Inventory

**Status:** Completed (Read-Only Inventory)  
**Date:** 2026-12-27  
**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine` (`main` @ `ae89e9deae8907733e7b32528713cd68bde7fc6f`, PR #40 Draft @ `b0e68b6660b68cc3f027b2e2de4a23f9930c1133`)  
**Primary Mapping Export:** `D:\Synthage WAV Test\Synthage_Mapping_Export.json` (Kontakt `8.15.2`, `Synthage_Test_Extract`)  
**Primary WAV Directory:** `D:\Synthage WAV Test\Synthage_Test_Extract Samples`

---

## 1. Sample-Library Inventory Report

### 1.1 Local Directories Inspected (Read-Only)
| Directory | Contents | File Count | Total Size |
|---|---|---|---|
| `D:\Synthage WAV Test\Synthage_Test_Extract Samples` | Extracted `.wav` audio files | `20,074` | `22,528,828,106` B (`20.982 GiB`) |
| `D:\Synthage WAV Test\CFX Builder` | `.py` (1), `.txt` (1), `.json` (1) | `3` | `889,965` B |
| `D:\Synthage WAV Test\Collected Samples` | Empty directory | `0` | `0` B |
| `D:\Synthage` | `.sf2` (1), `.json` (4), `.wav` (792) | `797` | `1,484,078,909` B |
| `D:\SYNTHAGE 1.4` | Original Kontakt library (`.nkx` 13, `.nkc` 14, `.nkr` 1, `.nka` 4, `.nki` 1, `.nkm` 1) | `34` | `10,499,595,337` B (`9.779 GiB`) |
| `D:\Synthage Extract` | Extracted `.ncw` (`20,074`) + `.nki` (`1`) | `20,075` | `11,204,068,719` B (`10.435 GiB`) |

### 1.2 Extracted WAV Format, Frame & Duration Breakdown (`20,074` Files)
All `20,074` WAV files in `D:\Synthage WAV Test\Synthage_Test_Extract Samples` passed structural RIFF/WAVE header validation (`RIFF`/`WAVE` identifiers, chunk bounds/truncation, `fmt ` chunk structure, nonzero channels/sample rate, supported PCM/Extensible format & bit depth, `BlockAlign`, `ByteRate`, `data` chunk divisibility by bytes-per-frame, and overflow-safe frame calculation; `0` invalid headers, all `AudioFormat = 1` uncompressed PCM). Note: this verifies container/header integrity rather than decoding every PCM sample frame.

| Format (`AudioFormat=1` PCM) | Sample Rate | Bit Depth | Channels | File Count |
|---|---|---|---|---|
| PCM16 Mono | `11,025 Hz` | 16-bit | 1 | `3,811` |
| PCM16 Stereo | `11,025 Hz` | 16-bit | 2 | `13,504` |
| PCM24 Stereo | `11,025 Hz` | 24-bit | 2 | `448` |
| PCM16 Stereo | `22,050 Hz` | 16-bit | 2 | `2,310` |
| PCM16 Stereo | `48,000 Hz` | 16-bit | 2 | `1` |
| **Total** | — | — | — | **`20,074`** |

- **Total frames across all 20,074 WAVs:** `6,193,773,522`
- **Total audio duration:** `148.55 hours`
- **Frame count range:** `179 .. 1,688,665` frames
- **Duration range:** `0.016 s .. 120.409 s`

---

## 2. Missing, Orphaned, and Duplicate Asset Report

- **Unique sample references in `Synthage_Mapping_Export.json`:** `20,074` (`0` zones with empty `samplePath`, `0` group lookup issues, `0` required field read errors).
- **Physical `.wav` files in `D:\Synthage WAV Test\Synthage_Test_Extract Samples`:** `20,074`.
- **Missing sample references:** **`0`** (100% of referenced files exist on disk).
- **Orphaned audio files:** **`0`** (100% of disk files are referenced by at least one zone).
- **Cross-group sample sharing:** `7,246` unique WAV files are referenced by `> 1` group, explaining `38,274` total zones mapping to `20,074` unique files.
- **Duplicate audio content (SHA-256 across all `7,628` size-matched candidate files):**
  - **Duplicate hash sets:** `115` (verified strictly `2x:115` two-file pairs = `230` total files)
  - **Extra duplicate files:** `115`
  - **Redundant bytes:** `52,808,922` B (`50.36 MiB`)
  - **Examples:** Drum snare pairs such as `SD_Ludwig_4x14_D#1_127_1.wav == SD_Ludwig_4x14_D1_127_1.wav`, `SD_Zildjian_6.5x14_D#1_95_1.wav == SD_Zildjian_6.5x14_D1_95_1.wav`, `SD_Gretsch_5x14_D#1_127_2.wav == SD_Gretsch_5x14_D1_127_2.wav`.

---

## 3. Instrument / Category Catalog

`Synthage_Mapping_Export.json` defines `356` Kontakt groups and `38,274` zones organized under `12` category headers (`[ CATEGORY ]`), plus `65` visual separator groups (`=====================`) and `1` empty placeholder (`Empty`, group 3). There are **`278` non-empty instrument/articulation groups**.

| Category | Total Groups | Non-Empty Groups | Zones | Looped Zones | Fade Zones | Representative Groups / Articulations |
|---|---|---|---|---|---|---|
| `[ PIANO ]` | 36 | 29 | 15,335 | 0 | 0 | `CFX Premium` / `Pop` / `Studio` / `Stage` + `Damper` (792 zones each, keys 21..108, 9 vel layers) |
| `[ DX ]` | 20 | 16 | 3,129 | 0 | 0 | `The FM Piano`, `DX FM EP`, `Full Tine 1/2`, `TX816 E.Piano 1/2` (up to 14 vel layers) |
| `[ ORGAN ]` | 28 | 21 | 910 | 259 | 0 | `All 9 Bars`, `Js Jazz`, `888862200`, `Gospel` + `* Rotor` looped groups |
| `[ ELECTRIC ]` | 32 | 23 | 1,616 | 110 | 0 | `Clavi Wah`, `Clavi D.I.`, `Clavi Auto Wah`, `Clavi Phaser` + `* Key Off` groups |
| `[ ACOUSTIC ]` | 44 | 34 | 2,020 | 18 | 0 | `Active TRB`, `Vintage JB`, `Straight`, `Velo Bass` + `* Key Off` groups |
| `[ STRINGS ]` | 44 | 28 | 3,400 | 2,514 | 0 | `Chamber Strings AE`, `Rich Strings AE`, `Romance Strings AE`, `Seattle Sections AE`, `Film Strings Sustain AE` |
| `[ BRASS ]` | 20 | 16 | 1,039 | 940 | 0 | `Mellow/Modern Brass`, `Shake`, `Doit`, `Fall` |
| `[ SYNTH ]` | 24 | 19 | 544 | 433 | 0 | `Africa`, `Dance Surviver`, `Kustom`, `HyperSaw`, `Noiz Rezz`, `TranceSynth` |
| `[ LEAD ]` | 24 | 20 | 429 | 378 | 26 | `MOOG Sine/Tri/Saw/Saw OSC`, `Mars`, `Mars Octave` |
| `[ PADS ]` | 20 | 16 | 403 | 403 | 0 | `Ambient Synth`, `Bell Pad`, `Boys Choir Ah/Oh`, `Dark Atmo`, `Deep Dreams` |
| `[ OTHER ]` | 20 | 16 | 1,041 | 651 | 0 | `Latin Flute`, `Flute`, `Sweet Flute`, `Sweet Oboe`, `Marimba`, `Marimbell` |
| `[ DRUM ]` | 44 | 40 | 8,408 | 30 | 0 | `HR Rock Kit YMH A..D`, `HR Northeast Kit PRL A..D` (keys 33..59, 8 vel layers) |
| **Total** | **356** | **278** | **38,274** | **5,736** | **26** | — |

- Every non-empty group in `Synthage_Mapping_Export.json` reports `volumeDb = -6`, `tuneSemitones = 0`.
- `4` groups contain zones with `sampleStart != 0`; `2` groups contain zones with `sampleEnd != 0`; `2` groups contain zones with `tuneSemitones != 0`.

---

## 4. Mapping & Configuration Completeness Matrix

| Domain | Exported / Verified in `Synthage_Mapping_Export.json` | Missing / `UNKNOWN` from Export |
|---|---|---|
| Zone key/velocity ranges & root keys | **Complete** (`38,274` zones) | — |
| Zone & group `volumeDb` / `tuneSemitones` | **Complete** (group `-6 dB`, per-zone `volumeDb`) | Kontakt gain-staging curve & velocity->amp curve (**UNKNOWN**) |
| Key/velocity crossfades & loops | **Complete** (`5,736` looped zones, `26` fade zones) | Exact loop crossfade / multi-loop mode details beyond exported loop list (**UNKNOWN**) |
| Group activation & articulation routing | Group names (`Damper`, `Key Off`, `Rotor`, `Shake`, etc.) | Exact KSP gating / CC64 / note-off trigger conditions (**UNKNOWN**) |
| Voice allocation, polyphony & stealing | Not exported | Max voices, steal mode, fade-out ms (**UNKNOWN**) |
| Amplifier & Filter AHDSR envelopes | Partial UI observation for CFX LP2 (`0/15000/25000/0dB/300ms`) | All 278 groups' amp/filter envelopes & mod depths (**UNKNOWN**) |
| Velocity curves & KSP tables | Observed KSP uses multiple clamped velocity tables | Exact table formulas & per-instrument curves (**UNKNOWN**) |
| Per-group / Bus / Send FX & IRs | Partial UI observation for CFX & Bus 1 (`HD Plate Medium.NCW`, `dru.NCW`) | Bypass states & per-instrument `set_engine_par()` presets across all 278 groups (**UNKNOWN**) |

---

## 5. Unresolved Questions, Provenance & Distribution-Rights Register

1. **Provenance & Rights (Critical Gate Before Packaging):**
   - Source assets originate from `D:\SYNTHAGE 1.4` (`.nkx`/`.nkc`/`.nkr`/`.nki`/`.nkm`), `D:\Synthage Extract` (`.ncw`/`.nki`), and `D:\Synthage WAV Test\Synthage_Test_Extract Samples` (`.wav`), plus `D:\Synthage` (`.sf2` + 792 `.wav`).
   - Third-party Synthage WAVs, NCWs, NKIs, Kontakt binaries, and proprietary KSP source must **never** be committed to `Kestrel-Sampler-Engine` (per `AGENTS.md` Rule 3).
   - User/legal distribution rights for any future instrument pack must be verified before any asset packaging or redistribution.
2. **Technical Unknowns Blocking Full-Library Parity:**
   - **Memory vs. Disk Streaming:** `20,074` WAVs total `20.982 GiB` on disk (`~6.19B` frames; ~46+ GiB decoded Float32 planar!). Kestrel's current `512 MiB` RAM `SampleBank` budget cannot hold even a single full 88-key CFX group (~2.12 GB source), let alone the full library.
   - **Looping & Key/Vel Fades:** `5,736` zones require loop playback (Organ, Strings, Brass, Synth, Lead, Pads, Other).
   - **Articulation Semantics:** Exact activation rules for `Damper`, `Key Off`, `Rotor`, and KSP `set_engine_par()` presets are `UNKNOWN` without controlled Kontakt A/B renders.
   - **Sample Rate Distribution:** `99.995%` (`20,073 / 20,074`) of WAVs are `11,025 Hz` or `22,050 Hz` (`1` file is `48,000 Hz`).

---

## 6. Recommendations for Next Architecture Phase

1. **Do NOT load full instruments into `SampleBank` RAM:** Prioritize **DFD-style worker-thread disk streaming** with a bounded LRU cache and lock-free RT handoff so any of the 278 groups (including 88-key CFX Premium) can play within Kestrel's memory budget.
2. **Support Cross-Group Sample Sharing in Kestrel Manifests:** Because `7,246` WAVs are shared across multiple groups, keep `SampleBank` asset deduplication by canonical path/SHA-256 while allowing multiple zones/groups to bind to one shared `BoundedSampleAsset`.
3. **Verify Loop & Articulation Semantics on Representative Instruments:** Audit one looped instrument (e.g. `[ STRINGS ]` or `[ ORGAN ]`) and CFX `Damper` activation via isolated Kontakt A/B renders before designing Kestrel's multi-instrument manifest v2.
4. **Keep Asset Provenance Out-of-Repo:** Maintain local user-supplied sample paths / manifest builders outside Git, keeping `Kestrel-Sampler-Engine` strictly code + synthetic test fixtures.

---

## 7. Independent Audit Verification (2026-12-27)

An independent verification pass was executed against `inventory_audit.ps1`, `catalog_audit.ps1`, `task-6941.log`, `group_catalog.csv`, `Synthage_Mapping_Export.json`, and `D:\Synthage WAV Test\Synthage_Test_Extract Samples`. A sanitized, parameterized reproduction script (`tools/phase1_audit/audit_library.ps1`) and aggregate machine-readable summary (`tools/phase1_audit/phase1_aggregate_summary.json`) are committed alongside this report without proprietary assets.

1. **Stale progress line resolution:** During the initial Phase 1 execution, `task-6941` exceeded the 10 s synchronous wait threshold and emitted an interim status message (*"Scanning all 20,074 WAV headers and computing SHA-256 duplicate hashes. Waiting for completion."*). `task-6941.log` (lines 1–27) confirms `task-6941` subsequently ran to completion in `1m26s` with exit code `0`.
2. **Hash audit completeness:** `inventory_audit.ps1` bucketed all `20,074` files by exact `FileInfo.Length` and computed SHA-256 on all `7,628` files in buckets with `Count > 1`. Because files of unequal byte length cannot have identical SHA-256 digests, this guarantees zero missed duplicates.
3. **Reference-to-file & catalog cross-check:** Re-running independent queries against `group_catalog.csv`, `Synthage_Mapping_Export.json`, and disk files confirmed:
   - `totalGroups = 356`, `nonEmpty = 278`, `catHeaders = 12`, `separators = 65`, `emptyOther = 1` (`Empty`, group 3).
   - `sumZones = 38,274`, `sumLoops = 5,736` (`0` zones with `> 1` loop entry), `sumFades = 26`.
   - `Disk Check`: `count = 20,074`, `bytes = 22,528,828,106` (`20.982 GiB`).

## 8. R4 Strict Full-Library Reproduction (2026-12-27)

After the R4 path-normalization correction, the current committed `tools/phase1_audit/audit_library.ps1` was executed again against the full local mapping export and all physical WAV files at branch HEAD `8a0eaf3145bba89ae139c79e4a91dcfc2f8e1b5e` (the local worktree reported this same HEAD). The workstation did not have PowerShell 7 (`pwsh`); the run used Windows PowerShell 5.1:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "D:\\Projects\\KSE-Phase1-Phase2-Docs\\tools\\phase1_audit\\audit_library.ps1" -MappingJsonPath "D:\\Synthage WAV Test\\Synthage_Mapping_Export.json" -SamplesDir "D:\\Synthage WAV Test\\Synthage_Test_Extract Samples" -OutputSummaryPath "C:\\Users\\Caleb\\AppData\\Local\\Temp\\phase1_r4_strict_audit.json" -FailOnDuplicateBasename -FailOnInvalidWav
```

**Result:** exit code `0`; sanitized aggregate summary written successfully. The R4 run reconfirmed:

| Check | R4 result |
|---|---:|
| Unique sample references | `20,074` |
| Physical WAV files | `20,074` |
| Reference/file reconciliation | `20,074 : 20,074` |
| Missing references | `0` |
| Orphaned files | `0` |
| Ambiguous references | `0` |
| Duplicate basenames | `0` |
| Structurally invalid WAV headers | `0` |
| SHA-256 duplicate sets | `115` |
| Extra duplicate files | `115` |
| Total bytes | `22,528,828,106` (`20.982 GiB`) |
| Total frames | `6,193,773,522` |
| Total audio duration | `148.55 hours` |
| Size-matched SHA-256 candidates | `7,628` |

The format counts, group/zone counts, sharing counts, loop counts and fade counts were unchanged from the inventory above: `3,811` mono 11,025 Hz PCM16, `13,504` stereo 11,025 Hz PCM16, `448` stereo 11,025 Hz PCM24, `2,310` stereo 22,050 Hz PCM16, `1` stereo 48,000 Hz PCM16; `356` groups, `38,274` zones, `7,246` shared samples, `5,736` single-loop zones, `0` multi-loop zones and `26` fade zones.

The accompanying synthetic audit regression suite also passed on this R4 worktree: `test_audit_library.ps1: PASS (all assertions passed)`. The R4 strict audit establishes mapping/path reconciliation and structural RIFF/WAVE validation; it does **not** claim that every PCM sample frame was decoded or that Kontakt/KSP behavior and asset redistribution rights are fully resolved.

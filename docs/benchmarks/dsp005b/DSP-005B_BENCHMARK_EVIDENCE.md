# KSE-006 DSP-005b — Standalone Release Benchmark Evidence

- **Target:** `dsp005b_bench` (`docs/benchmarks/dsp005b/CMakeLists.txt`, `docs/benchmarks/dsp005b/dsp005b_bench.cpp`)
- **Compiler & Flags:** MSVC `19.51.36256.0` (x64), CMake `Release` (`/O2 /Ob2 /DNDEBUG /W4 /WX /permissive-`)
- **Sample Rate & Trial Protocol:** `48,000 Hz` stereo, `96,000` frames (`2.0 s`) per trial, `1` warmup + `5` timed trials, **median** reported.
- **Matrix (`108` configurations):**
  - `block_size`: `{64, 128, 512}`
  - `active_voices`: `{1, 16, 64}`
  - `bus_count`: `{1, 4, 8}`
  - `eq_bands`: `{0, 4}` (per bus + master)
  - `compressor`: `{off, on}` (per bus + master)
- **Raw CSV:** `docs/benchmarks/dsp005b/dsp005b_bench_results.csv` (`108` data rows)

## Mandatory Maximum Configuration (`64` stereo voices, `8` buses × `4` EQ bands + `8` bus compressors + `4` master EQ bands + `1` master compressor)

| Block Size | Active Voices | Buses | EQ Bands | Compressor | Median `ns/frame/voice` | Median `RTF` |
|---:|---:|---:|---:|---|---:|---:|
| 64 | 64 | 8 | 4 | on | 54.979 | 0.16890 |
| 128 | 64 | 8 | 4 | on | 53.852 | 0.16543 |
| 512 | 64 | 8 | 4 | on | 52.919 | 0.16257 |

- **Worst-Case Measured `RTF` across all `108` configurations:** `0.16890` (`64` frames/block max config on this desktop x64 host).
- **Performance Note:** Results are host-specific measurements on Windows x64 MSVC Release and do not constitute a universal real-time guarantee across mobile/embedded targets.

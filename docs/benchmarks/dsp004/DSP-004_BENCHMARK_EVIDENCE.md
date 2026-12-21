# DSP-004 Standalone Benchmark Evidence & Reproducibility

**Repository:** `natoymahalfifty1/Kestrel-Sampler-Engine`  
**Branch:** `feature/kse-006-dsp-004-group-bus-routing`  
**Host:** Windows 11 Pro `10.0.26300` AMD64, `13th Gen Intel(R) Core(TM) i5-13420H`, MSVC `19.51.36256.0` (`/O2` Release)

---

## 1. Notice of Superseded Initial Run

The initial benchmark run that reported `0.0565 ns/frame/voice` (`RTF = 0.000174`) for `64` voices (`all_disabled`) is **explicitly marked INVALID and SUPERSEDED**.

- **Root cause:** The initial harness did not reset `BusMixerState::voice_routing` between trials (`trial = -1 .. 4`), causing `cursors[slot].voice_id (0) != voice_routing[slot].voice_id (1)` on timed trials. `render_active_voices_routed()` Pass 1 properly rejected those trials with `PlaybackErrorCode::InvalidCursorState` (`6`), while the unvalidated harness ignored the return code and timed the early preflight return.
- **Remediation:** `dsp004_bus_bench.cpp` now resets `st.voice_routing` before each trial, asserts `engine.active_voice_count() == voices` before and after every trial, asserts `PlaybackErrorCode::None` and `BusMixerErrorCode::None` on every block, and accumulates output into a `volatile double sink`.

---

## 2. Benchmark Methodology

- **Source:** `docs/benchmarks/dsp004/dsp004_bus_bench.cpp`
- **Full CSV:** `docs/benchmarks/dsp004/dsp004_bench_results.csv` (`864` data rows, `0` failed trials)
- **Matrix (`864` configurations):**
  - Active voices: `{1, 16, 64}` (each voice mapped to its own key `[0 .. voices-1]` and group `v % groups`)
  - Groups: `{1, 8, 64, 256}`
  - Buses: `{1, 4, 8}`
  - Block sizes: `{64, 128, 512}`
  - Channel counts: `{mono, stereo}` (`1` or `2` channels per voice)
  - Modes: `{all_disabled, group_only, bus_only, combined}` (with `bus_1` pan `-0.1F` on `1`-bus `all_disabled` so `use_legacy_fast_path == false` and the routed mixer path is always exercised)
- **Duration:** `96,000` frames (`2.0 s` @ `48,000 Hz`) per trial, processed in `chunk = min(block_size, 96000 - f)` blocks.
- **Warmup & Trials:** `1` warmup trial (`trial = -1`, unrecorded) followed by `5` timed trials (`trial = 0 .. 4`).
- **Timing Source:** `std::chrono::steady_clock::now()` spanning the full `96,000`-frame block loop (`render_active_voices_routed` + `mix_and_process_buses`), excluding `VoiceEngine::create()`, `note_on()`, and off-RT plan/scratch allocation.
- **Median Calculation:** `std::sort(trials_ns.begin(), trials_ns.end()); median_ns = trials_ns[2];`.
- **Formulas:**
  - `median_ns_per_frame_per_voice = median_ns / (96000.0 * static_cast<double>(voices))`
  - `median_rtf = median_ns / 2.0e9` (ratio of wall-clock render time to `2.0 s` of audio)
- **Failed Trials:** `0` failed trials across all `864` rows; any `note_on`, `active_voice_count`, `render_active_voices_routed`, or `mix_and_process_buses` failure immediately aborts the benchmark with non-zero exit code.

---

## 3. Summary of Audited Results (`864/864` Rows Passed)

- **Lowest `ns/frame/voice`:** `64` mono voices, `1` group, `8` buses, `512` block, `group_only` → **`15.0434 ns/frame/voice`**, **`RTF = 0.046213`**.
- **Lowest `RTF` (`1`-voice `all_disabled`):** `1` mono voice, `64` groups, `1` bus, `512` block, `all_disabled` → **`15.1438 ns/frame/voice`**, **`RTF = 0.000727`**.
- **Worst-case `RTF`:** `64` stereo voices, `256` filtered groups, `8` filtered buses, `64` block, `combined` → **`362.3512 ns/frame/voice`**, **`RTF = 1.113143`**.
  - **Implication (`RTF > 1.0`):** When all `256` per-group stereo SVFs and `4`–`8` per-bus stereo SVFs are simultaneously active, the mixer processes up to `264` stereo SVF stages (`528` `process_svf_sample()` calls with per-sample `tan()` / `sin()` / `cos()`) per output frame, exceeding `1.0x` real-time on this CPU (`RTF` `1.1015`–`1.1131` at `64` stereo voices). Off-RT precomputed static SVF coefficients remain a future optimization candidate if 256-group simultaneous filtering is required in real time.

---

## 4. Reproducibility

Configure, build, and run `dsp004_bus_bench` from a clean out-of-tree Release build directory using the standalone `docs/benchmarks/dsp004/CMakeLists.txt`:

```powershell
# Windows MSVC Release (from repository root)
cmake -S docs/benchmarks/dsp004 -B build-dsp004-bench -DCMAKE_BUILD_TYPE=Release
cmake --build build-dsp004-bench --config Release --target dsp004_bus_bench --parallel
.\build-dsp004-bench\Release\dsp004_bus_bench.exe
```

On Linux (GCC/Clang + Ninja):

```bash
cmake -S docs/benchmarks/dsp004 -B build-dsp004-bench -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-dsp004-bench --target dsp004_bus_bench --parallel
./build-dsp004-bench/dsp004_bus_bench
```

It writes `dsp004_bench_results.csv` (`864` data rows) in the current working directory.

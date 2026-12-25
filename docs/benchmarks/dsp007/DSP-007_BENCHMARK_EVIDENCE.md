# KSE-006 DSP-007 — Partitioned Convolution Benchmark Evidence

## 1. Environment & Build Metadata
- **CPU:** `13th Gen Intel(R) Core(TM) i5-13420H` (x86_64, 8 cores / 12 logical processors, reported base/max clock `2100 MHz`)
- **Power / Pinning Policy:** Windows Power Scheme `Acer` (`6689084c-cd95-4746-9170-d3f1bce403ed`); WSL2 `scaling_governor: unavailable`; no manual thread pinning/affinity applied (`OS scheduler default`).
- **Toolchains & Release Flags:**
  - **Windows MSVC:** `19.51.36256.0` (Windows 11 Pro `10.0.26300`), `/O2 /W4 /WX /permissive-`
  - **WSL2 GCC:** `g++ (Ubuntu 15.2.0-16ubuntu1) 15.2.0` (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`), `-O3 -Wall -Wextra -Wpedantic -Werror`
  - **WSL2 Clang:** `Ubuntu clang version 21.1.8 (6ubuntu1)` (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`), `-O3 -Wall -Wextra -Wpedantic -Werror`
- **Clock & Overhead:** `std::chrono::steady_clock`; measured back-to-back clock read overhead: MSVC `53.1 ns`, GCC `56.9 ns`.
- **Outlier & Reporting Policy:** No outliers are discarded. All maxima (`obs_max_us`, `non_hop_max_us`, `single_hop_max_us`, `multi_hop_max_us`, `max_split_chunk_us`, `split_seq_total_max_us`, `cold_hop_us`) are **observed maxima** over the measured sample, not guaranteed worst-case bounds. Unmeasured categories (`0` calls, such as non-hop calls at `block_size >= 512`, single-hop calls at `block_size == 4096`, or multi-hop calls at `block_size <= 512`) are recorded as `NA`, never `0.000`.
- **Matrix:** `3` return counts (`1, 4, 7`) × `3` layouts (`Mono, Stereo, TrueStereo4`) × `3` durations (`1.0 s, 2.5 s, 5.0 s`) × `6` block sizes (`1, 17, 64, 128, 512, 4096`) = **`162` configurations per compiler**.
- **Warm-up, Measurement & Validation:**
  - Warm-up: `max(8, ceil(2048 / block_size))` calls.
  - Steady-state measurement: `max(64, ceil(16384 / block_size))` calls (`16,384` calls at `bs=1`, `964` at `bs=17`, `256` at `bs=64`, `128` at `bs=128`, `64` at `bs=512` and `4096`), yielding `32` hop events for `bs <= 128`, `64` hop events for `bs = 512`, and `512` hop events (`8` hops/call) for `bs = 4096`.
  - Cold-cache hop: measured after a `64 MiB` cache-eviction sweep outside the timed window.
  - MIDI-split sequence: `8` repetitions of the complete `17 + 495 + 31`-frame sequence starting from `fifo_pos == 0`, where chunk `1` (`495` frames) crosses the `512`-frame hop boundary; both `max_split_chunk_us` and `split_seq_total_max_us` / `split_seq_total_avg_us` are recorded.
  - Output validation: full-buffer `energy_sum` and FNV-1a `output_hash_hex` computed over all `bs` stereo samples outside the timed region, asserting `std::isfinite(energy_sum) && energy_sum > 0.0`.

## 2. Raw Data Files
- [dsp007_bench_msvc.csv](dsp007_bench_msvc.csv) (`162` rows)
- [dsp007_bench_gcc.csv](dsp007_bench_gcc.csv) (`162` rows)
- [dsp007_bench_clang.csv](dsp007_bench_clang.csv) (`162` rows)

## 3. Selected Summary Results (Observed Maxima & Averages)

| Compiler | Returns | Layout | Dur (s) | Block | Calls (Hops) | Avg (µs) | Obs Max (µs) | Non-Hop Max (µs) | Single-Hop Max (µs) | Multi-Hop Max (µs) | Max Split Chunk (µs) | Split Seq Total Max (µs) | Cold Hop (µs) |
|---|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| MSVC | 1 | Mono | 1.0 | 1 | 16384 (32) | 2.229 | 1068.900 | 27.300 | 1068.900 | NA | 939.200 | 950.400 | 1163.900 |
| MSVC | 1 | Mono | 1.0 | 128 | 128 (32) | 222.891 | 1033.700 | 15.500 | 1033.700 | NA | 932.800 | 943.800 | 887.300 |
| MSVC | 1 | Mono | 1.0 | 512 | 64 (64) | 688.831 | 1014.000 | NA | 1014.000 | NA | 975.700 | 990.900 | 1314.000 |
| MSVC | 1 | Mono | 1.0 | 4096 | 64 (512) | 6477.619 | 7031.800 | NA | NA | 7031.800 | 907.000 | 921.900 | 8773.200 |
| MSVC | 7 | TrueStereo4 | 5.0 | 1 | 16384 (32) | 107.824 | 60995.000 | 104.000 | 60995.000 | NA | 60585.500 | 60639.000 | 47265.500 |
| MSVC | 7 | TrueStereo4 | 5.0 | 128 | 128 (32) | 12870.101 | 60013.300 | 100.100 | 60013.300 | NA | 60673.300 | 60706.700 | 50575.300 |
| MSVC | 7 | TrueStereo4 | 5.0 | 512 | 64 (64) | 55204.519 | 62940.800 | NA | 62940.800 | NA | 60155.900 | 60202.300 | 53819.300 |
| MSVC | 7 | TrueStereo4 | 5.0 | 4096 | 64 (512) | 420731.514 | 470997.400 | NA | NA | 470997.400 | 58491.200 | 58553.800 | 460446.400 |
| GCC | 1 | Mono | 1.0 | 128 | 128 (32) | 195.701 | 889.310 | 25.574 | 889.310 | NA | 792.574 | 800.562 | 1110.497 |
| GCC | 1 | Mono | 1.0 | 512 | 64 (64) | 718.872 | 972.458 | NA | 972.458 | NA | 814.521 | 823.732 | 1035.252 |
| GCC | 7 | TrueStereo4 | 5.0 | 128 | 128 (32) | 12449.980 | 56508.864 | 88.280 | 56508.864 | NA | 51080.923 | 51113.675 | 53382.778 |
| GCC | 7 | TrueStereo4 | 5.0 | 512 | 64 (64) | 49055.077 | 67299.910 | NA | 67299.910 | NA | 95814.441 | 95845.436 | 52850.397 |
| Clang | 1 | Mono | 1.0 | 128 | 128 (32) | 187.811 | 799.206 | 9.913 | 799.206 | NA | 1009.449 | 1018.031 | 940.216 |
| Clang | 1 | Mono | 1.0 | 512 | 64 (64) | 726.464 | 848.159 | NA | 848.159 | NA | 975.484 | 984.287 | 994.498 |
| Clang | 7 | TrueStereo4 | 5.0 | 128 | 128 (32) | 12627.910 | 58050.877 | 62.495 | 58050.877 | NA | 54729.419 | 54757.636 | 44959.040 |
| Clang | 7 | TrueStereo4 | 5.0 | 512 | 64 (64) | 50667.071 | 58422.585 | NA | 58422.585 | NA | 53319.966 | 53355.060 | 54372.914 |

## 4. Performance Interpretation & Real-Time Deadline Disclosure
- Non-hop calls perform only FIFO ingress/egress and downstream aux DSP (`9.9–145.2 µs` observed max).
- Hop-boundary calls (`512`-frame FDL/FFT work) dominate observed maxima. For `1` Mono `1.0 s` return, observed single-hop maxima are `799.2–1068.9 µs` (`0.80–1.07 ms`, within `2.67 ms` @ `128` frames and `10.67 ms` @ `512` frames at 48 kHz).
- For **`7` concurrent `5.0 s` TrueStereo4 returns** (`469` partitions × `7` = `3,283` partition-returns, `~6.74M` complex multiplies per hop), **observed single-hop maxima are `52.0–67.3 ms`** (and `434.4–476.4 ms` at `block_size=4096` across 8 hops), which **exceeds real-time audio buffer deadlines** (`10.67 ms` for 512 frames). Uniform-partition (`B=512`) convolution at that maximum poly-return scale is suitable for offline rendering or must be bounded in live host presets; non-uniform partitioned convolution is deferred beyond DSP-007.

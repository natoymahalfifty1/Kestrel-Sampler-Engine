# KSE-006 DSP-007 — Partitioned Convolution Benchmark Evidence

## 1. Environment & Build Metadata
- **CPU:** `13th Gen Intel(R) Core(TM) i5-13420H` (x86_64, 8 cores / 12 logical processors, reported base/max clock `2100 MHz`)
- **Power / Pinning Policy:** Windows Power Scheme `Acer` (`6689084c-cd95-4746-9170-d3f1bce403ed`); WSL2 `scaling_governor: unavailable`; no manual thread pinning/affinity applied (`OS scheduler default`).
- **Toolchains & Release Flags:**
  - **Windows MSVC:** `19.51.36256.0` (Windows 11 Pro `10.0.26300`), `/O2 /W4 /WX /permissive-`
  - **WSL2 GCC:** `g++ (Ubuntu 15.2.0-16ubuntu1) 15.2.0` (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`), `-O3 -Wall -Wextra -Wpedantic -Werror`
  - **WSL2 Clang:** `Ubuntu clang version 21.1.8 (6ubuntu1)` (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`), `-O3 -Wall -Wextra -Wpedantic -Werror`
- **Clock & Overhead:** `std::chrono::steady_clock`; measured back-to-back clock read overhead: MSVC `53.8 ns`, GCC `57.5 ns`, Clang `~60 ns`.
- **Outlier Policy:** No outliers are discarded; `worst_us`, `hop_worst_us`, `non_hop_worst_us`, `midi_split_worst_us`, and `cold_hop_us` report the true observed maximum.
- **Matrix:** `3` return counts (`1, 4, 7`) × `3` layouts (`Mono, Stereo, TrueStereo4`) × `3` durations (`1.0 s, 2.5 s, 5.0 s`) × `6` block sizes (`1, 17, 64, 128, 512, 4096`) = **`162` configurations per compiler**.
- **Warm-up / Measurement:** Warm-up `max(4, ceil(1024 / block_size))` calls; measurement `max(16, ceil(1024 / block_size))` calls; cold-cache hop measured after a `64 MiB` cache-eviction sweep outside the timed window; MIDI-split worst-case measured across `17 + 495 + 31`-frame chunks (`3` reps). Output checksums verified finite to prevent dead-code elimination.

## 2. Raw Data Files
- [dsp007_bench_msvc.csv](dsp007_bench_msvc.csv) (`162` rows)
- [dsp007_bench_gcc.csv](dsp007_bench_gcc.csv) (`162` rows)
- [dsp007_bench_clang.csv](dsp007_bench_clang.csv) (`162` rows)

## 3. Selected Summary Results (Warm-Cache Steady State & Cold Hop)

| Compiler | Returns | Layout | Dur (s) | Block | Avg (µs) | Worst (µs) | Hop Worst (µs) | Non-Hop Worst (µs) | MIDI-Split Worst (µs) | Cold Hop (µs) |
|---|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|
| MSVC | 1 | Mono | 1.0 | 1 | 2.662 | 1184.300 | 1184.300 | 28.700 | 996.500 | 1227.100 |
| MSVC | 1 | Mono | 1.0 | 128 | 240.944 | 993.100 | 993.100 | 9.700 | 859.400 | 1067.900 |
| MSVC | 1 | Mono | 1.0 | 512 | 803.856 | 933.700 | 933.700 | 0.000 | 922.100 | 903.400 |
| MSVC | 7 | TrueStereo4 | 5.0 | 1 | 107.295 | 55319.900 | 55319.900 | 10.400 | 56646.000 | 59105.600 |
| MSVC | 7 | TrueStereo4 | 5.0 | 128 | 13168.575 | 58629.500 | 58629.500 | 49.500 | 56973.300 | 56852.100 |
| MSVC | 7 | TrueStereo4 | 5.0 | 512 | 53619.238 | 59103.400 | 59103.400 | 0.000 | 51535.200 | 56130.300 |
| GCC | 1 | Mono | 1.0 | 128 | 181.640 | 832.593 | 832.593 | 10.570 | 779.357 | 1002.608 |
| GCC | 1 | Mono | 1.0 | 512 | 386.652 | 459.081 | 459.081 | 0.000 | 367.101 | 470.722 |
| GCC | 7 | TrueStereo4 | 5.0 | 128 | 15031.060 | 71377.290 | 71377.290 | 33.395 | 67855.567 | 56966.358 |
| GCC | 7 | TrueStereo4 | 5.0 | 512 | 67455.841 | 85906.331 | 85906.331 | 0.000 | 58685.386 | 72558.225 |
| Clang | 1 | Mono | 1.0 | 128 | 216.112 | 1041.178 | 1041.178 | 9.708 | 907.980 | 604.159 |
| Clang | 1 | Mono | 1.0 | 512 | 745.463 | 926.823 | 926.823 | 0.000 | 910.681 | 994.446 |
| Clang | 7 | TrueStereo4 | 5.0 | 128 | 13026.840 | 59930.868 | 59930.868 | 36.591 | 54873.191 | 55109.649 |
| Clang | 7 | TrueStereo4 | 5.0 | 512 | 60029.857 | 75929.729 | 75929.729 | 0.000 | 65711.997 | 66929.957 |

## 4. Performance Interpretation & Real-Time Deadline Disclosure
- Non-hop calls perform only FIFO ingress/egress and downstream aux DSP (`4.2–147.2 µs`).
- Hop-boundary calls (`512`-frame FDL/FFT work) dominate worst-case latency. For `1` Mono `1.0 s` return, hop-boundary calls complete in `0.46–1.40 ms` (within `2.67 ms` @ `128` frames and `10.67 ms` @ `512` frames at 48 kHz).
- For **`7` concurrent `5.0 s` TrueStereo4 returns** (`469` partitions × `7` = `3,283` partition-returns, `~6.74M` complex multiplies per hop), **hop-boundary calls take `55.3–89.2 ms` worst-case** (and `421.9–897.6 ms` at `block_size=4096` across 8 hops), which **exceeds real-time audio buffer deadlines** (`10.67 ms` for 512 frames). Uniform-partition (`B=512`) convolution at that maximum poly-return scale is suitable for offline rendering or must be bounded in live host presets; non-uniform partitioned convolution is deferred beyond DSP-007.

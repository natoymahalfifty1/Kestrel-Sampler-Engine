# KSE-006 DSP-007 — Partitioned Convolution Benchmark Evidence

## 1. Environment & Build Metadata
- **CPU:** `13th Gen Intel(R) Core(TM) i5-13420H` (x86_64, 8 cores / 12 logical processors, reported base/max clock `2100 MHz`)
- **Power / Pinning Policy:** Windows Power Scheme `Acer` (`6689084c-cd95-4746-9170-d3f1bce403ed`); WSL2 `scaling_governor: unavailable`; no manual thread pinning/affinity applied (`OS scheduler default`).
- **Toolchains & Release Flags:**
  - **Windows MSVC:** `19.51.36256.0` (Windows 11 Pro `10.0.26300`), `/O2 /W4 /WX /permissive-`
  - **WSL2 GCC:** `g++ (Ubuntu 15.2.0-16ubuntu1) 15.2.0` (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`), `-O3 -Wall -Wextra -Wpedantic -Werror`
  - **WSL2 Clang:** `Ubuntu clang version 21.1.8 (6ubuntu1)` (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`), `-O3 -Wall -Wextra -Wpedantic -Werror`
- **Clock & Overhead:** `std::chrono::steady_clock`; measured back-to-back clock read overhead: MSVC `88.1 ns`, GCC `98.5 ns`.
- **Outlier & Reporting Policy:** No outliers are discarded. All maxima (`obs_max_us`, `non_hop_max_us`, `single_hop_max_us`, `multi_hop_max_us`, `max_split_chunk_us`, `split_seq_total_max_us`, `cold_call_us`) are **observed maxima** over the measured sample, not guaranteed worst-case bounds. Unmeasured categories (`0` calls) are recorded as `NA`, never `0.000`.
- **Matrix:** `3` return counts (`1, 4, 7`) × `3` layouts (`Mono, Stereo, TrueStereo4`) × `3` durations (`1.0 s, 2.5 s, 5.0 s`) × `6` block sizes (`1, 17, 64, 128, 512, 4096`) = **`162` configurations per compiler**.
- **Warm-up, Measurement & Validation:**
  - Warm-up: `max(8, ceil(2048 / block_size))` calls.
  - Steady-state measurement: `max(64, ceil(16384 / block_size))` calls (`16,384` calls at `bs=1`, `964` at `bs=17`, `256` at `bs=64`, `128` at `bs=128`, `64` at `bs=512` and `4096`), yielding `32` hop events for `bs <= 128`, `64` hop events for `bs = 512`, and `512` hop events (`8` hops/call) for `bs = 4096`.
  - Cold-cache call (`cold_call_us`, `cold_call_hops`): advances `511` frames, sweeps a `64 MiB` cache-eviction buffer outside the timed window, then times a single `block_size`-frame call. For `block_size = 1..512`, `cold_call_hops = 1`; for `block_size = 4096`, `cold_call_hops = 8` (eight hops, not one).
  - MIDI-split sequence: `8` repetitions of `17 + 495 + 31`-frame chunks starting from `fifo_pos == 0` (chunk `1` of `495` frames crosses the `512`-frame hop boundary); both `max_split_chunk_us` and `split_seq_total_avg_us` / `split_seq_total_max_us` are recorded.
  - Output validation: full-buffer `energy_sum` and FNV-1a `output_hash_hex` computed over all `bs` stereo samples outside the timed region, asserting `std::isfinite(energy_sum) && energy_sum > 0.0`.

## 2. Raw Data Files
- [dsp007_bench_msvc.csv](dsp007_bench_msvc.csv) (`162` rows)
- [dsp007_bench_gcc.csv](dsp007_bench_gcc.csv) (`162` rows)
- [dsp007_bench_clang.csv](dsp007_bench_clang.csv) (`162` rows)

## 3. Selected Summary Results (Observed Maxima & Averages)

| Compiler | Returns | Layout | Dur (s) | Block | Calls (Hops) | Avg (µs) | Obs Max (µs) | Non-Hop Max (µs) | Single-Hop Max (µs) | Multi-Hop Max (µs) | Max Split Chunk (µs) | Split Seq Total Max (µs) | Cold Call (µs, Hops) |
|---|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| MSVC | 1 | Mono | 1.0 | 1 | 16384 (32) | 2.263 | 1265.500 | 335.700 | 1265.500 | NA | 1566.700 | 1581.000 | 898.800 (1) |
| MSVC | 1 | Mono | 1.0 | 128 | 128 (32) | 209.608 | 1111.200 | 14.700 | 1111.200 | NA | 948.200 | 954.000 | 835.100 (1) |
| MSVC | 1 | Mono | 1.0 | 512 | 64 (64) | 841.169 | 2005.100 | NA | 2005.100 | NA | 1300.100 | 1309.000 | 963.500 (1) |
| MSVC | 1 | Mono | 1.0 | 4096 | 64 (512) | 7092.322 | 11483.300 | NA | NA | 11483.300 | 1398.000 | 1587.300 | 6133.500 (8) |
| MSVC | 7 | TrueStereo4 | 5.0 | 1 | 16384 (32) | 95.412 | 59727.000 | 322.200 | 59727.000 | NA | 53703.800 | 53745.000 | 52493.700 (1) |
| MSVC | 7 | TrueStereo4 | 5.0 | 128 | 128 (32) | 13434.598 | 80678.300 | 123.600 | 80678.300 | NA | 72455.700 | 72506.000 | 47953.800 (1) |
| MSVC | 7 | TrueStereo4 | 5.0 | 512 | 64 (64) | 60432.436 | 385359.100 | NA | 385359.100 | NA | 51562.000 | 51593.700 | 91563.300 (1) |
| MSVC | 7 | TrueStereo4 | 5.0 | 4096 | 64 (512) | 409741.378 | 649725.400 | NA | NA | 649725.400 | 49301.300 | 49380.300 | 358043.000 (8) |
| GCC | 1 | Mono | 1.0 | 128 | 128 (32) | 159.776 | 1209.131 | 10.016 | 1209.131 | NA | 788.478 | 849.288 | 800.819 (1) |
| GCC | 1 | Mono | 1.0 | 512 | 64 (64) | 583.138 | 953.407 | NA | 953.407 | NA | 841.969 | 846.400 | 421.727 (1) |
| GCC | 1 | Mono | 1.0 | 4096 | 64 (512) | 4405.423 | 6811.629 | NA | NA | 6811.629 | 372.799 | 375.033 | 6030.602 (8) |
| GCC | 7 | TrueStereo4 | 5.0 | 128 | 128 (32) | 10680.970 | 48751.923 | 67.063 | 48751.923 | NA | 44443.469 | 44468.296 | 44088.559 (1) |
| GCC | 7 | TrueStereo4 | 5.0 | 512 | 64 (64) | 40871.750 | 47481.540 | NA | 47481.540 | NA | 44453.921 | 44481.744 | 38498.169 (1) |
| GCC | 7 | TrueStereo4 | 5.0 | 4096 | 64 (512) | 318743.160 | 366383.872 | NA | NA | 366383.872 | 47470.127 | 47543.850 | 324706.953 (8) |
| Clang | 1 | Mono | 1.0 | 128 | 128 (32) | 174.192 | 969.019 | 132.112 | 969.019 | NA | 910.601 | 920.863 | 535.729 (1) |
| Clang | 1 | Mono | 1.0 | 512 | 64 (64) | 704.576 | 4797.765 | NA | 4797.765 | NA | 657.101 | 665.257 | 1189.941 (1) |
| Clang | 1 | Mono | 1.0 | 4096 | 64 (512) | 5313.306 | 6476.704 | NA | NA | 6476.704 | 884.342 | 900.154 | 6880.008 (8) |
| Clang | 7 | TrueStereo4 | 5.0 | 128 | 128 (32) | 12602.383 | 53382.710 | 77.561 | 53382.710 | NA | 50195.687 | 50224.299 | 48719.227 (1) |
| Clang | 7 | TrueStereo4 | 5.0 | 512 | 64 (64) | 49994.376 | 54012.798 | NA | 54012.798 | NA | 54354.429 | 54379.549 | 47054.015 (1) |
| Clang | 7 | TrueStereo4 | 5.0 | 4096 | 64 (512) | 391248.129 | 416703.666 | NA | NA | 416703.666 | 49737.991 | 49802.277 | 399479.655 (8) |

## 4. Performance Interpretation & Real-Time Deadline Disclosure
- Non-hop calls execute the full `mix_and_process_buses()` path—including structural and input-finiteness preflight, output and auxiliary scratch clearing, source-bus processing and direct-output summing, auxiliary send accumulation, and auxiliary FIFO ingress/egress plus return processing—skipping only the `512`-frame hop-boundary FFT/FDL convolution work for that call (`2.8–335.7 µs` observed max).
- Hop-boundary calls (`512`-frame FDL/FFT work) dominate observed maxima. For `1` Mono `1.0 s` return at `block_size=128`, observed single-hop maxima are `969.0–1209.1 µs` (`0.97–1.21 ms`, within `2.67 ms` @ `128` frames).
- For **`7` concurrent `5.0 s` TrueStereo4 returns** (`469` partitions × `7` = `3,283` partition-returns, `~6.74M` complex multiplies per hop), **observed single-hop maxima are `43.8–385.4 ms`** (and `366.4–649.7 ms` at `block_size=4096` across 8 hops), which **exceeds real-time audio buffer deadlines** (`10.67 ms` for 512 frames). Uniform-partition (`B=512`) convolution at that maximum poly-return scale is suitable for offline rendering or must be bounded in live host presets; non-uniform partitioned convolution is deferred beyond DSP-007.

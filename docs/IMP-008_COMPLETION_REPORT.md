# KSE-005 IMP-008 Completion Report — Bounded-block float32 WAV Stream Writer

**Branch:** `codex/kse-005-imp-008-wav-writer`
**Base commit (`main`):** `4bb12183244180e7d8b85f7ca9e4258ca1ea630d`
**Tracking issue:** https://github.com/natoymahalfifty1/Kestrel-Sampler-Engine/issues/15
**Specification:** `docs/KSE-005_OFFLINE_RENDERER_SPEC.md` v14 Sections 7, 8.3, and 9

## Summary of Changes

1. **`include/kestrel/wav_writer.hpp`** (new public header)
   - `WavWriteErrorCode` (`None`, `IoError`, `InvalidBuffer`, `OutputTooLarge`, `AlreadyFinalized`)
   - `WavWriteError`, `WavWriteResult`, `WavStreamOpenResult`
   - `kMaxWavStreamBlockFrames = 4096U`, `kWavFloat32HeaderBytes = 56U`, `kWavRiffOverheadAfterSize = 48U`
   - `detail::check_wav_riff_bounds()` — overflow-safe RIFF/data/frame-count boundary helper directly testable at `UINT32_MAX` boundaries without allocating multi-gigabyte fixtures.
   - `WavFloat32StreamWriter` (`open()`, move constructor/assignment, destructor, `append_interleaved_block()`, `finalize()`, `abort_and_remove()`, `frames_written()`, `max_block_frames()`, `staging_capacity_bytes()`).
   - `write_wav_float32_file()` convenience API implemented directly on top of `WavFloat32StreamWriter`.
2. **`src/wav_writer.cpp`** (new core implementation)
   - `static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4U)`.
   - Validates `channel_count` in `{1, 2}`, `sample_rate > 0` (without `uint32_t` `byte_rate` overflow), and `max_block_frames` in `[1, kMaxWavStreamBlockFrames]`.
   - Allocates `staging_bytes_` **once** in `open()` with exact size `max_block_frames * channel_count * 4`.
   - Writes exact 56-byte little-endian ITU-R BS.2088-1 header (`RIFF`, placeholder `riff_size` at offset `4`, `WAVE`, `fmt ` with tag `0x0003`, `fact` with placeholder `dwSampleLength` at offset `44`, `data` with placeholder `data_size` at offset `52`).
   - Serializes every `float` sample via `std::bit_cast<std::uint32_t>` and explicit little-endian byte emission (never raw native memory writes).
   - Enforces `total_frames <= UINT32_MAX` and `48 + data_bytes <= UINT32_MAX` before writing; aborts and removes partial file on `OutputTooLarge`, write/seek/flush/close errors, or unfinalized destruction.
   - Custom move construction/assignment transfers file ownership safely and cleans up any unfinalized file replaced during move assignment; self-move is safe.
3. **`tests/wav_writer_tests.cpp`** (new test suite)
   - Standalone header compile check (`"kestrel/wav_writer.hpp"` included first).
   - Verifies exact 56-byte header fields/offsets, IEEE-754 LE bit patterns (including `-0.0F` and sensitive bit patterns), empty output and mono round-trip, arbitrary append partition byte-identity, all validation error paths, exact `UINT32_MAX` RIFF/frame boundary arithmetic, destructor/abort/idempotent-abort cleanup, move construction/assignment/self-move ownership safety, multi-block convenience API (`> 4096` frames), and KSE-002 `decode_wav_file()` round-trip compatibility.
4. **`CMakeLists.txt`**
   - Added `src/wav_writer.cpp` to `kestrel_core`.
   - Registered `kestrel_wav_writer_tests` as the 11th CTest suite under strict warnings (`/W4 /WX /permissive-` and `-Wall -Wextra -Wpedantic -Werror`).

## Local Validation Evidence (Windows Release)

- **Compiler:** `MSVC 19.51.36256.0` (`Visual Studio 18 2026`, Windows SDK `10.0.26100.0`)
- **Build directory:** `%LOCALAPPDATA%\Temp\kse-build-imp-008` (clean configure, Release build, `/W4 /WX /permissive-`)
- **Compiler warnings:** 0 warnings from project source files (MSBuild emitted `MSB8029` only because the build dir resides under `Temp`).
- **CTest result:** `100% tests passed out of 11` (`1.14 sec`):
  1. `kestrel_core_tests` — Passed (0.04s)
  2. `kestrel_wav_reader_tests` — Passed (0.04s)
  3. `kestrel_manifest_tests` — Passed (0.03s)
  4. `kestrel_zone_selector_tests` — Passed (0.13s)
  5. `kestrel_voice_engine_tests` — Passed (0.03s)
  6. `kestrel_bounded_arena_tests` — Passed (0.03s)
  7. `kestrel_sample_bank_tests` — Passed (0.12s)
  8. `kestrel_midi_file_tests` — Passed (0.52s)
  9. `kestrel_midi_scheduler_tests` — Passed (0.03s)
  10. `kestrel_sample_cursor_tests` — Passed (0.06s)
  11. `kestrel_wav_writer_tests` — Passed (0.05s)

## PR #16 Remediation (R1–R3)

Following independent review of PR #16 (`65925c7cc3e040b284807f2e7d287ae8ad190e7d`), all three findings were resolved:

- **R1 — Unsafe cleanup after failed initial open:** Removed the unconditional `std::filesystem::remove(path, ec)` in `WavFloat32StreamWriter::open()` when `stream_.open()` fails. Only files opened and owned by the writer (`open_ == true`) are removed on abort/destruction. Added a regression test verifying that opening an existing empty directory fails with `IoError` without deleting the directory.
- **R2 — Invalid append leaves partial output alive:** Updated `append_interleaved_block()` in `src/wav_writer.cpp` to call `abort_and_remove()` on both `InvalidBuffer` failure paths (misaligned sample count and `block_frames > max_block_frames_`). Updated `tests/wav_writer_tests.cpp` to verify that partial files are removed and subsequent `append_interleaved_block()` / `finalize()` calls fail safely with `IoError`.
- **R3 — Unhandled allocation failure:** Caught `std::bad_alloc` around `writer.staging_bytes_.resize(staging_size)` in `open()` (before opening the output file) and around `block.resize(...)` in `write_wav_float32_file()` (calling `writer.abort_and_remove()`), returning defined `WavWriteErrorCode::IoError` results. Added `test_allocation_failure_handling()` with `KESTREL_NOINLINE` global `operator new`/`delete` failure injection verifying no throw and no partial output file.

### Remediation Local Validation Evidence (Windows Release)

- **Compiler:** `MSVC 19.51.36256.0` (`Visual Studio 18 2026`, Windows SDK `10.0.26100.0`)
- **Build directory:** `%LOCALAPPDATA%\Temp\kse-build-imp-008-r1` (clean configure, Release build, `/W4 /WX /permissive-`)
- **Compiler warnings:** 0 warnings from project source files (MSBuild emitted `MSB8029` only because the build dir resides under `Temp`).
- **CTest result:** `100% tests passed out of 11` (`1.09 sec`):
  1. `kestrel_core_tests` — Passed (0.04s)
  2. `kestrel_wav_reader_tests` — Passed (0.02s)
  3. `kestrel_manifest_tests` — Passed (0.03s)
  4. `kestrel_zone_selector_tests` — Passed (0.11s)
  5. `kestrel_voice_engine_tests` — Passed (0.02s)
  6. `kestrel_bounded_arena_tests` — Passed (0.02s)
  7. `kestrel_sample_bank_tests` — Passed (0.08s)
  8. `kestrel_midi_file_tests` — Passed (0.52s)
  9. `kestrel_midi_scheduler_tests` — Passed (0.03s)
  10. `kestrel_sample_cursor_tests` — Passed (0.06s)
  11. `kestrel_wav_writer_tests` — Passed (0.09s)

## PR #16 R3 Final Remediation (R3-A & R3-B)

Following re-review of PR #16 (`497e042940e3eef365394c46731f212b2139c070`):

- **R3-A — Targeted convenience allocation-failure test:** Upgraded `ScopedFailAlloc` in `tests/wav_writer_tests.cpp` to match a disjoint byte range `[min_bytes, max_bytes]` (with `+64 B` slack for STL big-allocation alignment padding such as MSVC's `+39 B` header) and added a `triggered()` assertion. The test now targets:
  - Staging allocation inside `open()`: `[32768, 32832]` — must trigger, return `IoError`, create no file.
  - Convenience `block.resize()` inside `write_wav_float32_file()` (with `AudioBuffer(2, 2048)`): `[16384, 16448]` — 32,768 B staging allocation succeeds, 16,384 B block allocation must trigger, return `IoError`, remove partial file.
- **R3-B — Path-copy allocation-failure handling:** Wrapped `writer.path_ = path;` in `WavFloat32StreamWriter::open()` (`src/wav_writer.cpp`) in a `try`/`catch (const std::bad_alloc&)` returning `WavWriteErrorCode::IoError` before allocating staging or opening the stream. Added a regression test using `max_block_frames = 1` (`8 B` staging) and a `1,024`-char path with `ScopedFailAlloc(512, 8192)`, asserting `fail.triggered()`, `!res.ok()`, `IoError`, and no file created.

### R3-A/R3-B Local Validation Evidence (Windows Release)

- **Compiler:** `MSVC 19.51.36256.0` (`Visual Studio 18 2026`, Windows SDK `10.0.26100.0`)
- **Build directory:** `%LOCALAPPDATA%\Temp\kse-build-imp-008-r3` (clean configure, Release build, `/W4 /WX /permissive-`)
- **Compiler warnings:** 0 warnings from project source files (MSBuild emitted `MSB8029` only because the build dir resides under `Temp`).
- **CTest result:** `100% tests passed out of 11` (`1.11 sec`):
  1. `kestrel_core_tests` — Passed (0.05s)
  2. `kestrel_wav_reader_tests` — Passed (0.03s)
  3. `kestrel_manifest_tests` — Passed (0.03s)
  4. `kestrel_zone_selector_tests` — Passed (0.15s)
  5. `kestrel_voice_engine_tests` — Passed (0.03s)
  6. `kestrel_bounded_arena_tests` — Passed (0.03s)
  7. `kestrel_sample_bank_tests` — Passed (0.09s)
  8. `kestrel_midi_file_tests` — Passed (0.53s)
  9. `kestrel_midi_scheduler_tests` — Passed (0.03s)
  10. `kestrel_sample_cursor_tests` — Passed (0.04s)
  11. `kestrel_wav_writer_tests` — Passed (0.06s)

## PR #16 Final R3 Error-Reporting Hardening

- Added `noexcept` non-allocating fallback helpers `make_open_oom_error()` and `make_write_oom_error()` in `src/wav_writer.cpp` returning `WavWriteErrorCode::IoError` with an empty default-constructed `std::string` message (zero dynamic allocation).
- Updated all three `std::bad_alloc` handlers (`writer.path_ = path`, `writer.staging_bytes_.resize(staging_size)`, and `block.resize(...)` in `write_wav_float32_file()`) to return those helpers while preserving partial-file cleanup.
- Extended `ScopedFailAlloc` in `tests/wav_writer_tests.cpp` with `keep_failing_after_trigger = true` across all three OOM tests, proving that fallback error construction and cleanup trigger zero subsequent allocations and do not throw another `std::bad_alloc`.
- Also records the `std::filesystem::exists(long_path, exists_ec)` fix (`c4be2405543bf5494d6394ed16617e97ca450328`) that resolved `ENAMETOOLONG` on Linux CI.

### Final R3 Hardening Local Validation Evidence (Windows Release)

- **Compiler:** `MSVC 19.51.36256.0` (`Visual Studio 18 2026`, Windows SDK `10.0.26100.0`)
- **Build directory:** `%LOCALAPPDATA%\Temp\kse-build-imp-008-r3-final` (clean configure, Release build, `/W4 /WX /permissive-`)
- **Compiler warnings:** 0 warnings from project source files (MSBuild emitted `MSB8029` only because the build dir resides under `Temp`).
- **CTest result:** `100% tests passed out of 11` (`1.09 sec`):
  1. `kestrel_core_tests` — Passed (0.05s)
  2. `kestrel_wav_reader_tests` — Passed (0.03s)
  3. `kestrel_manifest_tests` — Passed (0.03s)
  4. `kestrel_zone_selector_tests` — Passed (0.13s)
  5. `kestrel_voice_engine_tests` — Passed (0.04s)
  6. `kestrel_bounded_arena_tests` — Passed (0.03s)
  7. `kestrel_sample_bank_tests` — Passed (0.10s)
  8. `kestrel_midi_file_tests` — Passed (0.51s)
  9. `kestrel_midi_scheduler_tests` — Passed (0.03s)
  10. `kestrel_sample_cursor_tests` — Passed (0.05s)
  11. `kestrel_wav_writer_tests` — Passed (0.05s)

## Known Limitations / Deferred Scope

- Does not implement `offline_renderer.hpp`, `render_midi_to_buffer()`, `render_midi_to_wav_file()`, audio analysis, FFT, golden MIDI renders, or platform adapters (out of scope per Issue #15).
- Disk-full / mid-write OS I/O failure is not deterministically injected on portable standard `std::ofstream`; open failure (empty path, missing parent directory), abort/destructor cleanup, and `UINT32_MAX` boundary arithmetic are deterministically tested.
- Local host does not have `g++`, `clang++`, or WSL installed; Linux GCC verification runs on GitHub Actions upon PR push.

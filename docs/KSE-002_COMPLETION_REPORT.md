# KSE-002 Completion Report — WAV Reader & Instrument Manifest

**Date:** 2026-12-19  
**Milestone:** KSE-002 (WAV Reader and Versioned Instrument Manifest)  
**Tracking Issue:** #2  

## Scope Delivered
- **Safe WAV RIFF Parser & Decoder** ([`wav_reader.hpp`](../include/kestrel/wav_reader.hpp), [`wav_reader.cpp`](../src/wav_reader.cpp))
  - Parses RIFF/WAVE headers and chunks with 64-bit bounds arithmetic, word-aligned chunk padding, and `RIFX` big-endian rejection.
  - Supports `PCM16`, `PCM24` (with 24-bit sign extension), `PCM32`, `IEEE float32`, and `WAVE_FORMAT_EXTENSIBLE` (PCM / IEEE float GUIDs).
  - Extensible policy: requires `18 + cbSize <= fmt_chunk_size`, requires `valid_bits == bits_per_sample` for PCM (rejects non-equal valid/container bit depths with `WavErrorCode::UnsupportedFormat`), and requires `valid_bits == 32` for IEEE float32 (`WavErrorCode::InvalidFmtChunk`).
  - Rejects odd-sized RIFF chunks missing their required word-alignment pad byte (`WavErrorCode::TruncatedChunk`) and rejects non-finite (`NaN`, `±Inf`) IEEE float32 samples (`WavErrorCode::InvalidSampleData`).
- **Bounded Dependency-Free JSON Parser** ([`json_parser.hpp`](../src/json_parser.hpp), [`json_parser.cpp`](../src/json_parser.cpp))
  - Enforces max input size (`16 MiB`) and max nesting depth (`64`).
  - Supports RFC 8259 string escapes including UTF-16 surrogate pairs (and rejects unpaired surrogates).
  - Rejects duplicate object keys and trailing non-whitespace tokens.
- **Versioned Instrument Manifest** ([`instrument_manifest.hpp`](../include/kestrel/instrument_manifest.hpp), [`instrument_manifest.cpp`](../src/instrument_manifest.cpp))
  - Validates `schema_version == 1`, unique group/zone IDs, group references, key/velocity bounds (`0..127`), `sample_start`/`sample_end`/loop bounds, and optional 64-hex `sha256`.
  - Enforces safe relative asset paths (`is_safe_relative_asset_path`): rejects empty paths, leading/trailing slashes, drive letters, `.` / `..` traversal segments, and control characters.
- **Unit Tests** ([`wav_reader_tests.cpp`](../tests/wav_reader_tests.cpp), [`instrument_manifest_tests.cpp`](../tests/instrument_manifest_tests.cpp))
  - Covers PCM16/24/32, IEEE float32, `WAVE_FORMAT_EXTENSIBLE`, odd-byte `JUNK` chunk padding, `data`-before-`fmt `, `NaN`/`+Inf` float rejection, truncated headers/chunks, overflow chunk sizes (`0xFFFFFFFF`), unaligned data, duplicate keys, deep nesting, surrogate errors, duplicate IDs, loop/key/velocity boundaries, and path traversal.

## Real-Time Audio Safety
- All file I/O, JSON parsing, manifest validation, and WAV decoding live in non-real-time loader functions (`parse_wav_metadata`, `decode_wav`, `read_wav_metadata_file`, `decode_wav_file`, `parse_instrument_manifest_json`, `load_instrument_manifest_file`).
- No platform APIs, audio callback allocations, or mutex locks were introduced into `kestrel_core`.

## Audit Fixes Applied
1. Added `WavErrorCode::InvalidSampleData` and rejected non-finite `Float32` samples (`NaN`/`±Inf`) during `decode_wav`.
2. Enforced `valid_bits == 32` for `WAVE_FORMAT_EXTENSIBLE` IEEE float32 streams.
3. Rejected duplicate JSON object keys in `json_parser.cpp` to prevent key-smuggling.
4. Added UTF-16 surrogate pair decoding and unpaired-surrogate rejection in `json_parser.cpp`.
5. Hardened `is_safe_relative_asset_path` against `.` segments, trailing slashes, and control characters, and validated `loop` bounds against `[sample_start, sample_end]`.

## KSE-002-R1 Remediation Fixes Applied
1. **Extensible PCM valid-bit policy:** Explicitly rejected `valid_bits != bits_per_sample` for `WAVE_FORMAT_EXTENSIBLE` PCM (`WavErrorCode::UnsupportedFormat`), and added passing (`24`-in-`24`) and failing (`20`-in-`24`) regression tests.
2. **Extensible `cbSize` bounds:** Validated `18 + cbSize <= chunk.size()` in `parse_fmt_chunk` (`WavErrorCode::InvalidFmtChunk`) and added a regression test.
3. **Odd-sized RIFF chunk pad byte:** Required the full word-padded chunk extent (`padded_size_u64`) to fit within the RIFF container (`WavErrorCode::TruncatedChunk`), rejecting odd-sized final chunks missing their pad byte.
4. **JSON double-to-float overflow:** Validated `std::isfinite(static_cast<float>(*d))` in `get_optional_float` (`ManifestErrorCode::InvalidFieldValue`) and added regression tests for `1e300` / `-1e300`.

## Clean Windows Build & Test Evidence
- **Compiler:** `MSVC 19.51.36256.0` (Visual Studio 18 2026, Windows SDK `10.0.26100.0`)
- **CMake / CTest:** `4.4.3`
- **Commands:**
  ```powershell
  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
  cmake --build build --config Release
  ctest --test-dir build -C Release --output-on-failure
  ```
- **Build Result:** Exit code `0`, 0 warnings, 0 errors (`/W4 /WX /permissive-`).
- **CTest Output:**
  ```text
  Test project D:/projects/Kestrel-Sampler-Engine/build
      Start 1: kestrel_core_tests
  1/3 Test #1: kestrel_core_tests ...............   Passed    0.03 sec
      Start 2: kestrel_wav_reader_tests
  2/3 Test #2: kestrel_wav_reader_tests .........   Passed    0.02 sec
      Start 3: kestrel_manifest_tests
  3/3 Test #3: kestrel_manifest_tests ...........   Passed    0.02 sec

  100% tests passed out of 3

  Total Test time (real) =   0.08 sec
  ```

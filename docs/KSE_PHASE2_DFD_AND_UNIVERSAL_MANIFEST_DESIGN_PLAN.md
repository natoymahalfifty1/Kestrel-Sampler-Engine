# KSE Phase 2 — DFD Streaming & Universal Multi-Instrument Manifest Architecture (DESIGN ONLY)

**Status:** Proposed Design (No Implementation Authorized)  
**Date:** 2026-12-27  
**Baseline:** `origin/main` @ `ae89e9deae8907733e7b32528713cd68bde7fc6f`  
**Input Evidence:** `docs/KSE_PHASE1_SAMPLE_LIBRARY_INVENTORY.md`

> **Scope Notice:** This is a **DESIGN-ONLY** specification. No C++ headers, source files, DSP code, or DFD streaming implementations are authorized until the user reviews and formally accepts this design and resolves the open decisions in Section 11. Unknown Kontakt/KSP parameters remain explicitly marked `UNKNOWN`.

---

## 1. Design Drivers from Phase 1 Inventory

Phase 1 verified the following scale and constraints for the local multisample library:
- **Storage & Frame Scale:** `20,074` valid PCM WAV files totaling `22,528,828,106` bytes (`20.982 GiB`, `6,193,773,522` frames, `148.55` audio hours). Fully decoded planar Float32 RAM storage would require `> 46 GiB`, far exceeding Kestrel's current `512 MiB` `SampleBank` RAM budget.
- **Instrument & Zone Scale:** `356` groups (`12` category headers, `65` visual separators, `1` empty placeholder, `278` non-empty groups) and `38,274` zones.
- **Cross-Group Sharing & Deduplication:** `7,246` unique WAVs are referenced by `> 1` group; `115` SHA-256 duplicate pairs (`50.36 MiB`) exist on disk.
- **Looping & Fades:** `5,736` zones have `1` active loop (`0` multi-loop zones); `26` zones in `[ LEAD ]` have non-zero key/velocity fades.
- **Formats:** `11,025 Hz` (mono 16-bit, stereo 16-bit, stereo 24-bit), `22,050 Hz` (stereo 16-bit), and `48,000 Hz` (stereo 16-bit).
- **Real-Time Rules (`AGENTS.md`):** Audio callback must never allocate, lock a mutex, access files, or perform unbounded work.

---

## 2. Universal Instrument Manifest Schema (`schema_version = 2`)

Extend Kestrel's manifest format cleanly while preserving `schema_version = 1` compatibility:

- **Top-level fields:**
  - `schema_version`: `2` (v1 remains supported via Section 9).
  - `instrument`: `{ id, name, category, author, version, source_provenance }`.
  - `assets[]`: Deduplicated sample asset table `{ asset_id, path, sha256, sample_rate, channel_count, bit_depth, frame_count, preload_frames }`.
  - `groups[]`: `{ id, name, articulation, gain_db, pan, output_bus, polyphony_limit (optional), activation_condition (optional) }`.
  - `zones[]`: `{ id, group_id, asset_id, key_low, key_high, root_key, velocity_low, velocity_high, key_low_fade, key_high_fade, velocity_low_fade, velocity_high_fade, gain_db, tuning_cents, pan, sample_start, sample_end, loop { enabled, start_frame, end_frame } }`.
  - `dsp_chain` (optional): Declarative per-group, bus, send, and master EQ/SVF/compressor/convolution/delay parameters (with `UNKNOWN` fields omitted or explicitly marked unconfigured).
- **Validation:** Reject duplicate IDs, unknown `group_id` / `asset_id`, unsafe/non-relative paths (unless explicitly configured local library root), invalid key/velocity ranges, and out-of-bounds loop/sample offsets off-RT.

---

## 3. Category & Instrument Catalog Model

- **Library Catalog Index (`library_catalog.json`, off-RT only):**
  - Stores lightweight metadata for browsing without opening WAVs: `categories[]` (`12` categories), `instruments[]` (`instrument_id`, `display_name`, `category`, `manifest_path`, `group_count`, `zone_count`, `estimated_preload_bytes`, `completeness_status`).
  - Separates visual Kontakt separators (`=====================` / `Empty`) from playable instruments during catalog generation.
- **UI Separation:** The browser UI queries `LibraryCatalog` on the UI/control thread and issues an off-RT `load_instrument(instrument_id)` command to the host controller; the RT audio thread never sees catalog strings or JSON.

---

## 4. Shared Sample Asset Identity & Deduplication

- **Canonical Asset Identity:** Keyed by `(canonical_relative_path, sha256)` in `assets[]` within an instrument manifest and in a shared `DfdAssetRegistry` across loaded instruments.
- **Cross-Group Sharing:** All `7,246` cross-group shared references bind to a single `AssetId` / `DfdAssetHandle` instead of duplicating preload buffers or file descriptors.
- **Content-Hash Deduplication:** Optional off-RT manifest builder can alias identical SHA-256 files (such as the `115` drum snare pairs) to one canonical `AssetId` while preserving per-zone `gain_db`, `tuning_cents`, and `key`/`velocity` bounds.

---

## 5. DFD Streaming & Prefetch Architecture

To play a `20.982 GiB` library within bounded RAM:

1. **Preload Head Buffer (RAM, immutable at load):**
   - For each zone/asset in the active instrument, decode the first `N_preload` frames (e.g., `8,192` frames @ source rate: ~`64 KiB` per stereo float32 asset; `792` CFX zones = ~`50 MiB`!).
   - Guarantees **instant zero-latency NoteOn** on the RT thread with zero disk I/O at attack time.
2. **Worker-Thread Stream Pool & Ring Buffers:**
   - Preallocated fixed pool of `K` stream slots (matching `max_voices`, e.g. `64`–`128` streams).
   - Each stream owns a bounded lock-free SPSC planar Float32 ring buffer (`SpscStreamBuffer`, e.g. `32,768` frames per channel = `256 KiB` stereo).
   - On `NoteOn` in the RT thread, if the voice is expected to outlive `preload_frames`, the RT thread publishes a lock-free `StreamOpenRequest{voice_id, asset_id, start_frame}` into a bounded SPSC request queue (`Voice -> Worker`).
   - Dedicated **DFD Worker Thread(s)** open/read PCM16/PCM24 WAV chunks from disk, decode into Float32 planar samples, and push into the stream's SPSC ring buffer.
3. **RT Audio Thread Consumption:**
   - Reads from `preload_buffer` for frames `[0, preload_frames)`, then seamlessly reads from the stream's SPSC ring buffer for frames `>= preload_frames`.
   - Zero heap allocation, zero mutexes, zero syscalls on the audio thread.

---

## 6. Loop-Aware Streaming & Buffer Boundaries

`5,736` zones in the Synthage library use loops (`0` multi-loop zones).
- **Loop Boundary Handling:**
  - When `loop.enabled` is true (`[loop_start, loop_end)`), the DFD worker's read cursor wraps from `loop_end` back to `loop_start` while filling the stream ring buffer, so the RT consumer sees a continuous stream of frames without needing to seek on the RT thread.
  - **Interpolation Margin:** For `WindowedSinc32` (`32` taps, `k - 15`..`k + 16`) and `CubicHermite4`, the worker appends/wraps at least `16` lookahead frames across `loop_end -> loop_start` and across `preload_frames` handoff so interpolation never reads uninitialized or discontinuous samples.
  - **Short Looped Assets:** Assets whose total length `<= preload_frames` (e.g., short single-cycle or rotor loops) remain 100% resident in the preload buffer and require zero DFD worker streams.

---

## 7. Cache, Eviction & Resource Ownership

- **Bounded Memory Accounting:**
  - Explicit `DfdMemoryBudget` separating:
    1. `max_preload_bytes` (e.g., `256 MiB` default, hard-capped),
    2. `max_stream_ring_bytes` (`max_voices * ring_frames * 2 * sizeof(float)`, e.g. `64 * 256 KiB = 16 MiB`),
    3. `max_page_cache_bytes` (optional shared decoded-chunk LRU cache on worker thread, e.g., `128 MiB`).
- **LRU Eviction & Epoch Reclamation:**
  - Eviction happens strictly on the **worker thread**.
  - Immutable `PreloadBuffer` / cached chunk blocks are reference-counted or epoch-tagged; the RT thread never frees memory (any dropped handle is returned to an off-RT reclamation queue).

---

## 8. Audio-Thread Starvation & Fail-Safe Behavior

If disk I/O lags behind real-time playback (stream ring buffer underflow):
1. **No blocking, no spinning, no error crash:** The RT voice marks `stream_underrun = true`, increments an atomic `dfd_underrun_count` telemetry counter, and applies a short deterministic click-free fade-out (`e.g. 64 frames`) to silence (or holds silent frames) until data arrives or the voice finishes.
2. **Offline Renderer Parity:** In offline rendering (`OfflineRenderer`), the DFD worker/reader runs synchronously/deterministically before each block so offline golden renders are **100% bit-deterministic** and never experience disk starvation.

---

## 9. Instrument Loading / Unloading Lifecycle

1. **Off-RT Load:** Worker/control thread parses manifest v2, validates zones, loads `preload_frames` for all unique assets into a new immutable `InstrumentRuntimePackage`.
2. **Atomic / Quiescence Swap:**
   - If switching instruments while audio is stopped: direct swap.
   - If switching instruments while live: issue `AllSoundOff` / quiesce active voices, drain pending DFD requests on the worker thread, publish the new `InstrumentRuntimePackage`, and reclaim the old package off-RT.
3. **Backward Compatibility (`schema_version = 1`):**
   - Existing v1 manifests continue to work unchanged via `SampleBank` full-RAM loading (or automatic in-memory `PreloadBuffer` wrapping when `total_decoded_bytes <= max_preload_bytes`).

---

## 10. Acceptance Criteria (for Future Implementation Phases)

- **Unit Tests:** Manifest v2 validation, asset deduplication, preload/ring handoff continuity (exact sample-by-sample match vs full-RAM decode), loop-wrap + `WindowedSinc32` 32-tap boundary continuity, starvation fade-out determinism.
- **Integration Tests:** Load full 88-key 9-layer CFX Premium (~`2.12 GiB` source) within `<= 256 MiB` RAM; play looped `[ STRINGS ]` / `[ ORGAN ]` zones; offline vs live render parity.
- **Performance & RT Safety:** Zero RT allocations/locks/file I/O (verified via mock/sanitizer/audit), bounded CPU overhead, zero WASAPI underruns under 64-voice polyphony.

---

## 11. Unresolved Decisions Requiring User Acceptance

1. **Preload size & RAM budget:** Confirm default `preload_frames` (e.g., `8,192` frames) and `DfdMemoryBudget` caps (e.g., `256 MiB` preload + `16 MiB` stream rings).
2. **Manifest v2 vs v1 coexistence:** Confirm keeping `schema_version = 1` as full-RAM legacy/test path and introducing `schema_version = 2` for DFD/multi-instrument catalogs.
3. **Kontakt `UNKNOWN` parameters:** Confirm whether Phase 2 proceeds with schema support for optional envelopes/FX/modulations while deferring exact Synthage values (`UNKNOWN` amp AHDSR, Damper activation, KSP velocity curves, FX bypass states) to controlled Kontakt A/B renders in Phase 3.
4. **Asset distribution rights:** Confirm local-only user-supplied library path policy (no third-party WAV/NCW/NKI files committed or redistributed).

# KSE Phase 2 — DFD Streaming & Universal Multi-Instrument Manifest Architecture (DESIGN ONLY — Revision R2)

**Revision:** R2 (hardens DFD slot ownership, atomic memory reservation, epoch reclamation, prefetch/loop contracts, and synthetic test matrix)  
**Status:** Proposed Design (No Implementation Authorized)  
**Date:** 2026-12-27  
**Baseline:** `origin/main` @ `ae89e9deae8907733e7b32528713cd68bde7fc6f`  
**Input Evidence:** `docs/KSE_PHASE1_SAMPLE_LIBRARY_INVENTORY.md`, `tools/phase1_audit/phase1_aggregate_summary.json`

> **Scope Notice:** This is a **DESIGN-ONLY** specification. No C++ headers, source files, DSP code, or DFD streaming implementations are authorized until the user reviews and formally accepts Revision R2 and resolves the open decisions in Section 12. Unknown Kontakt/KSP parameters remain explicitly marked `UNKNOWN`.

---

## 1. Design Drivers from Phase 1 Inventory

- **Storage & Frame Scale:** `20,074` valid PCM WAV files totaling `22,528,828,106` bytes (`20.982 GiB`, `6,193,773,522` frames, `148.55` audio hours). Fully decoded planar Float32 RAM storage exceeds `46 GiB`.
- **Single-Export Topology:** `Synthage_Mapping_Export.json` exports **one** Kontakt instrument (`Synthage_Test_Extract`) containing `356` groups (`12` `[ CATEGORY ]` headers, `65` `=====================` separators, `1` `Empty` group, `278` non-empty groups) and `38,274` zones.
- **Sharing & Duplicates:** `7,246` unique WAVs are referenced by `> 1` group; `115` SHA-256 duplicate sets exist on disk, verified to be strictly `115` two-file pairs (`230` total files, `115` extra copies, `52,808,922` bytes / `50.36 MiB`).
- **Looping & Fades:** `5,736` zones have `1` active loop (`0` multi-loop zones); `26` zones in `[ LEAD ]` have non-zero key/velocity fades.
- **Formats:** `11,025 Hz` (3,811 mono 16-bit, 13,504 stereo 16-bit, 448 stereo 24-bit), `22,050 Hz` (2,310 stereo 16-bit), and `48,000 Hz` (1 stereo 16-bit).
- **Real-Time Rules (`AGENTS.md`):** Audio callback must never allocate, lock a mutex, access files, or perform unbounded work.

---

## 2. Global Atomic Memory Reservation & Accounting Model

All engine audio-memory allocations share **one unified `GlobalAudioMemoryBudget`** enforced at runtime via atomic compare-exchange (`try_reserve(pool, bytes)` / `release(pool, bytes)`), guaranteeing the `492 MiB` hard ceiling can never be exceeded even under concurrent loads:

| Budget Pool | Hard Cap | Ownership & Enforcement |
|---|---|---|
| `sample_ram_and_preload_bytes` | `256 MiB` | Shared across v1 `SampleBank` full-RAM allocations AND v2 `PreloadBuffer`s |
| `stream_ring_bytes` | `16 MiB` | Fixed preallocated `64` DFD stream slots (`32,768` frames * `2ch` * `4 B` = `256 KiB`/slot) |
| `worker_page_cache_bytes` | `64 MiB` | Worker-thread-only decoded chunk LRU cache |
| `decoder_scratch_bytes` | `4 MiB` | Worker-thread-only I/O & PCM-to-Float32 scratch |
| `metadata_and_selector_bytes` | `24 MiB` | `BoundedZoneSelector` / `InstrumentRuntimePackage` arenas |
| `transition_overlap_bytes` | `128 MiB` | Explicit headroom for retiring old `InstrumentRuntimePackage`(s) during live switches |
| **Total Global Ceiling** | **`492 MiB`** | Enforced atomically: `total_reserved_.load() + bytes <= 492 MiB` AND `pool_reserved_[p] + bytes <= pool_cap[p]` |

### Admission, Concurrent Load & Rollback Rules
1. **Atomic Pre-Reservation:** Before allocating any buffer for a v1 `SampleBank` or v2 `InstrumentRuntimePackage`, the loader calls `budget.try_reserve(pool, required_bytes)` wrapped in a RAII `BudgetReservationGuard`.
2. **Concurrent Instrument Load Requests:** Multiple off-RT `load_instrument()` requests are serialized by an off-RT `load_mutex_` (never touched by the RT audio thread) and still contend atomically against `GlobalAudioMemoryBudget` (which also accounts for currently active and retiring packages).
3. **Transition Overlap Reservation:** During a live instrument switch, the new package's preload + metadata bytes must fit within `sample_ram_and_preload_bytes` + `transition_overlap_bytes` while the old package's reservation remains held. The old package's reservation is released **only** after epoch reclamation destroys the old package off-RT (Section 9).
4. **Partial-Load Rollback & Allocation Failure:** If any WAV open, decode, `std::bad_alloc`, or validation step fails mid-load, the partially built package is destroyed off-RT and `BudgetReservationGuard` atomically returns `100%` of its reserved bytes to `GlobalAudioMemoryBudget`.
5. **Deterministic Rejection (`LoadPolicy::StrictReject`, Default):** If `try_reserve()` fails, the load fails immediately with `LoadError::MemoryBudgetExceeded` without altering the currently active instrument.

---

## 3. Universal Manifest Schema (`schema_version = 2`) & State Semantics

### 3.1 Five-State Field Model
Every manifest/DSP/modulation parameter uses an explicit 5-state representation so `UNKNOWN` Kontakt/KSP settings are **never** silently replaced with guessed defaults:
- `Configured(T value)` — explicitly specified and validated.
- `Disabled` — explicitly turned off.
- `Absent` — not present in manifest; only engine-structural fields (e.g. `pan = 0.0`) have documented neutral defaults.
- `Unsupported` — present in source metadata but not supported by current engine tier; rejected or flagged per policy.
- `Unknown` — source value inaccessible in Kontakt export/probe; **preserved as `Unknown`**, not synthesized.

### 3.2 Schema v2 Structure
- `schema_version: 2`
- `instrument`: `{ id, name, category, author, version, provenance }`
- `assets[]`: `{ asset_id, relative_path, sha256, sample_rate, channel_count, bit_depth, frame_count }`
- `groups[]`: `{ id, name, articulation, gain_db, pan, output_bus, activation_state (Configured|Unknown), dsp_state (Configured|Disabled|Unknown) }`
- `zones[]`: `{ id, group_id, asset_id, key_low, key_high, root_key, velocity_low, velocity_high, fades, gain_db, tuning_cents, pan, sample_start, sample_end, loop { enabled, start_frame, end_frame } }`

### 3.3 Backward Compatibility with `schema_version = 1`
- `schema_version = 1` manifests remain supported via `SampleBank`.
- **Mandatory Budget Gate:** Before `SampleBank` allocates decoded PCM buffers for a v1 manifest, `load_sample_bank()` calls `GlobalAudioMemoryBudget::try_reserve(sample_ram_and_preload_bytes, estimated_decoded_bytes)`. Oversized v1 manifests are rejected deterministically with `MemoryBudgetExceeded`.

---

## 4. Instrument Catalog Semantics

`Synthage_Mapping_Export.json` exports **one** Kontakt instrument (`Synthage_Test_Extract`) containing `356` groups (`278` non-empty) under `12` `[ CATEGORY ]` headers. **278 non-empty Kontakt groups are NOT 278 standalone instruments.**

- **Filtering:** Ignore `[ CATEGORY ]` headers (`12`), `=====================` separators (`65`), and `Empty` (`1`).
- **Articulation Pairing:** Combine a base group with companion articulation groups (e.g., `CFX Premium` + `CFX Premium Damper` -> 1 `InstrumentPreset` with `normal` + `damper` articulations).
- **Provisional Status:** Any group whose KSP activation/layering relationship is not yet verified by Kontakt A/B or KSP audit is tagged `status: "provisional_group_candidate"`.

---

## 5. Shared Sample Asset Identity & Deduplication

1. **`PhysicalAssetKey`:** Canonical normalized relative path (`/` separators, case-folded on Windows, `..` rejected) within the library root. Preserves exact provenance and user-visible aliases.
2. **`ContentHashKey`:** `(sha256, byte_size, sample_rate, channel_count, bit_depth)`.
3. **Deduplication & Metadata Separation:**
   - Zones referencing the same `PhysicalAssetKey` (`7,246` cross-group shared files) share one `AssetId` and one `PreloadBuffer`.
   - Content-hash aliasing (for the `115` two-file duplicate pairs) is opt-in at catalog build time and maps aliases to one canonical `PreloadBuffer` / disk file while preserving each zone's distinct `sample_start`, `sample_end`, `loop`, `gain_db`, `tuning_cents`, and provenance label.

---

## 6. Race-Safe DFD Stream Slot Ownership & Lifecycle

### 6.1 Threading & SPSC Topology
- **Single-RT / Single-Worker Model:** Phase 2 supports **strictly 1 RT audio thread** and **1 DFD worker thread** per engine instance (multiple concurrent audio threads or multiple DFD worker threads are **not** supported, preserving strict SPSC invariants).
- **Two Bounded SPSC Queues:**
  - `request_queue_` (`RT producer -> Worker consumer`, capacity `256`): `DfdRequest { Open, Cancel }`.
  - `status_queue_` (`Worker producer -> RT consumer`, capacity `256`): `DfdStatus { Ready, EofReached, ReadFailed, Cancelled }`.

### 6.2 Slot Reservation, Generation Fencing & Stale-Write Prevention
- Preallocated pool of `kMaxDfdStreamSlots = 64` `DfdStreamSlot` objects.
- Each slot holds:
  - `owner_generation` (`std::atomic<uint64_t>`, starts at `1`; `0` is invalid; wraparound at `UINT64_MAX` permanently retires that slot rather than wrapping to `1`),
  - `cancel_requested` (`std::atomic<bool>`),
  - `SlotState` (`Free`, `PendingOpen`, `Streaming`, `EndOfFile`, `Failed`, `Cancelling`),
  - `SpscRingBuffer<float>` planar L/R buffers (`ring_frames` per channel).
- **Strict Non-Reuse Until Worker Retirement:**
  1. When a voice ends (`NoteOff` finish, voice steal, or `NoteOff` while `PendingOpen`), the RT thread sets `slot.cancel_requested.store(true, release)`, transitions `SlotState -> Cancelling`, and enqueues `DfdRequest::Cancel { slot_index, owner_generation }`.
  2. **The RT thread MUST NOT reassign the slot (`Cancelling -> Free`) until it receives `DfdStatus::Cancelled { slot_index, owner_generation }` from the worker**, proving the worker has definitively stopped touching that slot for `owner_generation`.
  3. On the worker side, before writing **any** sample or EOF flag into `slot.ring`, the worker checks `slot.cancel_requested.load(acquire)` and `slot.owner_generation.load(acquire) == req.stream_generation`. If either mismatches, the worker aborts the read/decode immediately, discards scratch, and posts `DfdStatus::Cancelled { slot_index, req.stream_generation }`.
- **Queue Overflow Behavior:**
  - If `request_queue_` is full on `Open`: RT does not block; voice plays `preload_frames` and triggers `StarvationFadeOut` if `request_queue_` remains full.
  - If `request_queue_` is full on `Cancel`: `slot.cancel_requested` is already `true` (atomic store cannot fail); RT keeps `SlotState::Cancelling` and retries enqueuing `Cancel` on the next block before the slot can ever become `Free`.
  - If `status_queue_` is full on worker: worker yields/sleeps briefly off-RT (`1 ms`) until RT drains `status_queue_` (RT drains `status_queue_` unconditionally at the start of every `render_block()`).
- **Worker Shutdown & Draining:** Control thread stops/joins the audio thread first (quiescence), sets `worker_stop_requested`, wakes worker, drains/discards remaining `request_queue_` entries, joins worker thread, and then frees slot memory.

---

## 7. Testable Prefetch, Variable-Rate & Loop/Interpolation Contracts

### 7.1 Variable-Rate Sizing & Scheduling Assumptions
- **Supported Bounds:** `max_source_sr = 48,000 Hz`, `max_semitone_offset = +24`, `max_pitch_bend = +12` -> `max_phase_increment = (48000 / 48000) * 2^((24+12)/12) = 8.0` source frames per output frame (`4,096` source frames per `512`-frame block).
- **Worker Margin & Disclaimer:** Sizing assumes typical worker wakeup `<= 10 ms`; `kDefaultPreloadFrames = 16,384` (`~371 ms` @ `11,025 Hz` `1.0x`, `~42.6 ms` @ `48 kHz` `8.0x`) does **not** guarantee glitch-free playback under arbitrary OS or disk stalls.
- **Watermarks & Dynamic Pitch Reaction:** `ring_frames = 32,768` per channel; `low_water = 16,384` frames; `high_water = 31,744` frames. RT publishes `slot.current_phase_increment` atomically; worker scales read-ahead priority by `ceil(current_phase_increment * max_block_size * 2)` whenever pitch bend increases playback rate.

### 7.2 Exact Addressing, Preload Handoff & Loop/Interpolation Boundaries
- **Half-Open Bounds:** `0 <= sample_start <= loop_start < loop_end <= sample_end <= asset.frame_count`.
- **Interpolation Footprints:** `WindowedSinc32` requires `[k - 15, k + 16]` (`15` history + `16` lookahead); `CubicHermite4` requires `[k - 1, k + 2]` (`1` history + `2` lookahead).
- **Preload-to-Ring Mapping:**
  - Preload buffer stores `[sample_start, min(sample_end, sample_start + preload_frames + 16))` (`16`-frame lookahead overlap).
  - Stream ring begins at `stream_origin = sample_start + preload_frames - 15`, so both `preload` and `ring` provide full `k - 15 .. k + 16` support across `F = sample_start + preload_frames` with zero split-buffer reads.
- **Short Loops (`loop_len < 32`):** Off-RT / worker unrolls `ceil(64 / loop_len)` periods into a contiguous virtual buffer `>= 64` frames (or marks short assets `<= preload_frames` 100% preload-resident).
- **Independent Ring Wrap vs Musical Loop Wrap:** The SPSC ring wraps modulo `ring_frames` (`index & mask`) independently of musical `[loop_start, loop_end)` wrap. Worker writes wrapped musical frames sequentially into the SPSC ring (maintaining `15` history frames from `loop_end - 15 .. loop_end` before `loop_start`), and RT reads linearly from a contiguous `ring_frames + 32` mirrored-tail ring layout so `k - 15 .. k + 16` is always contiguous.

---

## 8. Audio-Thread Starvation & Fail-Safe Behavior

- **Live Starvation:** If ring frames available `< required_frames` and `!eof_reached`, RT voice transitions to `StarvationFadeOut`, applies a deterministic `64`-frame linear ramp to `0.0F`, increments `dfd_starvation_count`, and releases (`Idle`). No mid-note arbitrary resumption.
- **Offline Renderer Parity:** `OfflineRenderer` drives DFD reads synchronously/deterministically before each block; disk read failure returns `OfflineDfdReadFailed`.

---

## 9. Strengthened Epoch Reclamation & Instrument Switching

1. **Single-Audio-Thread Epoch Tracking:**
   - Each `InstrumentRuntimePackage` has a monotonic `package_epoch` (`uint64_t`).
   - Active voices store `voice.package_epoch`.
   - At the end of every `render_block()`, the single RT audio thread scans its fixed `max_voices` array, computes `oldest_live_epoch = min(voice.package_epoch for all active voices)` (or `UINT64_MAX` if `active_voices == 0`), and stores it to `std::atomic<uint64_t> oldest_live_epoch_`.
   - Multiple consecutive switches (`E -> E+1 -> E+2`) while old tails play: each retiring package `{epoch, ptr, BudgetReservationGuard}` is appended to off-RT `retiring_packages_`. Control/worker thread frees every retiring entry where `entry.epoch < oldest_live_epoch_.load(acquire)` and releases its `GlobalAudioMemoryBudget` reservation off-RT.
2. **Shutdown With Active Voices:** `LiveSessionController::stop()` stops and joins the audio thread first (quiescence), then sets `oldest_live_epoch_ = UINT64_MAX`, allowing off-RT teardown to reclaim all active and retiring packages.
3. **Failed Package Publication:** Destroyed immediately off-RT; `BudgetReservationGuard` releases reservation.
4. **Zero RT Destructors:** No `shared_ptr` destruction, `delete`, heap deallocation, or blocking ever executes on the RT audio thread.

---

## 10. Acceptance Criteria & Synthetic Regression Test Matrix

All automated tests remain strictly separate from physical hardware verification and human listening:

1. **Duplicate-basename audit test** (`tools/phase1_audit/test_audit_library.ps1`): verifies duplicate basenames across subdirectories are flagged/rejected without silent dictionary overwrites.
2. **Malformed/truncated WAV header test** (`tools/phase1_audit/test_audit_library.ps1`): verifies truncated RIFF/chunks, zero rate/channels, invalid block align, and unaligned data chunks are rejected.
3. **Concurrent memory reservation test:** verifies two concurrent load attempts cannot exceed `GlobalAudioMemoryBudget` (`492 MiB`) and failing load returns `MemoryBudgetExceeded` leaving active package intact.
4. **Partial-load rollback test:** injects decode/allocation failure mid-load and verifies `100%` of reserved budget bytes are returned.
5. **Cancellation / slot reuse race test:** issues `NoteOff` while `PendingOpen` and verifies slot stays `Cancelling` until worker posts `Cancelled` for `old_generation` before reuse.
6. **Stale worker write test:** simulates delayed worker with stale `stream_generation` and verifies zero writes to reassigned slot ring.
7. **Multiple consecutive package switch test:** switches `E -> E+1 -> E+2` with active sounding tails and verifies old packages are reclaimed off-RT only after their voices finish, with zero RT deallocations.
8. **Variable-rate prefetch test:** exercises `max_phase_increment = 8.0` pitch-bend sweeps and verifies watermark/read-ahead adaptation.
9. **Loop boundary & preload transition test:** compares DFD streamed output against full-RAM `SampleBank` reference across `Linear`, `CubicHermite4`, and `WindowedSinc32` at `F = preload_frames`, `loop_len < 32`, and `loop_len >= 32`.
10. **v1 oversized manifest rejection test:** verifies an oversized `schema_version = 1` manifest is rejected with `MemoryBudgetExceeded` before allocating `SampleBank`.

---

## 11. Unresolved Decisions Requiring User Acceptance

1. **Global Memory Budget Caps:** Confirm `492 MiB` ceiling (`256 MiB` preload/SampleBank, `16 MiB` rings, `64 MiB` page cache, `4 MiB` scratch, `24 MiB` metadata, `128 MiB` transition overlap).
2. **Single-RT / Single-Worker Phase 2 Scope:** Confirm restricting Phase 2 DFD to `1` RT audio thread + `1` DFD worker thread.
3. **Max Pitch/Playback Rate Bound:** Confirm `max_phase_increment = 8.0` (`48 kHz` + `+24` semitones + `+12` bend) and `kDefaultPreloadFrames = 16,384`.
4. **Kontakt `UNKNOWN` Parameters:** Confirm keeping `Unknown` explicit in schema v2 and deferring Synthage amp AHDSR, Damper activation, KSP velocity curves, and FX bypass states to Phase 3 controlled Kontakt A/B renders.

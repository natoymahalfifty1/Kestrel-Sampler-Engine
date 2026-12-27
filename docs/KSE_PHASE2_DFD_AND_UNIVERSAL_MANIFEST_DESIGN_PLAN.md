# KSE Phase 2 — DFD Streaming & Universal Multi-Instrument Manifest Architecture (ACCEPTED DESIGN — IMPLEMENTATION AUTHORIZED, Revision R4)

**Revision:** R4 (synchronizes project status, closes Open-request cancellation ordering, and adds exact frame-index contract tests)  
**Status:** Accepted Design — Production Implementation Authorized (2026-12-27)  
**Date:** 2026-12-27  
**Baseline:** `origin/main` @ `ae89e9deae8907733e7b32528713cd68bde7fc6f`  
**Input Evidence:** `docs/KSE_PHASE1_SAMPLE_LIBRARY_INVENTORY.md`, `tools/phase1_audit/phase1_aggregate_summary.json`

> **Acceptance & Scope:** The user formally accepted Revision R4 and authorized Phase 2 production implementation on 2026-12-27. The four decisions in Section 11 are binding implementation constraints. Production work must stay within this architecture, preserve all real-time and memory invariants, and keep unverified Kontakt/KSP values explicitly `UNKNOWN`. This authorization does not clear sample-asset usage/distribution rights and does not authorize Phase 3 reconstruction or redistribution of proprietary assets.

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

All engine audio-memory allocations share **one unified `GlobalAudioMemoryBudget`** with **5 disjoint physical pools** whose hard caps sum to **exactly `492 MiB` (`515,899,392` bytes)**. No allocation may exceed its pool cap or the `492 MiB` global ceiling, even temporarily during instrument transitions:

| Pool # | Pool Name | Hard Cap | Ownership & What It Counts |
|---:|---|---:|---|
| 1 | `sample_ram_and_preload_bytes` | `384 MiB` | **All** active + retiring v1 `SampleBank` allocations AND v2 `PreloadBuffer`s (including `16`-frame lookahead overlap). Single-instrument max = `256 MiB`, leaving `128 MiB` within this pool for transition overlap. |
| 2 | `stream_ring_bytes` | `16 MiB` | Fixed preallocated `64` DFD stream slots: `32,768` physical frames (`32,736` logical + `32` mirrored tail) * `2 ch` * `4 B` = `262,144 B` (`256 KiB`)/slot * `64` = `16,777,216 B` (**exact `16 MiB`**). |
| 3 | `worker_page_cache_bytes` | `64 MiB` | Worker-thread-only decoded chunk LRU cache. |
| 4 | `decoder_scratch_bytes` | `4 MiB` | Worker-thread-only I/O & PCM-to-Float32 scratch. |
| 5 | `metadata_and_selector_bytes` | `24 MiB` | **All** active + retiring `BoundedZoneSelector` / `InstrumentRuntimePackage` arenas. |
| — | **Total Global Ceiling** | **`492 MiB`** | `384 + 16 + 64 + 4 + 24 = 492 MiB` (`515,899,392` B) exact sum. |

### Atomic Reservation, Eviction & Rollback Rules
1. **Atomic Check-and-Reserve (`try_reserve`):** `GlobalAudioMemoryBudget` maintains `std::atomic<std::size_t> pool_reserved_[5]` and `std::atomic<std::size_t> total_reserved_`. Off-RT `load_mutex_` serializes concurrent `load_instrument()` calls, while `try_reserve(pool, bytes)` uses an atomic compare-exchange loop checking **both** `pool_reserved_[pool] + bytes <= pool_cap[pool]` and `total_reserved_ + bytes <= 492 MiB` **before** any heap allocation.
2. **Transition Overlap Accounting:** Transition overlap is **not** a separate additive pool. Both the retiring old package(s) and the incoming new package reserve from `sample_ram_and_preload_bytes` (`384 MiB`) and `metadata_and_selector_bytes` (`24 MiB`). An old package's reservation is released **only** when epoch reclamation destroys that package off-RT (Section 9).
3. **Page Cache Eviction:** Before the worker allocates a new decoded page, if `pool_reserved_[worker_page_cache_bytes] + page_bytes > 64 MiB`, the worker evicts LRU pages first and calls `budget.release(worker_page_cache_bytes, evicted_bytes)` before `try_reserve()`.
4. **Partial Failure Rollback:** Every in-flight load uses a RAII `BudgetReservationGuard`. On any WAV open/decode error, validation failure, or `std::bad_alloc`, the partial package is destroyed off-RT and the guard atomically calls `budget.release()` for `100%` of its reserved bytes.

### Worked Numerical Examples
- **Example A — Successful Switch:**
  - Startup reserves `16 MiB` (`stream_ring_bytes`) + `4 MiB` (`decoder_scratch_bytes`) = `20 MiB`. Page cache currently holds `40 MiB`.
  - Active Instrument `A` holds `180 MiB` (`sample_ram_and_preload`) + `8 MiB` (`metadata`) = `188 MiB`. Global used = `248 MiB`.
  - User loads Instrument `B` requiring `140 MiB` (`sample_ram_and_preload`) + `6 MiB` (`metadata`) = `146 MiB`.
  - Pool checks: `sample_ram_and_preload`: `180 + 140 = 320 <= 384 MiB` (PASS); `metadata`: `8 + 6 = 14 <= 24 MiB` (PASS); global: `248 + 146 = 394 <= 492 MiB` (PASS).
  - `B` loads and publishes. Once `A`'s voices finish, `A` is destroyed off-RT and releases `180 + 8 = 188 MiB`, dropping global used to `206 MiB`.
- **Example B — Rejected Switch:**
  - Active Instrument `A` holds `240 MiB` (`sample_ram_and_preload`) + `10 MiB` (`metadata`). Page cache holds `40 MiB`. Global used = `310 MiB`.
  - User attempts to load Instrument `C` requiring `160 MiB` (`sample_ram_and_preload`) + `6 MiB` (`metadata`).
  - Pool check: `sample_ram_and_preload`: `240 + 160 = 400 MiB > 384 MiB` cap! `try_reserve()` returns `false` **before any allocation**; loader returns `LoadError::MemoryBudgetExceeded`; `A` remains active and untouched.

---

## 3. Universal Manifest Schema (`schema_version = 2`) & State Semantics

### 3.1 Five-State Field Model
Every manifest/DSP/modulation parameter uses an explicit 5-state representation so `UNKNOWN` Kontakt/KSP settings are **never** silently replaced with guessed defaults:
- `Configured(T value)` — explicitly specified and validated.
- `Disabled` — explicitly turned off.
- `Absent` — not present in manifest; only engine-structural fields (e.g. `pan = 0.0`) have documented neutral defaults.
- `Unsupported` — present in source metadata but unsupported by current engine tier; rejected or flagged per policy.
- `Unknown` — source value inaccessible in Kontakt export/probe; **preserved as `Unknown`**, not synthesized.

### 3.2 Schema v2 Structure & v1 Compatibility
- `schema_version: 2`: `instrument` (`id, name, category, author, version, provenance`), `assets[]` (`asset_id, relative_path, sha256, sample_rate, channel_count, bit_depth, frame_count`), `groups[]` (`id, name, articulation, gain_db, pan, output_bus, activation_state, dsp_state`), `zones[]` (`id, group_id, asset_id, key_low, key_high, root_key, velocity_low, velocity_high, fades, gain_db, tuning_cents, pan, sample_start, sample_end, loop { enabled, start_frame, end_frame }`).
- **`schema_version = 1` Gate:** Before `SampleBank` allocates decoded PCM buffers for a v1 manifest, `load_sample_bank()` calls `GlobalAudioMemoryBudget::try_reserve(sample_ram_and_preload_bytes, estimated_decoded_bytes)`. Oversized v1 manifests are rejected deterministically with `MemoryBudgetExceeded`.

---

## 4. Instrument Catalog Semantics

`Synthage_Mapping_Export.json` exports **one** Kontakt instrument (`Synthage_Test_Extract`) containing `356` groups (`278` non-empty) under `12` `[ CATEGORY ]` headers. **278 non-empty Kontakt groups are NOT 278 standalone instruments.**

- Ignore `[ CATEGORY ]` headers (`12`), `=====================` separators (`65`), and `Empty` (`1`).
- Pair base groups with companion articulation groups (e.g., `CFX Premium` + `CFX Premium Damper` -> 1 `InstrumentPreset` with `normal` + `damper` articulations).
- Tag any unverified grouping `status: "provisional_group_candidate"` pending Kontakt A/B or KSP audit.

---

## 5. Shared Sample Asset Identity & Deduplication

1. **`PhysicalAssetKey`:** Canonical normalized relative path (`/` separators, case-folded on Windows, `..` rejected) within library root. Preserves provenance and user-visible aliases.
2. **`ContentHashKey`:** `(sha256, byte_size, sample_rate, channel_count, bit_depth)`.
3. **Deduplication:** Zones sharing a `PhysicalAssetKey` (`7,246` cross-group shared files) share one `AssetId` and one `PreloadBuffer`. Content-hash aliasing (for the `115` two-file duplicate pairs) is opt-in at catalog build time and preserves per-zone `sample_start`, `sample_end`, `loop`, `gain_db`, `tuning_cents`, and provenance aliases.

---

## 6. Race-Safe DFD Stream Slot Ownership & Cancellation Protocol

### 6.1 SPSC Topology
- **Strictly 1 RT audio thread** and **1 DFD worker thread** per engine instance (multi-RT and multi-worker are **not** supported in Phase 2).
- Worker is the **exclusive producer** of each slot's `SpscRingBuffer`; RT is the **exclusive consumer**.
- `request_queue_` (`RT -> Worker`, capacity `256`): `DfdRequest { Open, Cancel }`.
- `status_queue_` (`Worker -> RT`, capacity `256`): `DfdStatus { Ready, EofReached, ReadFailed }` (advisory; cancellation retirement does **not** depend on `status_queue_`).

### 6.2 Bounded Per-Slot Atomic Retirement Handshake
Each of the `64` `DfdStreamSlot`s owns:
- `std::atomic<uint64_t> active_generation{0}` (written **only** by RT when reserving a `Free` slot: `1, 2, ...`; `0` is invalid; if `active_generation == UINT64_MAX`, slot is permanently retired).
- `std::atomic<bool> cancel_requested{false}` (set `true` by RT on cancellation; cleared by RT only after retirement).
- `std::atomic<uint64_t> retired_generation{0}` (written **only** by Worker after it has completely stopped touching `slot.ring` for that generation).
- RT-private `rt_slot_state[i]` (`Free`, `PendingOpen`, `Streaming`, `EndOfFile`, `Failed`, `Cancelling`).

**Exact Invariants:**
1. **RT never reads after cancellation begins:** On `NoteOff` finish, voice steal, or `NoteOff` while `PendingOpen`, RT immediately detaches the voice from slot `i`, sets `slot.cancel_requested.store(true, release)`, sets `rt_slot_state[i] = Cancelling`, and enqueues `DfdRequest::Cancel { i, G }` (if `request_queue_` is full, `cancel_requested` is already `true` and RT retries `Cancel` on subsequent blocks). RT **never** reads `slot.ring` for slot `i` again during `G`.
2. **Worker never writes after retirement acknowledgement:** Before every read chunk and before every `slot.ring` write, the worker checks `slot.cancel_requested.load(acquire)` and `slot.active_generation.load(acquire) == req.generation`. On cancellation (or when finishing an `Open` request for a cancelled slot), the worker stops writing to `slot.ring`, discards scratch, and executes `slot.retired_generation.store(req.generation, release)`. The worker **never** touches `slot.ring` for `req.generation` after storing `retired_generation`.
3. **Bounded, queue-independent retirement:** At the start of `render_block()`, RT polls `slot.retired_generation.load(acquire) == slot.active_generation.load(relaxed)` for any `Cancelling` slot. Once equal, the worker is definitively retired from `G`, so RT clears `cancel_requested`, resets ring indices off-stream (both producer and consumer are quiesced), and marks `rt_slot_state[i] = Free`. **Cancellation never blocks on a full `status_queue_`.**
4. **Stale generation cannot write into reassigned slot:** Because RT never increments `active_generation` or transitions `Cancelling -> Free` until `retired_generation == G`, no worker operation for `G` can still be alive when `G + 1` begins.
5. **Worker shutdown:** Control thread stops and joins the RT audio thread first (confirming RT quiescence), sets `worker_stop_requested = true`, wakes worker, worker finishes/aborts any in-flight read and stores `retired_generation` for any active slot, control thread joins worker, and then drains `request_queue_` / `status_queue_` off-RT.


### 6.3 Open-Request Cancellation Before the First Ring Write

An Open request may be queued, dequeued, opening the asset, or preparing its first decode chunk when RT cancels the voice. Cancellation is governed by the per-slot atomics, not by the position of a Cancel message in request_queue_.

1. **Still queued:** RT sets cancel_requested = true and detaches the voice before the worker dequeues Open. When the worker later dequeues {slot, G}, it checks active_generation == G and cancel_requested == false before opening the file. If cancelled, it performs no file open and no ring write, then publishes retired_generation = G.
2. **Dequeued but not opened:** The worker captures {slot, G} as an immutable request token and checks generation/cancellation immediately before opening. A cancellation already visible at that check prevents the open.
3. **Opened, but before first write:** After opening the asset and preparing bounded worker scratch, the worker checks generation/cancellation again before reading and immediately before its first ring write. If cancellation is visible, it closes the asset, discards scratch, performs zero ring writes, then publishes retirement.
4. **Cancellation races the final pre-write check:** A single already-admitted, bounded ring-write operation may complete if RT sets cancellation after the worker's final check but before that write finishes. RT has already detached the voice and must not read the ring again for G. The worker checks cancellation immediately after the bounded write, performs no subsequent write, closes the asset, discards scratch, and only then publishes retired_generation = G.
5. **Retirement meaning:** retired_generation = G is a release-store made only after the worker has closed any slot-specific asset handle, discarded/retired its scratch operation, completed any already-admitted bounded write, and irrevocably stopped touching the slot ring for G. No worker code may read or write that ring for G after publishing retirement.
6. **Cancel queue ordering:** The atomic cancellation flag is authoritative even when Cancel is queued behind Open or the request queue is full. A full queue leaves the slot in Cancelling; RT retries enqueueing Cancel, while the worker observes the flag at the next Open/read/write checkpoint. A later duplicate Cancel for an already-retired generation is idempotently discarded.
7. **No RT wait:** RT performs only bounded atomic stores/polls and queue operations. It never waits for file close, worker completion, or retirement. Slot reuse still requires retired_generation == G.

The worker's file I/O and decode operations remain off-RT. The synthetic contract tests model cancellation while Open is queued, after dequeue/open but before the first write, and after one bounded write has been admitted. These are specification-level tests; they do not claim to execute a production C++ DFD implementation.

---

## 7. Testable Prefetch, Ring Memory & Loop/Interpolation Contracts

### 7.1 Physical Ring Memory & Variable-Rate Bounds
- **Physical Ring Allocation:** Each of the `64` slots allocates `32,768` physical frames per channel (`logical_ring_frames = 32,736`, plus `32`-frame mirrored tail `[32,736 .. 32,767]` mirroring `[0 .. 31]`). Total = `64 * 32,768 * 2 * 4 = 16,777,216 B` (**exact `16 MiB`**), 100% counted in `stream_ring_bytes`.
- **Variable-Rate Bounds:** `max_source_sr = 48,000 Hz`, `max_semitone_offset = +24`, `max_pitch_bend = +12` -> `max_phase_increment = 8.0` (`4,096` source frames per `512`-frame block).
- **Watermarks & Margin:** `low_water = 16,384` logical frames; `high_water = 31,744` logical frames; worker wakeup target `<= 10 ms`. `kDefaultPreloadFrames = 16,384` does **not** guarantee glitch-free playback under arbitrary OS or disk stalls. RT updates atomic `slot.current_phase_increment`; worker scales refill priority by `ceil(current_phase_increment * max_block_size * 2)`.

### 7.2 Exact Source-Frame Indexing & Loop/Interpolation Boundaries
- **Half-Open Bounds:** `0 <= sample_start <= loop_start < loop_end <= sample_end <= asset.frame_count`.
- **Preload Indexing (`preload_frames = 16,384`):**
  - Preload first frame = `sample_start`.
  - Preload last usable frame = `sample_start + 16,384 - 1` (for assets with `sample_end - sample_start > 16,384`).
  - Preload buffer stores `[sample_start, min(sample_end, sample_start + 16,384 + 16))` (`16`-frame lookahead overlap).
- **Stream Indexing:**
  - `stream_origin = sample_start + 16,384 - 15` (writes `15`-frame history `[F - 15 .. F - 1]` into logical ring offsets `0..14`).
  - First streamed frame consumed by RT = `sample_start + 16,384` (at logical ring offset `15`).
  - `15`-frame history: `[F - 15, F - 1]`; `16`-frame lookahead: `[F + 1, F + 16]`.
- **Ring Wrap vs Musical Loop Wrap:**
  - Logical ring index `idx` wraps modulo `32,736`; frames written at `[0..31]` are mirrored to `[32,736..32,767]` so `WindowedSinc32` (`[k - 15, k + 16]`) and `CubicHermite4` (`[k - 1, k + 2]`) reads are always contiguous.
  - Musical loop wrap: worker cursor `m` advances in `[loop_start, loop_end)` and wraps `m -> loop_start` at `loop_end`, writing wrapped frames sequentially into the ring.
- **Short Loops (`loop_len < 32`):** Off-RT / worker tiles `ceil(64 / loop_len)` periods into a contiguous virtual buffer `>= 64` frames (or keeps short assets `<= 16,384` frames 100% preload-resident).

### 7.3 Worked Boundary Example
Suppose `sample_start = 100`, `sample_end = 100,100`, `loop_start = 20,100`, `loop_end = 50,100`, `preload_frames = 16,384`:
1. **Preload:** Stores source frames `[100, 16,500)` (`16,384 + 16 = 16,400` frames). Last preload-consumed frame is `F = 16,483`, whose `WindowedSinc32` `[k - 15, k + 16]` reads `[16,468, 16,499]` — all inside preload!
2. **Stream Origin:** Worker starts reading at `stream_origin = 100 + 16,384 - 15 = 16,469`. Logical ring offsets `0..14` hold source frames `16,469..16,483` (`15`-frame history). Logical offset `15` holds source frame `16,484` (first streamed frame consumed by RT), with `[16,469, 16,500]` contiguous in the ring.
3. **Musical Loop Wrap (`m = 50,099`):** Next frame after `50,099` is `20,100` (`loop_start`). Worker writes `50,085..50,099`, then `20,100..20,115` sequentially into the ring, so `WindowedSinc32` at `m = 50,099` reads `15` history frames (`50,084..50,098`), `50,099`, and `16` wrapped lookahead frames (`20,100..20,115`) contiguously.


### 7.4 Exact Frame-Index Continuity Oracle

Use a synthetic source whose decoded sample value encodes its absolute source-frame index (for example, sample[n] = float(n)). This makes an off-by-one, duplicated, or skipped frame observable without relying on listening.

For sample_start = 100, preload_frames = 16,384, F = sample_start + preload_frames = 16,484, and stream_origin = F - 15 = 16,469:

- The preload contains [100, 16,500) because it includes the 16-frame lookahead.
- The final output cursor served wholly from preload is k = F - 1 = 16,483; its WindowedSinc32 tap indices must be exactly 16,468..16,499.
- The first output cursor served from the stream is k = F = 16,484; its tap indices must be exactly 16,469..16,500.
- At that first streamed cursor, logical ring offsets 0..31 must contain those 32 absolute source-frame indices in order, and logical offset 15 must identify source frame 16,484.
- For a ring-wrap cursor at logical index 32,735, the physical mirrored-tail locations 32,736..32,751 must equal logical locations 0..15, preserving the same absolute-frame tags.
- For the musical loop example in §7.3 at cursor loop_end - 1 = 50,099, the 32 tap tags must be exactly 50,084..50,099 followed by 20,100..20,115.

The test compares the complete ordered tap-index vectors against a full-RAM source-index oracle at each boundary. At the preload handoff it must verify both the final preload-served cursor and the first stream-served cursor; at ring wrap and musical loop wrap it must verify the exact expected 32-frame sequence. A future implementation must additionally compare rendered output against the full-RAM SampleBank reference for each supported interpolator.

---

## 8. Audio-Thread Starvation & Fail-Safe Behavior

- **Live Starvation:** If ring frames `< required_frames` and `!eof_reached`, RT voice enters `StarvationFadeOut`, applies a deterministic `64`-frame linear ramp to `0.0F`, increments `dfd_starvation_count`, and releases (`Idle`). No mid-note arbitrary resumption.
- **Offline Renderer Parity:** `OfflineRenderer` drives DFD reads synchronously/deterministically before each block; disk read failure returns `OfflineDfdReadFailed`.

---

## 9. Strengthened Epoch Reclamation & Instrument Switching

1. **Single-RT-Thread Epoch Tracking:** Each `InstrumentRuntimePackage` has a monotonic `package_epoch` (`uint64_t`). Active voices store `voice.package_epoch`. At the end of every `render_block()`, the single RT audio thread scans its fixed `max_voices` array, computes `oldest_live_epoch = min(voice.package_epoch)` across all active voices (`UINT64_MAX` if `0` active voices), and stores it to `std::atomic<uint64_t> oldest_live_epoch_`.
2. **Consecutive Switches (`E -> E+1 -> E+2`):** Each retiring package `{epoch, ptr, BudgetReservationGuard}` sits in off-RT `retiring_packages_`. Control/worker thread frees every entry where `entry.epoch < oldest_live_epoch_.load(acquire)` and releases its `GlobalAudioMemoryBudget` reservation off-RT.
3. **Shutdown & Failed Publication:** `LiveSessionController::stop()` quiesces/joins the audio thread first, then sets `oldest_live_epoch_ = UINT64_MAX` so off-RT teardown frees all active/retiring packages. Failed loads are destroyed immediately off-RT via `BudgetReservationGuard`. **Zero package destructors or heap deallocations ever run on the RT audio thread.**

---

## 10. Acceptance Criteria & Synthetic Regression Test Matrix

All automated tests remain strictly separate from physical hardware verification and human listening:

1. **Duplicate-basename audit test** (`tools/phase1_audit/test_audit_library.ps1`)
2. **Malformed/truncated WAV header test** (`tools/phase1_audit/test_audit_library.ps1`)
3. **Concurrent memory reservation test** (enforces `492 MiB` hard cap & pool caps)
4. **Partial-load rollback test** (`100%` reservation returned on mid-load error)
5. **Cancellation / slot reuse race test** (slot stays `Cancelling` until `retired_generation == G`)
6. **Stale worker write test** (worker aborts without writing when `cancel_requested` is set)
7. **Multiple consecutive package switch test** (`E -> E+1 -> E+2` off-RT reclamation with active tails)
8. **Variable-rate prefetch test** (`max_phase_increment = 8.0` pitch-bend sweeps)
9. **Loop boundary & preload transition test** (exact sample continuity vs full-RAM `SampleBank` across `Linear`, `CubicHermite4`, `WindowedSinc32`, preload handoff, `loop_len < 32`, `loop_len >= 32`)
10. **v1 oversized manifest rejection test** (`MemoryBudgetExceeded` before `SampleBank` allocation)
11. **Open-request cancellation tests** (`tools/phase2_design/test_dfd_design_contracts.ps1`): cancel while Open is still queued and after dequeue/file-open but before first ring write; assert zero ring writes and retirement only after the worker closes the handle. Also model cancellation after one bounded write has been admitted and assert no further writes after retirement.
12. **Exact frame-index continuity oracle** (`tools/phase2_design/test_dfd_design_contracts.ps1`): compare ordered source-frame tags for the final preload-served cursor, first stream-served cursor, mirrored ring wrap, and musical loop wrap against the exact vectors in §7.4. This is a specification-level synthetic test, not a production runtime test.

---

## 11. Accepted Architectural Decisions (Binding Phase 2 Constraints)

1. **Global Memory Budget Caps — ACCEPTED:** `492 MiB` total ceiling (`384 MiB` SampleBank/preload with `256 MiB` single-instrument cap, `16 MiB` stream rings, `64 MiB` page cache, `4 MiB` scratch, `24 MiB` metadata). All active and retiring packages must be counted; reservation must precede allocation.
2. **Single-RT / Single-Worker Phase 2 Scope — ACCEPTED:** exactly `1` RT audio thread + `1` DFD worker thread per engine instance. Do not add multi-RT or multi-worker support in Phase 2.
3. **Max Pitch/Playback Rate Bound — ACCEPTED:** `max_phase_increment = 8.0` (`48 kHz` + `+24` semitones + `+12` bend) and `kDefaultPreloadFrames = 16,384`. The preload default is not a guarantee against arbitrary OS or storage stalls.
4. **Kontakt `UNKNOWN` Parameters — ACCEPTED:** preserve `Unknown` explicitly in schema v2; defer Synthage amp AHDSR, Damper activation, KSP velocity curves, and FX bypass states to Phase 3 controlled Kontakt A/B evidence. Do not invent defaults.

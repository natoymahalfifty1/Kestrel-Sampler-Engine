# KSE Phase 2 — DFD Streaming & Universal Multi-Instrument Manifest Architecture (DESIGN ONLY — Revision R1)

**Revision:** R1 (addresses all 11 PR #42 design-review findings)  
**Status:** Proposed Design (No Implementation Authorized)  
**Date:** 2026-12-27  
**Baseline:** `origin/main` @ `ae89e9deae8907733e7b32528713cd68bde7fc6f`  
**Input Evidence:** `docs/KSE_PHASE1_SAMPLE_LIBRARY_INVENTORY.md`, `tools/phase1_audit/phase1_aggregate_summary.json`

> **Scope Notice:** This is a **DESIGN-ONLY** specification. No C++ headers, source files, DSP code, or DFD streaming implementations are authorized until the user reviews and formally accepts Revision R1 and resolves the open decisions in Section 12. Unknown Kontakt/KSP parameters remain explicitly marked `UNKNOWN`.

---

## 1. Design Drivers from Phase 1 Inventory

- **Storage & Frame Scale:** `20,074` valid PCM WAV files totaling `22,528,828,106` bytes (`20.982 GiB`, `6,193,773,522` frames, `148.55` audio hours). Fully decoded planar Float32 RAM storage exceeds `46 GiB`.
- **Single-Export Topology:** `Synthage_Mapping_Export.json` exports **one** Kontakt instrument (`Synthage_Test_Extract`) containing `356` groups (`12` `[ CATEGORY ]` headers, `65` `=====================` separators, `1` `Empty` group, `278` non-empty groups) and `38,274` zones.
- **Sharing & Duplicates:** `7,246` unique WAVs are referenced by `> 1` group; `115` SHA-256 duplicate sets exist on disk, verified to be strictly `115` two-file pairs (`230` total files, `115` extra copies, `52,808,922` bytes / `50.36 MiB`).
- **Looping & Fades:** `5,736` zones have `1` active loop (`0` multi-loop zones); `26` zones in `[ LEAD ]` have non-zero key/velocity fades.
- **Formats:** `11,025 Hz` (3,811 mono 16-bit, 13,504 stereo 16-bit, 448 stereo 24-bit), `22,050 Hz` (2,310 stereo 16-bit), and `48,000 Hz` (1 stereo 16-bit).
- **Real-Time Rules (`AGENTS.md`):** Audio callback must never allocate, lock a mutex, access files, or perform unbounded work.

---

## 2. Global Memory-Budget Admission Policy (Concern 1)

All engine audio-memory allocations share **one unified `GlobalAudioMemoryBudget`** (no independent per-subsystem budgets that sum silently above RAM limits):

| Budget Pool | Default Hard Cap | Ownership |
|---|---|---|
| `sample_ram_and_preload_bytes` | `256 MiB` | Shared across v1 `SampleBank` full-RAM instruments AND v2 DFD `PreloadBuffer`s |
| `stream_ring_bytes` | `16 MiB` | Fixed preallocated `kMaxDfdStreamSlots = 64` SPSC ring buffers (stereo Float32 planar) |
| `worker_page_cache_bytes` | `64 MiB` | Worker-thread-only decoded chunk LRU cache |
| `decoder_scratch_bytes` | `4 MiB` | Worker-thread-only I/O & PCM-to-Float32 scratch |
| `metadata_and_selector_bytes` | `24 MiB` | `BoundedZoneSelector` / `InstrumentRuntimePackage` arenas |
| `transition_overlap_bytes` | `128 MiB` | Explicit headroom reserved for retiring old `InstrumentRuntimePackage` during live switch |
| **Total Global Cap** | **`492 MiB`** | Hard ceiling (`< 512 MiB`); every pool has an explicit `std::size_t` hard upper bound |

### Admission & Failure Rules
1. **Deterministic Pre-Flight Estimation:** Before allocating any buffers during `load_instrument()`, compute `required_preload_bytes` (sum of unique deduplicated assets' `preload_frames * channels * sizeof(float)`) + `required_metadata_bytes`.
2. **Strict Rejection (`LoadPolicy::StrictReject`, Default):** If `active_preload_bytes + required_preload_bytes > preload_budget` (including during live transition when old package is still retiring), **reject the load immediately off-RT** with `LoadError::MemoryBudgetExceeded` and exact `required_bytes` vs `available_bytes`. Never silently truncate, drop zones, or exceed the hard cap.
3. **Optional Bounded Fallback (`LoadPolicy::DegradePreloadFrames`, Explicit Opt-In Only):** Only if the host explicitly requests reduced preload, reduce `preload_frames` uniformly down to a minimum of `kMinPreloadFrames = 2,048`; if even `kMinPreloadFrames` exceeds budget, still reject with `MemoryBudgetExceeded`.

---

## 3. Universal Manifest Schema (`schema_version = 2`) & State Semantics (Concern 9)

### 3.1 Five-State Field Model
Every manifest/DSP/modulation parameter uses an explicit 5-state representation so `UNKNOWN` Kontakt/KSP settings are **never** silently replaced with guessed defaults:
- `Configured(T value)` — explicitly specified and validated.
- `Disabled` — explicitly turned off.
- `Absent` — not present in manifest; only engine-structural fields (e.g. `pan = 0.0`) have documented neutral defaults, never Kontakt-proprietary FX/AHDSR/modulations.
- `Unsupported` — present in source metadata but not supported by current engine tier; rejected or flagged at validation time per policy.
- `Unknown` — source value inaccessible in Kontakt export/probe; **preserved as `Unknown`**, not synthesized.

### 3.2 Schema v2 Structure
- `schema_version: 2`
- `instrument`: `{ id, name, category, author, version, provenance }`
- `assets[]`: `{ asset_id, relative_path, sha256, sample_rate, channel_count, bit_depth, frame_count }`
- `groups[]`: `{ id, name, articulation, gain_db, pan, output_bus, activation_state (Configured|Unknown), dsp_state (Configured|Disabled|Unknown) }`
- `zones[]`: `{ id, group_id, asset_id, key_low, key_high, root_key, velocity_low, velocity_high, fades, gain_db, tuning_cents, pan, sample_start, sample_end, loop { enabled, start_frame, end_frame } }`

### 3.3 Backward Compatibility with `schema_version = 1`
- `schema_version = 1` manifests remain supported via `SampleBank`.
- **Mandatory Budget Gate:** Before `SampleBank` allocates decoded PCM buffers for a v1 manifest, `load_sample_bank()` checks `estimated_decoded_bytes` against `GlobalAudioMemoryBudget::sample_ram_and_preload_bytes`. Oversized v1 manifests (such as a full 88-key CFX v1 manifest) are **rejected deterministically** with `MemoryBudgetExceeded` rather than triggering an oversized full-RAM load.

---

## 4. Instrument Catalog Semantics (Concern 7)

`Synthage_Mapping_Export.json` exports **one** Kontakt instrument (`Synthage_Test_Extract`) containing `356` groups (`278` non-empty) under `12` `[ CATEGORY ]` headers. **278 non-empty Kontakt groups are NOT 278 standalone instruments.**

### Evidence-Backed Grouping Rule
- **Header & Separator Filtering:** Ignore `[ CATEGORY ]` headers (`12`), `=====================` separators (`65`), and `Empty` (`1`).
- **Articulation Pairing:** Combine a base group with its companion articulation groups (e.g., `CFX Premium` + `CFX Premium Damper` -> 1 `InstrumentPreset` with `normal` + `damper` articulations; `Clavi Wah` + `Clavi Wah Key Off` -> 1 `InstrumentPreset`; `All 9 Bars` + `All 9 Bars Rotor` -> 1 `InstrumentPreset`).
- **Provisional Status:** Any group whose KSP activation/layering relationship is not yet verified by Kontakt A/B or KSP audit is tagged `status: "provisional_group_candidate"` in `library_catalog.json` rather than prematurely promoted to a verified standalone instrument.

---

## 5. Shared Sample Asset Identity & Deduplication (Concern 6)

Distinguish physical identity from content identity:
1. **`PhysicalAssetKey`:** Canonical normalized relative path (`forward-slash`, lowercased on Windows) within the configured library root. Preserves exact provenance and user-visible asset aliases.
2. **`ContentHashKey`:** `(sha256, byte_size, sample_rate, channel_count, bit_depth)`.
3. **Deduplication & Metadata Separation:**
   - Multiple zones referencing the same `PhysicalAssetKey` (e.g., `7,246` cross-group shared files) share one `AssetId` and one `PreloadBuffer`.
   - Content-hash aliasing (for the `115` two-file duplicate pairs) is **opt-in at catalog build time** and maps aliases to one canonical `PreloadBuffer` / disk file while preserving each zone's distinct `sample_start`, `sample_end`, `loop`, `gain_db`, `tuning_cents`, and provenance label.
   - **Reference Lifetime:** `DfdAssetEntry` holds immutable `PreloadBuffer` + file path metadata and is owned by `InstrumentRuntimePackage` (or `SharedAssetStore` off-RT) with epoch reclamation (Section 9).

---

## 6. DFD Stream Lifecycle & Real-Time Handoff (Concern 2)

### 6.1 Fixed Stream Slot Pool & Generation Fencing
- Preallocated array of `kMaxDfdStreamSlots = 64` `DfdStreamSlot` objects.
- Each slot has:
  - `slot_index` (`0..63`),
  - `stream_generation` (`uint64_t`, monotonic, never `0`),
  - `voice_id` (`VoiceId`),
  - `SpscRingBuffer<float>` planar L/R buffers (`ring_frames` per channel),
  - Atomic `StreamSlotState` (`Free`, `PendingOpen`, `Streaming`, `EndOfFile`, `Failed`, `Cancelling`).
- Two bounded SPSC queues between **one RT audio thread** and **one DFD worker thread**:
  - `request_queue_` (`RT -> Worker`, capacity `256`): `DfdRequest { Open, Cancel, SeekOrClose }`, stamped with `{ slot_index, stream_generation, voice_id, asset_id, start_frame, loop_info }`.
  - `status_queue_` (`Worker -> RT`, capacity `256`): `DfdStatus { Ready, EofReached, ReadFailed, Cancelled }`, stamped with `{ slot_index, stream_generation }`.

### 6.2 Edge-Case Contracts
1. **Queue Overflow (`request_queue_` full):** RT thread does **not** block; voice plays `preload_frames` and if `request_queue_` remains full when preload nears exhaustion, voice triggers starvation fade-out (Section 8) and increments `dfd_request_overflow_count`.
2. **Worker / Asset-Load Failure:** Worker posts `DfdStatus::ReadFailed { slot_index, stream_generation }`. RT verifies `slot.stream_generation == status.stream_generation` and triggers click-free `StarvationFadeOut` (Section 8).
3. **`NoteOff` / Voice Stealing / Cancellation While Request Pending:**
   - RT increments `slot.stream_generation` (or marks `Cancelling`), enqueues `DfdRequest::Cancel { slot_index, old_generation }`, and frees/reassigns the slot after `old_generation` is retired.
   - Worker checks `request.stream_generation == slot.expected_generation` (or processes `Cancel`) and **discards any stale `Open` or `Read` results** without writing to a reassigned slot.
4. **End-of-File (`sample_end`):** For non-looped zones reaching `sample_end`, worker sets `eof_reached` after pushing the final valid frames. RT reads remaining frames to `sample_end` and ends the voice normally — **never** classified as starvation/underrun.
5. **Preload Exhaustion Before Worker Ready:** If voice reaches `preload_frames` before worker has filled `>= min_handoff_frames`, treat identically to starvation (Section 8) — never block or read uninitialized ring data.

---

## 7. Variable-Rate Playback, Prefetch & Loop/Interpolation Boundaries (Concerns 3 & 4)

### 7.1 Variable-Rate Sizing
- Maximum supported playback rate:
  `max_phase_increment = (max_source_sr / 48000.0) * 2^((max_semitone_offset + max_pitch_bend) / 12.0)`.
  With `max_source_sr = 48000 Hz`, `+24` semitones transpose, `+12` semitones bend: `max_phase_increment = 8.0` source frames per output frame.
- For `max_block_size = 512` (`10.67 ms` @ 48 kHz), a single voice consumes up to `8.0 * 512 = 4,096` source frames per block.
- **Sizing:** `kDefaultPreloadFrames = 16,384` (covers `>= 4` worst-case 512-frame blocks at `8.0x` pitch, or `~371 ms` at `11,025 Hz` `1.0x`), and `ring_frames = 32,768` per channel (`256 KiB` stereo).

### 7.2 Half-Open Bounds & Interpolation Footprint
- All bounds are half-open: `[sample_start, sample_end)` and `[loop_start, loop_end)` with `0 <= sample_start <= loop_start < loop_end <= sample_end <= asset.frame_count`.
- **Interpolation Footprints:**
  - `WindowedSinc32`: reads `[k - 15, k + 16]` (`15` history frames before `k`, `16` lookahead frames after `k`).
  - `CubicHermite4`: reads `[k - 1, k + 2]` (`1` history frame, `2` lookahead frames).
  - `Linear`: reads `[k, k + 1]`.
- **Exact Boundary Rules:**
  1. **Short Loops (`loop_len < 32`):** Off-RT / worker unrolls/tiles the loop period into a contiguous virtual buffer of length `>= 64` frames (or marks short assets `<= preload_frames` as 100% preload-resident) so `WindowedSinc32` never wraps multiple times per tap window.
  2. **Preload-to-Stream Transition (`F = preload_frames`):** Preload buffer stores `[sample_start, sample_start + preload_frames + 16)` (an extra `16`-frame lookahead overlap). The stream ring begins filling at `sample_start + preload_frames - 15`, so both `preload` and `ring` provide full `k - 15 .. k + 16` support across the handoff without splitting taps across buffers!
  3. **Loop Wrap (`loop_start >= preload_frames` vs `loop_start < preload_frames`):** Worker maintains a `15`-frame history tail from `loop_end - 15 .. loop_end` and wraps seamlessly into `loop_start .. loop_start + 16` inside the stream ring, so the RT consumer always sees a linear contiguous window in the ring.

---

## 8. Audio-Thread Starvation & Fail-Safe Behavior (Concern 5)

- **Live Playback Starvation:** If the stream ring has fewer frames than required for the current block (and `eof_reached == false`):
  - Do **not** block, spin, or arbitrarily resume mid-note (which causes time-skips/clicks).
  - Voice transitions to `StarvationFadeOut`, applies a deterministic `64`-frame linear ramp to `0.0F`, increments atomic `dfd_starvation_count`, and releases the voice (`Idle`).
  - Never promise zero underruns under arbitrary disk stalls.
- **Offline Renderer Parity:** `OfflineRenderer` drives the DFD reader synchronously/deterministically before each block; if a disk read fails, it aborts cleanly with `OfflineDfdReadFailed` (zero silent corruption).

---

## 9. Instrument Switching & Safe Package Reclamation (Concern 8)

1. **Non-Abrupt Epoch-Based Switching (Default):**
   - Control thread loads new `InstrumentRuntimePackage` (`epoch = E + 1`) off-RT after checking `GlobalAudioMemoryBudget` (including `transition_overlap_bytes`).
   - Control thread publishes `active_package_ptr` atomically for new `NoteOn`s.
   - Existing active voices continue reading their `old_package` (`epoch = E`) until they naturally release.
   - RT thread publishes `min_active_package_epoch` atomically at end of each `render_block()`.
   - Control/worker thread polls `min_active_package_epoch > E` and **frees `old_package` off-RT** (`shared_ptr` destruction / `delete` NEVER executes on the RT audio thread).
2. **Optional `PanicOnSwitch` Policy:** Host may explicitly issue `AllSoundOff` + quiesce before swap if the user enables immediate cutover.

---

## 10. Acceptance Criteria (For Future Implementation Phases)

- **Memory Budget:** Oversized v1 or v2 manifest exceeding `GlobalAudioMemoryBudget` fails deterministically with `MemoryBudgetExceeded`; zero allocations above hard cap.
- **DFD Lifecycle:** Deterministic tests for queue overflow, worker read failure, `NoteOff` cancellation while pending, voice stealing, EOF, and slot reuse.
- **Signal Continuity:** Bit-exact / `< 1e-6` match between DFD streamed playback and full-RAM `SampleBank` reference across `Linear`, `CubicHermite4`, and `WindowedSinc32`, across preload-to-stream handoff, loop boundaries (`loop_len < 32` and `loop_len >= 32`), and `8.0x` pitch bend.
- **Starvation & Switching:** `StarvationFadeOut` produces click-free ramp-to-zero; live instrument switch frees old package off-RT with zero RT deallocations.

---

## 11. Unresolved Decisions Requiring User Acceptance

1. **Global Memory Budget Caps:** Confirm `492 MiB` total ceiling (`256 MiB` preload/SampleBank, `16 MiB` stream rings, `64 MiB` page cache, `4 MiB` scratch, `24 MiB` metadata, `128 MiB` transition overlap) and `LoadPolicy::StrictReject` default.
2. **Max Pitch/Playback Rate Bound:** Confirm `max_phase_increment = 8.0` (`48 kHz` source + `+24` semitones + `+12` semitones bend) and `kDefaultPreloadFrames = 16,384`.
3. **Live Instrument Switch Policy:** Confirm non-abrupt Epoch Reclamation (old notes finish on retiring package) vs `PanicOnSwitch`.
4. **Kontakt `UNKNOWN` Parameters:** Confirm keeping `Unknown` explicit in schema v2 and deferring Synthage amp AHDSR, Damper activation, KSP velocity curves, and FX bypass states to Phase 3 controlled Kontakt A/B renders.

# Specification-level synthetic model tests for Phase 2 DFD contracts.
# These tests validate the documented state/index contract only. They do NOT
# execute or verify a production C++ DFD implementation, which is not authorized.

$ErrorActionPreference = 'Stop'

function Assert-True {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw "ASSERTION FAILED: $Message" }
}

function Invoke-OpenCancellationModel {
    param(
        [ulong]$Generation = 7,
        [bool]$CancelBeforeDequeue = $false,
        [bool]$CancelAfterOpenBeforeFirstWrite = $false,
        [bool]$CancelAfterFirstWrite = $false
    )

    $state = [ordered]@{
        active_generation = $Generation
        cancel_requested = $false
        retired_generation = [uint64]0
        open_count = 0
        close_count = 0
        ring_writes = 0
    }

    # RT may cancel while Open is still queued. The worker sees the atomic flag
    # when it dequeues Open and retires without opening the asset.
    if ($CancelBeforeDequeue) {
        $state.cancel_requested = $true
    }

    # Worker dequeues Open: generation/cancel check before opening.
    if ($state.cancel_requested -or $state.active_generation -ne $Generation) {
        $state.retired_generation = $Generation
        return [pscustomobject]$state
    }

    $state.open_count++

    # Model NoteOff arriving after Open was dequeued/opened but before the
    # first ring write. Worker closes and retires with zero writes.
    if ($CancelAfterOpenBeforeFirstWrite) {
        $state.cancel_requested = $true
    }
    if ($state.cancel_requested -or $state.active_generation -ne $Generation) {
        $state.close_count++
        $state.retired_generation = $Generation
        return [pscustomobject]$state
    }

    # Model one bounded write already admitted before cancellation. If RT
    # cancels immediately after it, worker observes cancellation at the next
    # checkpoint and retires only after the in-flight write has completed.
    $state.ring_writes++
    if ($CancelAfterFirstWrite) {
        $state.cancel_requested = $true
    }

    if ($state.cancel_requested -or $state.active_generation -ne $Generation) {
        $state.close_count++
        $state.retired_generation = $Generation
        return [pscustomobject]$state
    }

    # A continuing stream is not retired by this Open-path model.
    [pscustomobject]$state
}

# Test 1: cancellation while Open is queued, before worker dequeue.
$queued = Invoke-OpenCancellationModel -CancelBeforeDequeue $true
Assert-True ($queued.open_count -eq 0) "Queued Open cancellation must not open the asset"
Assert-True ($queued.ring_writes -eq 0) "Queued Open cancellation must not write ring data"
Assert-True ($queued.retired_generation -eq 7) "Queued Open cancellation must publish retirement for generation 7"

# Test 2: Open dequeued and file opened, but cancellation occurs before first write.
$preWrite = Invoke-OpenCancellationModel -CancelAfterOpenBeforeFirstWrite $true
Assert-True ($preWrite.open_count -eq 1) "Pre-write cancellation model should dequeue and open once"
Assert-True ($preWrite.close_count -eq 1) "Pre-write cancellation must close the opened asset before retirement"
Assert-True ($preWrite.ring_writes -eq 0) "Pre-write cancellation must produce zero ring writes"
Assert-True ($preWrite.retired_generation -eq 7) "Pre-write cancellation must publish retirement for generation 7"

# Test 3: cancellation after one bounded write has been admitted.
$inFlight = Invoke-OpenCancellationModel -CancelAfterFirstWrite $true
Assert-True ($inFlight.ring_writes -eq 1) "At most the already-admitted bounded write may complete"
Assert-True ($inFlight.close_count -eq 1) "Worker must close the asset before retirement"
Assert-True ($inFlight.retired_generation -eq 7) "Retirement must follow completion of the bounded in-flight write"

# Test 4: preload-to-stream WindowedSinc32 frame-index continuity.
$sampleStart = 100
$preloadFrames = 16384
$boundary = $sampleStart + $preloadFrames # 16484
$streamOrigin = $boundary - 15             # 16469
$preloadEndExclusive = $sampleStart + $preloadFrames + 16 # 16500

Assert-True ($streamOrigin -eq 16469) "Unexpected stream origin"
Assert-True ($preloadEndExclusive -eq 16500) "Unexpected preload end"
$preloadTapFrames = @((16483 - 15)..(16483 + 16))
Assert-True ($preloadTapFrames.Count -eq 32) "WindowedSinc32 must have exactly 32 taps"
Assert-True (($preloadTapFrames[0] -eq 16468) -and ($preloadTapFrames[-1] -eq 16499)) "Last preloaded output frame must map to source frames 16468..16499"
Assert-True (($preloadTapFrames | Where-Object { $_ -lt $sampleStart -or $_ -ge $preloadEndExclusive }).Count -eq 0) "Last preloaded interpolation window must be inside preload"

$firstStreamTapFrames = @((16484 - 15)..(16484 + 16))
$ringMappedFrames = @(0..31 | ForEach-Object { $streamOrigin + $_ })
Assert-True (($firstStreamTapFrames -join ',') -eq ($ringMappedFrames -join ',')) "First streamed interpolation window must exactly map ring offsets 0..31 to source frames 16469..16500"
Assert-True ($ringMappedFrames[15] -eq $boundary) "First streamed frame must be consumed at logical ring offset 15"

# Test 5: physical mirrored-tail mapping across logical ring wrap.
$logicalRingFrames = 32736
$physicalRingFrames = 32768
$center = 32735
$logicalTags = [int[]](0..($logicalRingFrames - 1))
$physicalTags = [int[]]::new($physicalRingFrames)
[Array]::Copy($logicalTags, 0, $physicalTags, 0, $logicalRingFrames)
for ($i = 0; $i -lt 32; $i++) {
    $physicalTags[$logicalRingFrames + $i] = $logicalTags[$i]
}
$wrappedTapTags = @()
for ($tap = -15; $tap -le 16; $tap++) {
    $logical = $center + $tap
    $physical = $logical # mirrored physical tail preserves the wrapped logical index
    Assert-True ($physical -ge 0 -and $physical -lt $physicalRingFrames) "Tap maps outside physical ring allocation"
    $expectedLogical = $logical % $logicalRingFrames
    Assert-True ($physicalTags[$physical] -eq $expectedLogical) "Mirrored tail sample tag differs from wrapped logical sample"
    $wrappedTapTags += $physicalTags[$physical]
}
$expectedWrappedTags = @((32720..32735) + (0..15))
Assert-True (($wrappedTapTags -join ',') -eq ($expectedWrappedTags -join ',')) "Ring-wrap interpolation window must preserve exact ordered 32-frame tags"

# Test 6: musical loop-wrap source sequence for a cursor at loop_end - 1.
$loopStart = 20100
$loopEnd = 50100
$loopCursor = $loopEnd - 1
$loopTapFrames = @()
for ($tap = -15; $tap -le 16; $tap++) {
    $source = $loopCursor + $tap
    if ($source -ge $loopEnd) {
        $source = $loopStart + (($source - $loopEnd) % ($loopEnd - $loopStart))
    }
    $loopTapFrames += $source
}
$expectedLoopFrames = @((50084..50099) + (20100..20115))
Assert-True (($loopTapFrames -join ',') -eq ($expectedLoopFrames -join ',')) "Loop-end interpolation window must use 15 history frames and 16 wrapped lookahead frames in exact order"

Write-Output "test_dfd_design_contracts.ps1: PASS (6 specification-level synthetic checks)"

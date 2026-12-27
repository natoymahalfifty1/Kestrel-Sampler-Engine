<#
.SYNOPSIS
Reproducible, read-only sample-library and mapping-export audit script for Kestrel.

.DESCRIPTION
Reconciles a Kontakt mapping JSON export against a local WAV sample directory,
validates RIFF/WAVE headers, computes size-bucketed SHA-256 duplicate content
statistics, and emits an aggregate JSON summary without proprietary sample names
or machine-specific paths.
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$MappingJsonPath,

    [Parameter(Mandatory = $true)]
    [string]$SamplesDir,

    [Parameter(Mandatory = $false)]
    [string]$OutputSummaryPath = ".\phase1_aggregate_summary.json"
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path $MappingJsonPath)) {
    throw "MappingJsonPath not found: $MappingJsonPath"
}
if (-not (Test-Path $SamplesDir)) {
    throw "SamplesDir not found: $SamplesDir"
}

Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Security.Cryptography;
using System.Text;

public struct AuditWavHeader {
    public bool Valid;
    public ushort AudioFormat;
    public ushort Channels;
    public uint SampleRate;
    public ushort BitsPerSample;
    public ulong DataBytes;
    public ulong Frames;
    public double DurationSec;
    public string Error;
}

public static class AuditWavScanner {
    public static AuditWavHeader ReadHeader(string path) {
        var info = new AuditWavHeader();
        try {
            using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 4096))
            using (var br = new BinaryReader(fs)) {
                if (fs.Length < 44) { info.Error = "TooSmall"; return info; }
                string riff = Encoding.ASCII.GetString(br.ReadBytes(4));
                br.ReadUInt32();
                string wave = Encoding.ASCII.GetString(br.ReadBytes(4));
                if (riff != "RIFF" || wave != "WAVE") { info.Error = "NotRIFFWAVE"; return info; }

                bool gotFmt = false, gotData = false;
                while (fs.Position + 8 <= fs.Length) {
                    string cid = Encoding.ASCII.GetString(br.ReadBytes(4));
                    uint csz = br.ReadUInt32();
                    long nextPos = fs.Position + csz + (csz & 1);
                    if (cid == "fmt ") {
                        if (csz < 16) { info.Error = "ShortFmt"; return info; }
                        info.AudioFormat = br.ReadUInt16();
                        info.Channels = br.ReadUInt16();
                        info.SampleRate = br.ReadUInt32();
                        br.ReadUInt32();
                        br.ReadUInt16();
                        info.BitsPerSample = br.ReadUInt16();
                        gotFmt = true;
                    } else if (cid == "data") {
                        info.DataBytes = csz;
                        gotData = true;
                    }
                    if (gotFmt && gotData) break;
                    if (nextPos > fs.Length) break;
                    fs.Position = nextPos;
                }
                if (!gotFmt || !gotData) { info.Error = "MissingChunk"; return info; }
                uint bytesPerFrame = (uint)(info.Channels * (info.BitsPerSample / 8));
                info.Frames = bytesPerFrame > 0 ? info.DataBytes / bytesPerFrame : 0;
                info.DurationSec = info.SampleRate > 0 ? (double)info.Frames / info.SampleRate : 0.0;
                info.Valid = true;
            }
        } catch (Exception ex) {
            info.Error = ex.Message;
        }
        return info;
    }

    public static string Sha256File(string path) {
        using (var sha = SHA256.Create())
        using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1048576)) {
            byte[] hash = sha.ComputeHash(fs);
            var sb = new StringBuilder(64);
            for (int i = 0; i < hash.Length; i++) sb.Append(hash[i].ToString("x2"));
            return sb.ToString();
        }
    }
}
"@

$json = Get-Content -Raw $MappingJsonPath | ConvertFrom-Json

$refSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
$emptyRefZones = 0
$sampleToGroups = @{}
foreach ($z in $json.zones) {
    if ([string]::IsNullOrWhiteSpace($z.samplePath)) {
        $emptyRefZones++
    } else {
        $fileName = [System.IO.Path]::GetFileName($z.samplePath)
        [void]$refSet.Add($fileName)
        if (-not $sampleToGroups.ContainsKey($fileName)) {
            $sampleToGroups[$fileName] = [System.Collections.Generic.HashSet[int]]::new()
        }
        [void]$sampleToGroups[$fileName].Add([int]$z.groupIndex)
    }
}

$diskFiles = Get-ChildItem $SamplesDir -Recurse -File
$diskByName = [System.Collections.Generic.Dictionary[string, System.IO.FileInfo]]::new([System.StringComparer]::OrdinalIgnoreCase)
$sizeBuckets = [System.Collections.Generic.Dictionary[long, System.Collections.Generic.List[string]]]::new()
$totalBytes = [int64]0
foreach ($f in $diskFiles) {
    $diskByName[$f.Name] = $f
    $totalBytes += $f.Length
    if (-not $sizeBuckets.ContainsKey($f.Length)) {
        $sizeBuckets[$f.Length] = [System.Collections.Generic.List[string]]::new()
    }
    $sizeBuckets[$f.Length].Add($f.FullName)
}

$missingCount = 0
foreach ($r in $refSet) {
    if (-not $diskByName.ContainsKey($r)) { $missingCount++ }
}
$orphanedCount = 0
foreach ($k in $diskByName.Keys) {
    if (-not $refSet.Contains($k)) { $orphanedCount++ }
}

$fmtCounts = @{}
$invalidWavs = 0
$totalFrames = [uint64]0
$totalDurationSec = 0.0
$minDur = [double]::MaxValue
$maxDur = 0.0
$minFrames = [uint64]::MaxValue
$maxFrames = [uint64]0

foreach ($f in $diskFiles) {
    $h = [AuditWavScanner]::ReadHeader($f.FullName)
    if (-not $h.Valid) {
        $invalidWavs++
    } else {
        $key = "pcm_fmt=$($h.AudioFormat)_sr=$($h.SampleRate)_bit=$($h.BitsPerSample)_ch=$($h.Channels)"
        if (-not $fmtCounts.ContainsKey($key)) { $fmtCounts[$key] = 0 }
        $fmtCounts[$key]++
        $totalFrames += $h.Frames
        $totalDurationSec += $h.DurationSec
        if ($h.DurationSec -lt $minDur) { $minDur = $h.DurationSec }
        if ($h.DurationSec -gt $maxDur) { $maxDur = $h.DurationSec }
        if ($h.Frames -lt $minFrames) { $minFrames = $h.Frames }
        if ($h.Frames -gt $maxFrames) { $maxFrames = $h.Frames }
    }
}

$hashGroups = @{}
$candidateFiles = 0
foreach ($kv in $sizeBuckets.GetEnumerator()) {
    if ($kv.Value.Count -gt 1) {
        $candidateFiles += $kv.Value.Count
        foreach ($p in $kv.Value) {
            $sha = [AuditWavScanner]::Sha256File($p)
            if (-not $hashGroups.ContainsKey($sha)) {
                $hashGroups[$sha] = [System.Collections.Generic.List[string]]::new()
            }
            $hashGroups[$sha].Add($p)
        }
    }
}
$dupSets = 0
$dupExtraFiles = 0
$dupExtraBytes = [int64]0
foreach ($kv in $hashGroups.GetEnumerator()) {
    if ($kv.Value.Count -gt 1) {
        $dupSets++
        $dupExtraFiles += ($kv.Value.Count - 1)
        $sz = (Get-Item $kv.Value[0]).Length
        $dupExtraBytes += ($kv.Value.Count - 1) * $sz
    }
}

$sharedSamples = ($sampleToGroups.Values | Where-Object { $_.Count -gt 1 }).Count
$loopZones = ($json.zones | Where-Object { $_.loops -and $_.loops.Count -gt 0 }).Count
$multiLoopZones = ($json.zones | Where-Object { $_.loops -and $_.loops.Count -gt 1 }).Count
$fadeZones = ($json.zones | Where-Object { $_.keyLowFade -ne 0 -or $_.keyHighFade -ne 0 -or $_.velocityLowFade -ne 0 -or $_.velocityHighFade -ne 0 }).Count

$summaryObj = [ordered]@{
    schema_version = 1
    unique_sample_references = $refSet.Count
    empty_reference_zones = $emptyRefZones
    physical_wav_files = $diskFiles.Count
    total_bytes = $totalBytes
    missing_references = $missingCount
    orphaned_files = $orphanedCount
    invalid_wav_headers = $invalidWavs
    format_breakdown = $fmtCounts
    total_frames = $totalFrames
    total_duration_hours = [math]::Round($totalDurationSec / 3600.0, 2)
    min_frames = $minFrames
    max_frames = $maxFrames
    min_duration_sec = [math]::Round($minDur, 3)
    max_duration_sec = [math]::Round($maxDur, 3)
    size_matched_hash_candidates = $candidateFiles
    duplicate_sha256_sets = $dupSets
    duplicate_extra_files = $dupExtraFiles
    duplicate_extra_bytes = $dupExtraBytes
    total_groups = $json.groups.Count
    total_zones = $json.zones.Count
    shared_samples_across_groups = $sharedSamples
    looped_zones = $loopZones
    multi_loop_zones = $multiLoopZones
    fade_zones = $fadeZones
}

$summaryObj | ConvertTo-Json -Depth 5 | Set-Content -Path $OutputSummaryPath -Encoding UTF8
Write-Output "Wrote sanitized aggregate summary to $OutputSummaryPath"

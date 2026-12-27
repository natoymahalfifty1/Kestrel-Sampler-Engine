<#
.SYNOPSIS
Reproducible, read-only sample-library and mapping-export audit script for Kestrel.

.DESCRIPTION
Reconciles a Kontakt mapping JSON export against a local WAV sample directory,
detects duplicate basenames and ambiguous references without silent overwrites,
performs strict RIFF/WAVE header & chunk-bounds validation, computes
size-bucketed SHA-256 duplicate content statistics, and emits a sanitized
aggregate JSON summary without proprietary sample names or machine paths.
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$MappingJsonPath,

    [Parameter(Mandatory = $true)]
    [string]$SamplesDir,

    [Parameter(Mandatory = $false)]
    [string]$OutputSummaryPath = ".\phase1_aggregate_summary.json",

    [Parameter(Mandatory = $false)]
    [switch]$FailOnDuplicateBasename,

    [Parameter(Mandatory = $false)]
    [switch]$FailOnInvalidWav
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
    public ushort EffectiveFormat;
    public ushort Channels;
    public uint SampleRate;
    public ushort BitsPerSample;
    public uint DataBytes;
    public ulong Frames;
    public double DurationSec;
    public string ErrorCode;
}

public static class AuditWavScanner {
    public static AuditWavHeader ReadHeader(string path) {
        var info = new AuditWavHeader();
        try {
            using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 4096))
            using (var br = new BinaryReader(fs)) {
                if (fs.Length < 44) { info.ErrorCode = "TruncatedFile"; return info; }
                string riff = Encoding.ASCII.GetString(br.ReadBytes(4));
                uint riffSize = br.ReadUInt32();
                string wave = Encoding.ASCII.GetString(br.ReadBytes(4));
                if (riff != "RIFF" || wave != "WAVE") { info.ErrorCode = "NotRIFFWAVE"; return info; }
                if ((ulong)riffSize + 8UL > (ulong)fs.Length) { info.ErrorCode = "TruncatedRiff"; return info; }

                bool gotFmt = false, gotData = false;
                ushort blockAlign = 0;
                uint byteRate = 0;
                while (fs.Position + 8 <= fs.Length) {
                    string cid = Encoding.ASCII.GetString(br.ReadBytes(4));
                    uint csz = br.ReadUInt32();
                    long payloadStart = fs.Position;
                    ulong paddedEnd = (ulong)payloadStart + (ulong)csz + (ulong)(csz & 1U);
                    if ((ulong)payloadStart + (ulong)csz > (ulong)fs.Length) {
                        info.ErrorCode = "TruncatedChunk";
                        return info;
                    }
                    if (cid == "fmt ") {
                        if (csz < 16U) { info.ErrorCode = "ShortFmt"; return info; }
                        info.AudioFormat = br.ReadUInt16();
                        info.Channels = br.ReadUInt16();
                        info.SampleRate = br.ReadUInt32();
                        byteRate = br.ReadUInt32();
                        blockAlign = br.ReadUInt16();
                        info.BitsPerSample = br.ReadUInt16();
                        if (info.Channels == 0 || info.SampleRate == 0 || info.BitsPerSample == 0) {
                            info.ErrorCode = "ZeroFmtField";
                            return info;
                        }
                        if ((info.BitsPerSample % 8) != 0) {
                            info.ErrorCode = "NonByteBitDepth";
                            return info;
                        }
                        uint expectedBlockAlign = (uint)info.Channels * (uint)(info.BitsPerSample / 8);
                        if ((uint)blockAlign != expectedBlockAlign) {
                            info.ErrorCode = "InvalidBlockAlign";
                            return info;
                        }
                        ulong expectedByteRate = (ulong)info.SampleRate * (ulong)expectedBlockAlign;
                        if ((ulong)byteRate != expectedByteRate) {
                            info.ErrorCode = "InvalidByteRate";
                            return info;
                        }
                        info.EffectiveFormat = info.AudioFormat;
                        if (info.AudioFormat == 0xFFFE) {
                            if (csz < 40U) { info.ErrorCode = "ShortExtensibleFmt"; return info; }
                            ushort cbSize = br.ReadUInt16();
                            if (cbSize < 22U) { info.ErrorCode = "InvalidCbSize"; return info; }
                            ushort validBits = br.ReadUInt16();
                            if (validBits != info.BitsPerSample) {
                                info.ErrorCode = "InvalidValidBits";
                                return info;
                            }
                            br.ReadUInt32(); // channel mask
                            byte[] subGuid = br.ReadBytes(16);
                            ushort subFmt = BitConverter.ToUInt16(subGuid, 0);
                            info.EffectiveFormat = subFmt;
                        }
                        bool fmtOk = (info.EffectiveFormat == 1 && (info.BitsPerSample == 8 || info.BitsPerSample == 16 || info.BitsPerSample == 24 || info.BitsPerSample == 32)) ||
                                     (info.EffectiveFormat == 3 && info.BitsPerSample == 32);
                        if (!fmtOk) {
                            info.ErrorCode = "UnsupportedFormatOrBitDepth";
                            return info;
                        }
                        gotFmt = true;
                    } else if (cid == "data") {
                        info.DataBytes = csz;
                        gotData = true;
                    }
                    if (paddedEnd > (ulong)fs.Length) {
                        fs.Position = fs.Length;
                    } else {
                        fs.Position = (long)paddedEnd;
                    }
                }
                if (!gotFmt || !gotData) { info.ErrorCode = "MissingChunk"; return info; }
                uint bytesPerFrame = (uint)info.Channels * (uint)(info.BitsPerSample / 8);
                if (bytesPerFrame == 0 || (info.DataBytes % bytesPerFrame) != 0) {
                    info.ErrorCode = "UnalignedDataChunk";
                    return info;
                }
                checked {
                    info.Frames = (ulong)info.DataBytes / (ulong)bytesPerFrame;
                }
                info.DurationSec = (double)info.Frames / (double)info.SampleRate;
                info.Valid = true;
            }
        } catch (Exception) {
            info.ErrorCode = "IoOrOverflowException";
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

function Normalize-RelativeSamplePath {
    param([string]$RootFull, [string]$CandidatePath)

    $rootFullPath = [System.IO.Path]::GetFullPath($RootFull).TrimEnd('\', '/') + [System.IO.Path]::DirectorySeparatorChar
    if ([System.IO.Path]::IsPathRooted($CandidatePath)) {
        $candidateFullPath = [System.IO.Path]::GetFullPath($CandidatePath)
        if (-not $candidateFullPath.StartsWith($rootFullPath, [System.StringComparison]::OrdinalIgnoreCase)) {
            throw "Absolute sample path is outside the configured sample root"
        }
        $relative = $candidateFullPath.Substring($rootFullPath.Length)
        return $relative.Replace('\', '/')
    }

    $relative = $CandidatePath.Replace('\', '/').Trim().TrimStart('/')
    $segments = $relative.Split('/')
    if ($segments -contains '..') {
        throw "Relative sample path contains a parent-directory traversal"
    }
    return $relative
}

$samplesRootFull = (Resolve-Path $SamplesDir).Path.TrimEnd('\', '/')
$json = Get-Content -Raw $MappingJsonPath | ConvertFrom-Json

# 1. Index physical files without silent overwrites.
$diskFiles = @(Get-ChildItem $samplesRootFull -Recurse -File)
$diskByRelPath = [System.Collections.Generic.Dictionary[string, System.IO.FileInfo]]::new([System.StringComparer]::OrdinalIgnoreCase)
$basenameBuckets = [System.Collections.Generic.Dictionary[string, System.Collections.Generic.List[string]]]::new([System.StringComparer]::OrdinalIgnoreCase)
$sizeBuckets = [System.Collections.Generic.Dictionary[long, System.Collections.Generic.List[string]]]::new()
$totalBytes = [int64]0

foreach ($f in $diskFiles) {
    $rel = Normalize-RelativeSamplePath -RootFull $samplesRootFull -CandidatePath $f.FullName
    if ($diskByRelPath.ContainsKey($rel)) {
        throw "Duplicate normalized relative path (case collision): $rel"
    }
    $diskByRelPath[$rel] = $f

    if (-not $basenameBuckets.ContainsKey($f.Name)) {
        $basenameBuckets[$f.Name] = [System.Collections.Generic.List[string]]::new()
    }
    $basenameBuckets[$f.Name].Add($rel)

    $totalBytes += $f.Length
    if (-not $sizeBuckets.ContainsKey($f.Length)) {
        $sizeBuckets[$f.Length] = [System.Collections.Generic.List[string]]::new()
    }
    $sizeBuckets[$f.Length].Add($f.FullName)
}

$duplicateBasenames = @($basenameBuckets.Values | Where-Object { $_.Count -gt 1 }).Count
if ($FailOnDuplicateBasename -and $duplicateBasenames -gt 0) {
    throw "Duplicate basenames detected across subdirectories: $duplicateBasenames"
}

# 2. Reconcile mapping references by normalized relative path (or unique basename only if unambiguous).
$matchedRelSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
$uniqueRefSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
$emptyRefZones = 0
$missingRefs = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
$ambiguousRefs = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
$sampleToGroups = @{}

foreach ($z in $json.zones) {
    if ([string]::IsNullOrWhiteSpace($z.samplePath)) {
        $emptyRefZones++
        continue
    }
    $relRef = Normalize-RelativeSamplePath -RootFull $samplesRootFull -CandidatePath $z.samplePath
    [void]$uniqueRefSet.Add($relRef)

    $resolvedRel = $null
    if ($diskByRelPath.ContainsKey($relRef)) {
        $resolvedRel = $relRef
    } else {
        $baseName = [System.IO.Path]::GetFileName($relRef)
        if ($basenameBuckets.ContainsKey($baseName)) {
            $basenameMatches = $basenameBuckets[$baseName]
            if ($basenameMatches.Count -eq 1 -and -not $relRef.Contains('/')) {
                $resolvedRel = $basenameMatches[0]
            } elseif ($basenameMatches.Count -gt 1) {
                [void]$ambiguousRefs.Add($relRef)
                continue
            }
        }
    }

    if ($null -eq $resolvedRel) {
        [void]$missingRefs.Add($relRef)
    } else {
        [void]$matchedRelSet.Add($resolvedRel)
        if (-not $sampleToGroups.ContainsKey($resolvedRel)) {
            $sampleToGroups[$resolvedRel] = [System.Collections.Generic.HashSet[int]]::new()
        }
        [void]$sampleToGroups[$resolvedRel].Add([int]$z.groupIndex)
    }
}

$orphanedCount = 0
foreach ($rel in $diskByRelPath.Keys) {
    if (-not $matchedRelSet.Contains($rel)) { $orphanedCount++ }
}

# 3. Validate all WAV headers.
$fmtCounts = @{}
$invalidWavs = 0
$wavErrorCounts = @{}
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
        if (-not $wavErrorCounts.ContainsKey($h.ErrorCode)) { $wavErrorCounts[$h.ErrorCode] = 0 }
        $wavErrorCounts[$h.ErrorCode]++
    } else {
        $key = "pcm_fmt=$($h.EffectiveFormat)_sr=$($h.SampleRate)_bit=$($h.BitsPerSample)_ch=$($h.Channels)"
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

if ($FailOnInvalidWav -and $invalidWavs -gt 0) {
    throw "Invalid WAV headers detected: $invalidWavs"
}

# 4. Size-bucketed SHA-256 duplicate detection.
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
$loopZones = @($json.zones | Where-Object { $_.loops -and $_.loops.Count -gt 0 }).Count
$multiLoopZones = @($json.zones | Where-Object { $_.loops -and $_.loops.Count -gt 1 }).Count
$fadeZones = @($json.zones | Where-Object { $_.keyLowFade -ne 0 -or $_.keyHighFade -ne 0 -or $_.velocityLowFade -ne 0 -or $_.velocityHighFade -ne 0 }).Count

$summaryObj = [ordered]@{
    schema_version = 2
    unique_sample_references = $uniqueRefSet.Count
    empty_reference_zones = $emptyRefZones
    physical_wav_files = $diskFiles.Count
    total_bytes = $totalBytes
    duplicate_basenames = $duplicateBasenames
    ambiguous_references = $ambiguousRefs.Count
    missing_references = $missingRefs.Count
    orphaned_files = $orphanedCount
    invalid_wav_headers = $invalidWavs
    wav_validation_errors = $wavErrorCounts
    format_breakdown = $fmtCounts
    total_frames = $totalFrames
    total_duration_hours = [math]::Round($totalDurationSec / 3600.0, 2)
    min_frames = if ($minFrames -eq [uint64]::MaxValue) { 0 } else { $minFrames }
    max_frames = $maxFrames
    min_duration_sec = if ($minDur -eq [double]::MaxValue) { 0.0 } else { [math]::Round($minDur, 3) }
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

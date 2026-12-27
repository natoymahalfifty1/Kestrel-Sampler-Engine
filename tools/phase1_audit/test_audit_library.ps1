$ErrorActionPreference = 'Stop'

$scriptPath = Join-Path $PSScriptRoot "audit_library.ps1"

function Write-SyntheticWav {
    param(
        [string]$Path,
        [uint32]$SampleRate = 48000,
        [uint16]$Channels = 2,
        [uint16]$BitsPerSample = 16,
        [uint32]$Frames = 16,
        [int16]$FillValue = 1000
    )
    $parent = Split-Path -Parent $Path
    if (-not (Test-Path $parent)) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
    $blockAlign = [uint16]($Channels * ($BitsPerSample / 8))
    $byteRate = [uint32]($SampleRate * $blockAlign)
    $dataBytes = [uint32]($Frames * $blockAlign)
    $riffSize = [uint32](36 + $dataBytes)

    $ms = [System.IO.MemoryStream]::new()
    $bw = [System.IO.BinaryWriter]::new($ms)
    $bw.Write([System.Text.Encoding]::ASCII.GetBytes("RIFF"))
    $bw.Write($riffSize)
    $bw.Write([System.Text.Encoding]::ASCII.GetBytes("WAVE"))
    $bw.Write([System.Text.Encoding]::ASCII.GetBytes("fmt "))
    $bw.Write([uint32]16)
    $bw.Write([uint16]1)
    $bw.Write($Channels)
    $bw.Write($SampleRate)
    $bw.Write($byteRate)
    $bw.Write($blockAlign)
    $bw.Write($BitsPerSample)
    $bw.Write([System.Text.Encoding]::ASCII.GetBytes("data"))
    $bw.Write($dataBytes)
    for ($i = 0; $i -lt ($Frames * $Channels); $i++) {
        if ($BitsPerSample -eq 16) { $bw.Write($FillValue) }
        elseif ($BitsPerSample -eq 8) { $bw.Write([byte]128) }
    }
    [System.IO.File]::WriteAllBytes($Path, $ms.ToArray())
    $bw.Dispose()
    $ms.Dispose()
}

function Assert-True {
    param([bool]$Cond, [string]$Msg)
    if (-not $Cond) { throw "ASSERTION FAILED: $Msg" }
}

$tmpRoot = Join-Path $env:TEMP ("kestrel_audit_test_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $tmpRoot | Out-Null

try {
    # Test 1: Duplicate basename detection & relative path disambiguation + SHA-256 duplicate detection
    $t1Dir = Join-Path $tmpRoot "t1_samples"
    Write-SyntheticWav -Path (Join-Path $t1Dir "subA\dup.wav") -Frames 32 -FillValue 123
    Write-SyntheticWav -Path (Join-Path $t1Dir "subB\dup.wav") -Frames 32 -FillValue 123
    Write-SyntheticWav -Path (Join-Path $t1Dir "subB\unique.wav") -Frames 32 -FillValue 456

    $t1Json = @{
        groups = @(@{ groupIndex = 0; name = "G0" }, @{ groupIndex = 1; name = "G1" })
        zones = @(
            @{ groupIndex = 0; samplePath = "subA/dup.wav"; keyLowFade = 0; keyHighFade = 0; velocityLowFade = 0; velocityHighFade = 0; loops = @() },
            @{ groupIndex = 0; samplePath = "subB/dup.wav"; keyLowFade = 0; keyHighFade = 0; velocityLowFade = 0; velocityHighFade = 0; loops = @() },
            @{ groupIndex = 1; samplePath = "subB/unique.wav"; keyLowFade = 0; keyHighFade = 0; velocityLowFade = 0; velocityHighFade = 0; loops = @() },
            @{ groupIndex = 0; samplePath = "dup.wav"; keyLowFade = 0; keyHighFade = 0; velocityLowFade = 0; velocityHighFade = 0; loops = @() }
        )
    } | ConvertTo-Json -Depth 5
    $t1JsonPath = Join-Path $tmpRoot "t1_map.json"
    $t1OutPath = Join-Path $tmpRoot "t1_out.json"
    Set-Content -Path $t1JsonPath -Value $t1Json -Encoding UTF8

    & $scriptPath -MappingJsonPath $t1JsonPath -SamplesDir $t1Dir -OutputSummaryPath $t1OutPath | Out-Null
    $r1 = Get-Content -Raw $t1OutPath | ConvertFrom-Json
    Assert-True ($r1.physical_wav_files -eq 3) "Expected 3 physical files"
    Assert-True ($r1.duplicate_basenames -eq 1) "Expected 1 duplicate basename group"
    Assert-True ($r1.ambiguous_references -eq 1) "Expected 1 ambiguous bare-basename reference, got $($r1.ambiguous_references)"
    Assert-True ($r1.duplicate_sha256_sets -eq 1 -and $r1.duplicate_extra_files -eq 1) "Expected 1 duplicate SHA-256 pair"
    Assert-True ($r1.invalid_wav_headers -eq 0) "Expected 0 invalid headers in Test 1"

    $threwDup = $false
    try {
        & $scriptPath -MappingJsonPath $t1JsonPath -SamplesDir $t1Dir -OutputSummaryPath $t1OutPath -FailOnDuplicateBasename | Out-Null
    } catch {
        $threwDup = $true
    }
    Assert-True $threwDup "-FailOnDuplicateBasename must throw when duplicate basenames exist"

    # Test 2: Malformed / truncated WAV headers
    $t2Dir = Join-Path $tmpRoot "t2_samples"
    New-Item -ItemType Directory -Force -Path $t2Dir | Out-Null
    [System.IO.File]::WriteAllBytes((Join-Path $t2Dir "too_small.wav"), [byte[]]@(1,2,3,4))
    [System.IO.File]::WriteAllBytes((Join-Path $t2Dir "bad_riff.wav"), [byte[]]::new(48))
    Write-SyntheticWav -Path (Join-Path $t2Dir "trunc_data.wav") -Frames 32
    $bytes = [System.IO.File]::ReadAllBytes((Join-Path $t2Dir "trunc_data.wav"))
    [System.IO.File]::WriteAllBytes((Join-Path $t2Dir "trunc_data.wav"), $bytes[0..($bytes.Length - 10)])
    # Unaligned data chunk (dataBytes=3 for 16-bit stereo 4-byte frames)
    Write-SyntheticWav -Path (Join-Path $t2Dir "unaligned.wav") -Frames 4
    $ub = [System.IO.File]::ReadAllBytes((Join-Path $t2Dir "unaligned.wav"))
    [Array]::Copy([BitConverter]::GetBytes([uint32]3), 0, $ub, 40, 4)
    [System.IO.File]::WriteAllBytes((Join-Path $t2Dir "unaligned.wav"), $ub)

    $t2Json = @{
        groups = @(@{ groupIndex = 0; name = "G0" })
        zones = @(
            @{ groupIndex = 0; samplePath = "too_small.wav"; keyLowFade = 0; keyHighFade = 0; velocityLowFade = 0; velocityHighFade = 0; loops = @() },
            @{ groupIndex = 0; samplePath = "bad_riff.wav"; keyLowFade = 0; keyHighFade = 0; velocityLowFade = 0; velocityHighFade = 0; loops = @() },
            @{ groupIndex = 0; samplePath = "trunc_data.wav"; keyLowFade = 0; keyHighFade = 0; velocityLowFade = 0; velocityHighFade = 0; loops = @() },
            @{ groupIndex = 0; samplePath = "unaligned.wav"; keyLowFade = 0; keyHighFade = 0; velocityLowFade = 0; velocityHighFade = 0; loops = @() }
        )
    } | ConvertTo-Json -Depth 5
    $t2JsonPath = Join-Path $tmpRoot "t2_map.json"
    $t2OutPath = Join-Path $tmpRoot "t2_out.json"
    Set-Content -Path $t2JsonPath -Value $t2Json -Encoding UTF8

    & $scriptPath -MappingJsonPath $t2JsonPath -SamplesDir $t2Dir -OutputSummaryPath $t2OutPath | Out-Null
    $r2 = Get-Content -Raw $t2OutPath | ConvertFrom-Json
    Assert-True ($r2.invalid_wav_headers -eq 4) "Expected all 4 malformed WAVs rejected, got $($r2.invalid_wav_headers)"

    Write-Output "test_audit_library.ps1: PASS (all assertions passed)"
} finally {
    if (Test-Path $tmpRoot) { Remove-Item -Recurse -Force $tmpRoot }
}

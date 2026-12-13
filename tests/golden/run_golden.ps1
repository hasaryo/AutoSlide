param(
    [Parameter(Mandatory = $true)]
    [string]$ProjectPath,

    [Parameter(Mandatory = $true)]
    [string[]]$Sets,

    [string]$Preset = "",
    [string]$BodySlideExe = "",
    [string]$AutoSlideGoldenExe = "",
    [string]$WorkDir = "$env:TEMP\autoslide-golden-work"
)

$ErrorActionPreference = "Stop"

if (-not $AutoSlideGoldenExe) {
    $repoRoot = Resolve-Path (Join-Path $PSScriptRoot "..\..")
    $candidates = @(
        (Join-Path $repoRoot "build\windows\x64\releasedbg\autoslide-golden.exe"),
        (Join-Path $repoRoot "build\windows\x64\release\autoslide-golden.exe"),
        (Join-Path $repoRoot "build\windows\x64\debug\autoslide-golden.exe")
    )
    $AutoSlideGoldenExe = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
}

if (-not $AutoSlideGoldenExe -or -not (Test-Path $AutoSlideGoldenExe)) {
    throw "autoslide-golden.exe not found. Build it first with: xmake build autoslide-golden"
}

$asOut = Join-Path $WorkDir "autoslide"
if (Test-Path $asOut) { Remove-Item -Recurse -Force $asOut }
New-Item -ItemType Directory -Force -Path $asOut | Out-Null

$asArgs = @("--project-path", $ProjectPath, "--out-dir", $asOut)
foreach ($s in $Sets) {
    $asArgs += @("--set", $s)
}
if ($Preset) {
    $asArgs += @("--preset", $Preset)
}

Write-Host "Running autoslide-golden..."
& $AutoSlideGoldenExe @asArgs
if ($LASTEXITCODE -ne 0) {
    throw "autoslide-golden build failed with exit code $LASTEXITCODE"
}

if ($BodySlideExe -and (Test-Path $BodySlideExe)) {
    $bsOut = Join-Path $WorkDir "bodyslide"
    if (Test-Path $bsOut) { Remove-Item -Recurse -Force $bsOut }
    New-Item -ItemType Directory -Force -Path $bsOut | Out-Null

    $bsArgs = @("-q", "--build", ($Sets -join ";"), "--trimorphs", "-t", $bsOut)
    if ($Preset) {
        $bsArgs += @("--preset", $Preset)
    }

    Write-Host "Running BodySlide CLI..."
    & $BodySlideExe @bsArgs
    if ($LASTEXITCODE -ne 0) {
        throw "BodySlide CLI failed with exit code $LASTEXITCODE"
    }

    Write-Host "Comparing BodySlide vs AutoSlide..."
    & $AutoSlideGoldenExe --compare $bsOut $asOut
    if ($LASTEXITCODE -ne 0) {
        throw "Golden diff failed with exit code $LASTEXITCODE"
    }
    Write-Host "Golden diff PASSED."
} else {
    Write-Host "BodySlideExe not provided; running structural self-check..."
    & $AutoSlideGoldenExe --compare $asOut $asOut
    if ($LASTEXITCODE -ne 0) {
        throw "Golden self-check failed with exit code $LASTEXITCODE"
    }
    Write-Host "Golden self-check PASSED."
}

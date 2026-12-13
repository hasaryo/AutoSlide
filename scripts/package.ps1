# Builds AutoSlide and packages it into final\ as .zip and .7z, plus the debug symbols. Needs 7-Zip.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
Set-Location $root

$version = [regex]::Match((Get-Content xmake.lua -Raw), 'set_version\("([^"]+)"\)').Groups[1].Value
$sevenZip = (Get-Command 7z -ErrorAction SilentlyContinue).Source
if (-not $sevenZip) { $sevenZip = "$env:ProgramFiles\7-Zip\7z.exe" }
if (-not (Test-Path $sevenZip)) { throw '7-Zip was not found' }

xmake build -y AutoSlide
if ($LASTEXITCODE -ne 0) { throw 'The build failed' }

$bin = "$root\build\windows\x64\releasedbg"
$stage = "$root\final\AutoSlide"
$plugins = "$stage\SKSE\Plugins"
New-Item -ItemType Directory -Force $plugins | Out-Null
Copy-Item "$bin\AutoSlide.dll", "$root\dist\Data\SKSE\Plugins\AutoSlide.ini" $plugins -Force
Copy-Item "$root\LICENSE" $stage -Force

function New-Package($source, $name, $type) {
    $target = "$root\final\$name.$type"
    if (Test-Path $target) { Remove-Item $target }
    & $sevenZip a "-t$type" -mx=9 $target $source | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "Could not create $target" }
    Write-Output $target
}
foreach ($type in 'zip', '7z') {
    New-Package "$stage\*" "AutoSlide v$version" $type
    New-Package "$bin\AutoSlide.pdb" "AutoSlide v$version - PDB" $type
}

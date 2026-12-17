<#
.SYNOPSIS
  Dev loop: build for the Steam Frame in WSL, copy to the headset over SSH, install.

.EXAMPLE
  .\scripts\deploy.ps1 -Target deck@steamframe.local      # first time (remembered)
  .\scripts\deploy.ps1                                     # next times
  .\scripts\deploy.ps1 -Run                                # also start handpeek-probe
  .\scripts\deploy.ps1 -SkipBuild                          # reuse dist\handpeek-linux-arm64.tar.gz
#>
param(
    [string]$Target,
    [switch]$Run,
    [switch]$SkipBuild,
    [string]$Distro = "Ubuntu"
)
$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$TargetFile = Join-Path $PSScriptRoot ".frame-target"

if (-not $Target) {
    if (Test-Path $TargetFile) { $Target = (Get-Content $TargetFile -Raw).Trim() }
    else { throw "Give the headset once: -Target user@host (it is remembered in scripts\.frame-target)" }
}
Set-Content -Path $TargetFile -Value $Target -Encoding ascii

if (-not $SkipBuild) {
    Write-Host "[deploy] building in WSL ($Distro)..."
    wsl -d $Distro --cd "$Root" -- bash scripts/build-arm64.sh
    if ($LASTEXITCODE -ne 0) { throw "build failed" }
}

$Tarball = Join-Path $Root "dist\handpeek-linux-arm64.tar.gz"
if (-not (Test-Path $Tarball)) { throw "missing $Tarball" }

Write-Host "[deploy] copying to $Target..."
scp -q "$Tarball" (Join-Path $Root "scripts\install.sh") "${Target}:/tmp/"
if ($LASTEXITCODE -ne 0) { throw "scp failed" }

ssh $Target "HANDPEEK_TARBALL=/tmp/handpeek-linux-arm64.tar.gz bash /tmp/install.sh && rm -f /tmp/install.sh /tmp/handpeek-linux-arm64.tar.gz"
if ($LASTEXITCODE -ne 0) { throw "install failed" }

if ($Run) {
    Write-Host "[deploy] starting handpeek-probe on the headset (Ctrl+C to stop)..."
    ssh -t $Target '~/.local/bin/handpeek-probe'
}

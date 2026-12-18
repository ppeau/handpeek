<#
.SYNOPSIS
  One-time: copy this PC's SSH public key to the Steam Frame, so deploy.ps1 never
  asks for a password again. You type the Frame's password once, here.

.EXAMPLE
  .\scripts\setup-ssh-key.ps1 -Target steamos@steamframe.local
#>
param([Parameter(Mandatory)][string]$Target)
$ErrorActionPreference = "Stop"

$Key = Join-Path $HOME ".ssh\id_ed25519.pub"
if (-not (Test-Path $Key)) {
    ssh-keygen -t ed25519 -f (Join-Path $HOME ".ssh\id_ed25519") -N '""'
}

Write-Host "[ssh] sending $Key to $Target (type the Frame's password when asked)"
Get-Content $Key | ssh -o StrictHostKeyChecking=accept-new $Target "mkdir -p ~/.ssh && cat >> ~/.ssh/authorized_keys && chmod 700 ~/.ssh && chmod 600 ~/.ssh/authorized_keys"
if ($LASTEXITCODE -ne 0) { throw "could not install the key" }

ssh -o BatchMode=yes $Target "echo '[ssh] OK, password-less login works:' && uname -m && ldd --version | head -1"
Set-Content -Path (Join-Path $PSScriptRoot ".frame-target") -Value $Target -Encoding ascii

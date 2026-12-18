# Compare one host at one boundary against a recording made by its previous build.
param(
    [Parameter(Mandatory=$true)][string]$Media,
    [Parameter(Mandatory=$true)][string]$MpvDir,
    [Parameter(Mandatory=$true)][string]$Baseline,
    [string]$Plugin = (Join-Path $PSScriptRoot "..\build\windows\Release\joc_mpv.dll"),
    [string]$Rosella = "",
    [string]$Ffmpeg = "ffmpeg",
    [string]$Layout = "2.0",
    [switch]$Native,
    [switch]$Int24,
    [switch]$Pcm,
    [string]$WorkDir = (Join-Path $PSScriptRoot "..\build\parity"),
    [string]$Python = "python",
    [switch]$Dialnorm
)
$ErrorActionPreference = 'Stop'
$options = @('--layout', $Layout, '--work', $WorkDir)
if ($Native) { $options += '--native' }
else { $options += @('--plugin', $Plugin, '--ffmpeg', $Ffmpeg) }
if ($Rosella) { $options += @('--model', $Rosella) }
if ($Int24) { $options += '--int24' }
if ($Pcm) { $options += '--pcm' }
if ($Dialnorm) { $options += '--dialnorm' }
& $Python -I (Join-Path $PSScriptRoot "verify_parity.py") (Join-Path $MpvDir 'mpv.exe') $Media $Baseline @options
if ($LASTEXITCODE) { throw "Playback failed or PCM differs. Inspect the capture under $WorkDir" }

param(
    [Parameter(Mandatory=$true)][string]$MpvDir,
    [string]$Hrtf = "",
    [string]$BuildDir = (Join-Path $PSScriptRoot "..\build\windows"),
    [string]$Configuration = "Release"
)
$ErrorActionPreference = 'Stop'
$mpv = (Resolve-Path -LiteralPath $MpvDir).Path
$plugin = Join-Path $BuildDir "$Configuration\joc_mpv.dll"
$lock = Get-Content (Join-Path $PSScriptRoot '..\deps.lock.json') -Raw | ConvertFrom-Json
$libraries = foreach ($name in $lock.dekophony.modules) {
    Join-Path $BuildDir "$Configuration\dekophony_$name.dll"
}
foreach ($path in @($plugin) + $libraries) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing $path" }
}
if ($Hrtf -and ($Hrtf -notmatch '\.personalized_headphone$' -or !(Test-Path -LiteralPath $Hrtf -PathType Leaf))) {
    throw "Specify a .personalized_headphone model"
}
$scripts = Join-Path $mpv "scripts"
New-Item -ItemType Directory -Force -Path $scripts | Out-Null
Copy-Item -LiteralPath $plugin -Destination $scripts -Force
Copy-Item -LiteralPath $libraries -Destination $mpv -Force
if ($Hrtf) {
    $target = Join-Path $mpv "HRTF"
    New-Item -ItemType Directory -Force -Path $target | Out-Null
    Copy-Item -LiteralPath $Hrtf -Destination (Join-Path $target "binaural.personalized_headphone") -Force
}
Write-Output "Installed joc_mpv.dll and Dekophony in $mpv"

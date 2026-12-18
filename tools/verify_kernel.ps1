param(
    [string]$BuildDir = (Join-Path $PSScriptRoot "..\build\windows"),
    [string]$Configuration = "Release",
    [string]$Python = "python"
)
$ErrorActionPreference = 'Stop'
& $Python -I (Join-Path $PSScriptRoot 'windows.py') $BuildDir --configuration $Configuration
if ($LASTEXITCODE) { throw "Dekophony SDK or plugin validation failed" }

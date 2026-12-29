# Use the locked sources and an isolated UCRT64 environment.
param(
    [string]$MpvRef = "",
    [string]$DekophonySource = "",
    [string]$WorkDir = (Join-Path $PSScriptRoot "..\..\build\windows"),
    [string]$Python = "python",
    [switch]$SkipBuild,
    [string]$Ac4imsSource = ""
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$tools = Join-Path $repo 'tools'
if (($MpvRef -or $DekophonySource -or $Ac4imsSource) -and !$PSBoundParameters.ContainsKey('WorkDir')) {
    $WorkDir = Join-Path $repo 'build\development'
}
$pythonExe = (Get-Command $Python -CommandType Application -TotalCount 1).Source
$WorkDir = [IO.Path]::GetFullPath($WorkDir)
$sources = Join-Path $WorkDir sources
if ($SkipBuild) {
    $options = @()
    if ($MpvRef) { $options += @('--mpv-ref', $MpvRef) }
    if ($DekophonySource) { $options += @('--dekophony-source', $DekophonySource) }
    if ($Ac4imsSource) { $options += @('--ac4ims-source', $Ac4imsSource) }
    & $pythonExe -I "$tools\deps.py" $sources @options
    if ($LASTEXITCODE) { throw 'Source preparation failed' }
    return
}
& "$tools\build.ps1" -BuildDir $WorkDir -Python $pythonExe -MpvRef $MpvRef -DekophonySource $DekophonySource `
    -Ac4imsSource $Ac4imsSource
& $pythonExe -I "$tools\windows.py" $WorkDir --player
if ($LASTEXITCODE) { throw 'Native build or validation failed' }

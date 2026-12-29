param(
    [Alias("JocCoreSource")][string]$DekophonySource = "",
    [string]$MpvRef = "",
    [ValidateSet("Release", "Debug", "RelWithDebInfo")][string]$Configuration = "Release",
    [string]$BuildDir = (Join-Path $PSScriptRoot "..\build\windows"),
    [string]$Python = "python",
    [string]$Ac4imsSource = ""
)
$ErrorActionPreference = 'Stop'
if (($MpvRef -or $DekophonySource -or $Ac4imsSource) -and !$PSBoundParameters.ContainsKey('BuildDir')) {
    $BuildDir = Join-Path $PSScriptRoot '..\build\development'
}
$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$interpreter = (Get-Command $Python -CommandType Application -TotalCount 1).Source
$cmake = Get-Command cmake -CommandType Application -TotalCount 1 -ErrorAction SilentlyContinue
if (!$cmake) {
    $finder = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $finder -version '[17.0,18.0)' -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $cmake = Get-Command (Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe')
}
if ($DekophonySource) { $DekophonySource = (Resolve-Path -LiteralPath $DekophonySource).Path }
if ($Ac4imsSource) { $Ac4imsSource = (Resolve-Path -LiteralPath $Ac4imsSource).Path }
& $cmake.Source -S $root -B $BuildDir -G "Visual Studio 17 2022" -A x64 @(
    "-DPython3_EXECUTABLE=$interpreter", "-DDEKOPHONY_SOURCE=$DekophonySource",
    "-DAC4IMS_SOURCE=$Ac4imsSource", "-DMPV_REF=$MpvRef"
)
if ($LASTEXITCODE) { throw "CMake configure failed" }
& $cmake.Source --build $BuildDir --config $Configuration --parallel 4
if ($LASTEXITCODE) { throw "MSVC build failed" }
& (Join-Path $PSScriptRoot "verify_kernel.ps1") -BuildDir $BuildDir -Configuration $Configuration -Python $interpreter

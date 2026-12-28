param(
    [string]$Config = "Development",
    [string]$OutDir = "",
    [switch]$SkipBuild,
    [switch]$SkipCook
)
# Packages ExoWorld as a standalone Win64 build (BuildCookRun) into Packaging\<Config>\.
# Usage: powershell -ExecutionPolicy Bypass -File Scripts\package.ps1 [-Config Development] [-OutDir D:\ExoWorldBuild]
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$proj = Join-Path $root "ExoWorld.uproject"
if (-not $OutDir) { $OutDir = Join-Path $root ("Packaging\" + $Config) }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
if (Test-Path 'D:\BuildTools') { $env:UE_SDKS_ROOT = 'D:\BuildTools' }
$uat = 'D:\Epic Games\UE_5.9\Engine\Build\BatchFiles\RunUAT.bat'
$log = Join-Path $root ("Saved\Logs\package_" + $Config + ".log")
New-Item -ItemType Directory -Force -Path (Split-Path $log) | Out-Null
$args = @(
    'BuildCookRun',
    "-project=$proj",
    '-noP4',
    '-platform=Win64',
    "-clientconfig=$Config",
    '-build',
    '-cook',
    '-stage',
    '-pak',
    '-iostore',
    '-archive',
    "-archivedirectory=$OutDir",
    '-map=/Game/Maps/ExoWorld',
    '-utf8output',
    '-nocompileeditor'
)
if ($SkipBuild) { $args += '-skipbuild' }
if ($SkipCook) { $args += '-skipcook' }
Write-Output ("Running: " + $uat + " " + ($args -join ' '))
& $uat @args *> $log
$code = $LASTEXITCODE
Write-Output "BuildCookRun exit=$code log=$log out=$OutDir"
if ($code -eq 0) {
    Get-ChildItem $OutDir -Recurse -Filter '*.exe' -ErrorAction SilentlyContinue | Select-Object FullName, Length | Format-Table -AutoSize | Out-String | Write-Output
}
exit $code

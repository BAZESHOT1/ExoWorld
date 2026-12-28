param(
    [Parameter(Mandatory = $true)][string]$Script,
    [string]$LogName = "",
    [switch]$NoRendering,
    [switch]$ExtraArgs
)
# Runs a Python script inside the ExoWorld UE 5.9 editor commandlet (headless).
# Usage: .\Scripts\vegetation\run_ue_python.ps1 -Script Scripts\vegetation\import_vegetation_assets.py -LogName import
$ErrorActionPreference = "Stop"
$ue = 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor-Cmd.exe'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$proj = Join-Path $root 'ExoWorld.uproject'
if (-not (Test-Path $Script)) { $Script = Join-Path $root $Script }
$Script = (Resolve-Path $Script).Path
if (-not $LogName) { $LogName = [System.IO.Path]::GetFileNameWithoutExtension($Script) }
$logDir = Join-Path $root 'Saved\Logs'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$log = Join-Path $logDir ("ExoWorld_{0}.log" -f $LogName)
$ueArgs = @($proj, '-run=pythonscript', "-script=$Script", '-unattended', '-nop4', '-nosplash', '-stdout', '-FullStdOutLogOutput')
if (-not $NoRendering) { $ueArgs += '-AllowCommandletRendering' }
& $ue @ueArgs *> $log
$code = $LASTEXITCODE
Write-Output "EXIT=$code LOG=$log"
exit $code

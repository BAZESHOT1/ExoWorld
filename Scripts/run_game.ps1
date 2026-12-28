param(
    [string]$EngineRoot = "D:\Epic Games\UE_5.9",
    [string]$ExtraArgs = "",
    [int]$Seed = 0,
    [string]$SaveSlot = "",
    [switch]$Listen,
    [switch]$ResetSave
)

$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$ProjectFile = Join-Path $ProjectRoot "ExoWorld.uproject"
$Editor = Join-Path $EngineRoot "Engine\Binaries\Win64\UnrealEditor.exe"
if (-not (Test-Path $Editor)) { throw "UnrealEditor.exe not found at $Editor" }

$url = "/Game/Maps/ExoWorld"
$options = @()
if ($Seed -gt 0) { $options += "Seed=$Seed" }
if ($SaveSlot -ne "") { $options += "SaveSlot=$SaveSlot" }
if ($ResetSave) { $options += "ResetSave=1" }
if ($Listen) { $options += "listen" }
if ($options.Count -gt 0) { $url += "?" + ($options -join "?") }

$argsList = @($ProjectFile, $url, "-game", "-log", "-windowed", "-ResX=1600", "-ResY=900")
if ($ExtraArgs -ne "") { $argsList += $ExtraArgs.Split(" ") }
& $Editor @argsList

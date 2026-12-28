param(
    [string]$EngineRoot = "D:\Epic Games\UE_5.9",
    [int]$Port = 7777,
    [int]$Seed = 12346,
    [string]$SaveSlot = "Stage1",
    [switch]$ResetSave,
    [string]$LogFile = ""
)

$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$ProjectFile = Join-Path $ProjectRoot "ExoWorld.uproject"
$Editor = Join-Path $EngineRoot "Engine\Binaries\Win64\UnrealEditor.exe"
if (-not (Test-Path $Editor)) { throw "UnrealEditor.exe not found at $Editor" }

# Dedicated server mode. The installed UE 5.9 binary distribution does not allow building TargetType.Server
# targets, so the editor binary is used in -server -nullrhi mode. With a source/server-enabled engine build
# the ExoWorldServer target (Source/ExoWorldServer.Target.cs) can be built and used instead.
$url = "/Game/Maps/ExoWorld?Seed=$Seed?SaveSlot=$SaveSlot"
if ($ResetSave) { $url += "?ResetSave=1" }

$argsList = @($ProjectFile, $url, "-server", "-nullrhi", "-nosplash", "-port=$Port")
if ($LogFile -ne "") { $argsList += "-abslog=$LogFile" }
Write-Host "Starting ExoWorld dedicated server on UDP $Port (seed $Seed, slot $SaveSlot)..."
& $Editor @argsList

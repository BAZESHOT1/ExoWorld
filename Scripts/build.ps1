param(
    [ValidateSet("Editor", "Game", "Server")]
    [string]$Target = "Editor",
    [string]$Configuration = "Development",
    [string]$EngineRoot = "D:\Epic Games\UE_5.9",
    [string]$PortableSdkRoot = "D:\BuildTools"
)

$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$ProjectFile = Join-Path $ProjectRoot "ExoWorld.uproject"

if (-not (Test-Path $EngineRoot)) {
    throw "Unreal Engine not found at '$EngineRoot'. Pass -EngineRoot <path>."
}

# Optional portable MSVC + Windows SDK root (AutoSDK layout: HostWin64\Win64\VS2022 and Windows Kits).
# A normal Visual Studio 2022+ installation with the C++ workload and Windows SDK works without this.
if (Test-Path $PortableSdkRoot) {
    $env:UE_SDKS_ROOT = $PortableSdkRoot
}

$TargetName = switch ($Target) {
    "Editor" { "ExoWorldEditor" }
    "Game"   { "ExoWorld" }
    "Server" { "ExoWorldServer" }
}

$BuildBat = Join-Path $EngineRoot "Engine\Build\BatchFiles\Build.bat"
& $BuildBat $TargetName Win64 $Configuration "-Project=$ProjectFile" -WaitMutex -FromMsBuild
exit $LASTEXITCODE

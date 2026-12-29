param(
    [string]$Slot = "QAFar1",
    [string]$OutDir = "",
    [string]$Mode = "full",
    [string]$HeroYaw = "",
    [string]$HeroPitch = "",
    [int]$TimeoutSec = 420,
    [int]$WaitExclusiveSec = 0,
    [switch]$KeepOpen,
    [switch]$NoResetSave,
    [string]$ExtraArgs = ""
)
# Stage 5.5 (Agent FARTERRAIN) windowed QA runner for the far terrain layer.
#   - optionally waits until no other UnrealEditor/ExoWorld process has been running for ~6 s
#   - launches ExoWorld in UnrealEditor.exe -game at 1920x1080 Medium, SkipMenu=1, -ExoPerfLog
#   - passes -ExoFarQA=<OutDir> -ExoFarQAMode=<Mode>: UExoFarTerrainSubsystem runs a built-in, focus-independent
#     QA sequence (aim / screenshot via FScreenshotRequest / cvar toggles / high-point teleport / perf windows /
#     simulated walk) and logs "ExoFarQA: ..." + "ExoFarTerrain: ..." lines
#   - waits for the final ExoFarTerrain "(done)" line, prints the summary lines, stops the game
# Log: Saved\Logs\qa55_far_<Mode>.log ; screenshots: <OutDir> (default Saved\QA\stage55)
$ErrorActionPreference = "Continue"
$ue = 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor.exe'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$proj = Join-Path $root 'ExoWorld.uproject'
$log = Join-Path $root ("Saved\Logs\qa55_far_{0}.log" -f $Mode)
if (-not $OutDir) { $OutDir = Join-Path $root 'Saved\QA\stage55' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

if ($WaitExclusiveSec -gt 0) {
    $start = Get-Date
    $quietSince = $null
    while (((Get-Date) - $start).TotalSeconds -lt $WaitExclusiveSec) {
        $busy = Get-Process -Name 'UnrealEditor', 'ExoWorld' -ErrorAction SilentlyContinue
        if ($busy) { $quietSince = $null; Start-Sleep -Seconds 2 }
        else {
            if ($null -eq $quietSince) { $quietSince = Get-Date }
            if (((Get-Date) - $quietSince).TotalSeconds -ge 6) { break }
            Start-Sleep -Seconds 1
        }
    }
}

if (Test-Path $log) { Remove-Item $log -Force -ErrorAction SilentlyContinue }
$reset = if ($NoResetSave) { "" } else { "&ResetSave=1" }
$url = "/Game/Maps/ExoWorld?SaveSlot=$Slot$reset&SkipMenu=1&Quality=Medium"
$argList = @("`"$proj`"", "`"$url`"", '-game', '-windowed', '-ResX=1920', '-ResY=1080', '-WinX=20', '-WinY=20', '-nosplash', '-ExoPerfLog',
             "-ExoFarQA=$OutDir", "-ExoFarQAMode=$Mode")
if ($HeroYaw -ne "") { $argList += "-ExoFarQAYaw=$HeroYaw" }
if ($HeroPitch -ne "") { $argList += "-ExoFarQAPitch=$HeroPitch" }
if ($ExtraArgs -ne "") { $argList += $ExtraArgs.Split(" ") }
$argList += "-abslog=$log"
Write-Output ("args: " + ($argList -join ' '))
$p = Start-Process -FilePath $ue -ArgumentList $argList -PassThru
Write-Output "started pid=$($p.Id) log=$log out=$OutDir mode=$Mode"

$deadline = (Get-Date).AddSeconds($TimeoutSec)
$done = $false
$armed = $false
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 2
    if ($p.HasExited) { break }
    if (Test-Path $log) {
        if (-not $armed -and (Select-String -Path $log -Pattern 'ExoFarQA: armed' -Quiet -ErrorAction SilentlyContinue)) {
            $armed = $true
            Write-Output "armed at $([int]((Get-Date) - $p.StartTime).TotalSeconds)s"
        }
        if ($armed -and (Select-String -Path $log -Pattern 'ExoFarTerrain: .*\(done\)' -Quiet -ErrorAction SilentlyContinue)) { $done = $true; break }
    }
}
Write-Output "done=$done elapsed=$([int]((Get-Date) - $p.StartTime).TotalSeconds)s"
if (Test-Path $log) {
    $rows = Select-String -Path $log -Pattern 'ExoFarQA:|ExoFarTerrain:|ExoPerf:' | ForEach-Object { $_.Line }
    $rows | Set-Content -Path (Join-Path $OutDir ("summary_{0}.txt" -f $Mode)) -Encoding UTF8
    $rows | Where-Object { $_ -match 'ExoFarTerrain:|ExoFarQA: (highpoint|walk|steady|shot)' } | ForEach-Object {
        if ($_.Length -gt 300) { $_.Substring(0, 300) } else { $_ }
    }
}
if (-not $KeepOpen) {
    Start-Sleep -Seconds 2
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Seconds 2
    $others = Get-Process -Name 'UnrealEditor', 'ExoWorld' -ErrorAction SilentlyContinue
    if (-not $others) { Get-Process -Name 'LiveCodingConsole' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue }
}
Write-Output "qa_far done mode=$Mode done_marker=$done"
if (-not $done) { exit 1 }

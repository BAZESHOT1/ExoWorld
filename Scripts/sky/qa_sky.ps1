param(
    [string]$Slot = "QASky1",
    [string]$OutDir = "",
    [string]$Mode = "full",
    [int]$TimeoutSec = 540,
    [int]$WaitExclusiveSec = 0,
    [switch]$KeepOpen,
    [switch]$NoResetSave,
    [string]$ExtraArgs = ""
)
# Stage 5.5 (Agent SKY) windowed QA runner (1920x1080 Medium).
#   - launches ExoWorld in UnrealEditor.exe -game with SkipMenu=1, -ExoPerfLog
#   - passes -ExoSkyQA=<OutDir> -ExoSkyQAMode=<Mode>: UExoSkyQASubsystem runs a focus-independent scripted sequence
#     (hill vantage, clock changes, FScreenshotRequest captures, ExoPerf windows, clock progression, underwater restore)
#     and logs "ExoSkyQA: ...", "ExoTimeInfo:", "ExoSkyInfo:", "ExoMountainFogStats:", "ExoPerf:" lines
#   - waits for the final "ExoSkyQA: (done)" line, prints the summary, stops the game
# Log: Saved\Logs\qa55_sky_<Mode>.log ; screenshots: <OutDir> (default Saved\QA\stage55_sky)
$ErrorActionPreference = "Continue"
$ue = 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor.exe'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$proj = Join-Path $root 'ExoWorld.uproject'
$log = Join-Path $root ("Saved\Logs\qa55_sky_{0}.log" -f $Mode)
if (-not $OutDir) { $OutDir = Join-Path $root 'Saved\QA\stage55_sky' }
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

# A running game instance locks Live Coding: refuse to start a second one unless it is ours.
$busy = Get-Process -Name 'UnrealEditor', 'ExoWorld' -ErrorAction SilentlyContinue
if ($busy) {
    Write-Output ("another UnrealEditor/ExoWorld is running (pid " + (($busy | ForEach-Object { $_.Id }) -join ',') + ") - aborting launch")
    exit 2
}

if (Test-Path $log) { Remove-Item $log -Force -ErrorAction SilentlyContinue }
$reset = if ($NoResetSave) { "" } else { "&ResetSave=1" }
$url = "/Game/Maps/ExoWorld?SaveSlot=$Slot$reset&SkipMenu=1&Quality=Medium"
$argList = @("`"$proj`"", "`"$url`"", '-game', '-windowed', '-ResX=1920', '-ResY=1080', '-WinX=20', '-WinY=20', '-nosplash', '-ExoPerfLog',
             "-ExoSkyQA=$OutDir", "-ExoSkyQAMode=$Mode")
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
        if (-not $armed -and (Select-String -Path $log -Pattern 'ExoSkyQA: armed' -Quiet -ErrorAction SilentlyContinue)) {
            $armed = $true
            Write-Output "armed at $([int]((Get-Date) - $p.StartTime).TotalSeconds)s"
        }
        if ($armed -and (Select-String -Path $log -Pattern 'ExoSkyQA: \(done\)' -Quiet -ErrorAction SilentlyContinue)) { $done = $true; break }
    }
}
Write-Output "done=$done elapsed=$([int]((Get-Date) - $p.StartTime).TotalSeconds)s"
if (Test-Path $log) {
    $rows = Select-String -Path $log -Pattern 'ExoSkyQA:|ExoTimeInfo:|ExoSkyInfo:|ExoMountainFogStats:|ExoPerf:|ExoTime:|ExoCloudField:|ExoStarDome:|ExoMountainFog:|underwater overrides restored|ExoWorldEnvironment: camera' | ForEach-Object { $_.Line }
    $rows | Set-Content -Path (Join-Path $OutDir ("summary_{0}.txt" -f $Mode)) -Encoding UTF8
    $rows | Where-Object { $_ -match 'ExoSkyQA: (highpoint|settled|clock|MARK|done)|ExoTime:' } | ForEach-Object {
        if ($_.Length -gt 320) { $_.Substring(0, 320) } else { $_ }
    }
}
if (-not $KeepOpen) {
    Start-Sleep -Seconds 2
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Seconds 2
    $others = Get-Process -Name 'UnrealEditor', 'ExoWorld' -ErrorAction SilentlyContinue
    if (-not $others) { Get-Process -Name 'LiveCodingConsole' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue }
}
Write-Output "qa_sky done mode=$Mode done_marker=$done"
if (-not $done) { exit 1 }

param(
    [Parameter(Mandatory = $true)][string]$Mode,
    [string]$Slot = "QAChar1",
    [string]$QAFile = "",
    [int]$TimeoutSec = 200,
    [int]$WaitExclusiveSec = 0,
    [switch]$KeepOpen
)
# Stage 5.1 (Agent CHAR) windowed QA runner.
#   - prepares a deferred QA script file (ExoCharQAFile) via Scripts/character/qa_character_visuals.py prepare <Mode>
#   - launches ExoWorld in UnrealEditor.exe -game at 1920x1080 (SkipMenu=1) with -ExoCharQAFile=<file>
#   - waits for the character visuals init log line, then runs qa_character_visuals.py run <Mode> <pid> <log>
#     (marker-synced PrintWindow screenshots + timed movement keys for Mode=body)
#   - closes the game window it started. Logs: Saved/Logs/qa51_char_<Mode>.log; screenshots: Docs/Screenshots/stage51_*.png
$ErrorActionPreference = "Continue"
$ue = 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor.exe'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$proj = Join-Path $root 'ExoWorld.uproject'
$log = Join-Path $root ("Saved\Logs\qa51_char_{0}.log" -f $Mode)
$genDir = Join-Path $root 'SourceArt\Characters\QA'
New-Item -ItemType Directory -Force -Path $genDir | Out-Null
if (-not $QAFile) { $QAFile = Join-Path $genDir ("qa_char_{0}.txt" -f $Mode) }
if ($Mode -ne "none") {
    & python (Join-Path $root 'Scripts\character\qa_character_visuals.py') prepare $Mode $QAFile
}

if ($WaitExclusiveSec -gt 0) {
    $waitUntil = (Get-Date).AddSeconds($WaitExclusiveSec)
    while ((Get-Date) -lt $waitUntil) {
        $busy = Get-Process -Name 'UnrealEditor', 'ExoWorld' -ErrorAction SilentlyContinue
        if (-not $busy) { break }
        Start-Sleep -Seconds 2
    }
}

if (Test-Path $log) { Remove-Item $log -Force -ErrorAction SilentlyContinue }
$url = "/Game/Maps/ExoWorld?SaveSlot=$Slot&ResetSave=1&SkipMenu=1&Quality=Medium"
$args = @("`"$proj`"", "`"$url`"", '-game', '-windowed', '-ResX=1920', '-ResY=1080', '-WinX=20', '-WinY=20', '-nosplash', "-ExoCharQAFile=$QAFile", "-abslog=$log")
$p = Start-Process -FilePath $ue -ArgumentList $args -PassThru
Write-Output "started pid=$($p.Id) log=$log qa=$QAFile"
$deadline = (Get-Date).AddSeconds($TimeoutSec)
$ready = $false
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 1200
    if ($p.HasExited) { break }
    if (Test-Path $log) {
        if (Select-String -Path $log -Pattern '\[ExoChar\].*remote body ready' -Quiet -ErrorAction SilentlyContinue) { $ready = $true; break }
    }
}
Write-Output "ready=$ready elapsed=$([int]((Get-Date) - $p.StartTime).TotalSeconds)s"
if ($Mode -ne "none" -and $ready) {
    & python (Join-Path $root 'Scripts\character\qa_character_visuals.py') run $Mode $p.Id $log
}
if (-not $KeepOpen) {
    Start-Sleep -Seconds 1
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Seconds 2
    $others = Get-Process -Name 'UnrealEditor', 'ExoWorld' -ErrorAction SilentlyContinue
    if (-not $others) { Get-Process -Name 'LiveCodingConsole' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue }
}
Write-Output "qa_char done mode=$Mode ready=$ready"

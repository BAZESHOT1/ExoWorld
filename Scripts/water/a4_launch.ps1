param(
    [string]$Slot = "A4Probe",
    [string]$LogName = "a4_probe",
    [string]$Exec = "",
    [int]$WaitSeconds = 150
)
# Agent A4 windowed-test helper: launches ExoWorld windowed 1280x720 in a private save slot, optional -ExecCmds
# (properly quoted so commands with spaces / commas work), waits until the water renderer has built at least one
# chunk, then prints PID + key log lines. The game keeps running so the caller can capture screenshots / send input.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Editor = 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor.exe'
$proj = Join-Path $root 'ExoWorld.uproject'
$log = Join-Path $env:LOCALAPPDATA ("Temp\opencode\" + $LogName + ".log")
Remove-Item $log -ErrorAction SilentlyContinue
$argList = @($proj, ("/Game/Maps/ExoWorld?SaveSlot=" + $Slot + "?ResetSave=1"), '-game', '-windowed', '-ResX=1280', '-ResY=720', '-WinX=40', '-WinY=40', '-nosplash', ("-abslog=" + $log))
if ($Exec -ne "") { $argList += ('-ExecCmds="' + $Exec + '"') }
Start-Process -FilePath $Editor -ArgumentList $argList
Start-Sleep -Seconds 4
# Identify our own process by the private save slot in its command line (other agents may run games concurrently).
$p = Get-CimInstance Win32_Process -Filter "Name like 'UnrealEditor%'" | Where-Object { $_.CommandLine -like ("*SaveSlot=" + $Slot + "*") } | Sort-Object CreationDate -Descending | Select-Object -First 1
if (-not $p) { Write-Output "LAUNCH_FAILED"; exit 1 }
Write-Output ("PID=" + $p.ProcessId + " LOG=" + $log)
$deadline = (Get-Date).AddSeconds($WaitSeconds)
while ((Get-Date) -lt $deadline) {
    if (-not (Get-Process -Id $p.ProcessId -ErrorAction SilentlyContinue)) { Write-Output "PROCESS_EXITED_EARLY"; break }
    if (Test-Path $log) {
        if (Select-String -Path $log -Pattern "ExoWaterRender: chunks=[1-9]" -ErrorAction SilentlyContinue) { break }
        if (Select-String -Path $log -Pattern "Assertion failed|Fatal error|appError" -ErrorAction SilentlyContinue) { Write-Output "CRASH_IN_LOG"; break }
    }
    Start-Sleep -Seconds 3
}
Select-String -Path $log -Pattern "ExoWaterLake:|ExoWaterRiver:|ExoWaterRender: chunks=|ExoWaterRenderer: first mesh|Assertion failed|Fatal error" | Select-Object -Last 4 | ForEach-Object { $_.Line.Substring([Math]::Max(0, $_.Line.IndexOf(']') + 2)) }

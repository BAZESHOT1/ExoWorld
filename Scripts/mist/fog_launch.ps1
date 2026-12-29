param(
    [string]$Slot = "QA52Fog",
    [string]$LogName = "fog_qa",
    [string]$Exec = "",
    [string]$WaitPattern = "",
    [int]$WaitSeconds = 60,
    [int]$ResX = 1920,
    [int]$ResY = 1080
)
# Stage 5.2 FOG QA helper: launches ExoWorld windowed in a private save slot, prints PID + log path, waits for WaitPattern.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Editor = 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor.exe'
$proj = Join-Path $root 'ExoWorld.uproject'
$log = Join-Path $env:LOCALAPPDATA ("Temp\opencode\" + $LogName + ".log")
Remove-Item $log -ErrorAction SilentlyContinue
$map = "/Game/Maps/ExoWorld?SaveSlot=$Slot&ResetSave=1&SkipMenu=1&Quality=Medium"
$argsStr = '"' + $proj + '" "' + $map + '" -game -windowed -ResX=' + $ResX + ' -ResY=' + $ResY + ' -WinX=20 -WinY=20 -nosplash -abslog="' + $log + '"'
if ($Exec -ne "") { $argsStr += ' -ExecCmds="' + $Exec + '"' }
Start-Process -FilePath $Editor -ArgumentList $argsStr
Start-Sleep -Seconds 3
$p = Get-CimInstance Win32_Process -Filter "Name like 'UnrealEditor%'" | Where-Object { $_.CommandLine -like ("*SaveSlot=" + $Slot + "*") } | Sort-Object CreationDate -Descending | Select-Object -First 1
if (-not $p) { Write-Output "LAUNCH_FAILED"; exit 1 }
Write-Output ("PID=" + $p.ProcessId + " LOG=" + $log)
$deadline = (Get-Date).AddSeconds($WaitSeconds)
while ((Get-Date) -lt $deadline) {
    if (-not (Get-Process -Id $p.ProcessId -ErrorAction SilentlyContinue)) { Write-Output "PROCESS_EXITED_EARLY"; break }
    if ($WaitPattern -ne "" -and (Test-Path $log)) {
        if (Select-String -Path $log -Pattern $WaitPattern -Quiet -ErrorAction SilentlyContinue) { Write-Output "PATTERN_FOUND"; break }
    }
    Start-Sleep -Seconds 2
}
if (Test-Path $log) {
    Select-String -Path $log -Pattern "ExoWaterAtmosphere|ExoWaterRiver:|ExoWaterLake:|ExoWaterRender: chunks=|Fatal error|Assertion failed" | Select-Object -Last 8 | ForEach-Object { $_.Line }
}

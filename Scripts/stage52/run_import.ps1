param(
    [int]$MaxAttempts = 8,
    [int]$WaitSeconds = 25,
    [string]$LogName = "stage52_import"
)
# Runs Scripts/stage52/import_stage52_assets.py in the ExoWorld UE 5.9 editor commandlet via
# Scripts/vegetation/run_ue_python.ps1. Retries when another UE process holds the project (lock /
# non-zero exit). Prints the final summary lines from the log and exits 0 on success.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$runner = Join-Path $root 'Scripts\vegetation\run_ue_python.ps1'
$script = Join-Path $root 'Scripts\stage52\import_stage52_assets.py'
$log = Join-Path $root ("Saved\Logs\ExoWorld_{0}.log" -f $LogName)
for ($i = 1; $i -le $MaxAttempts; $i++) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File $runner -Script $script -LogName $LogName
    $code = $LASTEXITCODE
    $lock = $false
    if (Test-Path $log) {
        $lock = [bool](Select-String -Path $log -Pattern 'is already open|Another instance of UnrealEditor|Unable to lock|Failed to open descriptor file|Project is already loaded' -Quiet)
    }
    if ($code -eq 0 -and -not $lock) {
        Write-Output "IMPORT_OK attempt=$i exit=$code log=$log"
        exit 0
    }
    if (Test-Path $log) { Copy-Item -Force $log (Join-Path $root ("Saved\Logs\ExoWorld_{0}_attempt{1}.log" -f $LogName, $i)) }
    Write-Output "IMPORT_RETRY attempt=$i exit=$code lock=$lock wait=${WaitSeconds}s"
    if ($i -lt $MaxAttempts) { Start-Sleep -Seconds $WaitSeconds }
}
Write-Output "IMPORT_FAILED after $MaxAttempts attempts"
exit 1

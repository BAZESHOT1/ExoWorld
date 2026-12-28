param(
    [string]$Script = "Scripts\water\build_water_assets.py",
    [string]$LogName = "build_water",
    [int]$MaxAttempts = 2
)
# Runs the water asset pipeline inside the UE 5.9 editor commandlet, serialised against other agents:
# waits until no UnrealEditor* process has been running for 10 s, then invokes the shared run_ue_python.ps1
# (which adds -AllowCommandletRendering so materials really compile). Retries once on lock/import failures.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$wrapper = Join-Path $root "Scripts\vegetation\run_ue_python.ps1"
$log = Join-Path $root ("Saved\Logs\ExoWorld_{0}.log" -f $LogName)

function Wait-NoEditor([int]$QuietSeconds = 10, [int]$MaxWaitSeconds = 420) {
    $start = Get-Date
    $quietSince = $null
    while (((Get-Date) - $start).TotalSeconds -lt $MaxWaitSeconds) {
        $procs = Get-Process UnrealEditor* -ErrorAction SilentlyContinue
        if ($procs) {
            $quietSince = $null
            Start-Sleep -Milliseconds 800
        } else {
            if ($null -eq $quietSince) { $quietSince = Get-Date }
            if (((Get-Date) - $quietSince).TotalSeconds -ge $QuietSeconds) { return $true }
            Start-Sleep -Milliseconds 500
        }
    }
    return $false
}

for ($attempt = 1; $attempt -le $MaxAttempts; $attempt++) {
    $ok = Wait-NoEditor -QuietSeconds 10 -MaxWaitSeconds 420
    if (-not $ok) { Write-Output "WATER_ASSETS: timed out waiting for other UnrealEditor processes to finish"; exit 2 }
    Start-Sleep -Milliseconds 300
    & powershell -ExecutionPolicy Bypass -File $wrapper -Script $Script -LogName $LogName
    $code = $LASTEXITCODE
    $done = ""
    if (Test-Path $log) {
        $done = (Select-String -Path $log -Pattern "\[ExoWater\] Done in" -ErrorAction SilentlyContinue | Select-Object -Last 1).Line
    }
    if ($code -eq 0 -and $done) {
        Write-Output ("WATER_ASSETS: OK attempt={0} {1}" -f $attempt, $done.Trim())
        exit 0
    }
    Write-Output ("WATER_ASSETS: attempt {0} failed (exit={1}, done='{2}')" -f $attempt, $code, $done)
    Start-Sleep -Seconds 5
}
Write-Output "WATER_ASSETS: FAILED"
exit 1

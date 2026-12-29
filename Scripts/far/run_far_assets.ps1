param(
    [string]$Script = "Scripts\far\build_far_assets.py",
    [string]$LogName = "build_far",
    [int]$MaxAttempts = 2,
    [int]$QuietSeconds = 4,
    [int]$MaxWaitSeconds = 240
)
# Stage 5.5 far-terrain asset pipeline runner: waits until no other UnrealEditor* process has been running
# for a few seconds (other agents may be baking/QA-ing), then runs the shared UE Python commandlet.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$wrapper = Join-Path $root "Scripts\vegetation\run_ue_python.ps1"
$log = Join-Path $root ("Saved\Logs\ExoWorld_{0}.log" -f $LogName)

function Wait-NoEditor([int]$Quiet = 4, [int]$MaxWait = 240) {
    $start = Get-Date
    $quietSince = $null
    while (((Get-Date) - $start).TotalSeconds -lt $MaxWait) {
        $procs = Get-Process UnrealEditor* -ErrorAction SilentlyContinue
        if ($procs) {
            $quietSince = $null
            Start-Sleep -Milliseconds 800
        } else {
            if ($null -eq $quietSince) { $quietSince = Get-Date }
            if (((Get-Date) - $quietSince).TotalSeconds -ge $Quiet) { return $true }
            Start-Sleep -Milliseconds 500
        }
    }
    return $false
}

for ($attempt = 1; $attempt -le $MaxAttempts; $attempt++) {
    $ok = Wait-NoEditor -Quiet $QuietSeconds -MaxWait $MaxWaitSeconds
    if (-not $ok) { Write-Output "FAR_ASSETS: timed out waiting for other UnrealEditor processes to finish"; exit 2 }
    Start-Sleep -Milliseconds 300
    & powershell -ExecutionPolicy Bypass -File $wrapper -Script $Script -LogName $LogName
    $code = $LASTEXITCODE
    $done = ""
    if (Test-Path $log) {
        $done = (Select-String -Path $log -Pattern "\[ExoFar\] Done in" -ErrorAction SilentlyContinue | Select-Object -Last 1).Line
    }
    if ($done) { Write-Output ("FAR_ASSETS: " + $done) }
    if ($code -eq 0 -and $done) { exit 0 }
    Write-Output "FAR_ASSETS: attempt $attempt failed (exit $code)"
    Start-Sleep -Seconds 2
}
exit 1

param(
    [int]$MaxAttempts = 60,
    [int]$WaitSeconds = 20,
    [string]$OutLog = "C:\Users\vital\AppData\Local\Temp\opencode\pickups_build.log"
)
# Retries the ExoWorldEditor build while other agents' editors hold Live Coding / lock the DLLs, or while another
# agent's in-flight files fail to compile (errors outside the Stage 5.5 PICKUPS files are treated as transient).
$ErrorActionPreference = "Continue"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$build = Join-Path $root 'Scripts\build.ps1'
$mineRe = '(ExoItemPickupActor|ExoInventoryComponent|ExoInteraction\.cpp|ExoWorldManager\.cpp|ExoTreeSubsystem|ExoLooseRockSubsystem|ExoBaseSummary\.cpp|ExoPlayerController\.|SExoHud\.cpp|ExoUISubsystem\.|ExoPickupsSelfTest)'
for ($i = 1; $i -le $MaxAttempts; $i++) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File $build -Target Editor *> $OutLog
    $text = ""
    if (Test-Path $OutLog) { $text = Get-Content $OutLog -Raw }
    if ($text -match 'Result: Succeeded') { Write-Output "BUILD_OK attempt=$i"; exit 0 }
    $live = $text -match 'Live Coding is active'
    $locked = $text -match 'cannot open|being used by another process|Permission denied|could not be removed|LNK1104'
    $errLines = @(Select-String -Path $OutLog -Pattern 'error C\d+|error LNK|: Error:|: fatal error' | ForEach-Object { $_.Line })
    if (-not $live -and -not $locked -and $errLines.Count -gt 0) {
        $mineErrs = @($errLines | Where-Object { $_ -match $mineRe })
        if ($mineErrs.Count -gt 0) {
            Write-Output "BUILD_COMPILE_ERROR attempt=$i (Stage 5.5 PICKUPS files)"
            $mineErrs | Select-Object -First 25 | ForEach-Object { Write-Output $_ }
            exit 2
        }
        Write-Output ("BUILD_RETRY attempt={0} transient other-agent compile errors: {1}" -f $i, ($errLines[0]))
    }
    else {
        Write-Output "BUILD_RETRY attempt=$i live=$live locked=$locked wait=${WaitSeconds}s"
    }
    if ($i -lt $MaxAttempts) { Start-Sleep -Seconds $WaitSeconds }
}
Write-Output "BUILD_FAILED after $MaxAttempts attempts"
exit 1

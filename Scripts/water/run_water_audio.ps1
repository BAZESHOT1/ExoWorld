param(
    [ValidateSet("synth", "import", "all")]
    [string]$Mode = "all",
    [switch]$Force
)
# Agent A9 water audio helper:
#   -Mode synth   re-synthesises the CC0 WAVs (numpy) + audio_manifest.json
#   -Mode import  imports them into /Game/Audio/Water through the UE editor commandlet
#   -Mode all     both (synth first, then import)
# The import step waits until no UnrealEditor* process has been seen for ~10 s (other agents run windowed
# games / asset imports on the same machine and lock the asset registry); it retries up to -ImportRetries.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$synth = Join-Path $root 'Scripts\water\synthesize_water_audio.py'
$runner = Join-Path $root 'Scripts\vegetation\run_ue_python.ps1'
$logDir = Join-Path $root 'Saved\Logs'

if ($Mode -eq "synth" -or $Mode -eq "all") {
    $args = @($synth)
    if ($Force) { $args += '--force' }
    & python @args
    if ($LASTEXITCODE -ne 0) { Write-Output "SYNTH_FAILED=$LASTEXITCODE"; exit $LASTEXITCODE }
}

if ($Mode -eq "import" -or $Mode -eq "all") {
    $maxAttempts = 6
    for ($attempt = 1; $attempt -le $maxAttempts; $attempt++) {
        # Wait for a clean 10 s window with no UnrealEditor* process (editor cmdlets, windowed games, importers).
        $cleanSince = $null
        $waited = 0
        while ($waited -lt 900) {
            $procs = Get-Process -Name 'UnrealEditor*' -ErrorAction SilentlyContinue
            if (-not $procs) {
                if ($null -eq $cleanSince) { $cleanSince = Get-Date }
                if (((Get-Date) - $cleanSince).TotalSeconds -ge 10) { break }
            } else {
                $cleanSince = $null
            }
            Start-Sleep -Seconds 2
            $waited += 2
        }
        Write-Output ("IMPORT_ATTEMPT={0} clean={1}" -f $attempt, ($null -ne $cleanSince))
        & powershell -NoProfile -ExecutionPolicy Bypass -File $runner -Script $synth.Replace('synthesize_water_audio.py', 'build_water_audio_assets.py') -LogName water_audio_import
        $code = $LASTEXITCODE
        $log = Join-Path $logDir 'ExoWorld_water_audio_import.log'
        $ok = $false
        if (Test-Path $log) {
            $tail = Get-Content $log -Tail 400 -ErrorAction SilentlyContinue
            if ($tail | Select-String -Pattern 'water audio import: DONE .*errors=0') { $ok = $true }
            if ($tail | Select-String -Pattern '\[ExoWaterAudio\] .* (error|failed)|Import failed') { $ok = $false }
        }
        if ($ok) {
            Get-Content $log | Select-String -Pattern '\[ExoWaterAudio\]' | Select-Object -Last 24 | ForEach-Object { $_.Line }
            Write-Output ("IMPORT_OK attempt=" + $attempt + " code=" + $code)
            exit 0
        }
        Write-Output ("IMPORT_RETRY attempt=" + $attempt + " code=" + $code + " (lock or errors, see " + $log + ")")
        Start-Sleep -Seconds 4
    }
    Write-Output "IMPORT_FAILED"
    exit 1
}

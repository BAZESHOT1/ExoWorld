param(
    [ValidateSet("synth", "import", "all", "analyze")]
    [string]$Mode = "all",
    [switch]$Force
)
# Stage 5.5 (Agent AUDIO) - one-stop audio pipeline helper.
#   -Mode synth    re-synthesise all Stage 5.5 WAVs (water loops, trees, construction) + manifests + analysis
#   -Mode import   import all WAVs into /Game/Audio/{Water,Trees,Construction,Vegetation} via UE editor commandlet
#   -Mode analyze  numeric before/after report only (Saved/AudioStage55/analysis.txt)
#   -Mode all      synth -> import -> analyze
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$runner = Join-Path $root 'Scripts\vegetation\run_ue_python.ps1'
$logDir = Join-Path $root 'Saved\Logs'

function Invoke-Py([string[]]$PyArgs) {
    & python @PyArgs
    if ($LASTEXITCODE -ne 0) { Write-Output ("PY_FAILED={0} args={1}" -f $LASTEXITCODE, ($PyArgs -join ' ')); exit $LASTEXITCODE }
}

if ($Mode -eq "synth" -or $Mode -eq "all") {
    $forceArg = @(); if ($Force -or $Mode -eq "all") { $forceArg = @('--force') }
    Invoke-Py (@((Join-Path $root 'Scripts\water\synthesize_water_audio.py')) + $forceArg)
    Invoke-Py (@((Join-Path $root 'Scripts\audio\synthesize_audio_stage55.py')) + $forceArg)
    Invoke-Py (@((Join-Path $root 'Scripts\audio\synthesize_construction_audio.py')) + $forceArg)
}

if ($Mode -eq "analyze" -or $Mode -eq "all") {
    Invoke-Py @((Join-Path $root 'Scripts\audio\analyze_stage55_audio.py'))
}

if ($Mode -eq "import" -or $Mode -eq "all") {
    $maxAttempts = 6
    for ($attempt = 1; $attempt -le $maxAttempts; $attempt++) {
        # Wait briefly for a clean window without another UnrealEditor* holding the asset registry.
        $cleanSince = $null; $waited = 0
        while ($waited -lt 600) {
            $procs = Get-Process -Name 'UnrealEditor*' -ErrorAction SilentlyContinue
            if (-not $procs) {
                if ($null -eq $cleanSince) { $cleanSince = Get-Date }
                if (((Get-Date) - $cleanSince).TotalSeconds -ge 4) { break }
            } else { $cleanSince = $null }
            Start-Sleep -Seconds 2; $waited += 2
        }
        Write-Output ("IMPORT_ATTEMPT={0} clean={1}" -f $attempt, ($null -ne $cleanSince))
        & powershell -NoProfile -ExecutionPolicy Bypass -File $runner -Script (Join-Path $root 'Scripts\audio\import_audio_stage55.py') -LogName audio_stage55_import
        $code = $LASTEXITCODE
        $log = Join-Path $logDir 'ExoWorld_audio_stage55_import.log'
        $ok = $false
        if (Test-Path $log) {
            $tail = Get-Content $log -Tail 600 -ErrorAction SilentlyContinue
            if ($tail | Select-String -Pattern 'Stage 5\.5 audio import: DONE .*errors=0') { $ok = $true }
            if ($tail | Select-String -Pattern '\[ExoAudioImport\] .*(error|failed)|Import failed') { $ok = $false }
        }
        if ($ok) {
            Get-Content $log | Select-String -Pattern 'TOTAL SoundWaves|DONE in|imported \d+/\d+' | Select-Object -Last 8 | ForEach-Object { $_.Line }
            Write-Output ("IMPORT_OK attempt=" + $attempt + " code=" + $code)
            exit 0
        }
        Write-Output ("IMPORT_RETRY attempt=" + $attempt + " code=" + $code + " (lock or errors, see " + $log + ")")
        Start-Sleep -Seconds 4
    }
    Write-Output "IMPORT_FAILED"
    exit 1
}

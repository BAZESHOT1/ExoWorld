param(
    [string]$Version = "0.10.0",
    [string]$StageDir = "",
    [string]$OutDir = "",
    [long]$PartSizeBytes = 1500000000,
    [string]$Notes = "",
    [string]$LauncherExe = "",
    [string]$InstallerExe = ""
)
# Builds the GitHub Release payload for ExoWorld PC:
#   <OutDir>\ExoWorld-PC-<Version>.zip.001 ...   split archive of Packaging\Development\Windows (without *.pdb)
#   <OutDir>\latest.json                         manifest read by ExoWorldLauncher.exe (version, parts, sizes, SHA-256,
#                                                launcherVersion/launcherSha256/launcherSize for self-update,
#                                                installerVersion/installerSha256/installerSize, releaseNotes)
#   <OutDir>\ExoWorldLauncher.exe                launcher copy (source: LauncherExe, default Launcher\ExoWorldLauncher.exe)
#   <OutDir>\ExoWorldLauncherSetup.exe           per-user launcher installer (source: InstallerExe, default
#                                                Launcher\ExoWorldLauncherSetup.exe; when missing the installer fields are
#                                                omitted from latest.json and the asset is skipped with a warning)
# The archive has the packaging folder as its root (ExoWorld.exe, ExoWorld\, Engine\, Play_ExoWorld.bat, NOTICES.txt).
# NOTE: keep this file pure ASCII (Windows PowerShell 5.1 reads BOM-less .ps1 as ANSI).
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.IO.Compression.FileSystem

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $StageDir) { $StageDir = Join-Path $root "Packaging\Development\Windows" }
if (-not $OutDir) { $OutDir = Join-Path $root ("Release\v" + $Version) }
if (-not $LauncherExe) { $LauncherExe = Join-Path $root "Launcher\ExoWorldLauncher.exe" }
if (-not $InstallerExe) { $InstallerExe = Join-Path $root "Launcher\ExoWorldLauncherSetup.exe" }
if (-not (Test-Path (Join-Path $StageDir "ExoWorld.exe"))) { throw "StageDir has no ExoWorld.exe: $StageDir" }
if (-not (Test-Path $LauncherExe)) { throw "Launcher exe not found: $LauncherExe (run Launcher\build_launcher.ps1)" }
$haveInstaller = Test-Path $InstallerExe
if (-not $haveInstaller) { Write-Output ("WARNING: installer exe not found: {0} - installerVersion/installerSha256/installerSize and the ExoWorldLauncherSetup.exe asset are omitted (run Launcher\build_launcher.ps1)" -f $InstallerExe) }

function Get-ExeVersion([string]$path) {
    $vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($path)
    $v = $vi.FileVersion
    if (-not $v) { $v = $vi.ProductVersion }
    $m = [regex]::Match([string]$v, '^\d+(\.\d+){1,3}')
    if ($m.Success) {
        $p = $m.Value.Split('.')
        if ($p.Length -ge 3) { return ($p[0..2] -join '.') }
        return $m.Value
    }
    return ([string]$v).Trim()
}

$tag = "v" + $Version
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$copyDir = Join-Path $root ("Release\_stage_" + $tag)
if (Test-Path $copyDir) { Remove-Item -Recurse -Force $copyDir }
New-Item -ItemType Directory -Force -Path $copyDir | Out-Null

Write-Output "Staging (excluding *.pdb / debug manifest)..."
$t0 = Get-Date
$srcFull = (Resolve-Path $StageDir).Path.TrimEnd('\')
Get-ChildItem -Path $srcFull -Recurse -File | Where-Object { $_.Extension -ne ".pdb" -and $_.Name -ne "Manifest_DebugFiles_Win64.txt" } | ForEach-Object {
    $rel = $_.FullName.Substring($srcFull.Length + 1)
    $dst = Join-Path $copyDir $rel
    $dir = Split-Path -Parent $dst
    if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    Copy-Item -LiteralPath $_.FullName -Destination $dst -Force
}
Write-Output ("Staged in {0:N1}s" -f ((Get-Date) - $t0).TotalSeconds)

$zipName = "ExoWorld-PC-$Version.zip"
$zipPath = Join-Path $OutDir $zipName
if (Test-Path $zipPath) { Remove-Item -Force $zipPath }
Write-Output "Creating $zipName (Optimal)..."
$t0 = Get-Date
[System.IO.Compression.ZipFile]::CreateFromDirectory($copyDir, $zipPath, [System.IO.Compression.CompressionLevel]::Optimal, $false, [System.Text.Encoding]::UTF8)
Write-Output ("Zip created in {0:N1}s" -f ((Get-Date) - $t0).TotalSeconds)

$zipFi = Get-Item $zipPath
$zipHash = (Get-FileHash -Path $zipPath -Algorithm SHA256).Hash.ToLower()
Write-Output ("Archive: {0} bytes ({1:N0} MB) sha256={2}" -f $zipFi.Length, ($zipFi.Length / 1MB), $zipHash)

# ---- split into parts (each <= PartSizeBytes, GitHub release asset limit is 2 GiB per file)
# NOTE: no -Filter "$zipName.*" here - Windows wildcard matching also matches the bare ".zip" file itself (foo.* matches foo).
Get-ChildItem -Path $OutDir -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -match ('^' + [regex]::Escape($zipName) + '\.\d{3}$') } | Remove-Item -Force
$parts = @()
$in = [System.IO.File]::OpenRead($zipPath)
try {
    $buf = New-Object byte[] (4MB)
    $index = 0
    while ($in.Position -lt $in.Length) {
        $index++
        $partName = "{0}.{1:000}" -f $zipName, $index
        $partPath = Join-Path $OutDir $partName
        $out = [System.IO.File]::Create($partPath)
        $written = [long]0
        try {
            while ($written -lt $PartSizeBytes -and $in.Position -lt $in.Length) {
                $want = [int][Math]::Min($buf.Length, [Math]::Min($PartSizeBytes - $written, $in.Length - $in.Position))
                $n = $in.Read($buf, 0, $want)
                if ($n -le 0) { break }
                $out.Write($buf, 0, $n)
                $written += $n
            }
        } finally { $out.Dispose() }
        $h = (Get-FileHash -Path $partPath -Algorithm SHA256).Hash.ToLower()
        $parts += [pscustomobject]@{ name = $partName; size = $written; sha256 = $h }
        Write-Output ("Part {0}: {1} bytes ({2:N0} MB) sha256={3}" -f $partName, $written, ($written / 1MB), $h)
    }
} finally { $in.Dispose() }

$installBytes = [long]0
Get-ChildItem -Path $copyDir -Recurse -File | ForEach-Object { $installBytes += $_.Length }

# ---- launcher / installer assets: version from the PE version resource, size + SHA-256 from the files themselves
$lFi = Get-Item $LauncherExe
$lSha = (Get-FileHash -Path $LauncherExe -Algorithm SHA256).Hash.ToLower()
$lVer = Get-ExeVersion $LauncherExe
if (-not $lVer) { $lVer = $Version }
Write-Output ("Launcher: version={0} size={1} sha256={2}" -f $lVer, $lFi.Length, $lSha)

$manifest = [ordered]@{
    schema      = 1
    version     = $Version
    tag         = $tag
    exe         = "ExoWorld.exe"
    archive     = [ordered]@{ name = $zipName; size = $zipFi.Length; sha256 = $zipHash }
    parts       = $parts
    installBytes = $installBytes
    notes       = $Notes
    releaseNotes = $Notes
    launcherVersion = $lVer
    launcherSha256  = $lSha
    launcherSize    = [long]$lFi.Length
}
if ($haveInstaller) {
    $iFi = Get-Item $InstallerExe
    $iSha = (Get-FileHash -Path $InstallerExe -Algorithm SHA256).Hash.ToLower()
    $iVer = Get-ExeVersion $InstallerExe
    if (-not $iVer) { $iVer = $lVer }
    Write-Output ("Installer: version={0} size={1} sha256={2}" -f $iVer, $iFi.Length, $iSha)
    $manifest["installerVersion"] = $iVer
    $manifest["installerSha256"] = $iSha
    $manifest["installerSize"] = [long]$iFi.Length
}
$manifest["published"] = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")

$manifestPath = Join-Path $OutDir "latest.json"
$json = $manifest | ConvertTo-Json -Depth 6
[System.IO.File]::WriteAllText($manifestPath, $json, (New-Object System.Text.UTF8Encoding($false)))
Copy-Item -Path $LauncherExe -Destination (Join-Path $OutDir "ExoWorldLauncher.exe") -Force
if ($haveInstaller) { Copy-Item -Path $InstallerExe -Destination (Join-Path $OutDir "ExoWorldLauncherSetup.exe") -Force }

Remove-Item -Recurse -Force $copyDir -ErrorAction SilentlyContinue
Write-Output ("RELEASE_DIR_READY " + $OutDir)
Get-ChildItem $OutDir | ForEach-Object { "{0,-36} {1,12:N0} bytes" -f $_.Name, $_.Length }

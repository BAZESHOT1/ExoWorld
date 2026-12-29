param(
    [string]$Version = "0.10.0",
    [string]$ReleaseDir = "",
    [string]$Title = "",
    [string]$BodyFile = "",
    [switch]$DryRun
)
# Publishes the prepared release folder (latest.json + ExoWorldLauncher.exe + ExoWorldLauncherSetup.exe + archive parts) to GitHub Releases.
# Uses the token cached by Git Credential Manager for github.com (git credential fill) - nothing is stored in the repo.
# The release is kept as a DRAFT while assets are being uploaded and is published only after the last asset finished,
# so https://github.com/BAZESHOT1/ExoWorld/releases/latest/download/latest.json never resolves to a half-uploaded release.
# NOTE: keep this file pure ASCII (Windows PowerShell 5.1 reads BOM-less .ps1 as ANSI).
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $ReleaseDir) { $ReleaseDir = Join-Path $root ("Release\v" + $Version) }
$repo = "BAZESHOT1/ExoWorld"
$tag = "v" + $Version
if (-not $Title) { $Title = "ExoWorld $Version beta - PC build + Launcher" }
if (-not (Test-Path (Join-Path $ReleaseDir "latest.json"))) { throw "latest.json missing in $ReleaseDir" }
$curl = Join-Path $env:WINDIR "System32\curl.exe"

$git = "D:\Program\Git\cmd\git.exe"
if (-not (Test-Path $git)) { $git = "git" }
$credIn = "protocol=https`nhost=github.com`n`n"
$credOut = $credIn | & $git credential fill 2>$null
$token = (($credOut | Where-Object { $_ -match '^password=' }) -replace '^password=', '').Trim()
if (-not $token) { throw "No github.com credentials found via git credential fill" }
$tmp = Join-Path $env:TEMP ("exoworld_release_" + $PID)
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
$hdrFile = Join-Path $tmp "hdr.txt"
[System.IO.File]::WriteAllText($hdrFile, "Authorization: Bearer $token`r`nUser-Agent: ExoWorldRelease`r`nAccept: application/vnd.github+json`r`n")
function Api([string]$method, [string]$url, [string]$bodyFile = "") {
    $a = @("-s", "-S", "-X", $method, "-H", "@$hdrFile", "-H", "Content-Type: application/json; charset=utf-8")
    if ($bodyFile) { $a += @("--data-binary", "@$bodyFile") }
    $a += $url
    $out = & $curl @a
    return ($out -join "`n")
}
function WriteJson([string]$path, $obj) {
    [System.IO.File]::WriteAllText($path, ($obj | ConvertTo-Json -Depth 5), (New-Object System.Text.UTF8Encoding($false)))
}

$apiBase = "https://api.github.com/repos/$repo"

if (-not $BodyFile) {
    $BodyFile = Join-Path $ReleaseDir "release_body.md"
    if (-not (Test-Path $BodyFile)) {
        [System.IO.File]::WriteAllText($BodyFile, "ExoWorld $Version PC build. Download ExoWorldLauncher.exe and run it: the launcher downloads and installs the game to a folder of your choice (and offers an Update button when a newer release appears).", (New-Object System.Text.UTF8Encoding($false)))
    }
}
$bodyText = [System.IO.File]::ReadAllText($BodyFile, [System.Text.Encoding]::UTF8)

# ---- find existing release for the tag or create it as DRAFT
$existing = Api "GET" "$apiBase/releases/tags/$tag"
$relId = 0
try { $relObj = $existing | ConvertFrom-Json; if ($relObj.id) { $relId = [long]$relObj.id } } catch { }
if ($relId -gt 0) {
    Write-Output "Release $tag already exists (id=$relId) - switching to draft, updating, re-uploading assets"
    $updFile = Join-Path $tmp "update.json"
    WriteJson $updFile ([ordered]@{ name = $Title; body = $bodyText; draft = $true; prerelease = $false })
    $r = Api "PATCH" "$apiBase/releases/$relId" $updFile
    $assetsJson = Api "GET" "$apiBase/releases/$relId/assets"
    try {
        $assets = $assetsJson | ConvertFrom-Json
        foreach ($a in $assets) { if ($a.id) { Write-Output ("  delete old asset " + $a.name); Api "DELETE" "$apiBase/releases/assets/$($a.id)" | Out-Null } }
    } catch { }
} else {
    $payloadFile = Join-Path $tmp "release.json"
    WriteJson $payloadFile ([ordered]@{ tag_name = $tag; target_commitish = "main"; name = $Title; body = $bodyText; draft = $true; prerelease = $false })
    $r = Api "POST" "$apiBase/releases" $payloadFile
    try { $relObj = $r | ConvertFrom-Json; $relId = [long]$relObj.id } catch { }
    if ($relId -le 0) { Write-Output "CREATE_RELEASE_FAILED: $r"; exit 1 }
    Write-Output "Created DRAFT release $tag (id=$relId)"
}
$htmlUrl = $relObj.html_url
Write-Output "Release page (draft until finished): $htmlUrl"

if ($DryRun) { Write-Output "DRY_RUN done"; exit 0 }

# ---- upload assets: latest.json FIRST (small), then the launcher, then the launcher installer, then the archive parts
$order = @{ "latest.json" = 0; "ExoWorldLauncher.exe" = 1; "ExoWorldLauncherSetup.exe" = 2; "ExoWorld-PC-" = 3 }
$files = Get-ChildItem -Path $ReleaseDir -File | Where-Object { $_.Name -match '^(latest\.json|ExoWorldLauncher\.exe|ExoWorldLauncherSetup\.exe|ExoWorld-PC-.*\.zip\.\d{3})$' } | Sort-Object @{ Expression = { if ($_.Name -eq "latest.json") { 0 } elseif ($_.Name -eq "ExoWorldLauncher.exe") { 1 } elseif ($_.Name -eq "ExoWorldLauncherSetup.exe") { 2 } else { 3 } } }, Name
foreach ($f in $files) {
    Write-Output ("Uploading {0} ({1:N0} MB)..." -f $f.Name, ($f.Length / 1MB))
    $t0 = Get-Date
    $upUrl = "https://uploads.github.com/repos/$repo/releases/$relId/assets?name=" + [uri]::EscapeDataString($f.Name)
    $resp = & $curl -s -S --max-time 7200 -X POST -H "@$hdrFile" -H "Content-Type: application/octet-stream" --data-binary "@$($f.FullName)" $upUrl
    $respText = ($resp -join "`n")
    $ok = $false; $url = ""
    try { $o = $respText | ConvertFrom-Json; if ($o.state -eq "uploaded" -and $o.browser_download_url) { $ok = $true; $url = $o.browser_download_url } } catch { }
    if (-not $ok) { Write-Output ("UPLOAD_FAILED " + $f.Name + ": " + $respText.Substring(0, [Math]::Min(300, $respText.Length))); exit 1 }
    Write-Output ("  uploaded in {0:N0}s -> {1}" -f ((Get-Date) - $t0).TotalSeconds, $url)
}

# ---- publish (draft=false) only after every asset is uploaded
$pubFile = Join-Path $tmp "publish.json"
WriteJson $pubFile ([ordered]@{ draft = $false; prerelease = $false })
$pubResp = Api "PATCH" "$apiBase/releases/$relId" $pubFile
$pubOk = $false
try { $po = $pubResp | ConvertFrom-Json; if ($po.id -and -not $po.draft) { $pubOk = $true; $htmlUrl = $po.html_url } } catch { }
if (-not $pubOk) { Write-Output ("PUBLISH_FAILED: " + $pubResp.Substring(0, [Math]::Min(300, $pubResp.Length))); exit 1 }
Write-Output ("RELEASE_PUBLISHED " + $htmlUrl)
Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue

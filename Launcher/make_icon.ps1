param(
    [string]$Out = ""
)
# Generates Launcher\ExoWorldLauncher.ico (multi-size icon: vector ExoWorld mark) using IconGen.cs.
# Pure ASCII script (Windows PowerShell 5.1 reads BOM-less .ps1 as ANSI).
$ErrorActionPreference = "Stop"
if (-not $Out) { $Out = Join-Path $PSScriptRoot "ExoWorldLauncher.ico" }
$csc = Join-Path $env:WINDIR "Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if (-not (Test-Path $csc)) { throw "csc.exe not found at $csc" }
$tmp = Join-Path $env:TEMP ("exoworld_icongen_{0}" -f $PID)
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
$genExe = Join-Path $tmp "IconGen.exe"
try {
    & $csc /nologo /target:exe /optimize+ /utf8output ('/out:"{0}"' -f $genExe) /r:System.Drawing.dll (Join-Path $PSScriptRoot "IconGen.cs")
    if ($LASTEXITCODE -ne 0) { throw "IconGen compile failed ($LASTEXITCODE)" }
    & $genExe $Out
    if ($LASTEXITCODE -ne 0) { throw "IconGen run failed ($LASTEXITCODE)" }
} finally {
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
}
$fi = Get-Item $Out
Write-Output ("ICON_BUILD_OK {0} ({1:N0} bytes)" -f $fi.FullName, $fi.Length)
exit 0

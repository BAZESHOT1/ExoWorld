param(
    [string]$Out = ""
)
# Builds Launcher\ExoWorldLauncher.exe from Launcher\ExoWorldLauncher.cs using the in-box .NET Framework 4.x csc.exe
# (single small WinForms EXE, no runtime dependencies beyond Windows' built-in .NET Framework 4.8).
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$src = Join-Path $PSScriptRoot "ExoWorldLauncher.cs"
if (-not $Out) { $Out = Join-Path $PSScriptRoot "ExoWorldLauncher.exe" }
$csc = Join-Path $env:WINDIR "Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if (-not (Test-Path $csc)) { throw "csc.exe not found at $csc" }
$refs = @(
    "System.dll", "System.Core.dll", "System.Drawing.dll", "System.Windows.Forms.dll",
    "System.Net.Http.dll", "System.IO.Compression.dll", "System.IO.Compression.FileSystem.dll"
)
$rsp = Join-Path $env:TEMP ("exoworld_launcher_csc_{0}.rsp" -f $PID)
$lines = @("/nologo", "/target:winexe", "/optimize+", "/platform:anycpu", "/utf8output", "/codepage:65001", ('/out:"{0}"' -f $Out))
foreach ($r in $refs) { $lines += ('/r:"{0}"' -f $r) }
$lines += ('"{0}"' -f $src)
Set-Content -Path $rsp -Value $lines -Encoding ASCII
& $csc "@$rsp"
$code = $LASTEXITCODE
Remove-Item $rsp -ErrorAction SilentlyContinue
if ($code -ne 0) { Write-Output "LAUNCHER_BUILD_FAILED exit=$code"; exit $code }
$fi = Get-Item $Out
Write-Output ("LAUNCHER_BUILD_OK {0} ({1:N0} bytes)" -f $fi.FullName, $fi.Length)
exit 0

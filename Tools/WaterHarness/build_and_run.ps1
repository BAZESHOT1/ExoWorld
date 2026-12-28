# Builds and runs the offline water core harness (pure C++, no Unreal) with the portable MSVC
# toolchain used by this project (D:\BuildTools\HostWin64\Win64). Run from anywhere:
#   powershell -ExecutionPolicy Bypass -File Tools\WaterHarness\build_and_run.ps1
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vsRoot = 'D:\BuildTools\HostWin64\Win64\VS2022'
$sdk = 'D:\BuildTools\HostWin64\Win64\Windows Kits\10'
$vct = Get-ChildItem $vsRoot -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '^\d' } | Sort-Object Name -Descending | Select-Object -First 1
if (-not $vct) { throw "MSVC toolchain not found under $vsRoot; edit this script to point at your Visual Studio installation." }
$sdkVer = (Get-ChildItem (Join-Path $sdk 'Include') -Directory | Sort-Object Name -Descending | Select-Object -First 1).Name
$vctRoot = $vct.FullName
$env:INCLUDE = "$vctRoot\include;$sdk\Include\$sdkVer\ucrt;$sdk\Include\$sdkVer\shared;$sdk\Include\$sdkVer\um;$sdk\Include\$sdkVer\winrt;$sdk\Include\$sdkVer\cppwinrt"
$env:LIB = "$vctRoot\lib\x64;$sdk\Lib\$sdkVer\ucrt\x64;$sdk\Lib\$sdkVer\um\x64"
$env:PATH = "$vctRoot\bin\Hostx64\x64;$env:PATH"
Push-Location $here
try {
    $cl = Join-Path $vctRoot 'bin\Hostx64\x64\cl.exe'
    & $cl /nologo /std:c++17 /EHsc /O2 /W3 /Fe:WaterHarness.exe WaterHarness.cpp
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Remove-Item *.obj -ErrorAction SilentlyContinue
    & .\WaterHarness.exe
    $code = $LASTEXITCODE
    Remove-Item *.obj -ErrorAction SilentlyContinue
    exit $code
} finally {
    Pop-Location
}

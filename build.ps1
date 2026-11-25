# Builds BatteryTray.exe with MinGW-w64 (g++).
# Install once with:  winget install BrechtSanders.WinLibs.POSIX.UCRT
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

if (-not (Get-Command g++ -ErrorAction SilentlyContinue)) {
    throw 'g++ was not found. Install MinGW-w64 with: winget install BrechtSanders.WinLibs.POSIX.UCRT'
}

$libs = '-lsetupapi', '-lhid', '-lcfgmgr32', '-ldwmapi', '-lpsapi', '-lshell32', '-lgdi32', '-luser32', '-ladvapi32', '-lole32'
& g++ -O2 -s -static -municode -mwindows -std=c++17 -Wall src\BatteryTray.cpp -o BatteryTray.exe @libs
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
Write-Host ('Built BatteryTray.exe ({0:N0} KB)' -f ((Get-Item BatteryTray.exe).Length / 1KB))

# Builds BatteryTray.exe with MinGW-w64 (g++ and windres).
# Install once with:  winget install BrechtSanders.WinLibs.POSIX.UCRT
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

foreach ($tool in 'g++', 'windres') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        throw "$tool was not found. Install MinGW-w64 with: winget install BrechtSanders.WinLibs.POSIX.UCRT"
    }
}

& windres -I res res\app.rc -O coff -o app.res.o
if ($LASTEXITCODE -ne 0) { throw 'Resource build failed' }

$libs = '-lsetupapi', '-lhid', '-lcfgmgr32', '-ldwmapi', '-lpsapi', '-lshell32', '-lgdi32', '-luser32', '-ladvapi32', '-lole32', '-lcomctl32'
& g++ -O2 -s -static -municode -mwindows -std=c++17 -Wall src\BatteryTray.cpp app.res.o -o BatteryTray.exe @libs
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
Remove-Item app.res.o
Write-Host ('Built BatteryTray.exe ({0:N0} KB)' -f ((Get-Item BatteryTray.exe).Length / 1KB))

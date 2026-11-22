# Builds BatteryTray.exe with the C# compiler that ships with Windows (.NET Framework 4.x).
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path $csc)) { $csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe' }

& $csc /nologo /target:winexe /optimize+ /out:BatteryTray.exe /r:System.Windows.Forms.dll /r:System.Drawing.dll src\BatteryTray.cs
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }

if (Test-Path src\BatteryTray.exe.config) { Copy-Item src\BatteryTray.exe.config . -Force }
Write-Host 'Built BatteryTray.exe'

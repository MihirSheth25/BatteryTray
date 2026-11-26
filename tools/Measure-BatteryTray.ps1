<#
.SYNOPSIS
    Measures BatteryTray's memory, handles, GDI objects and CPU time.

.DESCRIPTION
    Takes one reading, or several readings a set number of seconds apart. Compare a reading taken
    before heavy use (opening the panel, the menu, the overlay and the shortcut window many times)
    with one taken after it: memory should come back to about the same level and the handle and
    GDI object counts should not grow. See docs/performance.md.

.EXAMPLE
    .\tools\Measure-BatteryTray.ps1

.EXAMPLE
    .\tools\Measure-BatteryTray.ps1 -Samples 60 -IntervalSeconds 60   # one reading a minute for an hour
#>
param(
    [int]$Samples = 1,
    [int]$IntervalSeconds = 10
)

$ErrorActionPreference = 'Stop'

if (-not ('BatteryTrayMeasure.Native' -as [type])) {
    Add-Type -Namespace BatteryTrayMeasure -Name Native -MemberDefinition '
        [DllImport("user32.dll")] public static extern int GetGuiResources(IntPtr process, int flags);'
}

for ($i = 1; $i -le $Samples; $i++) {
    $p = Get-Process BatteryTray -ErrorAction SilentlyContinue
    if (-not $p) { throw 'BatteryTray is not running.' }
    [pscustomobject]@{
        'Time'             = Get-Date -Format 'HH:mm:ss'
        'Working set (MB)' = [math]::Round($p.WorkingSet64 / 1MB, 1)
        'Private (MB)'     = [math]::Round($p.PrivateMemorySize64 / 1MB, 1)
        'Handles'          = $p.HandleCount
        'GDI objects'      = [BatteryTrayMeasure.Native]::GetGuiResources($p.Handle, 0)
        'CPU (s)'          = [math]::Round($p.CPU, 2)
    }
    if ($i -lt $Samples) { Start-Sleep -Seconds $IntervalSeconds }
}

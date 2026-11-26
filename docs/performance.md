# Performance

BatteryTray is meant to sit in the tray all day without anyone noticing it. This page shows how
that is measured and the latest results.

## How to measure

With BatteryTray running, from the repository folder:

```powershell
.\tools\Measure-BatteryTray.ps1                                  # one reading
.\tools\Measure-BatteryTray.ps1 -Samples 60 -IntervalSeconds 60  # one reading a minute for an hour
```

The leak test:

1. Take a reading.
2. Open and close the panel about 10 times, open and close the tray menu about 10 times, show the
   overlay about 10 times and open and cancel the shortcut window a few times.
3. Wait about 10 seconds and take another reading.

What the columns mean:

| Column | Meaning | What to expect |
| --- | --- | --- |
| Working set | Memory in RAM right now | Under 1 MB at rest. It rises while a window is open and drops again because the app hands unused memory back to Windows. |
| Private | Memory reserved for the app alone | About 3 MB and flat across the leak test |
| Handles | Open Windows objects (threads, events, registry keys, ...) | The same before and after the leak test |
| GDI objects | Bitmaps, fonts and icons | The same before and after the leak test |
| CPU | Total processor time since the app started | Grows by a fraction of a second per hour at rest |

## Results

### v1.5.0, 2026-11-26

Windows 11 Home, Lenovo Legion Pro 5i Gen 10 (Core Ultra 9 275HX, 32 GB). Devices: Razer
DeathAdder V4 Pro, YUNZII RT75 Pro, Razer BlackShark V2 Pro and two DualSense controllers.

| | Before the leak test | After the leak test |
| --- | --- | --- |
| Working set | 0.3 MB | 0.1 MB |
| Private | 2.8 MB | 2.7 MB |
| Handles | 214 | 214 |
| GDI objects | 20 | 20 |
| CPU | 0.88 s | 2.05 s |

No leak: memory came back down and the handle and GDI object counts did not move. The extra CPU
time is the leak test itself, since the panel, menu and shortcut window redraw their anti-aliased
shapes on every hover change.

### History

| Version | Private memory | Notes |
| --- | --- | --- |
| C# (0.4.0) | 23.8 MB | WinForms on .NET Framework |
| 1.0.0 | 2.5 MB | Rewrite in native C++ |
| 1.5.0 | 2.7 MB | Adds the headset, the last seen list, the overlay, the shortcut window and the custom menu |

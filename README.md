# BatteryTray

[![Build](https://github.com/MihirSheth25/BatteryTray/actions/workflows/build.yml/badge.svg)](https://github.com/MihirSheth25/BatteryTray/actions/workflows/build.yml)
![Platform](https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-0078D4)
![License](https://img.shields.io/badge/license-MIT-green)

One tray icon for the battery of every wireless peripheral on a Windows PC.
BatteryTray reads Razer, YUNZII and DualSense devices directly, so Razer Synapse,
the YUNZII Driver and Steam do not need to stay open just to check a battery level.

<p align="center">
  <img src="docs/panel.png" alt="BatteryTray panel" width="380">
</p>

## Features

- **One glance:** the tray icon is an iOS style battery filled to the level of the lowest device,
  green from 50%, yellow from 20% and red below that, with a bolt while that device charges.
- **Panel:** left click for every device with its level. A green bolt badge marks a device that is
  charging and a grey moon badge marks one that is asleep. The panel opens above the hidden icons
  flyout instead of covering it.
- **Low battery alert:** one Windows notification per device at 15%, reset once it is charged again.
- **Tiny footprint:** a single 290 KB native executable with no runtime. About 1.7 MB working set,
  2.5 MB private memory, Windows 11 efficiency mode and below normal priority.
- **Rename or hide devices** with a plain text file.
- **Start with Windows** from the tray menu.

<p align="center">
  <img src="docs/tray-icon.png" alt="Tray icon on dark and light taskbars, normal and charging" width="640">
</p>

## Supported devices

| Device | Connection | How the level is read |
| --- | --- | --- |
| Razer wireless mice and keyboards | HyperSpeed receiver or cable | Razer HID power command (class `0x07`, id `0x80`, charging `0x84`) |
| YUNZII keyboards and mice | 2.4 GHz receiver | Receiver status query (`0xF7` feature report), the same one the YUNZII Driver sends |
| Sony DualSense and DualSense Edge | USB or Bluetooth | Status byte in the controller's input report |
| Any Bluetooth device | Bluetooth | The battery value Windows keeps for the device |

Tested with a Razer DeathAdder V4 Pro, a YUNZII RT75 Pro and two DualSense controllers.

**Not supported yet:** the Razer BlackShark V2 Pro headset. Its receiver does not answer the
standard Razer battery command, and the only known method needs a raw USB driver that would
break Synapse.

## Install

Download `BatteryTray.exe` from the latest [release](../../releases) and run it.
Right click the tray icon and choose **Start with Windows** to keep it running.

To keep the icon visible on the taskbar instead of under the `^` arrow:
**Settings > Personalization > Taskbar > Other system tray icons > BatteryTray**.

## Usage

| Action | Result |
| --- | --- |
| Left click the icon | Open or close the panel |
| Hover the icon | One line summary of every device |
| Right click the icon | Refresh now, Start with Windows, Rename or hide devices, Save diagnostics, Exit |
| `Esc`, the X button or clicking elsewhere | Close the panel |

### Rename or hide devices

**Rename or hide devices** opens `%APPDATA%\BatteryTray\names.txt`:

```text
# Name as shown=New name
DualSense 1=Left controller
DualSense 2=Right controller
# A dash hides a device
Some Device=-
```

Changes apply on the next refresh.

### Diagnostics

**Save diagnostics** writes `%APPDATA%\BatteryTray\diag.txt` with every HID collection on the PC
and the raw answer from each Razer, YUNZII and DualSense probe. It is the first thing to check
when a device does not appear.

## How it works

A background thread checks the devices and posts the results to the UI thread.

| Source | Interval | Notes |
| --- | --- | --- |
| DualSense | 1 minute | Over USB the level is always available. Over Bluetooth it is only in the full reports that Steam turns on, so BatteryTray reads it while Steam is running and otherwise keeps the last level it saw. BatteryTray never changes the controller's mode, because games that use basic controller input stop seeing a controller in full mode. |
| Razer, YUNZII | 2 minutes | Sleeping devices keep their last known level and get a moon badge. The receivers answer for sleeping devices, so checking never wakes them. |
| Windows Bluetooth value | 5 minutes | Scans every device on the PC, so it runs least often. |

Everything is drawn without GDI+: shapes are anti-aliased with 4x4 supersampling straight into a
32-bit bitmap, and text uses GDI with ClearType.

## Build

**Windows** (MinGW-w64):

```powershell
winget install BrechtSanders.WinLibs.POSIX.UCRT
.\build.ps1
```

**Linux or macOS** (cross-compile):

```sh
sudo apt install g++-mingw-w64-x86-64   # or: brew install mingw-w64
make
```

Every push builds on GitHub Actions, and every `v*` tag publishes a release with the executable.

Set `BATTERYTRAY_DEMO=1` before starting the app to add sample devices, which is useful for
working on the panel layout without the hardware.

## History

BatteryTray started as a C# WinForms app built with the compiler that ships with Windows.
It was rewritten in native C++ for v1.0.0, which cut private memory from 23.8 MB to 2.5 MB.
The C# version is in the history before the `refactor!: rewrite in native C++` commit.
See [CHANGELOG.md](CHANGELOG.md).

## License

[MIT](LICENSE)

# BatteryTray

[![Build](https://github.com/MihirSheth25/BatteryTray/actions/workflows/build.yml/badge.svg)](https://github.com/MihirSheth25/BatteryTray/actions/workflows/build.yml)
![Platform](https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-0078D4)
![License](https://img.shields.io/badge/license-MIT-green)

One tray icon for the battery of every wireless peripheral on a Windows PC.
BatteryTray reads Razer mice, keyboards and headsets, YUNZII receivers and DualSense controllers
directly, so Razer Synapse and the YUNZII Driver do not need to stay open just to check a battery level.

<p align="center">
  <img src="docs/panel.png" alt="BatteryTray panel" width="380">
</p>

## Features

- **One glance:** the tray icon is an iOS style battery filled to the level of the lowest device,
  green from 50%, yellow from 20% and red below that, with a bolt while that device charges.
- **Panel:** left click for every device with its level. A green bolt badge marks a device that is
  charging and a grey moon badge marks one that is asleep. A level that cannot be read right now is
  shown in grey as "Last 40%" instead of looking current. The panel opens above the hidden icons
  flyout instead of covering it.
- **Last seen:** devices that are off or unplugged stay in the panel under "Not connected", in grey,
  with their last level and how long ago they were seen. Right click one to forget it.
- **Devices window:** rename a device, hide it from the panel, the overlay and the tray icon, or
  forget one that is gone.
- **Charging on a cable:** a mouse, keyboard or controller plugged in to charge stays the same device
  in the list, with a bolt badge.
- **Overlay shortcut:** press **Ctrl+Alt+V** to see every level on screen for 5 seconds, even over a
  game. It never takes focus and clicks go straight through it. Change the shortcut or turn it off
  from the tray menu.
- **Low battery alert:** one Windows notification per device at 15%, reset once it is charged again.
- **Tiny footprint:** a single native executable under 500 KB with no runtime. About 2.7 MB private memory
  and under 1 MB in RAM at rest, with Windows 11 efficiency mode and below normal priority.
  See [docs/performance.md](docs/performance.md) for how this is measured.
- **Start with Windows** from the tray menu.

## Screenshots

<table>
  <tr>
    <td align="center"><img src="docs/panel-not-connected.png" alt="Panel with a headset under Not connected" width="340"><br><sub>Devices that are off keep their last level</sub></td>
    <td align="center"><img src="docs/menu.png" alt="Tray menu styled like the panel" width="320"><br><sub>Tray menu</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="docs/devices.png" alt="Devices window" width="340"><br><sub>Rename, hide or forget devices</sub></td>
    <td align="center"><img src="docs/shortcut.png" alt="Overlay shortcut window" width="380"><br><sub>Overlay shortcut settings</sub></td>
  </tr>
  <tr>
    <td align="center" colspan="2"><img src="docs/shortcut-recording.png" alt="Recording a new overlay shortcut" width="380"><br><sub>Recording a new shortcut</sub></td>
  </tr>
</table>

## Supported devices

| Device | Connection | How the level is read |
| --- | --- | --- |
| Razer wireless mice and keyboards | HyperSpeed receiver or cable | Razer HID power command (class `0x07`, id `0x80`, charging `0x84`) |
| YUNZII keyboards and mice | 2.4 GHz receiver | Receiver status query (`0xF7` feature report), the same one the YUNZII Driver sends. On its cable the keyboard does not report a level, so it shows as charging. |
| Razer BlackShark V2 Pro (2020) | HyperSpeed receiver (`1532:0528`) | "Get battery" request as feature report `FF` on the receiver, answered by the headset about 100 ms later |
| Sony DualSense and DualSense Edge | USB or Bluetooth | Status byte in the controller's full input report. Over Bluetooth that report is only on while Steam Input is in use. |
| Any Bluetooth device | Bluetooth | The battery value Windows keeps for the device |

Tested with a Razer DeathAdder V4 Pro, a YUNZII RT75 Pro, a Razer BlackShark V2 Pro and two
DualSense controllers.
While the BlackShark V2 Pro is on its charger its level is not reliable, so the panel shows the
last level it had with a charging badge.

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
| Right click the icon | Menu styled like the panel: Refresh now, Start with Windows (toggle), Overlay shortcut, Devices, Save diagnostics, Exit |
| Right click a "Not connected" device | Forget it |
| `Esc`, the X button or clicking elsewhere | Close the panel |
| **Ctrl+Alt+V** (changeable) | Show the overlay for 5 seconds, press again to hide it |

### Overlay shortcut

**Overlay shortcut** in the tray menu opens a small window, styled like the panel, where the
shortcut can be turned off with a toggle or changed with the pencil at the end of the field: click it,
press the new keys (they need Ctrl, Alt or Shift), or click the red X or press Esc to stop. If
another app already uses the shortcut you pick, BatteryTray says so and keeps the old one. The overlay shows up over borderless and windowed games;
games running in exclusive fullscreen draw over everything, including it.

### Devices

**Devices** in the tray menu opens a window, styled like the panel, with every device BatteryTray
has seen. Click a name to rename it (Enter or a click elsewhere keeps the new name, Esc undoes it,
and an empty name goes back to the device's own). The eye hides a device from the panel, the overlay
and the tray icon, and the bin forgets a device that is not connected. Nothing changes until
**Save**.

### Diagnostics

**Save diagnostics** writes `%APPDATA%\BatteryTray\diag.txt` with every HID collection on the PC
and the raw answer from each Razer, YUNZII, BlackShark and DualSense probe. It is the first thing to check
when a device does not appear.

## How it works

A background thread checks the devices and posts the results to the UI thread.

| Source | Interval | Notes |
| --- | --- | --- |
| DualSense | 1 minute | Over USB the level is always available. Over Bluetooth it is only in the full reports that Steam turns on while Steam Input is in use, so BatteryTray reads it then and otherwise shows the last level it saw in grey ("Last 40%"). BatteryTray never changes the controller's mode, because games that use basic controller input stop seeing a controller in full mode. |
| Razer, YUNZII, BlackShark V2 Pro | 2 minutes | Sleeping devices keep their last known level and get a moon badge. The receivers answer for sleeping devices, so checking never wakes them. A Razer mouse on its cable answers on the cable and counts as the same device. |
| Windows Bluetooth value | 5 minutes | Scans every device on the PC, so it runs least often. |

Settings live in `%APPDATA%\BatteryTray`: `settings.ini` for the overlay shortcut and
`devices.tsv` for every known device with its name, whether it is hidden and its last level. Devices
not seen for 30 days drop off the list.

Everything is drawn without GDI+: shapes are anti-aliased with 4x4 supersampling straight into a
32-bit bitmap, and text uses GDI with ClearType.

## Build

**Windows** (MinGW-w64, which includes `g++` and `windres` for the icon and version info):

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

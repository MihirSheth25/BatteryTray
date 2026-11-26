# Changelog

All notable changes to this project are documented here.
The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/).

## [1.5.0] - 2026-11-26

### Changed
- The tray menu and the "Forget this device" menu are drawn like the panel instead of using the
  Windows menu: dark, rounded hover highlights, an icon per item, the overlay shortcut shown on the
  right and a toggle for Start with Windows that flips without closing the menu. Arrow keys, Enter
  and Esc work as before.

## [1.4.1] - 2026-11-26

### Changed
- The shortcut field has a pencil icon at its end that turns into a red X while recording, with a
  tooltip ("Change shortcut", "Stop recording (Esc)"). The hint text under the field is gone; that
  line only shows errors now.

## [1.4.0] - 2026-11-26

### Changed
- The overlay shortcut window now matches the panel: dark, rounded, with a toggle switch, a shortcut
  field that records the keys you press, and messages inside the window instead of pop-up dialogs.
  It has its own taskbar button so it cannot get lost behind other windows.

## [1.3.0] - 2026-11-26

### Added
- Razer BlackShark V2 Pro (2020) headset battery, with a charging badge while it is on its charger.
- "Not connected" section in the panel: devices that are off or unplugged keep their last level and
  show how long ago they were seen. Right click one to forget it. Devices drop off after 30 days.
- Overlay shortcut (Ctrl+Alt+V by default) that shows every level for 5 seconds over other windows,
  without taking focus. The shortcut can be changed or turned off from the tray menu.
- App icon and version information in the executable.

## [1.2.0] - 2026-11-26

### Fixed
- BatteryTray no longer switches Bluetooth DualSense controllers into full report mode.
  Games that use basic controller input stopped seeing a controller once it was switched.
  The level is now read while Steam has the controller in full mode, and the last known level
  stays on screen otherwise.

## [1.1.0] - 2026-11-25

### Changed
- Sleeping devices show a grey moon badge on their icon instead of the "asleep" text and last seen time.

## [1.0.0] - 2026-11-25

### Changed
- Rewrote the app in native C++ with plain Win32 and no GDI+.
  Private memory dropped from 23.8 MB to 2.5 MB and the executable is a single 290 KB file.
- The "last seen" label for sleeping devices is shorter and can no longer overlap the percentage.

### Added
- The tray icon comes back automatically when Windows Explorer restarts.
- `BATTERYTRAY_DEMO=1` adds sample devices for layout work.
- GitHub Actions build, with releases published from version tags.

## [0.4.0] - 2026-11-25 (C#)

### Changed
- Slimmer tray battery icon.
- The panel is created on demand and freed when it closes.
- Diagnostics only run when requested from the menu.
- The full Windows device scan runs every 5 minutes instead of every minute.
- The tray icon is only redrawn when the level, charging state or taskbar theme changes.
- Runs in Windows 11 efficiency mode at below normal priority.

### Removed
- Acrylic and glass panel experiments, back to the solid dark panel.

## [0.3.0] - 2026-11-24 (C#)

### Added
- Close button in the panel.

### Changed
- Larger tray icon.
- Removed the "updated" time from the panel header.

## [0.2.0] - 2026-11-23 (C#)

### Added
- iOS style tray battery icon colored by the lowest device, with a charging bolt.
- Charging badge on each device in the panel.
- The panel opens above the hidden icons flyout instead of covering it.

## [0.1.0] - 2026-11-22 (C#)

### Added
- Tray app with a panel listing every device.
- Razer, YUNZII receiver, DualSense and Windows Bluetooth battery readers.
- Rename or hide devices with `names.txt`.
- Low battery notifications, Start with Windows and diagnostics.

[1.5.0]: https://github.com/MihirSheth25/BatteryTray/releases/tag/v1.5.0
[1.4.1]: https://github.com/MihirSheth25/BatteryTray/releases/tag/v1.4.1
[1.4.0]: https://github.com/MihirSheth25/BatteryTray/releases/tag/v1.4.0
[1.3.0]: https://github.com/MihirSheth25/BatteryTray/releases/tag/v1.3.0
[1.2.0]: https://github.com/MihirSheth25/BatteryTray/releases/tag/v1.2.0
[1.1.0]: https://github.com/MihirSheth25/BatteryTray/releases/tag/v1.1.0
[1.0.0]: https://github.com/MihirSheth25/BatteryTray/releases/tag/v1.0.0

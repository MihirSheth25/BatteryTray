# BatteryTray

A small Windows tray app that shows the battery level of all my wireless peripherals in one place,
without keeping Razer Synapse or the YUNZII Driver open.

## Supported devices

| Device | How the level is read |
| --- | --- |
| Razer wireless mice and keyboards | Razer HID power command (class `0x07`, id `0x80`) |
| YUNZII 2.4 GHz receivers | Receiver status query (`0xF7` feature report) |
| Sony DualSense (USB or Bluetooth) | Status byte in the controller's input report |
| Bluetooth devices | The battery value Windows keeps for the device |

## Build

Uses the C# compiler that ships with Windows (.NET Framework 4.x), so nothing needs to be installed.

```powershell
.\build.ps1
.\BatteryTray.exe
```

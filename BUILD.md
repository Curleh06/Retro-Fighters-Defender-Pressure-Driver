# Build

Use Visual Studio 2022 x64 Developer PowerShell, Windows SDK 10.0.26100.0 and Microsoft.Windows.WDK.x64 10.0.26100.6584. Extract the WDK package to `wdk` so its headers are in `wdk\c\Include`. Use new output directories.

```powershell
.\test-protocol.ps1 -OutputDirectory .\test-results
.\build-driver.ps1 -WdkContent .\wdk\c -OutputDirectory .\driver-build
cl.exe /nologo /EHsc /W4 /std:c++17 /utf-8 /DUNICODE /D_UNICODE /MT /O2 .\meter\meter.cpp user32.lib gdi32.lib hid.lib setupapi.lib /Fe:DefenderMeter.exe /link /subsystem:windows
```

The build produces an unsigned driver package. It does not install it. The [installer source](installer/README.md) requires a signed package.

## Controller setup

With the driver installed, plug in the receiver and turn on the controller. Use **analog DirectInput (DInput)** for pressure-sensitive buttons, not XInput or digital DInput. If Windows shows an Xbox 360 controller, hold Home for about three seconds and release to switch modes. If input drops out on a hub, try a direct USB port.

- **PCSX2** — Select SDL, PS3 Controller and DualShock 2. The [optional profile](installer/Retro%20Fighters%20Defender.ini) maps pressure to axes on SDL-0 and filters out other controller IDs.
- **RPCS3** — Select the DualShock 3 handler and DS3 Pad #1.

# Installer source

`Build-PublicInstaller.ps1` takes `-SignedDriverDirectory`, `-SignTool` and `-OutFile`. It expects the original 1.0.7 driver INF, DLL and a valid Microsoft Windows Hardware Compatibility Publisher catalog covering both files.

Setup targets `USB\VID_2563&PID_0575&REV_0100`. It leaves emulator settings and certificate stores unchanged. Other devices may share this USB ID.

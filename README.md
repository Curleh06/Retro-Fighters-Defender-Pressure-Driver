# Retro Fighters Defender Pressure Sensitivity Driver

This Windows 11 x64 driver lets PCSX2 and RPCS3 read button pressure from the original Retro Fighters Defender through its included USB receiver. No PS2-to-USB adapter is needed.

**v1.0.7 • Source only.** No installer is included.

## Pressure tests

- [PCSX2 · PS2 Pad Test](https://youtu.be/zLOt1EHBf_Q)
- [RPCS3 · WipEout HD](https://youtu.be/8ej2DRs2xyM)

The official receiver worked in analog DirectInput mode (`2563:0575`, revision `0100`). One third-party receiver also worked but sometimes lost input.

I used OpenAI Codex to write the driver and tested it on my own hardware.

[Build and setup](BUILD.md) · [MIT license](LICENSE) · [Credits](THIRD-PARTY-NOTICES.md)

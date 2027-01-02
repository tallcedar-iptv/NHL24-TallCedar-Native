# TallCedar-Native: NHL 24 on PC

The Windows emulator build that comes with [Overtime NHL 24](https://github.com/tallcedar-iptv/Overtime-NHL24). It runs NHL 24 (`CUSA37933`) natively on PC. You supply your own game files.

**Current build: NHL24 PC v1.1.9**

## Which download do I need?

- **Most players: get [Overtime NHL 24](https://github.com/tallcedar-iptv/Overtime-NHL24/releases/latest).** The ZIP includes this emulator and sets it up for you. There is nothing to download here.
- **Only the emulator:** use the [`release`](release) folder and the steps below.

## First-time setup, without Overtime

1. Press **Code**, **Download ZIP**, and extract the `release` folder. Keep all its files together, `user` included.
2. Put the full path of your game's `eboot.bin` in `user\game_path.txt`, for example `C:\NHL24\game\eboot.bin`. The path must not contain spaces.
3. Start `nhl24.exe`. Your settings are created in `user\config.json` on the first run.

You need 64-bit Windows and a CPU with AVX2 (Intel Haswell, AMD Excavator, or newer). DLSS needs an NVIDIA RTX card.

## What it adds

| Feature | From |
|---|---|
| Stable base for NHL 24 | HajDEO v0.9.5 |
| DLSS and DLAA, up to 144 FPS, PS4 Pro mode, texture replacement, Utah Mammoth | hilals v1.0.2 |
| Memory fix for long sessions | TallCedar-Native |
| Automatic frame rate: menus at 60, heavy cutscenes at 30 (off by default) | TallCedar-Native |
| Uses system memory when the graphics card is full, instead of closing the game | TallCedar-Native, with ideas and code from NHL24PC V3.2 by LEVASTAK |

1.1.9 was played for a 24-minute session on an RTX 5050 laptop card. The automatic frame rate of 1.1.8 has not been tested in the game yet.

## More

- [Technical notes](documents/TALLCEDAR-NATIVE.md): version history, every switch, file hash and building
- [Report a problem](https://github.com/tallcedar-iptv/Overtime-NHL24/issues)

## Credits and licence

Built on [shadPS4](https://github.com/shadps4-emu/shadPS4), [HajDEO/nhl24pc](https://github.com/HajDEO/nhl24pc) and [hilals/nhl24pc](https://github.com/hilals/nhl24pc). GPL-2.0-or-later: see [LICENSE](LICENSE) and [LICENSES](LICENSES).

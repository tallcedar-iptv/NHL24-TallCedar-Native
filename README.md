# NHL 24 PC — Tallcedar-native build (NHL24 PC v1.1.8)

A native Windows emulator build for **NHL 24 (CUSA37933)** that combines three lines of work into
one Tallcedar-native build:

| Source | What it contributes |
|---|---|
| **HajDEO/nhl24pc `v0.9.5`** | the newer stable base |
| **VRAM reclaim memory fix** | stops VRAM creeping over 2–3 full-game sessions |
| **hilals/nhl24pc `v1.0.2`** | NVIDIA DLSS (SR + DLAA), up to 144 FPS cap, PS4 Pro mode, cutscene black-bar fix, Utah Mammoth branding/crests, `user\texture_override\*.dds` loader, startup/crash/freeze fixes |

**Current build:** `NHL24 PC v1.1.8`. The emulator has its own version series, separate from the Overtime app versions.

**New in v1.1.8:** automatic frame rate (`GPU.flip_rate_auto` in `user\config.json`, off by default). With a 60 Hz display limit it shows light frames the game asks for at 30 (menus) at full speed, keeps heavy cutscenes at a steady 30 and leaves gameplay (where the game asks for 60) unchanged. A gap between light and heavy and a 0.30 s hold prevent flicker: 600 draws or fewer is light, 800 or more is heavy. Request 2 (20 Hz) stays at 30, and a display limit other than 60 Hz turns automatic off so the old keys rule. While it picks 30, late frames are shown as with `flip_when_ready`; while it picks full speed, `flip_when_ready` is used as set. With the key absent or false the emulator behaves as 1.1.7. None of this has been checked in the game yet.

**New in v1.1.7:** when video memory is full, game buffers go to system memory (slower) instead of ending the game. The game closes with a reason in the log when the graphics card finishes nothing for 30 seconds, and after a fatal error the program ends within 5 seconds. `NHLPORT_RENDER_RES` draws the game at another size (experimental). Ideas and parts of the code come from NHL24PC V3.2 by LEVASTAK. Every change has a switch, see "New in 1.1.7". None of this has been checked in the game yet.

**New in v1.1.6:** some code patches could overlap and crash the game at the start of a match; patches that cannot be read one way are now left alone. The replay-compression patch is found by its signature, so it also works in other dumps of the game, and a signature that is missing or found twice changes nothing. Experimental: frames made by NVIDIA DLSS Frame Generation on RTX 40 and 50 cards, off by default (`frame_gen` in `user\config.json`). It needs six NVIDIA files that are not included. None of this has been checked in the game yet.

**New in v1.1.5:** a repeated image lookup reuses its last result, which saves work in every frame, and vertical stripes after cutscenes are fixed: both by HajDEO (PR #57 of their repository). Slow memory binds are written to `nhl24_diag.log`, to find the cause of the freeze at some faceoffs. Not measured in the game yet.

**New in v1.1.4:** the chosen light colour is sent to the controller again every 6 seconds, so it comes back after the controller is switched off and on. A texture the game writes to while it is being copied is read again, which is the likely cause of jerseys that look blocky for a moment.

**New in v1.1.3:** the emulator also reads `user\patches\nhl24.overtime.xml`, the file the Tuner in Overtime writes; without it nothing changes. The light on the controller can follow its battery (`battery_controller_color` in the input settings, off by default).

**New in v1.1.2:** the game no longer closes when a texture is only partly loaded. With large texture mods installed this happened while a game loaded or while looking through jerseys. Data written back to memory that lies in several pieces goes to the right place, and with the memory fix off a buffer is given back only once the graphics card is done with it.

**New in v1.1.1:** faster start, controller sticks and triggers without smoothing, steadier frame pacing, fewer waits when textures load, less CPU use while polling the controller, a shader cache that survives a crash, video memory clean-up during long games, and Linux builds. Each change that affects timing or memory has an `NHLPORT_` switch that restores the old behaviour.

## Ready-to-run release

The `release\` folder contains the Windows build for download:

- `nhl24.exe` — **NHL24 PC v1.1.7**, 61,322,240 bytes, SHA-256 `b135df39637fa4aa950bb698b89b2ee233404be2d49535724f80491cdcc3f724` (FileVersion 1.1.7.0)
- `launcher.exe`, `bbport_dlss.dll`, `nvngx_dlss.dll`, `msvcp140.dll`, `msvcp140_atomic_wait.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`
- `user\config.json`, `user\input_config\`, `user\patches\nhl24.xml`
- `LICENSE`, `LICENSES\`, `README.md`, `README.txt`, `tallcedar-native.txt`, `nhl24-tallcedar-native.patch`

No game files, saves, or modified Utah `.dds` textures are bundled here. Overtime NHL 24 installs the Utah textures from its own app data when setting up the build.

## Features

- **DLSS Super Resolution + DLAA** (with ultrawide support).
- **Frame-rate cap up to 144 FPS** and **experimental PS4 Pro ("neo") mode**.
- **Utah Mammoth presentation**: names/arena/crests rewritten in-game, and the leftover Coyotes crest hidden on Utah jerseys.
- **Texture override**: drop `.dds` files in `user\texture_override\` (filename = 16-hex hash or anything ending `_<16 hex>`) to replace textures in-game.
- **Cutscene black-bar fix** and the **replay-compression fix** (black-ice / frozen gameplay), applied as XML game patches for both APP_VER 01.00 and 01.60.
- **VRAM reclaim** (see below) — the memory fix that keeps long sessions stable.

## The memory fix

`NHLPORT_VRAM_GC` (default `1`; `0` turns the memory fix off; Overtime passes `1` when the Setup card's **Memory fix** switch is on and `0` when it is off):

- **bit 0 (1)** — free *superseded* GPU-written images (newer images together overwrote at least 90% of the same guest range and the old one sat idle ≥ 60 GC ticks) and run the backport of shadPS4 mainline's **tiled-image download-back GC** (#3396), **edge-hash free** (#5450) and the **GC-download race fix** (#5820): idle GPU-written *tiled* images are detiled and written back to guest memory before being freed. The download path is gated to never touch layered arrays (jersey crests) or texture-override targets.
- **bit 2 (4)** — experimental and opt-in: reclaim idle buffer-arena blocks (idle ≥ 1800 frames, only when device memory is above 60% of budget). It stops by itself once a bound shader reads the arena by raw address (DMA), and its bind-batch timeline wait chain only starts once it has actually queued an unbind, so the default mask never runs it.

With bit 0 clear (`NHLPORT_VRAM_GC=0`) the texture cache takes the v0.9.5 code paths: `GarbageCollectImages` runs the upstream body (no `Collected` flag, no download queue, no edge hashes, 160/80/16 ticks) and `DownloadImageMemory` runs the upstream mip-0 download (no detiling).

`NHLPORT_GC_FRAMES` (default `30`; `0` off): NHL 24 reports a finished frame to the collector only about every 240 frames. While video memory is nearly full (about 80% of the budget), the collector also runs every this many frames, without the write-backs that wait for the GPU.

Diagnostics: run with `NHLPORT_DIAG=1` for the memory-detail line in the overlay (F1).

## New in 1.1.7

None of this has been seen working in the game yet. Each change has its own switch (an environment variable), and with all of them off the emulator takes the same path as 1.1.6. Ideas and parts of the code come from **NHL24PC V3.2 by LEVASTAK** (same HajDEO base, GPL-2.0).

| Switch | Default | What it does |
|---|---|---|
| `NHLPORT_ARENA_FALLBACK=0` | on | When video memory is full, game buffers go to system memory (slower) instead of ending the game |
| `NHLPORT_VRAM_PAGING=0` | on where the card can | The driver may move video memory to system memory by itself |
| `NHLPORT_IMAGE_OVER_BUDGET=0` | on | A picture over the video memory budget is tried once more without the budget |
| `NHLPORT_CMASK_LIMIT=0` | on | A colour mask fill stops at the end of its own picture's mask |
| `NHLPORT_GPU_HANG_S=0` | 30 | Seconds in which the card finishes nothing before the game is closed with a reason in the log |
| `NHLPORT_CLOSE_AFTER_ERROR=0` | on | After a fatal error the program ends within 5 seconds, also when closing hangs |
| `NHLPORT_AJM_FAIL_RESULT=0` | on | The game is told when a sound it asked for cannot come |
| `NHLPORT_RENDER_RES=1280x720` | not set | Draws the game at `1280x720`, `1920x1080`, `2560x1440` or `3840x2160` (experimental). Changed in memory only, never in `eboot.bin`; the start of the log says what was changed |

The overlay's descriptor pool is also locked now, so two threads cannot use it at once (no switch).

**To test low memory on a bigger card:** `NHLPORT_VRAM_BUDGET_MB=4096` imitates a 4 GB card, `NHLPORT_ARENA_VRAM_LIMIT_MB=256` sends most game buffers to system memory.

## Running

The emulator looks for `user\` next to `nhl24.exe` (on Windows it ignores `NHLPORT_USER_DIR`). Do not start a bare copy of `nhl24.exe` without its `user\` folder.

The CPU needs AVX2 (x86-64-v3: Intel Haswell or AMD Excavator and newer), because the build uses `-march=x86-64-v3`.

1. Point `user\game_path.txt` at your game's `eboot.bin`. The path must **not contain spaces** (e.g. `S:\NHL24\game\eboot.bin` — copy the game to a plain-letter path if needed).
2. Keep `user\patches\nhl24.xml` in place (ships under `release\user\patches\`).
3. Run `nhl24.exe`, or use `launcher.exe` (built from `launcher\Launcher.cs`) to pick the PKG and settings.

Runtime DLLs that must sit next to `nhl24.exe`: `msvcp140.dll`, `msvcp140_atomic_wait.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`, and for DLSS `nvngx_dlss.dll` + `bbport_dlss.dll`.

Settings (`config.json` under `user\`) are generated on first run; DLSS / FPS cap / PS4 Pro mode are configured there or via the launcher.

## Building

Requires the Windows toolchain (LLVM clang-cl + CMake + Ninja) and populated `externals\` submodules. `release\` holds the ready-to-run Windows build produced from this source tree.

## Related project

Overtime NHL 24 (`https://github.com/tallcedar-iptv/Overtime-NHL24`) bundles this emulator build in its `emulator\dist\` folder and adds roster/ratings editing, Suite tools and Scorebug previews. The emulator is also maintained standalone here:
`https://github.com/tallcedar-iptv/NHL24-TallCedar-Native`.

## Credits & licence

- [shadPS4](https://github.com/shadps4-emu/shadPS4) (upstream emulator)
- [HajDEO/nhl24pc](https://github.com/HajDEO/nhl24pc) (base, `v0.9.5`)
- [hilals/nhl24pc](https://github.com/hilals/nhl24pc) (`v1.0.2`)

All GPL-2.0-or-later. See `LICENSE` and `LICENSES\`. No game files, saves, or hilals `.dds` textures are committed to this repository.

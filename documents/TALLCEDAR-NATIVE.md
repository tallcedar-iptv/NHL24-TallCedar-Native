# TallCedar-Native: technical notes

To download and run the emulator, see the [README](../README.md).

## Version history

**v1.1.9:** large textures are copied with a few helper threads, so the drawing thread waits less in the freeze at a camera cut and the puck drop. In the test game of 2 January 2027 that copying took a third less time. The freeze should be a little shorter, but it is not gone. `NHLPORT_TC_PARALLEL_COPY=0` turns it off. Two other switches made no difference in that game and stay off (`NHLPORT_TC_KEEP_RETURN`, `NHLPORT_GPU_THREAD_PRIORITY`). The log says which textures load in a freeze and which thread runs wild. 

**v1.1.8:** automatic frame rate, off by default (`flip_rate_auto` under `GPU` in `user\config.json`). The game asks for 30 FPS in menus and cutscenes alike. With this on and a limit of 60, light frames (600 draws or fewer) are shown at full speed and heavy ones (800 or more) at a steady 30; between the two nothing changes, and a switch waits 0.3 seconds. Play, where the game asks for 60, is never slowed down. With another limit it does nothing and the two older settings decide. A setting of the wrong type in `config.json` is skipped with a line in the log instead of ending the start. None of this has been checked in the game yet.

**v1.1.7:** when video memory is full, game buffers go to system memory (slower) instead of ending the game. The game closes with a reason in the log when the graphics card finishes nothing for 30 seconds, and after a fatal error the program ends within 5 seconds. `NHLPORT_RENDER_RES` draws the game at another size (experimental). Ideas and parts of the code come from NHL24PC V3.2 by LEVASTAK. Every change has a switch, see "New in 1.1.7". None of this has been checked in the game yet.

**v1.1.6:** some code patches could overlap and crash the game at the start of a match; patches that cannot be read one way are now left alone. The replay-compression patch is found by its signature, so it also works in other dumps of the game, and a signature that is missing or found twice changes nothing. Experimental: frames made by NVIDIA DLSS Frame Generation on RTX 40 and 50 cards, off by default (`frame_gen` in `user\config.json`). It needs six NVIDIA files that are not included. None of this has been checked in the game yet.

**v1.1.5:** a repeated image lookup reuses its last result, which saves work in every frame, and vertical stripes after cutscenes are fixed: both by HajDEO (PR #57 of their repository). Slow memory binds are written to `nhl24_diag.log`, to find the cause of the freeze at some faceoffs. Not measured in the game yet.

**v1.1.4:** the chosen light colour is sent to the controller again every 6 seconds, so it comes back after the controller is switched off and on. A texture the game writes to while it is being copied is read again, which is the likely cause of jerseys that look blocky for a moment.

**v1.1.3:** the emulator also reads `user\patches\nhl24.overtime.xml`, the file the Tuner in Overtime writes; without it nothing changes. The light on the controller can follow its battery (`battery_controller_color` in the input settings, off by default).

**v1.1.2:** the game no longer closes when a texture is only partly loaded. With large texture mods installed this happened while a game loaded or while looking through jerseys. Data written back to memory that lies in several pieces goes to the right place, and with the memory fix off a buffer is given back only once the graphics card is done with it.

**v1.1.1:** faster start, controller sticks and triggers without smoothing, steadier frame pacing, fewer waits when textures load, less CPU use while polling the controller, a shader cache that survives a crash, video memory clean-up during long games, and Linux builds. Each change that affects timing or memory has an `NHLPORT_` switch that restores the old behaviour.

## Files in `release\`

The `release\` folder contains the Windows build for download:

- `nhl24.exe` — **NHL24 PC v1.1.9**, 61,410,816 bytes, SHA-256 `e415c1c9eb65ee1357af9184f31227ab35cb03815cffbeaed17db2f81c159cea` (FileVersion 1.1.9.0)
- `launcher.exe`, `bbport_dlss.dll`, `nvngx_dlss.dll`, `msvcp140.dll`, `msvcp140_atomic_wait.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`
- `user\config.json`, `user\input_config\`, `user\patches\nhl24.xml`
- `LICENSE`, `LICENSES\`, `README.md`, `README.txt`, `tallcedar-native.txt`, `nhl24-tallcedar-native.patch`

No game files, saves, or modified Utah `.dds` textures are bundled here. Overtime NHL 24 adds the Utah textures from its own app data when you press **Apply Utah update to all builds**.

## The memory fix

`NHLPORT_VRAM_GC` (default `1`; `0` turns the memory fix off; Overtime passes `1` when its **Memory fix** switch is on (Settings, Performance) and `0` when it is off):

- **bit 0 (1)** — free *superseded* GPU-written images (newer images together overwrote at least 90% of the same guest range and the old one sat idle ≥ 60 GC ticks) and run the backport of shadPS4 mainline's **tiled-image download-back GC** (#3396), **edge-hash free** (#5450) and the **GC-download race fix** (#5820): idle GPU-written *tiled* images are detiled and written back to guest memory before being freed. The download path is gated to never touch layered arrays (jersey crests) or texture-override targets.
- **bit 2 (4)** — experimental and opt-in: reclaim idle buffer-arena blocks (idle ≥ 1800 frames, only when device memory is above 60% of budget). It stops by itself once a bound shader reads the arena by raw address (DMA), and its bind-batch timeline wait chain only starts once it has actually queued an unbind, so the default mask never runs it.

With bit 0 clear (`NHLPORT_VRAM_GC=0`) the texture cache takes the v0.9.5 code paths: `GarbageCollectImages` runs the upstream body (no `Collected` flag, no download queue, no edge hashes, 160/80/16 ticks) and `DownloadImageMemory` runs the upstream mip-0 download (no detiling).

`NHLPORT_GC_FRAMES` (default `30`; `0` off): NHL 24 reports a finished frame to the collector only about every 240 frames. While video memory is nearly full (about 80% of the budget), the collector also runs every this many frames, without the write-backs that wait for the GPU.

Diagnostics: run with `NHLPORT_DIAG=1` for the memory-detail line in the overlay (F1).

## Switches in 1.1.7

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

## Building

Requires the Windows toolchain (LLVM clang-cl + CMake + Ninja) and populated `externals\` submodules. `release\` holds the ready-to-run Windows build produced from this source tree.

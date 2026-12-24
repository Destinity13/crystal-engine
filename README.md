<div align="center">

# 💎 Crystal Engine

**A GPU renderer for statically recompiled PS2 games.**<br>
The graphics heart of [Crystal Cut](https://github.com/Destinity13/TimeSplitters-2-Native-Recomp-Windows-Linux-SteamDeck), the native PC port of TimeSplitters 2.

[![License](https://img.shields.io/badge/license-GPL--3.0-green?style=for-the-badge)](LICENSE)
[![OpenGL](https://img.shields.io/badge/OpenGL-4.5-5586a4?style=for-the-badge&logo=opengl&logoColor=white)](#requirements)
[![Ships in](https://img.shields.io/badge/ships%20in-Crystal%20Cut%201.6.6-e05d44?style=for-the-badge)](https://github.com/Destinity13/TimeSplitters-2-Native-Recomp-Windows-Linux-SteamDeck/releases/tag/v1.6.6)
[![Discord](https://img.shields.io/badge/Discord-join%20us-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/2pG9a8HNSh)

[What it is](#what-it-is) · [Latest](#latest) · [Numbers](#numbers) · [Engineering log](docs/ENGINEERING_LOG.md) · [How it works](#how-it-works) · [Inside the code](#inside-the-code) · [Roadmap](#roadmap) · [Credits](#credits)

</div>

> [!IMPORTANT]
> **Crystal Engine is released.** Since 20 December 2026 it draws every frame of [Crystal Cut 1.6](https://github.com/Destinity13/TimeSplitters-2-Native-Recomp-Windows-Linux-SteamDeck/releases/tag/v1.6.0), the normal version for everyone, on Windows, Linux and the Steam Deck. The PCSX2 GS is gone from the port. This repository is its home from now on: the renderer, its shaders, the tools around it, and the plan to grow it into a complete toolkit for native PS2 ports.

## What it is

A PS2 game talks to its graphics chip, the **GS**, in its own language: primitives, 4 MB of swizzled video memory, palettes, blend formulas, depth formats and alpha tests that no modern API has. Static recompilation turns the game's CPU code into a native program, but someone still has to draw what it asks for.

Most PS2 recomps borrow an emulator's GS for that. It works, but it's a black box built to handle every game at once, and it decides how your game looks.

**Crystal Engine is a GS renderer made for recompiled games:**

- **Exact where the game looks.** The GS memory layout, every texture format and palette, the blend formula `(A - B) * C + D`, alpha test with all fail modes, depth formats, dithering, region clamp and the game's own level-of-detail rule, all ported 1:1 and checked bit for bit against a CPU reference.
- **Hardware where the GPU can do it.** Real render targets, the GPU's rasterizer, depth test and blending, real GPU textures with mip levels. Only what fixed-function hardware can't express runs in compute shaders.
- **Real resolution, no upscaler.** At Nx every PS2 pixel is drawn N x N times, with the exact PS2 pixel kept next to the sub-pixels so that the game still reads back what it expects.
- **Measured, not guessed.** GPU timer queries for every stage, counters for every upload and write-back, a frame recorder and a replay tool.
- **Not tied to an emulator.** No emulator code in the renderer. PCSX2 stays what it should be: the reference we check against.

<img src="docs/img/faces-old-vs-new.jpg" width="100%" alt="Faces up close: first own renderer and Crystal Engine's hardware path">

## Latest

> **24 Dec 2026** · Crystal Cut 1.6.6 · full details: [Engineering log](docs/ENGINEERING_LOG.md)

**In-between pictures, even at last.** Each one used to decode about 45 unchanged textures again. They keep them now: uneven steps at 165 Hz went from **37 % to 2 %**, at 240 Hz from 19 % to 1.8 %, with 0 different pictures in 1,162.

**Steam Deck at 2x without the 60 limit:** bot match 207 fps (1.6.5: 162), Chicago 226 (171), Siberia 196 (127).

**One path for every card.** No specialised shaders, no vendor rules, exact depth, 8-bit targets that stop at white like the GS.

> **21 Dec 2026** · Crystal Cut 1.6.4 and 1.6.5 · full details: [Engineering log](docs/ENGINEERING_LOG.md)

<img src="docs/img/scoreboard-2026-12-21.svg" width="100%" alt="Engineering log 20-21 Dec 2026: wins, fixes, misses, open bugs">

**Nvidia and AMD on Windows.** The first wave of players on Nvidia and on AMD under Windows found what our own AMD on Linux setup could not. Specialised draw shaders now run on Mesa drivers only: on a GTX 1050 the menu at 2x went from **18 to 22 fps** and the freezes of up to 6 s are gone; on AMD under Windows the driver had built them for over an hour.

**A crash, found from a player's log.** A Radeon RX 7900 XTX on Windows crashed at the very first picture. We rebuilt the exact Windows exe with debug symbols, mapped the address from the log to the copy of the finished picture and found it was copied without checking that the GPU had handed it over completely. A reproduction that feeds the renderer exactly such a short picture crashes the old code; the new code skips that one frame and keeps running at **59.93 fps**.

**Frame fetch, two ways.** Non-overlapping strips now share one draw (pixel identical, 0.00 % in 10 shots). On Nvidia the strips read from a copy of the frame instead of the frame itself; forced on AMD to check it: **8239 runs from the copy, picture 0.00 % different, 61.0 vs 61.2 fps**.

**Open:** feedback-heavy matches on a GTX 1050 at 2x (2 to 4 fps, compute raster at ~270 ms per frame; 1x runs at 60) and the copy path on real Nvidia hardware.

> **20 Dec 2026**

**Shipped in Crystal Cut 1.6.** The first stable release with Crystal Engine as the only renderer. Full package test 35 of 35 on exactly the released packages: every resolution from 1x to 4x on OpenGL plus Vulkan output at 61.7 fps with 100 % of the picture, 144 Hz, effects, Online+, MapMaker.

**The micro stutter was not the renderer.** Players still felt stutter in 1.6 Beta 2g, so we measured it build by build. Turning parts of the renderer off one at a time changed nothing (7.5 to 9.1 % slow frames either way), and even the old PCSX2 GS showed 7.6 %. A bisect over the runtime builds found it: a checkpoint shortcut from 17 December let timers and interrupts arrive up to a batch late. Removed: Siberia slow frames **7.5 % > 0.1 %**.

**FOV and the world:** at wide angles the game's own room visibility cut rocks and walls. Scaling the portal test with the field of view closed one gap and broke another (the Siberia dam), so the FOV slider is held back for 1.6 and the room visibility is the next research topic.

> **18 Dec 2026**

<img src="docs/img/vs-pcsx2-steam-deck.svg" width="100%" alt="Crystal Engine vs PCSX2 GS on the Steam Deck">

<img src="docs/img/frame-fetch-steam-deck.svg" width="100%" alt="Frame fetch on the Steam Deck">

<img src="docs/img/gpu-draw-4x.svg" width="100%" alt="GPU drawing time at 4x, step by step">

<img src="docs/img/scoreboard-2026-12-18.svg" width="100%" alt="Engineering log 17-18 Dec 2026: wins, misses, open bugs">

**Early-Z** (`TS2_GS_HWZ=2`): depth now comes from the vertex stage instead of the fragment shader, so the GPU drops hidden pixels before shading them. On the Steam Deck at 2x the worst moments go from **31.5 to 40.3 fps (+28 %)** and the seconds below 58 fps drop by **82 %**.

<img src="docs/img/early-z-steam-deck.svg" width="100%" alt="Early-Z on the Steam Deck">

**Issue #61 fixed:** the black wedges in the 16:9 sky came from the port's radar rule, not from the renderer. The full hunt, with every suspect that was ruled out, is in the log.

<img src="docs/img/sky-wedges-61.svg" width="100%" alt="Black share of the 16:9 sky before and after the fix">

**Next on the CPU side:** primitive setup is ~61 % of the renderer thread on the Deck, one GS download per frame another ~17 %.

<img src="docs/img/gs-thread-steam-deck.svg" width="100%" alt="Renderer thread time per frame on the Steam Deck">

## Numbers

Measured in Crystal Cut on a Radeon RX 7900 XT, same level, same scripted 108 second route, only the renderer switched.

| Resolution | GPU work, compute renderer > Crystal Engine | Saved | Lowest fps | Frames over 20 ms | Card power |
|---|---|---|---|---|---|
| 1x | 122 > 21 | **83 %** | 59.9 > 59.9 | 0 > 0 | 68 W > 68 W |
| 2x | 1083 > 122 | **89 %** | 58.7 > 59.9 | 2 > 0 | 86 W > 71 W |
| 3x | 1924 > 353 | **82 %** | 38.5 > 59.9 | 34 > 0 | 136 W > 80 W |
| 4x | 2422 > 759 | **69 %** | 25.1 > 59.9 | 63 > 0 | 171 W > 100 W |
| 6x | not possible before | | 53.7 | 11 | 209 W |

<img src="docs/img/gpu-work.png" width="100%" alt="GPU work at 1x to 4x">

**Keeping GPU and PS2 memory in step,** exact GPU time per frame (timer queries, 4 runs each): 4x **0.66 > 0.47 ms (-29 %)**, 6x **1.57 > 1.15 ms (-27 %)**, after shared depth buffers, sample-0 read-backs for the CPU and showing the picture straight from the render target.

<img src="docs/img/sync-work.png" width="100%" alt="Sync work cut: depth uploads, full write-backs, planes per read-back">

**Steam Deck, 1x (Beta 2c):** the finished picture is now really picked up one frame late, so the renderer thread never waits for the GPU (5.3 ms per frame before, 0 now). Game speed **54.6 > 59.9 fps** on average, worst moments **32 > 58 fps**, seconds below 58 fps **18 of 61 > 0 of 50**, GPU load **-25 %**, power **8.0 > 6.4 W**. The Deck now holds 60.

**PC, same fix:** renderer thread wait per frame **4.2 > 0 ms** at 6x and **2.0 > 0 ms** at 4x, CPU time **-26 %** (4 runs, alternating), 6x frames over 20 ms **9 > 1**.

**Nvidia:** the sync shader no longer uses double precision (consumer RTX cards run it at 1/64 speed). Depth stays exact: 24-bit depth fits a float.

**Against PCSX2's hardware renderer** we are honest: at 4x PCSX2 still needs less from the GPU (6.7 % load against our 51 %). It has more than ten years of tuning. That gap is our roadmap.

<img src="docs/img/vs-pcsx2.png" width="100%" alt="GPU load, power and stutters at 4x: PCSX2, compute renderer, Crystal Engine">

## How it works

```mermaid
flowchart LR
    G["recompiled game<br/>(native code)"] -->|"GIF packets"| P["parser thread<br/>GS registers, primitives"]
    P --> Q["pass builder<br/>state list, tile order,<br/>read/write ranges"]
    Q -->|"hardware-able"| HW["hardware path<br/>render targets · rasterizer<br/>depth test · blending · GPU textures"]
    Q -->|"odd primitive"| CS["compute path<br/>exact GS rasterizer"]
    HW <-->|"hw_sync: upload / write back"| M["GS memory on the GPU<br/>4 MB + sub-pixel planes"]
    CS <--> M
    HW --> D["display<br/>straight from the target"]
    M --> D
    D --> F["post: Lanczos, CAS, FXAA,<br/>FSR 1, colour tables"]
    F --> W["window / zero copy"]
    M -->|"sample 0 only"| C["CPU read-backs<br/>for the game"]
```

1. **Parse.** GIF packets from the game become GS register writes and primitives on a parser thread. Textures are decoded once into a cache (`op 11`), with mip chains and optional 2x / 4x upscaled copies.
2. **Build passes.** Primitives are grouped into passes with their state list, the memory ranges they read and write, and a tile order.
3. **Classify.** Every primitive is checked: frame and depth format, blend mode (can fixed-function blending express it?), alpha test fail mode, frame mask (whole bytes only), self-reading. Passes that are all hardware-able go to the hardware path. Passes with up to 16 odd primitives are **split**: hardware draws up to the odd one, only that area is written back, the odd one runs on the compute path, its box is loaded back, hardware continues.
4. **Draw.** Render targets are RGBA16F (colour / 255, GS alpha / 128 so 0x80 is exactly 1.0) plus a 32-bit depth buffer and an exact depth copy (`z * 2^-24` for Z24, exact in a float). Depth buffers are their own objects, shared by every colour target that uses them.
5. **Stay in step.** `hw_sync.comp` uploads GS memory into a target when the game changed it and writes targets back only where the game reads: textures from the frame, CPU read-backs (sample 0 only), memory operations that touch them.
6. **Show.** The shown picture is read straight from the render target (bit for bit what a write-back plus read would give), scaled once to the window with Lanczos, then CAS, FXAA, FSR 1 or colour tables if switched on.

## Inside the code

| Path | What it is |
|---|---|
| [`src/gs/ts2gs_core.h`](src/gs/ts2gs_core.h) | the renderer: GS memory on the GPU, pass builder, classification, hardware path, compute path, sync, display, post effects |
| [`src/gs/gs_gpu_backend.h`](src/gs/gs_gpu_backend.h) | integration into a PS2Recomp runtime: GL thread, parser thread, fenced read-back rings, zero copy hand-over |
| [`src/gs/ts2gs_vk.h`](src/gs/ts2gs_vk.h) | Vulkan back end of the compute path (SPIR-V built ahead of time) |
| [`src/gs/ts2gs_repl*`](src/gs/) | texture replacement (texture packs) and texture dumping |
| [`src/gs/ts2gs_interp2.h`](src/gs/ts2gs_interp2.h) · [`src/gs/ts2gs_interp.h`](src/gs/ts2gs_interp.h) · [`src/gs/gs_record_backend.h`](src/gs/gs_record_backend.h) | in-between frames, frame recording |
| [`shaders/gs_common.glsl`](shaders/gs_common.glsl) | GS memory addressing (a 1:1 port of the PS2 page/block/column tables), formats, palettes |
| [`shaders/gs_raster.comp`](shaders/gs_raster.comp) | the exact GS rasterizer (compute path) |
| [`shaders/gs_hw_vert.glsl`](shaders/gs_hw_vert.glsl) · [`shaders/gs_hw_frag.glsl`](shaders/gs_hw_frag.glsl) | the hardware path: triangles, sprites, lines, points, GS texturing and fog |
| [`shaders/hw_sync.comp`](shaders/hw_sync.comp) | render targets and GS memory in step, direct display read-out |
| [`shaders/gs_ops.comp`](shaders/gs_ops.comp) | memory operations: transfers, clears, palettes, texture decode, display, Lanczos, FXAA, colour tables |
| [`shaders/gs_fsr.comp`](shaders/gs_fsr.comp) | AMD FSR 1 (EASU + RCAS) |
| [`tools/ts2gs_replay.cpp`](tools/ts2gs_replay.cpp) | replays recorded frames through the renderer and checks them against the CPU reference |

Every knob is an environment switch (`TS2_GS_*`), so every change can be measured on and off in the same build. A few: `TS2_GS_HWRT` (hardware path), `TS2_GS_HWDIRECT` (sync and direct display), `TS2_GS_SCALE` (resolution), `TS2_GS_STATS=2` (GPU timers), `TS2_GS_SHOTDIR` / `TS2_GS_SHOTAT` (frame dumps).

## Requirements

- OpenGL 4.5 (any current AMD, NVIDIA or Intel driver, Mesa on Linux and the Steam Deck)
- a PS2Recomp-based runtime that hands GIF packets to the renderer (see [Crystal Cut](https://github.com/Destinity13/TimeSplitters-2-Native-Recomp-Windows-Linux-SteamDeck) for a complete one)

## Roadmap

**Renderer**
- [x] compute renderer, exact against a CPU reference
- [x] hardware path: render targets, rasterizer, depth, blending, GPU textures, sprites, lines, points
- [x] split passes for odd primitives
- [x] shared depth buffers, sample-0 read-backs, direct display (sync time -27 to -29 %)
- [x] picture ring one frame behind for real: renderer thread wait -100 %, CPU -26 %, Steam Deck at 60
- [x] no double precision in shaders (Nvidia)
- [x] early-Z on the hardware path: Steam Deck worst fps +28 % (switch, default after the full test)
- [x] build and test on the Steam Deck with the package's own Zig toolchain
- [x] black wedges in the 16:9 sky (issue #61): found in the radar rule of the HUD squeeze, fixed, 5.7 % > 1.3 % black
- [x] specialised draw shaders on their own compiler thread, remembered between starts, warm-up draw: PC -19 %, Steam Deck 2x -14 %
- [x] released as the only renderer of Crystal Cut 1.6
- [x] Nvidia: specialised shaders on Mesa only, frame fetch strips in one draw, frame fetch from a copy (1.6.4)
- [x] AMD on Windows: crash at the first picture fixed from a player's log, reproduced and proven (1.6.5)
- [x] 16:9 scope sides blacked out on the GPU, also on the zero copy path (1.6.5)
- [ ] weak GPUs (GTX 1050 class) at 2x: feedback draws off the compute raster
- [ ] room visibility at wide field of view (portal culling uses the game's 60 degree scale)
- [ ] primitive setup and the per-frame GS download on the CPU side
- [ ] zero copy on Windows (shared GPU memory through Win32 handles, like Linux already does)
- [ ] self-reading effects (radar, screen effects) on the hardware path through texture copies
- [ ] Vulkan version of the hardware path
- [ ] 6x locked at 60 on strong cards, then 8x
- [ ] SMAA-style edge smoothing on the finished picture
- [ ] standalone build with a small public API and the replay tool as its test bench

**The bigger picture: a toolkit for native PS2 ports**

The renderer is the first piece. Around Crystal Cut we built everything else a native port needs, and it's all going to land here, step by step:

- [ ] the **setup pipeline** that turns a player's own disc into a native build with a bundled compiler, no installs
- [ ] the **launcher** with updates, news, settings and controller support
- [ ] the **test harness**: scripted input, same frame against PCSX2, a full check of every mode before every release
- [ ] the **measuring tools**: GPU timers, per-thread CPU time, frame pacing, power
- [ ] the **online layer**: lobbies, server browser, gateways anyone can host
- [ ] **achievements** in the game, compatible with RecompLauncher

Goal: the next PS2 port shouldn't start from zero.

## Credits

Crystal Engine is written by [Destinity13](https://github.com/Destinity13) for Crystal Cut. It builds on the work of others:

- **[PS2Recomp](https://github.com/ran-j/PS2Recomp)** by ran-j and contributors: the recompiler and runtime Crystal Cut is a fork of. Crystal Engine plugs into its GS front end and started as a GPU port of its CPU GS back end.
- **[PCSX2](https://pcsx2.net)**: the reference every frame is checked against, and the source of countless answers about how the GS really behaves.
- **AMD FidelityFX**: FSR 1 and CAS.
- The PS2 homebrew and reverse engineering community.

If you use Crystal Engine in your project, please keep the credits and link back here.

## License

GPL-3.0, see [LICENSE](LICENSE). Crystal Engine is part of a GPL-3.0 fork of PS2Recomp. No game code, data or assets are included, and none are needed to read this code.

## AI disclosure

Built by a human maintainer together with Claude (Anthropic) working as a coding agent. The maintainer sets the direction, owns the hardware and play-testing and makes the decisions. The agent did most of the implementation, measurement and documentation. Every change is measured and checked against the reference before it lands.

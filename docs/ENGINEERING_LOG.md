<div align="center">

# 💎 Crystal Engine · Engineering Log

**Every change, measured. Wins, misses and open bugs, all of them.**

[Back to the README](../README.md)

</div>

How to read this log: each entry says what was tried, how it was measured and what came out. A change only counts as a win when the numbers say so, and the switch to turn it off stays in the build (`TS2_GS_*`), so anyone can check it.

<img src="img/scoreboard-2026-12-18.svg" width="100%" alt="Scoreboard 17-18 Dec 2026: wins, misses, open bugs">

---

## 24 Dec 2026

### 🚀 The renderer of Crystal Cut 1.6.6

One path for every graphics card, no shader list to prepare, no vendor rules. Specialised shaders are off everywhere and the rules for single drivers are gone.

### ✅ In-between pictures: half of their cost was textures nobody had changed

**Problem.** At 144, 165 and 240 Hz the motion was uneven although the PC had plenty of room. Measured alone on a quiet PC, 165 Hz at 3x: 30 % of the steps of a turning view were more than a third too long or too short.

**Found.** Four timers inside an in-between picture: moving the primitives, drawing them, the copy of GS memory, handing the picture out. The last one took 2.4 ms per picture, more than the drawing itself. The renderer for in-between pictures threw away its decoded textures with every new memory state, so each picture decoded about 45 textures again, enlarged them 4x, built their mip levels and made GPU textures of them.

**Fix.** The entries keyed by content are valid in any memory and stay (`TS2_GS_MIDTEX`, 160 MB, 0 = old way).

**Measured.** Steps more than a third off, screen by screen: 144 Hz 35.8 % to 1.9 %, 165 Hz at 3x 36.7 % to 2.0 %, 240 Hz at 4x 19.0 % to 1.8 %. 1,162 pictures of 41 recordings, real and in-between, old way against new way: **0 different**.

### ✅ On the grid of the screen

The moments of the in-between pictures lie on the even grid of the display instead of equal parts of a logic frame. 90 Hz: 119 pictures made per second before, 89 now, steps off 35.0 % to 2.0 %.

### ✅ The game does not wait for in-between pictures

- A plan that is late is not waited for (Steam Deck outdoors: the game fell to 31 fps for two seconds). A plan that is nearly done is.
- Read-backs the game waits for are looked at while in-between pictures are drawn: 31 ms to 2 ms of waiting per second at 165 Hz.
- Too slow for the rate: an even half or third of it, or a pause after two seconds with growing breaks (10, 30, 90, 300 s).

### ❌ A miss on the way

The first version of "do not wait for a late plan" dropped finished work when two frames came close together: 240 Hz went from 19 % to 33 % bad steps. Found by measuring every rate alone, not in the candidate.

### 🔧 The measuring tool was wrong

The replay tool loaded the memory a recording starts with into the GPU, but not into the CPU copy that textures are recognised by. All textures of the same size looked the same to it: walls wore the sky, sparks were boxes. Both ways of drawing did it alike, so every comparison still passed. Seen by looking at the pictures, fixed, and all 41 recordings measured again with the right textures. The numbers here are the new ones.

### ✅ New planner (`ts2gs_interp2.h`)

One map of the camera for the whole building, exact in depth, taken from at least four fixed corners; weapons and moving parts follow their own corners. Weapons, walls and cuts no longer fall apart for a single picture.

### ✅ Exact depth, targets and blending

Depth range 0 to 1 (`glClipControl`): every one of the 16.7 million GS depth steps counts, before it was every 128th. Targets hold 8 bits per channel, colour times alpha is cut off like on the GS, targets are loaded by drawing instead of image stores. All ten story levels are at most 0.29 % of the pixels off the exact reference (anisotropic filter off), one match scene with many layers of smoke 1.1 %.

### 📊 Steam Deck, 2x, 60 limit off, same routes, two runs each

| Scene | 1.5.5 | 1.6.5 | 1.6.6 |
|---|---|---|---|
| Bot match | 105 | 162 | **207** |
| Chicago | 114 | 171 | **226** |
| Siberia | 127 | 127 | **196** |

### ⏳ Open

- The planner needs 7 to 9 ms per frame in Chicago on the Steam Deck, longer outdoors: Siberia runs mostly without in-between pictures at 90 Hz.
- GTX 1050: too slow for in-between pictures in a bot match, they pause there.

---

## 21 Dec 2026

<img src="img/scoreboard-2026-12-21.svg" width="100%" alt="Scoreboard 20-21 Dec 2026: wins, fixes, misses, open bugs">

### 🚀 Released: Crystal Cut 1.6.4 and 1.6.5

Two releases in two days, both driven by the first wave of Nvidia and Windows AMD players. 1.6.5 shipped after the full package test (35 of 35, 61.7 fps), update paths from 1.6.4 and 1.5.5 with saves kept, the PAL setup, and the launcher update downloaded back from the release (5006 files, 0 missing, 0 hash mismatches).

### ✅ Nvidia: specialised shaders off

**Problem.** Nvidia players reported low frame rates and freezes; a GTX 1050 laptop became our Nvidia test station.

**Measured.** Menu at 2x: with specialised shaders 18 fps and freezes of up to 6 s (the driver compiles on the draw), without them 22 fps and no freezes (**+22 %**). 1x vs 2x in the menu: 35 vs 23 fps, GPU-bound (80 to 95 % load). An RTX 3070 on Windows showed 23 to 26 fps with them on.

**Result.** Specialised shaders run on Mesa drivers only (Linux AMD and Intel, Steam Deck), where they win (PC -19 %, Deck 2x -14 %). `TS2_GS_HWSPEC=1` forces them on anywhere.

### ✅ Frame fetch strips and the copy path

Non-overlapping strips now share one draw (`TS2_GS_STRIPBATCH`, default on): pixel identical on AMD, 0.00 % difference in 10 shots. On Nvidia (by `GL_VENDOR`) the strips read from a copy of the touched boxes (`glCopyImageSubData`) and the trailing texture barrier is skipped (`TS2_GS_FBCOPY`). Forced on AMD in the Chicago scope: 8239 runs from the copy, picture 0.00 % different at both scope shots, 61.0 vs 61.2 fps over 169 s. Still to measure on real Nvidia hardware, where a player saw the scope fall from 60 to 11 fps.

### ✅ AMD on Windows: crash at the first picture

**Problem.** An RX 7900 XTX on Windows built shaders for over an hour, then crashed (player log through RecompLauncher).

**Found.** The Windows exe was rebuilt with the same toolchain and switches as the player's setup, plus a pdb. The crash address maps to a memcpy in `GSGpuBackend::Present`, reached from the presentation latch: the picture rows were copied with the picture size alone, never checked against the bytes actually read back.

**Proven.** A test-only switch handed `Present` a 4 KB picture followed by a page that faults, the way the driver did. Old code: crash in the crash handler, no picture. New code: 5 frames skipped, **59.93 fps**, normal screenshots.

### ✅ 16:9 scope sides on the GPU

The Vintage Rifle scope is 3D geometry, not a HUD sprite, so the sides showed level strips in 16:9. The scope ring's span is recorded per frame and a small compute pass blacks the columns outside it before the picture leaves the GPU, also on the zero copy path Linux uses. Two attempts on the CPU had no effect (the picture never passes the CPU on Linux), the first GPU mapping cut the ring (640 vs 512 units), a 1.5 unit margin removed the last seam.

### ❌ Compiling specialised shaders in batches

16 shaders handed to the driver at once (`TS2_GS_HWSPEC_BATCH`): 17 of 82 ready after 2 minutes on AMD, one at a time 19 of 82. Stays at 1.

### 🟡 Open

- GTX 1050 at 2x in matches: 2 to 4 fps, the compute raster needs ~270 ms per frame for feedback draws. 1x runs at 60.
- Intel HD 630: unplayable.
- Copy path on real Nvidia hardware.

---

## 20 Dec 2026

### 🚀 Released: Crystal Cut 1.6

Crystal Engine is the only renderer of the [1.6 release](https://github.com/Destinity13/TimeSplitters-2-Native-Recomp-Windows-Linux-SteamDeck/releases/tag/v1.6.0) (latest, launcher update for everyone). The full package test ran on exactly the released Linux package: 35 of 35, every resolution 1x to 4x on OpenGL and Vulkan output at 61.7 fps with 100 % of the picture visible, 144 Hz on both, effects, Online+, MapMaker. The Steam Deck run of the release package is still open (the Deck was offline during the release, it follows).

### 🔍 Micro stutter: not the renderer

**Problem.** After Beta 2g players reported a choppy mouse and stutter.

**Measured.** Siberia story route, slow frames = game frames that needed 2 or more VBlanks. Turning renderer parts off one at a time (job 5037): base 9.1 %, without the hardware path 8.9 %, without frame fetch 7.8 %, without specialised shaders 7.8 %, without late display lists 7.5 %, and the old PCSX2 GS 7.6 %. The renderer was ruled out.

**Bisect over runtime builds** (job 5038, PCSX2 GS, FOV 60):

| Build | 1150 | 1225 | 1231 | 1232 | **1233** | 1235 | 1243 | 1262 |
|---|---|---|---|---|---|---|---|---|
| Slow frames | 0.1 % | 0.1 % | 0.1 % | 0.1 % | **5.9 %** | 5.9 % | 6.4 % | 5.7 % |

Build 1233 added a checkpoint fast path: timers, interrupts and thread switches could arrive up to a batch late and the game missed its VBlank. **Off by default** (job 5041, current build): on 376 of 5011 frames slow = 7.5 %, off 4 of 4783 = **0.1 %**, also 0.1 % at FOV 110.

### ❌ FOV: scaling the portal test

**Problem.** At FOV 110 rocks and walls go missing in Siberia. The room visibility (bgPortalCalcPos 0x2614F8) converts the room's screen rectangle with the screen info's 60 degree projection scale.

**Tried.** Scaling the screen halves by tan(30)/tan(fov/2) while the portal functions run (Steam Deck jobs 0134, 0136, same route with and without): it closed one gap in the rocks and removed most of the Siberia dam in another spot. A "draw everything" reference by shrinking the halves did not work either: the room rectangles collapse and whole rooms disappear.

**Result.** Off. The FOV slider is held back for 1.6.0 (fixed at 60, an old saved value is ignored). Next: read the clip rectangles the renderer gets per room instead of guessing at the scale.

### 🧩 Smaller things in the release

- One-time notice on the first start of 1.6 about the new renderer (closes with Enter or A, or after 40 s).
- Fit any screen (21:9, 32:9 without bars) held back after graphics errors and mouse problems on a 32:9 screen; a saved fit mode becomes 16:9.

---

## 19 Dec 2026

### 🚀 Specialised shaders, part 2: key memory and a warm-up draw (Steam Deck)

**Problem.** On the Deck the variants almost never arrived (job 0130): a fresh variant takes about **18 s** to compile there, the compiler thread ran at low priority next to the game on 4 cores, and only 9 of about 25 were ready in a whole match, under 1 % of the draws used one. And every variant that did arrive caused a **0.2-0.7 s hitch** at its first draw, because the driver builds the final GPU code for the real draw state only then, on the drawing thread.

**Change.**
1. The compiler thread runs at normal priority.
2. Key memory: every variant key the game needs is written to a small file (`~/.cache/ts2-recomp/hwspec_keys.txt`). At the next start all of them are queued at once, during menus and loading, so a match has them from its first frame. From the driver's shader cache a variant then takes **22 ms** (median) instead of 18 s.
3. Warm-up draw: the compiler thread draws each new program once into a tiny target with the same formats (RGBA16F colour, 32-bit float depth, with and without blending). The buffers are zero, so nothing is drawn, but the driver's final compile happens on that thread.

**Measured.** Steam Deck, deathmatch 2x (jobs 0131, 0132):

| | Off | On | Change |
|---|---|---|---|
| GPU draw time (2 runs) | 71,840 / 72,416 ms | 61,773 / 62,042 ms | **-14 %** |
| Lowest fps (2 runs) | 36.0 / 37.7 | 43.7 / 45.6 | **+21 %** |
| Hitches >100 ms in a match while compiling fresh | 1 + 1 (no warm-up) | 0 + 0 (warm-up) | |

PC at 4x, same build: GPU draw time **20,126 > 16,219 ms (-19.4 %)**, 99.999 % of the draws with their variant, longest frame gap 20 ms while compiling fresh. At 3x on the Deck there was no gain yet (105,322 vs 108,706 ms); that is still open.

### 🐧 Black screen on Linux without libshaderc

A player on Ubuntu 26.04 with an RX 580 got a black screen: the bridge opens its window through Vulkan, and PCSX2's Vulkan device needs `libshaderc_shared.so.1` at run time, which that system did not have (`Failed to load shaderc ... Failed to create GS device`). The engine now checks for it before the start and opens the window through OpenGL when it is missing. Checked with a real window and the library hidden: OpenGL window, 61 pictures per second, 0 repeated.

### ❌ Hardware interpolation: no gain, off

The fragment shader reads the triangle's corners from a buffer for every pixel. Letting the rasterizer interpolate the weights, colour, fog, UV and S/T/Q instead (noperspective varyings, boxes and footprint once per triangle) changed nothing measurable: PC 4x -0.6 %, Deck 2x +2 %, Deck 3x -5 % with 7 % noise between identical runs. The reads come from cache and are not the brake. Kept as a research switch (`TS2_GS_HWVARY=1`), off by default.

### ❌ Radar parts scaled back at wide FOV: off

At FOV 110 the scale-back pushed the 3D HUD parts near the ammo display out of their block (moved packets 1,264 > 114). Off by default (`TS2_RADAR_FOV=1` for research). The oval radar pulse ring it was meant for also shows at FOV 60, so it has another cause.

### 🚀 Specialised draw shaders, compiled on their own thread (`TS2_GS_HWSPEC=1`, default)

**Problem.** On the Steam Deck the GPU is the limit, and two thirds of its draw time went into texture reads (job 0120: texture reads off = draw time -66 %). The texture filter was not the cause (job 0121: anisotropic and trilinear off changed the draw time by 1-2 %), nor the size of the upscaled copies (-8 %). One single path held it: switching off the upscaled-copy path alone cut the draw time by 32 % (job 0122), the other three texture paths by 1-2 % each. The fragment shader was one big shader for every case (points, lines, sprites, triangles, every texture path, every mode), so the compiler had to keep registers for all of them, few pixel groups fit on the GPU at once, and every texture fetch waited on memory with nothing to hide it.

**Change.** Like PCSX2's hardware renderer: one shader variant per draw state. The mode bits of the state (primitive kinds in the draw, texture format and function, filter, wrap mode, alpha test and fail mode, fog, which texture path) become constants, the compiler drops everything the state cannot reach. Addresses, sizes, colours and the alpha reference stay read from the state buffer, so a level needs only a few dozen variants (38 in a full deathmatch).

**First try missed.** Compiling the variants on the drawing thread took the 4x deathmatch from **61.7 to 38.5 fps**: the driver compiles only the back end in the background, reading the large source still happens on the calling thread. Now a second OpenGL context that shares objects with the renderer's (EGL on Linux, WGL on Windows) lives on its own low-priority thread, compiles and links there, and hands over finished programs. The drawing thread never compiles. Until a variant is ready the generic shader draws, so the picture is the same from the first frame. No second context = generic shader only.

**Measured.** PC, deathmatch, same build, on vs off:

| | Off | On | Change |
|---|---|---|---|
| GPU draw time, 4x (2 runs) | 20,094 ms | 17,845 / 17,810 ms | **-11.3 %** |
| GPU draw time, 2x | 5,559 ms | 5,116 ms | **-8.0 %** |
| fps, 4x | 61.72 | 61.60 / 61.65 | same |
| Draws with a variant, 4x | | 99 % | 38 made, 0 failed |

At 2x only 64 % of the draws had their variant yet, because everything was compiled fresh in that run; the driver's shader cache keeps them for the next start. Same frames on and off: same picture, differences only in animated parts (scrolling digits, radar pulse).

Steam Deck, deathmatch at 2x, same build, on vs off (job 0128):

| | Off | On | Change |
|---|---|---|---|
| GPU draw time, run 1 | 73,804 ms | 68,183 ms | **-7.6 %** |
| GPU draw time, run 2 | 74,011 ms | 69,405 ms | **-6.2 %** |
| Lowest fps, run 1 | 37.2 | 46.1 | +24 % |

At 3x on the Deck only 9 of 23 variants were ready within the run: the compiler thread is slow there on a first start without a shader cache, so there was no gain yet. Honest verdict: a solid step, no hitches, but not the big jump. The bigger brake stays: the fragment shader still reads every triangle's data from memory per pixel instead of letting the hardware interpolate it. That is the next big rebuild.

### 🎯 Field of view up to 120, weapon at its normal size

The rifle and other weapons were sometimes tiny or stretched at a wide field of view. The weapon matrix is double-buffered and read by the VU1 thread later than the camera hook ran, so restoring it after the draw raced with that thread. The scaled matrix is now kept and marked, so it is never scaled twice. FOV 120: rifle right in **9 of 9** frames (old code: stretched in 2 of 9). The menu slider is back on, range 60-120; online co-op keeps 60 for everyone.

### 🎯 Display sync was off in every release, now really on

The port has a "sync to host refresh rate" like PCSX2: with V-Sync the game's VBlank follows the display, so no frame is shown twice or dropped every few seconds. Two bugs kept it off for every player:

1. The launcher sets `PS2X_VBLANK_AUTO=1` (the game picks NTSC 59.94 / PAL 50 itself), and that switch turned the host sync off completely. Now the game's own rate is the base and the display's multiple replaces it.
2. The native Wayland window never reported the display's refresh rate (it said 0 Hz). The bridge now asks SDL for the current mode of the display the window is on.

Whole multiples count too: on a 240 Hz screen every game frame stays exactly 4 refreshes (240 / 4), on 120 Hz exactly 2. Measured on a KDE Wayland desktop with a 240 Hz screen: before `display reported 0.000 Hz -> own clock`, after `display reported 239.990 Hz -> VBlank synced 16667 us`. Lockstep co-op keeps the game's own rate on every PC. A start line in the log now always says which one is active.

### ❌ Stream ring: a fence bug, now off by default

The upload ring waited on the oldest fence instead of the newest one that overlaps, so under load a slot could be overwritten while the GPU still read it. Fixed, but the ring brought no measurable gain, so it is off by default (`TS2_GS_STREAM=1` turns it on).

### ❌ Misses tonight, written up

| Idea | Result |
|---|---|
| render-target textures read straight from the colour target | 0 uses in a match: kept, harmless, no gain |
| write pending drawing back before odd primitives | did not remove the garbage, sync time 5.9 > 14.1 s: off |
| split passes off on the Deck | 33 % slower |
| anisotropic / trilinear off on the Deck | 1-2 %: the filter is not the brake |

---

## 18 Dec 2026

### 🆚 Where we stand against the emulator (Steam Deck)

Same build, same deathmatch at 2x, our renderer against the PCSX2 GS that the port still carries as a hidden fallback (job 0116):

| | PCSX2 GS | Crystal Engine | |
|---|---|---|---|
| Average fps | 62.1 | **64.8** | +4 % |
| Lowest fps | 35.9 | **37.5** | +4 % |
| GPU busy | **19.1 %** | 48.4 % | about 2.5x the work |
| GPU power | **5.8 W** | 6.8 W | +17 % |

<img src="img/vs-pcsx2-steam-deck.svg" width="100%" alt="Crystal Engine vs PCSX2 GS on the Steam Deck">

On frame rate we are level with the emulator and slightly ahead, with our own renderer. On efficiency we are not there yet: the GPU works about 2.5 times as hard. The goal is half of PCSX2's GPU work, so this is the next big target. At 3x the PCSX2 GS capped itself at 2x, so there is no fair 3x comparison; ours runs a real 3x at 58.7 fps and 14.7 W.

### 🚀 Frame fetch: screen-effect strips drawn in hardware (`TS2_GS_HWFBFETCH=1`, default)

**Problem.** TS2 draws its screen effects as thin strips over the finished frame, and every strip reads exactly the pixel it is about to write. A GPU cannot normally sample the image it renders into, so each strip was cut out of the hardware pass ("split pass"): stop, write the target back to GS memory, draw the strip on the compute path, load the result back, go on. Tens of thousands of times per match. On the Steam Deck this was the real brake at 3x.

**Change.** The strip is drawn by the hardware path itself and reads the colour target as its texture behind a texture barrier, one strip per draw, the way PCSX2's hardware renderer handles "texture is the frame". Split passes, odd primitives and depth reloads drop to zero.

**Measured.** Steam Deck, deathmatch, same build, on vs off:

| | Off | On | Change |
|---|---|---|---|
| Average fps, 3x (2 runs) | 25.2 / 27.1 | 63.7 / 58.8 | **+130 %** |
| Lowest fps, 3x | 20.5 / 17.7 | 28.0 / 29.4 | **+50 %** |
| Windows below 58 fps, 3x | 10 of 10 | 1-2 of 10 | |
| Average fps, 2x | 47.2 | 68.8 | **+46 %** |

<img src="img/frame-fetch-steam-deck.svg" width="100%" alt="Frame fetch on the Steam Deck">

PC at 4x (2 runs each): total GPU time **-23 %**, sync 5,834 > 2,074 ms (**-64 %**), compute detours 2,844 > 0 ms, split passes 1,126 > 0.

**Checked.** Same frame on and off: identical apart from bot movement. It also removes a 1x bug: garbage blocks at the radar, ammo digits and health arc came from the split passes, and with no split passes they are gone (3 of 3 pictures clean). The test window is uncapped, so averages above 60 are possible there; in the game the frame rate is capped at 60.

### ✅ Steam Deck check of the GPU work

Same build, old switches against new, deathmatch on the Deck (job 0113):

| | Old | New | Change |
|---|---|---|---|
| GPU drawing time, 2x (2 runs) | 87,106 / 84,274 ms | 74,803 / 73,185 ms | **-13.6 %** |
| GPU drawing time, 3x | 141,516 ms | 110,184 ms | **-22.1 %** |
| Lowest fps, 3x | 23.5 | 28.3 | **+20 %** |
| Longest hitch, 3x | 210 ms | 113 ms | **-46 %** |

<img src="img/steam-deck-gpu-chunks.svg" width="100%" alt="Steam Deck GPU work, old vs new">

### ❌ Depth copy removed: small gain only

Every fragment wrote an R32F depth copy next to the real depth buffer. The resolve now reads the depth buffer itself. Picture bit-identical (0.0 % pixels differ at the same frame), drawing time at 4x **-2.6 %**. Kept, but not the bandwidth win it looked like on paper.

### ❌ Split passes off: worse on the Deck

On the PC at 4x, switching split passes off cut sync time by 66 %. On the Deck the game ran **33 % slower** at 2x (62.8 > 41.8 fps) and 21 % slower at 3x, because the compute work it adds is not in the GPU timers. Lesson: the PC timers alone are not enough; every GPU decision gets a Deck run.

### ❌ Write-back before odd primitives: no fix, much slower

An attempt to fix garbage blocks at 1x by writing pending drawing back before each odd primitive did not remove them and raised sync time at 4x from 5.9 to 14.1 s. Switched off again the same evening.

### ✅ GPU textures for region-clamp sampling (`TS2_GS_HWREGCLAMP=1`, default)

**Problem.** At 4x, 70 % of the GPU drawing time went into texture reads (with texture reads switched off for research, drawing time fell from 26,200 to 7,870 ms). Most of those reads did not use a real GPU texture. They went through the hand-written path that reads decoded texels from a buffer, which skips the texture units and their cache. Textures in GS "region clamp" mode (wrap mode 2) were always sent down that path.

**Change.** Region clamp is a clamp to a texel box, so the shader can clamp the coordinate to that box and then sample a normal GPU texture. The ones using mode 2 now take the texture path. Texture runs served from GPU textures went from 209,000 to 400,000 over the same route.

**Measured.** PC, deathmatch at 4x, GPU timer queries summed over the same 120 s route:

| | Draw time | Change |
|---|---|---|
| Before | 26,200 ms | |
| Region clamp, run 1 | 20,567 ms | **-21.5 %** |
| Region clamp, run 2 | 20,649 ms | **-21.2 %** |

<img src="img/gpu-draw-4x.svg" width="100%" alt="GPU drawing time at 4x, step by step">

**Checked.** In-match pictures at 4x side by side: wall textures, weapons, radar and HUD look the same, no seams or edge lines.

**What is left.** With the region-clamp textures on GPU, switching off the remaining hand-read path saves only 1 %. Real GPU-texture reads are 32 % of drawing time. The other ~68 % is fixed cost per pixel and does not shrink when shading is switched off, so the next target is render-target bandwidth: today every pixel writes 64-bit colour (RGBA16F, needed for PS2 alpha up to 2.0) plus a 32-bit depth copy.

### ❌ Hardware anisotropic filtering (`TS2_GS_HWANISO`): no gain

Replacing the shader's own anisotropic tap loop with the GPU's built-in anisotropic sampling measured 25,944 ms against 26,200 ms, which is inside run-to-run noise. Most texture reads were not on GPU textures yet, so this change barely ran. It stays on (same picture, simpler shader) and gets measured again now that most reads are on GPU textures.

### ✅ Streaming upload ring (`TS2_GS_STREAM=1`, default)

Primitive and state uploads now go into a persistently mapped 48 MB + 8 MB ring with one fence per pass, instead of re-specifying a buffer each flush. GS-thread work per 1,000 primitives: 0.271 to 0.239 ms (**-12 %**), flush time **-24 %**.

### 📊 GPU load at 4x vs PCSX2

<img src="img/gpu-vs-pcsx2-4x.svg" width="100%" alt="GPU load at 4x: Crystal Engine vs PCSX2">

Two days ago our renderer kept the GPU 51 % busy at 4x, PCSX2's hardware renderer 2.5 %. After early-Z and the buffer fixes it is 18 %. That is a 7x gap, down from 20x, and closing it is the main GPU goal.

### ✅ Early-Z on the hardware path (`TS2_GS_HWZ=2`)

**Problem.** The fragment shader wrote `gl_FragDepth` for every pixel, and it computed that depth in double precision. Writing depth in the fragment shader switches off the GPU's early depth test, so every hidden pixel was still fully shaded. Doubles run at 1/16 speed on the Steam Deck's GPU and at 1/64 on consumer RTX 30 cards.

**Change.** Depth now comes from the vertex stage. The GS interpolates depth linearly in screen space with no perspective, and so does `gl_Position.z` with `w = 1`, so the result is the same rule. The fragment shader no longer touches depth, and the GPU drops covered pixels before shading them.

**Measured.** Steam Deck, deathmatch at 2x, 2 to 3 runs per variant:

| | Before | Early-Z | Change |
|---|---|---|---|
| Average fps | 58.0 | 59.4 | **+2.4 %** |
| Worst moment | 31.5 fps | 40.3 fps | **+28 %** |
| Seconds below 58 fps per run | 12.5 | 2.3 | **-82 %** |
| GPU draw time | 100 | 86 | **-14 %** |
| Average fps at 3x | 38.7 | 41.8 | **+8 %** |

<img src="img/early-z-steam-deck.svg" width="100%" alt="Early-Z on the Steam Deck">

**Checked.** Six in-game pictures in the middle of a match: walls hide what is behind them, weapons stay in front, bullet holes on walls (two surfaces at the same depth, the hardest case for this change) draw correctly. It ships as a switch first and becomes the default after the full test.

### ❌ Lazy tile binning: no real gain, switched off again

**Idea.** The pass builder sorted every primitive into 16x16 tiles while it was submitted. On the hardware path almost every pass is drawn whole by the GPU, so those tile lists were thrown away unread. The new way counts tiles only when a pass really goes to the compute path (`TS2_GS_LAZYBIN=1`).

**Correction, said openly.** The first numbers in this log (-3 % submit) came from a run that, as the pictures showed later, never left the profile name menu: a direct level start without a saved profile. Measured again in a real deathmatch (PC, 2x, 2 runs each way, numbers per primitive because every run sees a different scene): the binning phase **-20 %**, primitive setup **unchanged**. The runs with it also showed fewer primitives on both the PC and the Steam Deck, which is not understood, so it is **off by default** until it is. Lessons: profile functions before estimating from phase timers, and look at the pictures of every measuring run.

### 🔍 Where the renderer thread spends a frame (Steam Deck)

<img src="img/gs-thread-steam-deck.svg" width="100%" alt="Renderer thread time per frame on the Steam Deck">

About 6 ms of a 16.7 ms frame. Primitive setup is the largest part (~61 %), then one GS download per frame that the game asks for (~17 %). Those two are the next targets on the CPU side, and a function-level profile is running to split them further.

### ✅ A build box on the Steam Deck

The Deck can now build and test on its own while the main PC is busy:

1. A container brings `cmake`, `make` and `python`; the **compiler is the Zig toolchain that ships in the player package**, targeting glibc 2.31.
2. The renderer runtime is built for the Deck's CPU tier (AVX2).
3. The package's own setup script relinks the game against it: **28 seconds**.

That is exactly the path a player's setup takes, so every Deck test is also a test of the setup itself.

### ❌ What did not work today

- **A plain container build for the Deck.** It built fine, but the binary asked for glibc 2.43 and SteamOS has an older one. Fixed by building with the package's Zig instead (above).
- **EE clock scaling.** More guest cycles per frame did not help anything; at 130 % it was slower. Kept at 100 %.
- **Chasing the wrong counter.** "Frames drawn" counts VBlanks with real drawing work, not the frame rate, and slow pad reads near the VBlank edge are read-time jitter, not dropped frames. The visible frame rate was 59.9 in every match. Documented so nobody chases them again.

### ✅ Issue #61: black wedges in the 16:9 sky, found and fixed

Players reported black wedges in the sky (Mexican Mission, and others) and coloured noise at the right picture edge. It took a test bench first: the deathmatch never shows the same view twice, so the free camera flies above the level and looks up, 60-80 sky pictures per run, and a script counts the black share of the upper sky area.

What it was **not**, each ruled out by measurement:

| Suspect | Result |
|---|---|
| hardware path | wedges on the compute path too |
| upscaling | wedges at 1x too |
| fast VU1 floats | wedges with exact FMAC too |
| corners behind the camera | 0 of 44 million textured triangles |
| corners wrapping the 16-bit GS range | 0 of 50 million triangles |
| the 15 aspect words of the 16:9 patch | all at the game's value: still 6.9 % |

What it **was**: switching off the port's HUD squeeze removed them (7.7 % > 1.8 %), and inside it the **radar rule**. It moves the 3D parts of the arcade radar to the screen edge together with the 2D HUD. The sky and parts of the floor are also drawn without a depth test, and pieces that happened to lie near the rank, radar or ammo display were squeezed with it. The log of all 400 moved packets showed the difference: every wrong one was cut at the picture edge by the game, the radar's own parts never touch it. The rule now ignores packets that touch the edge (`TS2_RADAR_RAND=0` = old rule).

<img src="img/sky-wedges-61.svg" width="100%" alt="Black share of the 16:9 sky before and after the fix">

The coloured noise around the radar and at the right edge came from the same rule and is gone too.

---

## 17 Dec 2026

### ✅ Picture ring one frame behind for real

The finished picture is now really picked up one frame late, so the renderer thread never waits for the GPU. Steam Deck at 1x: **54.6 > 59.9 fps** average, worst moments **32 > 58 fps**, seconds below 58 fps **18 of 61 > 0 of 50**, GPU load **-25 %**, power **8.0 > 6.4 W**. PC: wait per frame **4.2 > 0 ms** at 6x, CPU time **-26 %**.

### ✅ No repeated frames on the copy path

Menus hand over two pictures per frame, each taking two ring slots, so four slots wrapped around and dropped pending pictures: every second menu frame was a repeat on Windows. Eight slots: **17 of 40 > 0 of 40** repeated frames.

### ✅ No double precision in the sync shader

Consumer RTX cards run doubles at 1/64 speed. Depth stays exact: 24-bit depth fits a float.

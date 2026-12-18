<div align="center">

# 💎 Crystal Engine · Engineering Log

**Every change, measured. Wins, misses and open bugs, all of them.**

[Back to the README](../README.md)

</div>

How to read this log: each entry says what was tried, how it was measured and what came out. A change only counts as a win when the numbers say so, and the switch to turn it off stays in the build (`TS2_GS_*`), so anyone can check it.

<img src="img/scoreboard-2026-12-18.svg" width="100%" alt="Scoreboard 17-18 Dec 2026: wins, misses, open bugs">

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

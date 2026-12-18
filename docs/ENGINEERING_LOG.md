<div align="center">

# 💎 Crystal Engine · Engineering Log

**Every change, measured. Wins, misses and open bugs, all of them.**

[Back to the README](../README.md)

</div>

How to read this log: each entry says what was tried, how it was measured and what came out. A change only counts as a win when the numbers say so, and the switch to turn it off stays in the build (`TS2_GS_*`), so anyone can check it.

<img src="img/scoreboard-2026-12-18.svg" width="100%" alt="Scoreboard 17-18 Dec 2026: wins, misses, open bugs">

---

## 18 Dec 2026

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

### 🟡 Lazy tile binning: a small win, not the big one

**Idea.** The pass builder sorted every primitive into 16x16 tiles while it was submitted. On the hardware path almost every pass is drawn whole by the GPU, so those tile lists were thrown away unread. Now tiles are counted only when a pass really goes to the compute path (`TS2_GS_LAZYBIN=0` restores the old way).

**Measured.** PC, same level and route, 2 runs each way: the binning phase **-15 %**, primitive setup **-3 %**, renderer thread **-1 %**. It stays in because it costs nothing, but the earlier estimate was too optimistic: the timer around "binning" also covered storing the primitive itself. Lesson written down: profile functions before estimating from phase timers.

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

### 🔴 Open: black wedges and hard boxes in the sky

Reproduced on the Steam Deck in Mexican Mission, looking up: large black wedge shapes, hard-edged bright and dark boxes over the sky, thin seams along the skybox edges at 3x.

What we know so far:

- **Not the hardware path:** the compute path shows the wedges too.
- **Not upscaling:** they are there at 1x.
- They change shape from run to run and can reach the bottom of the screen, which points at huge triangles whose corners are converted wrongly, or at the sun glare being computed from wrong data.
- Next: VU1 transform and clipping (fast vs exact float, recompiled vs interpreted), then the per-frame GS download the game uses.

---

## 17 Dec 2026

### ✅ Picture ring one frame behind for real

The finished picture is now really picked up one frame late, so the renderer thread never waits for the GPU. Steam Deck at 1x: **54.6 > 59.9 fps** average, worst moments **32 > 58 fps**, seconds below 58 fps **18 of 61 > 0 of 50**, GPU load **-25 %**, power **8.0 > 6.4 W**. PC: wait per frame **4.2 > 0 ms** at 6x, CPU time **-26 %**.

### ✅ No repeated frames on the copy path

Menus hand over two pictures per frame, each taking two ring slots, so four slots wrapped around and dropped pending pictures: every second menu frame was a repeat on Windows. Eight slots: **17 of 40 > 0 of 40** repeated frames.

### ✅ No double precision in the sync shader

Consumer RTX cards run doubles at 1/64 speed. Depth stays exact: 24-bit depth fits a float.

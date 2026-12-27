# NVIDIA DLAA and DLSS

The game can use NVIDIA DLSS in two ways, on an **NVIDIA RTX** graphics card (20-series or newer) with a current driver:

- **DLAA**: anti-aliasing at the game's own resolution. OpenGL and Native Vulkan.
- **DLSS upscaling**: the 3D picture is drawn smaller and DLSS makes the full-size one. Native Vulkan only.

Both are off by default. DLAA, or DLSS at the Native quality, gives the best picture; upscaling trades detail for speed.

## Turning it on (players)

On the Play screen: **Graphics → NVIDIA DLAA anti-aliasing → GET**.

- GET downloads NVIDIA's DLSS file, `nvngx_dlss.dll` (59 MB), from NVIDIA's own GitHub repository
  (https://github.com/NVIDIA/DLSS, version **310.9.16**), checks it against its SHA-256 and puts it next to
  `Metroid Dread.exe`. DLAA then switches on by itself and applies at the next start.
- **Pressing GET means you accept NVIDIA's licence for that file.** READ opens it
  (https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt).
- After that the row is a normal on/off switch. In `Metroid Dread.ini` it is `dlss=1` / `dlss=0`.

**DLSS upscaling:** Display → Upscaling → **NVIDIA DLSS**, then the upscaling quality: Native (full size, the same as DLAA),
Ultra quality (1.3x), Quality (1.5x), Balanced (1.7x) or Performance (2x smaller per side). It needs the Native Vulkan
renderer and the same file from NVIDIA (GET, on the same page). In `Metroid Dread.ini`: `upscaler=dlss` and
`upscale_quality=native|ultra|quality|balanced|performance`. The picture is enlarged to the **Internal resolution**; the
HUD, text and menus are always drawn at that full size. DLSS then does the anti-aliasing too: TAA and DLAA aren't used
next to it. The in-game menu changes the quality at once; the first switch to DLSS takes a restart, unless DLAA was on.
With OpenGL, or where DLSS can't run, FSR 1 does the upscaling.

NVIDIA's file is not part of the release or this repository: it only comes to your PC from NVIDIA, when you ask for it.
To remove it, delete `nvngx_dlss.dll` from the game folder.

If you prefer to get the file yourself: download https://github.com/NVIDIA/DLSS, take
`lib\Windows_x86_64\rel\nvngx_dlss.dll` (the **`rel`** one; the `dev` one draws debug text over the picture) and copy it
next to `Metroid Dread.exe`.

## Checking that it works

`Metroid Dread.log` in the game folder shows, near the start:

```
dlss: NGX up; DLSS available
```

## Troubleshooting

| what you see | why |
|---|---|
| no DLAA row on the Play screen | not an NVIDIA RTX card, the renderer is "Vulkan output" (use OpenGL or Native Vulkan), or Linux (not available there) |
| "Download failed" | no internet connection, or GitHub could not be reached: try again |
| "does not match NVIDIA's file" | the download was damaged or changed: nothing was installed; try again |
| the log says NGX or DLSS is not available | not an RTX card, or the NVIDIA driver is too old: update it |
| debug text over the picture | a `dev` copy of `nvngx_dlss.dll` was put there by hand: use GET or the `rel` one |
| lower FPS than without DLAA | expected: DLAA costs GPU time, see below |
| about half the FPS with DLAA or DLSS | the NVIDIA App may be forcing a heavier model on every game: Graphics > Global Settings > DLSS Override - Model Presets; take the override off there or for this game, see below |
| DLSS is picked but the log has no `dlss:` lines | the renderer is OpenGL, or the game wasn't restarted: FSR 1 does the upscaling |

## What it costs

NVIDIA's network runs once per frame, and its time grows with the size of the full picture. Measured on an RTX 5070:

| internal resolution | NVIDIA's network | the rest (motion vectors, copying) | TAA instead |
|---|---|---|---|
| 3200x1800 (16:9 at 2x) | 2.0 ms per frame | 0.2 ms | 0.45 ms |
| 5040x2160 (21:9 at 3x) | 2.7 ms per frame | 0.3 ms | 0.85 ms |

At 165 FPS a frame has 6 ms, at 240 FPS 4.2 ms. The first column is NVIDIA's own and the same in every game at that size; a
lower internal resolution is what makes it cheaper.

**Which of NVIDIA's models runs matters most.** The game leaves the choice to NVIDIA's file, which takes model K. The NVIDIA App
can force another one on every game ([DLSS overrides](https://www.nvidia.com/en-us/geforce/news/nvidia-app-global-dlss-overrides-rtx-40-series-smooth-motion/),
Graphics > Global Settings > DLSS Override - Model Presets), and the newer ones are much heavier. At 5040x2160 on the same card:

| model | NVIDIA's network | highest frame rate with DLAA |
|---|---|---|
| F (older) | 1.2 ms | over 165 FPS |
| K (this file's choice) | 2.7 ms | over 165 FPS |
| M | 10.7 ms | 72 FPS |
| L | 14.1 ms | 58 FPS |

**DLSS upscaling** makes the 3D picture cheaper to draw, but the network still makes the full-size picture (2.65 ms above), and this
game's 3D picture takes only 1 to 2 ms on a fast card. There it is about as fast as DLAA and slower than no DLSS at all; it helps
where drawing the scene is what takes long.


## How it works (for developers)

The code (`runtime/dlss_gl.c` for OpenGL, `runtime/snxvk/src_new/nx/gpu/vk/dlss.c` for Native Vulkan) loads NVIDIA's
NGX core from the graphics driver at run time (found through the registry) and calls it through declarations of its own;
no NVIDIA SDK code or header is compiled in, and NVIDIA's files are never bundled. The download is in
`runtime/dread_ui/fe_sys.cpp` (`dlss_get_start`: pinned URL + SHA-256). The scene is handed to DLSS before the game's
bloom and post effects; motion vectors come from replaying the game's depth-prepass draws with this and last frame's
positions; the camera jitter is a Halton(2,3) sequence. With upscaling the scene's targets are drawn small and the scene target
changes to a full-size image after DLSS (as with FSR 3, `fsr.c`), and the scene's textures use the detail levels of the full size.
NGX's calls are packets of the renderer's recording thread. `SWR_VK_GPU_PROFILE=1` writes the GPU time of each part to
the log; `SWR_DLSS_PRESET=N` picks one of NVIDIA's models (tests). Without `nvngx_dlss.dll`, or on other GPUs, the game runs
without it.

`SWR_NO_DLSS=1` for `work-profiler/build_snxvk2.py` still builds the renderer without any NGX code (Linux always does).

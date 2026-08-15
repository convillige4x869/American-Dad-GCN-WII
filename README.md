# American Dad Intro Speedrun — Wii/GameCube Port

Native C++ homebrew port for Wii and GameCube. The program uses GX graphics,
libpng, asndlib, and a four-frame RGB565 prefetch ring buffer so video reads do
not block rendering. It runs at the console's 60 Hz display rate while keeping
the source video's timing.

There is no Python or Pygame dependency at runtime.

## Requirements

- devkitPro with devkitPPC and the Wii/GameCube libogc libraries
- Python 3 with the asset-preparation packages in `tools/requirements.txt`

## Prepare assets

The Wii cannot decode the source video directly. On a development computer,
install the preparation dependencies and run:

```powershell
python -m pip install -r tools/requirements.txt
python tools/extract_video_frames.py
```

This generates ten PNG frame-part directories, the packed RGB565 stream split into
`video_frames.rgb565.part000` and later parts, and RGB565 copies of the glitch
frames in `assets/`. The PNG folders contain at most 100 complete frames each.
Each RGB565 stream part contains 64 complete frames and stays
below GitHub's normal 100 MiB per-file limit. The split stream parts and small
glitch RGB565 files can be committed; the generated PNG video directory is
ignored because it is only a fallback.

## Build

From the devkitPro MSYS2 shell:

```sh
make
```

The output is `AmericanDadIntro.dol`. Use `make clean` to remove generated
native build output.

## Dolphin or SD-card layout

The virtual SD-card root must contain:

```text
apps/AmericanDadIntro/boot.dol
apps/AmericanDadIntro/American Dad Intro Audio.wav
apps/AmericanDadIntro/assets/
apps/AmericanDadIntro/video_frames/part*/
apps/AmericanDadIntro/video_frames.rgb565.part*
```

Copy the contents of the generated asset folders together with the built DOL
into that app directory. The RGB565 files are preferred; PNG files remain as a
fallback.

## Controls

- Wii Remote A / GameCube A: start or restart from the menu; hold during a run to perform glitches
- Wii Remote Plus / GameCube Start: restart the current run
- Wii Remote Home / GameCube B: quit

The floor, newspaper, family, and car glitch timing, frame cycling, thresholds,
audio seeks, timer, restart behavior, and completion screen are implemented in
`source/main.cpp`.

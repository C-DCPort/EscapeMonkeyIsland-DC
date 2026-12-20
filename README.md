# Escape from Monkey Island — Dreamcast port

*[Version française](README.fr.md)*

An unofficial homebrew port of LucasArts' **Escape from Monkey Island** (2000) to the Sega Dreamcast.
The whole game is playable, from the first act to the end credits, on real hardware and in emulators (Flycast).

It is built on ScummVM's `grim` engine (formerly ResidualVM) and KallistiOS, with:
- a native PowerVR renderer (3D sets and characters, lighting, shadows, VQ-compressed textures);
- MPEG-1 full-screen cutscenes, re-encoded for the console;
- saves on the VMU;
- hardware (AICA) voices and ADPCM music;
- Monkey Kombat with the hint screen from the PlayStation 2 version;
- menus in the language of your copy of the game.

**No game data is included or distributed.** You need your own original copy of the game (PC, and optionally
PS2) to build the disc image.

This is a fan project, not affiliated with or endorsed by LucasArts, Disney or the ScummVM team.
Escape from Monkey Island © 2000 LucasArts.

---

## What you need

### Game data

| Source | Required? | Used for |
|---|---|---|
| **PC version**, CD1 + CD2 (disc images or copies of the discs) | **Yes** | Everything: scripts, sets, models, voices, music, cutscenes |
| **Official PC update 1.1** for your language (`MonkeyUpdate.exe` for English, `MonkeyUpdate_FRA.exe`, `_DEU`, `_ITA`, `_ESN`… for other languages, as ScummVM expects) | **Yes** | Translated texts and script fixes (`i9n.m4b`, `patch.m4b`) |
| **PS2 version** (disc image), **same language as the PC version** | Recommended | Cutscene **sound** (without it cutscenes are silent), 16-bit backgrounds (sharper), subtitle font, PS2 "Press Start" and save screens, Monkey Kombat hint screen, VMU warning screen |

The game language (texts, voices, port menus) follows the PC data. A French PS2 disc gives the most 16-bit
backgrounds (208, against 150 for the English European disc); the cutscene sound comes from the PS2 disc, so use the
same language as your PC copy.

### Tools (Linux, or WSL2 on Windows)

- `sudo apt install build-essential git python3 zlib1g-dev ffmpeg genisoimage`
- **KallistiOS** and its SH4 toolchain, installed in `/opt/toolchains/dc` (see the
  [KallistiOS documentation](https://github.com/KallistiOS/KallistiOS)). Tested with KOS 2.3.0 (git `368a2eb`) and
  `sh-elf-gcc` 15.2. The build looks for `/opt/toolchains/dc/kos/environ.sh`, `$KOS_BASE/environ.sh` or
  `~/kos/environ.sh`, or takes the path as first argument.
- **zlib from kos-ports**: `cd /opt/toolchains/dc/kos-ports/zlib && make install`
- **libkosfat** (KallistiOS addon, built with KOS).
- **[mkdcdisc](https://gitlab.com/simulant/mkdcdisc)** in your `PATH`, to write the `.cdi` image.
- About 10 GB of free disk space. Python scripts only use the standard library; a few small C helpers are compiled
  on the fly with `gcc`.

---

## Folder layout

Everything lives side by side in one folder (any name, here `EMI-DC`):

```
EMI-DC/
├── src/            this repository
├── data/           files of the PC CDs (step 2)
├── emi_pc/         the game folder used by the build (step 2)
├── data_ps2/       optional: files from the PS2 disc (step 3)
├── <name> PS2.iso  optional: PS2 disc image (step 3)
└── scummvm_null/   ScummVM sources and a desktop build (created by step 1)
```

All commands below are run from `EMI-DC/`.

## 1. ScummVM sources

```sh
git clone https://github.com/C-DCPort/EscapeMonkeyIsland-DC.git src
src/tools/build_null.sh
```

`build_null.sh` clones ScummVM at commit `502dc22` into `scummvm_null/src`, applies the port's patch
(`src/patches/scummvm-emi-dreamcast.patch`), then builds a desktop version of the engine without a window (`scummvm_null/build/scummvm`). The Dreamcast build
uses those patched sources; the desktop build is used for step 2. First run: 5 to 15 minutes.

## 2. PC data

```sh
# copy both CDs into data/ (CD2 over CD1)
python3 src/tools/emi_iso.py extract data "CD1.iso" "CD2.iso"
# game folder: links to data/Monkey4/MonkeyData and local.m4b
src/tools/prep_pc.sh "$PWD/data" "$PWD/emi_pc"
# official 1.1 update for your language, then extract its files next to the game
cp /path/to/MonkeyUpdate_XXX.exe emi_pc/
EMI_DIRECT="$PWD/emi_pc" EMI_DUMP_UPDATE="$PWD/emi_pc" scummvm_null/build/scummvm
# ScummVM's script fixes for EMI
cp scummvm_null/src/dists/engine-data/monkey4-patch.m4b emi_pc/
# music: MP3 -> ADPCM for the sound chip (writes Textures/dcmus)
python3 src/tools/emi_music.py emi_pc
# cutscenes: Bink -> MPEG-1 in four sizes (writes Movies/*.mpg; takes a while)
src/tools/emi_mpeg.sh emi_pc/Movies all
```

If you already have the game installed, you can give `prep_pc.sh` the folder that contains `Monkey4/` instead of
extracting the CDs.

## 3. PS2 data (recommended)

```sh
# cutscene sound: one .dca file per video, next to the PC videos
python3 src/tools/emi_pss.py dca "Escape from Monkey Island PS2.iso" emi_pc/Movies
```

Then copy at least `ARTALL.M4B`, `ARTMEL.M4B`, `ARTMON.M4B` and `LOCAL.M4B` from the root of the PS2 disc into
`data_ps2/`. You can also copy the whole disc. The build finds `data_ps2/` and any `*PS2*.iso` placed in `EMI-DC/`;
`EMI_PS2_DIR=<iso or folder>` and `EMI_PS2_LOCAL=<LOCAL.M4B>` override the search, and `EMI_PS2_DIR=0` disables it.
Without PS2 data the game still works: silent cutscenes, PC backgrounds, fonts and screens.

## 4. Build the Dreamcast disc

```sh
cd src
dc/emi/build.sh
```

The script compiles `emi.elf`, prepares the disc contents (packed archives, VQ textures, Dreamcast scripts) and
writes `emi.cdi` (about 1.5 GB). The first build takes a long time (full ScummVM compile and data conversion); later
builds only redo what changed.

Where the files go:
- when the repository is on a Windows drive under WSL (`/mnt/c`, `/mnt/e`…), work files and `emi.cdi` go to
  `~/emi-dc-build` (much faster); otherwise to `dc/emi/`. `EMI_WORK=<folder>` and `EMI_CDI=<file>` choose another place;
- `EMI_CDI_COPY=<file>` also copies the finished image somewhere (for example onto your Windows drive);
- `ISO=<folder>` also writes `emi.iso` (same contents) into that folder.

Useful options:
- `EMI_DATA=<folder>`: game folder if it is not `EMI-DC/emi_pc`;
- `EMI_DEV=1`: smaller test disc (no high-quality music, no Windows files), quicker to write;
- `EMI_SHADOWS=1`: character shadows on at start-up (L + R + Up toggles them in game);
- `EMI_LOG_LIVE=1`: log sent live to the serial port (otherwise kept in memory and sent with L + R + Y);
- the header of `dc/emi/build.sh` lists the others.

## 5. Play

- **Flycast**: open `emi.cdi`.
- **Real Dreamcast**: the image is too big for a CD-R. Use an optical drive emulator (GDEMU, MODE…) with the `.cdi`,
  or DreamShell's ISO loader with `emi.iso`.
- A VMU is needed to save (one game takes about 48 blocks). The start-up screen warns you if there is not enough room.

Controls: stick or D-pad to move, A use/talk, B pick up, X examine, Y inventory, R run, L next object, Start menu.
The in-game help (Start > Help) shows them all.

---

## Repository contents

- `dc/emi/`: Dreamcast build script and port code (KOS backend, VMU saves, MPEG player, memory, sound);
- `dc/gfx_pvr/`: PowerVR renderer for the `grim` engine;
- `dc/lua/dc_menu.lua`: Dreamcast menus and game fixes, added to `monkey4-patch.m4b`;
- `patches/scummvm-emi-dreamcast.patch`: every change to ScummVM, as one patch against commit `502dc22`;
- `tools/`: preparation of the ScummVM sources and data conversion (archives, music, videos, textures, PS2 assets).

## License

GPL v3 or later (see [LICENSE](LICENSE)), like ScummVM, from which most of the engine code is derived.
Third-party code in `dc/third_party/` keeps its own license: pl_mpeg (MIT, Dominic Szablewski), sh4zam (MIT),
minimp3 (CC0) and the LZMA SDK (public domain, Igor Pavlov).

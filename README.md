# Rumble Racing for PSP

Unofficial port of **Rumble Racing** (PS2, 2001) to the PSP. It runs natively on the console, without an emulator, and you build it from
your own disc.

**This repository does not contain the game.** There is no executable, music, disc image or ready-made `EBOOT.PBP` here. The program in
this repository reads your disc and builds your copy on your computer.

[![Get it on PSPStore](https://pspstore.baboonlabs.io/badge.svg)](https://pspstore.baboonlabs.io/app/rumble-racing-psp)

## What you need

- A **PSP-2000 or later** with custom firmware. The PSP-1000 does not have enough memory. Tested on a PSP-2000 with ARK (6.61).
- About 600 MB free on the Memory Stick.
- Your **Rumble Racing disc, USA version (SLUS-20174)**, as `.iso`, `.bin` or `.cue`. Other versions will not work.
- 64-bit Windows (tested on Windows 11) or Linux.

## How to build it

### Windows

1. Download **Source code (zip)** from the [latest release](https://github.com/psp-ports-lab/rumble-psp/releases/latest) and unzip it.
2. Open `Build Rumble.bat`.
3. Choose your disc image and the folder where you want the result.
4. Copy the `RUMBLEPSP` folder to `PSP/GAME` on your Memory Stick.

The first run downloads about 190 MB of tools to `C:\rumble-psp-build` and needs about 1.5 GB free. The versions are pinned and every
download is verified. Nothing is installed on Windows, and you can delete that folder when you are done.

### Linux or WSL

With Python 3.11 or later, Pillow and [PSPDEV](https://github.com/pspdev/pspdev):

```bash
python3 psp/tools/build.py "Rumble Racing.cue" output --pspdev /usr/local/pspdev
```

The game videos are included only if you have `ffmpeg` installed. If something fails, look at `build_log.txt` in the work folder.

The `RUMBLEPSP` folder contains parts of your disc: **do not share it**.

## Is it safe?

All the code is here and you can read it before running it. There is no `.exe` in the repository; the ones it uses (Python and the
compiler) are downloaded from their public pages.

- `Build Rumble.bat` only opens `psp/windows/setup.ps1`, which downloads the tools and runs `psp/tools/build.py`.
- Downloads come from python.org, PyPI and GitHub. Each one is checked against a fixed SHA-256 hash and discarded if it does not match.
- It does not ask for administrator rights, install anything or send any data. Your disc never leaves your computer.
- Windows may show a blue warning (SmartScreen) because the `.bat` comes from the internet and is not signed.
- Download it only from this repository. If someone gives you a ready-made `EBOOT.PBP`, it did not come from here.

## Language

The game starts in **English**. To play in Spanish, go to **Game Options > Language** and press left or right. Your choice is saved.

## Controls

| Button | Racing | Menus |
|---|---|---|
| Analog stick or D-pad left/right | Steer | Move |
| Cross | Accelerate | Accept |
| Square | Brake and reverse | Depends on the screen |
| Circle | Handbrake | Depends on the screen |
| Triangle | Power-up 2 | Back |
| L | Power-up 1 | Previous group |
| R | Stunt: hold it in the air and press a direction | Next group |
| D-pad up | Tap to change the camera, hold for the horn | Move |
| D-pad down | Look back | Move |
| Select | Reset the car | |
| Start | Pause | |
| L + R + Select | Show or hide the FPS | Same |
| L + Select | Save a screenshot to `capturas/` | Same |

This is configuration 1. In configuration 2, L is stunt and R is power-up 1; in configuration 3, Triangle is stunt and R is power-up 2.

## What works

- All 16 tracks, power-ups, stunts, music and sound effects. Every track was tested in PPSSPP and five on the console.
- English and Spanish.
- Progress saves by itself in the menus (`guardado.bin`, with a backup in `guardado.bak`).
- Cars, tracks and cups unlock as you play, like in the original. If you want everything open from the start, create `opciones.txt` next
  to `EBOOT.PBP` with the line `unlock=all`. It becomes part of your save, so back up `guardado.bin` first.

## What is missing

- **Speed:** the goal is a steady 30 FPS. On a PSP-2000, True Grits, the heaviest track measured, averages 30 FPS with short drops to 24.
  JT2 stays at 30 and DA1 never went below 28. Other tracks and PSP models have not been measured with this version.
- The first moment of each race still has a short hitch.
- Sleep mode during a race has not been tested on a console. If the game freezes after waking up or when it reaches the first menu,
  delete `rumble_me.prx` from the game folder: it runs without it, a bit slower.
- Odd sound was heard once during a race and has not come back. If it happens to you, send your `log.txt`.
- "2 Players" does not work: it asks for a second controller.
- A championship in progress is not saved, same as in the original.

## How to help

You do not need to be a programmer: play and send your logs. **Issues > New issue** has one form for bugs and another to tell us how fast
it runs on your PSP. Programmers can send a pull request. Everything is explained in [CONTRIBUTING.md](CONTRIBUTING.md).

Attach logs only (`log.txt`, `log_previous.txt`, `crash.log`): the other files in the folder contain parts of the game.

## How it is made

It is based on the public decompilation
[ChrisCoy/rumble-racing-ps2-decomp](https://github.com/ChrisCoy/rumble-racing-ps2-decomp), which is downloaded separately when you build.
This repository has what makes it run on the PSP: graphics, sound, controls, saving and the build tools. Details are in
[docs/TECHNICAL.md](docs/TECHNICAL.md). Code comments and most log messages are in Spanish.

## License and notice

The code in this repository is under the [MIT](LICENSE) license. The Media Engine boot code is based on work by mcidclan,
also MIT (notice in `psp/me`). That license does not cover the game or the decompilation, which are not
included and belong to their owners.

Rumble Racing and its trademarks belong to Electronic Arts. This project is not affiliated with or endorsed by Electronic Arts or Sony. It
is free, it is not sold and it does not accept donations.

Ready-made builds, disc images and links to them are not shared here, and will be removed from Issues. If you own rights to something in
this repository and want it taken down, open an Issue and it will be handled.

This link is dead, snapshot, https://web.archive.org/web/20261220095355/https://github.com/ChrisCoy/rumble-racing-ps2-decomp

working on implementing the new updated repository listed in first link here 
https://github.com/psp-ports-lab/rumble-psp/issues/2#issuecomment-8232236922

# How to help

*Issues and pull requests in Spanish are welcome too. También puedes escribir en español.*

## Sending logs (no programming needed)

The game writes down what happens by itself. The files are in `PSP/GAME/RUMBLEPSP` on your Memory Stick:

| File | What it has |
|---|---|
| `log.txt` | The last time you opened the game: version, FPS per track and warnings |
| `log_previous.txt` | The time before that. If the game crashed and you opened it again, this is the one we need |
| `crash.log` | Where it failed, if it crashed |
| `build_log.txt` | From the builder, in `C:\rumble-psp-build`, if the build failed |

1. Connect the PSP over USB and copy those files to your computer.
2. On GitHub, go to **Issues > New issue** and choose **Bug** or **Performance**.
3. Drag the files into the form.

The logs do not contain your name or account data: only the firmware version, the battery and what the game did. They are plain text, so
you can read them before uploading; anything you attach is public.

**Never upload** `EBOOT.PBP`, `SLUS_201.74`, `disc.iso`, `pantallas*.bin`, the videos or the whole folder. They contain parts of the game
and the Issue would be deleted.

## Sending code

1. Fork the repository and use one branch per change.
2. To compile, use the builder or the steps in [docs/TECHNICAL.md](docs/TECHNICAL.md), which also explains how to debug.
3. Test at least one full race. For speed changes, measure on a real PSP: PPSSPP does not reproduce its timings.
   `python3 psp/tools/fps_summary.py log.txt` prints the FPS per track.
4. Run `python3 psp/tools/check_repo.py`, which looks for files that must not be in the repository. GitHub runs it too.
5. Open the pull request and tell us what you tested.

Rules:

- Nothing from the game: no executables, images, sound or original texts.
- Do not copy code from the decompilation. Fixes to its sources go as replacements in `psp/tools/build_game.py`, or rewritten in your own
  words in `psp/src/`.
- If you bring code from another project, its license must be compatible with MIT and you must give credit.
- Small changes about a single topic get reviewed faster.

## Where to start

- General speed, especially with eight cars on screen.
- The stutter at the start of each race.
- Translations to other languages: Spanish is in `psp/src/textos_es.inc`.

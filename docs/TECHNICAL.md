# Technical notes

How the port works and how to compile it by hand. To build your copy and play, the [README](../README.md) is enough.

Code comments, log messages and some file names are in Spanish. A short glossary: `guardado` save, `opciones` options, `capturas`
screenshots, `pantallas` screens, `cuadro` frame, `espera` wait, `fallo` failure, `caja` (black) box, `pista` track, `lógica` logic,
`dibujo` drawing.

## Phases

| Phase | What | Status |
|---|---|---|
| 0 | Set up the repo and read the decompilation | Done |
| 1 | Compile the decompilation for PS2 and test it in PCSX2 | Compiles and boots in PCSX2 up to the menu |
| 2 | Compile the game logic (`src/game`) for PSP with graphics and audio stubs | Done |
| 3 | Rewrite graphics (GU), audio and file reading for PSP | Done; some tracks still need more speed |
| 4 | Build everything from your own disc | Done (`psp/tools/build.py`) |

## Layout

- `decomp/`: clone of the decompilation, with its own git. Not part of this repo.
- `psp/compat/ps2types.h`: replaces the decompilation's base header when compiling for PSP.
- `psp/tools/build_game.py`: compiles the decompilation sources with psp-gcc and classifies the errors.
- `psp/tools/link_game.py`: generates stubs, data symbols and the function table, and builds `EBOOT.PBP`.
- `psp/src/`: PSP platform layer (startup, ELF loader, log, graphics, sound).
- `psp/tools/build.py` and `psp/windows/`: the builder for players.

## Requirements

- WSL with Ubuntu (native Windows has no gcc or make).
- ps2dev v2.0.0 toolchain (`mips64r5900el-ps2-elf-gcc`), from the official release at github.com/ps2dev/ps2dev.
- Python 3.11 or later with a venv (`capstone`, `pyelftools`).
- PCSX2 to test on a computer.
- Your dump of Rumble Racing USA as `.bin`/`.cue`.

## Compiling the decompilation (phase 1)

1. Clone the decompilation into `decomp/` and copy it to the WSL disk (`/root/rumble-decomp`). The ps2dev `ld` breaks if the path has
   spaces, and on the WSL disk it compiles in 10 s instead of 35 s.
2. Extract `SLUS_201.74` from your disc and check its SHA-256:
   `e3c2c19b5fdeeac9fb1f5a9b893346e7892e564796fa2f74fc40ae17a8ade594`.
3. Copy `config.example.toml` to `config.toml` and set your paths (ELF, gcc, `.bin`).
4. `functions_csv` is not optional: `ps2tr/binary.py` requires it. Generate it from `symbols/function_map.csv` with the columns
   `Name,Start,End` (End = address + size).
5. From WSL, inside the copy:

```bash
~/venvs/rumble/bin/python tools/build_full_elf.py               # work/SLUS_201.74.full
~/venvs/rumble/bin/python tools/readable.py verify --all --full
~/venvs/rumble/bin/python tools/build_iso.py --no-build --output <folder>/RumbleRacing_recomp.iso
```

6. Open the ISO in PCSX2.

### Phase 1 results

- All 2,172 functions compile without errors. The ELF links and its heap starts at `0x00340000`.
- `verify --all`: 2,169 of 2,172 objects match the baseline. The 3 that do not (`game_mode_init`, `frontend_init_screens`,
  `fx_burst_update`) are behavior fixes made by the author in the last 2 commits without regenerating the baseline.
- With revision `314021a` of the decompilation, the whole ELF is byte-for-byte identical to the baseline.
- Two ISOs are built: one from HEAD and a fallback from `314021a`.
- Test in PCSX2 2.8.2 (portable, USA BIOS from your console): the HEAD ISO loads the recompiled ELF, runs at 60 FPS and reaches the main
  menu. A full race with a controller has not been tested.

## Compiling for PSP (phase 2)

Requires PSPSDK (official release from github.com/pspdev/pspdev) in `/usr/local/pspdev` inside WSL.

```bash
export PATH=/usr/local/pspdev/bin:$PATH
python3 psp/tools/build_game.py --decomp /root/rumble-decomp --out /root/rpb \
    --dirs src/game,src/engine/core,src/engine/math,src/engine/resource,src/engine/graphics,src/engine/stream,src/engine/platform/cdrom,src/engine/platform/pad,src/engine/audio
python3 psp/tools/link_game.py --decomp /root/rumble-decomp --out /root/rpb   # /root/rpb/gen/EBOOT.PBP
```

Variables: `PSP_TRACE` controls the function trace. By default it keeps the last 16 in a ring (almost free), `1` also logs the first two
entries to each function and `0` removes it. `PSP_OPT` changes the optimization level (`-O2`).

### Diagnostics

- A watchdog thread writes the frame, the stubs and the loading state to `log.txt` every 10 s. If the frame stops advancing, it dumps the
  last functions in the ring and the state of the game thread.
- Every `while` checks the clock: if a wait takes more than 2 seconds without the frame advancing, the log gives function and line
  (`[espera] audio_submit_cmd_buffer:35 no termina`) and the wait is cut. After 3 audio cuts the game goes on without sound.
- `g_watch` in `main.c` lists game globals that are logged on load and in every watchdog line.
- `psp_fn_lookup` logs who asks for a code address that is not in the table.
- The log is written directly with `sceIo`, without newlib's `FILE`, so the watchdog can write even if the game hangs.

To test, copy `EBOOT.PBP` and `SLUS_201.74` from your disc to `ms0:/PSP/GAME/RUMBLEPSP/`. The port writes `log.txt` in that same folder.

No code from the decompilation is copied. `psp/compat/ps2types.h` replaces the helpers that use PS2 asm (`lq`/`sq`, COP0, VU0) with C, and
the mechanical fixes are applied in memory while compiling, also over a copy of `include/`:

- variables tied to PS2 registers;
- hand-written PS2 addresses. Data: always for 8 digits; 6-7 digits if it is not a round number. Code: start of a function, or code
  outside any known function (an unmapped callback); an address in the middle of a function (saved return) stays a number. Never on lines
  about sizes or next to bit operations (`flags |= 0x00100000` is a mask);
- every `while` gets the wait counter (see Diagnostics);
- raw `di`/`ei`/`sync` and COP0 reads (`heap_alloc` waited for a Status bit to drop: a hang);
- "opaque" stack frames (`__builtin_stack_address() + n`) become a static buffer per file;
- the PS2 scratchpad (`0x70000000`, 16 KB) becomes our own buffer;
- waits for the end of a DMA (`D_STAT`, `0x1000E010`) read a variable that always says "finished";
- the trace, if requested.

Files that write PS2 hardware registers (DMA, GS, VIF, IPU) or talk to the IOP (`sceSif*`, `sceSd*`, module loading) are not compiled and
stay as stubs, except those in `engine/audio` (see "Sound"). `psp/src/overrides.c` replaces specific functions of the decompilation with
our own versions, including the CD reader: `sceCd*` calls read an ISO 9660 image (`disc.iso`, 2048-byte sectors) next to the EBOOT.
`engine/platform/cdrom` and `engine/stream` run unchanged on top of that.

### How linking works

- The single segment of the original ELF (`0x00100000`–`0x0024B010`, 1.3 MB) is reserved as `ps2_image` and filled at startup from your
  `SLUS_201.74`. Each `D_XXXXXXXX` is a symbol inside that block.
- On load, the PS2 pointers stored in the data are translated (584 to data and 42 to functions). The 750 words that point to the middle
  of functions are `switch` tables from the original compiler and are left alone.
- Every function that is not compiled has a stub that logs its first calls and returns 0 (750 stubs). A table with the 2,171 functions
  translates PS2 addresses to PSP functions.
- A `D_` that is really code (a callback) becomes an alias of the function or a stub; it never points to the loaded PS2 MIPS code.
- PS2 code missing from the decompilation is rewritten in `psp/src` with the mark `/* ps2 0x001C0440 */` before the function: it enters
  the table with that address and the `D_` symbols pointing there become its aliases.
- `D_0000xxxx` are signed 16-bit offsets from `$gp` (`D_000099B8` is `gp - 0x6648`).

### Phase 2 status

- `src/game` and `engine/core`, `math`, `resource`, `graphics`, `stream`, `platform/cdrom` and `audio` compile (see "Sound"). `video`, the
  memory card and the pad stay as stubs.
- In PPSSPP, with `-O2` and no trace: it boots, reads the frontend stream (`FE2.TRK`) and `GLBLDATA.PS2` from the disc, loads textures,
  models and fonts, and stays stable in the main menu loop. At this point the screen was still black: rendering came in phase 3.
- The old "hang without a trace" was a set of hidden crashes: null pointers from stubs, the COP0 wait in `heap_alloc`, untranslated short
  addresses, a misplaced callback and overwritten stack frames. All fixed.

### Phase 3: graphics on PSP

The game builds each frame as a DMA chain to the PS2's VIF1. `psp/src/gs_psp.c` replaces `gs_ot_kick`: it walks the chain in software,
reads the VIF codes and passes the GIF packets (`DIRECT`) to a GS interpreter that draws with `sceGu`, scaling the PS2 frame (512x224, or
512x448 on loading screens) to 480x272. `SCISSOR_1` only clips.

`psp/src/vu1.c` is a VU1 interpreter in C: 16 KB data memory (`0x1100C000`) and microcode memory, the 66 opcodes the game uses (upper and
lower halves in parallel, Q and P latencies, MAC and clip flags with 4 instructions of delay, delay slot and E bit), and the VIF1 state
machine (`UNPACK` with masks and modes, `MPG`, `MSCAL`/`MSCNT`, double buffering with `BASE`/`OFFSET`). `XGKICK` passes GIF packets to the
same GS interpreter. The microcode (1,440 instructions, 19 programs) is uploaded from `0x001D8730`.

- Done: PSP screen, vblank pacing, GS primitives (points, lines, triangles, strips, fans, sprites), common alpha blending, VU1. The menu
  runs at 60 FPS (about 15,000 VU1 instructions per frame). In its first version the demo race ran at about 7 FPS in PPSSPP (about 110 VU1
  programs and 5,000 strips per frame).
- Textures: `psp/src/gs_mem.c` emulates the 4 MB of GS memory with the real order of pages, blocks and columns (CT32/24/16/16S, T8, T4,
  T8H, T4HL/HH), the transfers (`sceGsExecLoadImage`, IMAGE packets, local to local) and decodes TEX0 with its CLUT into cached PSP
  textures. PRMODE/PRMODECONT and both contexts are respected.
- The sceGu list (1 MB, which also stores vertices) is flushed mid-frame when it fills up: during races it went over 1 MB and overwrote
  the texture cache.
- What the 3D scene needed in order to show up (sky, track and textured terrain):
  - VU1's `vf0` is always (0,0,0,1); it was zero, so every `DIV Q, vf0w, …` gave 0 and vertices landed on (0,0).
  - The car-mounted camera (`0x0015A5F0`, not decompiled) is rewritten in `psp/src/overrides.c`. Without it the view matrix was zero.
  - Full GS blending, `(A-B)*C+D` with `FIX`, translated to `sceGuBlendFunc`.
  - `TEST` and `ZBUF` (Z and alpha tests) and `FRAME.FBMSK` with `sceGuPixelMask`. The game clears only the alpha channel with a
    full-screen black sprite; without the mask it covered everything.
- Physics: the car chassis, box-to-terrain collision, walls, ground height and `math_euler_to_matrix` compile. The decompilation passes
  VU0 registers from one function to another with asm (`lqc2`/`sqc2`/`qmfc2`/`qmtc2`); the `vu0_regs` transformation in `build_game.py`
  replaces them with a global bank, `psp_vu0_vf[32][4]`. That made the full track visible (stands, start line, lights).
- Speed (measured with the PSP clock in PPSSPP; in the same part of the race, from about 280 ms to about 55 ms per frame):
  - `psp/tools/vu1_recomp.py` translates the VU1 microcode to C at link time (`vu1_rec.inc`; it comes from the user's ELF and is not in
    the repo). Each instruction is a C block with fixed lanes and jumps are `goto`. A flow analysis keeps the MAC flags and the flag
    history only where an `FM*`/`FC*` instruction can read them. `vu1.c` uses it while the loaded microcode matches the compiled one;
    otherwise it falls back to the interpreter. `vu1_host -c` runs a dump with both and compares memory, registers and GIF output (the 18
    dumped programs match).
  - Paletted textures: indices are stored as PSP T8 (1 byte per pixel) with a separate palette. The PSP draws them with a CLUT; before,
    each texture was converted to RGBA and the 3 MB cache was flushed every frame.
  - Fast path for VIF `UNPACK` (no mask, contiguous writes).
  - CPU at 333 MHz (`scePowerSetClockFrequency`).
  - The recompiled VU1 keeps the VF, VI, ACC and Q/P registers in local variables (from about 100 to about 85 ns per instruction in
    PPSSPP) and does not saturate every lane.
  - Profile per VU1 program (`vu1 prog <pc>`: calls, instructions and ms per frame). In races, `0x2c3` (strips with perspective and
    clipping) was almost two thirds of VU1, so it was the first one moved to the GE.
  - Profile in the log every 120 frames: logic, DMA chain, VU1, GIF/GS, textures, GPU and vblank.
- Fix: `fix_pointers` (`main.c`) translated 7 VU1 microcode instructions that looked like addresses; it now skips that area (`0x1D8730`,
  724 quadwords).
- Fix: cars lost their wheels and disappeared. The game measures how long the frame takes and, if it is over budget, drops small objects
  and lowers detail; here it was always over. `build_game.py` caps that measurement and fixes the detail level: distant models switch to
  their simple version earlier and anything smaller than 1.5 pixels is dropped.
- Fix: beams of light across the screen (program `0x1b6`, flares). `WAITQ` and `DIV` did not stall the VU, so the upper half used the
  previous vertex's 1/w. Fixed in `vu1.c` and `vu1_recomp.py`.
- The heaviest VU1 programs (`0x2c3`, `0x285`, `0x080`, `0x108`, `0x167`, `0x1b6`) have their own C and VFPU version in
  `psp/src/vu1_native.inc`. Meshes go to the GE in indexed 3D mode: perspective-correct textures and less work per vertex. The other
  programs are still recompiled.
- Native programs read vertices straight from the chain packet without copying them to VU1 memory (deferred UNPACKs, `vu1.c`). The
  recompiler generates one function per program. `vu1_host -u` tests deferred UNPACKs.
- Mipmaps (`MIPTBP1`), minimap, smoke, flares and skid marks (packets the game builds in the scratchpad and sends over DMA channel 8).
- Car shadow: the silhouette is drawn to a 128x128 buffer behind the Z buffer and used as a texture.
- Menu images, thumbnails and loading screens: `psp/src/ipu.c` decodes the `ipum` format (intra MPEG-2), which the IPU handled on PS2.
  `psp/tools/ipu_host.c` tests it on a computer with a single file.
- Mismatched prototypes: some decompilation files declare as 64-bit a value that the real function handles as 32-bit. `build_game.py`
  fixes them (`proto_ret64`, `proto_str64`); they caused icons on top of texts.
- Static meshes (`psp/src/geo.inc`): the track, the scenery and the cars arrive every frame as the same VIF packets. When one has looked
  the same for 4 frames, it is converted in place to the PSP format, and from then on the GE transforms, lights and clips it. Of about
  40,000 vertices per frame, about 7,500 are left for the CPU (those crossing the edge of the drawing area, the car reflection and the
  effects). The `geo:` log line keeps count; linking with `GEO_CHECK=1` warns if the game writes to a converted mesh.
- VU1 respects pipeline data stalls (4 cycles): without them the car trail uses the previous division and looks like a lightning bolt.
  Lights, smoke, trails and moving textures have their own C version (`vu1_native.inc`). A program without its own function shows up in the
  log. `vu1_host -i` runs the interpreter.
- Wide sprites are split into 32-pixel strips so each one fits in the GE texture cache.
- The `partes:` log line breaks down the chain time: tags, VIF, VU1, GIF, meshes, state and clipping.
- Presentation (`psp/src/presenta.inc`): the CPU goes on with the logic of the next frame while the GE draws, and three buffers are shown
  from the vblank interrupt. Before freeing or rewriting memory the GE may be reading, it waits for it. `GE_ESPERA=1` returns to the
  previous mode, `GE_REVISA=1` warns if something changes while the GE reads it and `CUADRO_LENTO=20,45` simulates uneven frames.
- The GE list is written through the cache and flushed to memory when the GE is notified. Meshes go in groups with their commands already
  built inside the block. `psp/tools/orden.txt` (written by `orden.py`) and `calientes.txt` order the functions for the instruction cache.
- Profile-guided optimization (PGO): `psp/tools/pgo.zip` stores how many times each branch ran on six tracks, and GCC keeps together what
  always runs. Redo it with `PGO=gen` and `psp/tools/pgo.py`; `PGO=0` ignores it. It is best to redo `orden.txt` afterwards.
- The `cpu:` log line has the console's processor counters (read by `rumble_crash.prx`): what share of the cycles goes to waiting for
  memory, and how many code and data cache misses happen per second. Measured in races on a PSP-2000: between 54 and 63 % of the cycles
  are spent waiting for memory, so general speed gains come from touching less memory.
- Decoded textures go to free video memory first and to the 3 MB pool in RAM after that (`gs_mem.c`). What the GE reads from video memory
  does not compete with the CPU for the memory bus. With 2 MB there are only 80 KB left behind the three frame buffers; `rumble_vram.prx`
  (`psp/vram`) asks the kernel for the 4 MB that the PSP-2000 and later have, `vram_open` checks that the upper half is separate memory and
  not a mirror, and then 2,128 KB are free. A race uses 1.9 to 2.2 MB. When a scene finishes loading the cache is emptied, so the
  textures in use are the ones that get the video memory; after sleep mode it is requested and filled again. The log says `video: 4 MB` or
  `2 MB` at start-up, and `texmem:` how much is in use and how many textures were requested from each side. PPSSPP only has 2 MB, so the
  4 MB can only be tested on a console. Measured on a PSP-2000 in True Grits, 0.1.0 against
  0.1.2: 23.5 to 29.2 FPS on average, worst stretch 17.1 to 25.4, work per frame 42.5 to 28.9 ms, stall cycles per cache miss 135 to 95.
- Drawing code in internal memory (`psp/src/interna.c`). About a quarter of the CPU cycles in a race went to waiting for code to arrive
  from RAM. The PSP has 16 KB of internal memory (scratchpad, `0x00010000`) that needs neither the cache nor the bus, and it was free once
  the sound moved to the Media Engine. `link_game.py` puts the functions of `psp/tools/interna.txt` together, and when the Media Engine
  takes over they are copied there and every absolute jump to them is redirected. The originals stay in RAM and keep working, so a
  function pointer only loses speed. The game first times 512 instructions from both places and does nothing if the internal memory is
  slower; the result is in the `interna:` log line. `rumble_me.prx` puts the code back after sleep, before the game runs. In a crash log an
  `EPC` of `0x0001xxxx` is `psp_int_ini` plus the last four digits. `psp/tools/interna.py` chooses the functions with the traces of
  `orden.py`: in its simulation of races on four tracks, code misses drop from 20,900 to 8,700 per frame.
- New scenes (`HIDE_QW`, `geo.inc`): recognizing the static meshes takes two frames, and drawing those the slow way cost about 150 ms each
  on a console. When more than 5,000 new quadwords arrive in one frame and the previous one had almost no meshes (the race start), those two frames are not drawn and the
  previous picture stays on screen; the third comes out already converted.
- 0.1.4 on a PSP-2000 (one full race on JT2): the internal memory code was active (512 instructions take
  1570 ns from the cache and from there), 30 FPS in all 99 stretches (lowest 29.8), 17.7 ms of work per frame while driving. The race start
  had one frame of 114 ms and one of 67 ms. Sleep during a race is untested.
- Odd sound reported during a race with 0.1.4, not yet explained. The console log shows no cuts and no fallback to the CPU, and a recording
  of the same track in an emulator is clean. On the console both mixers had only been compared in the menu, with four voices and no reverb.
  `SND_DIAG=1` when linking compares them again during the race (`se compara otra vez`) and writes the last seconds of real output to
  `sonido/sNN.wav`, on its own and with every L + SELECT photo.
  Next session with that build, JT2 and SE1: the odd sound did not come back. Four comparisons during races with 17 to 34 voices and reverb
  modes 4, 5 and 7: equal, except one block with 59 samples off by at most 4 of 32,767. No clicks at block edges in the five recordings. The
  cause is still unknown. One difference to keep in mind: this build empties the decoded-sample cache at every comparison.
- 0.1.4 on SE1 (diagnostic build, 21 stretches): work per frame 27.2 -> 24.9 ms against 0.1.3, 30.3 FPS, worst stretch 24.3 (it was 23.0).
- 0.1.4 on DA1 (diagnostic build, 45 stretches): 30 FPS, 22.3 ms of work per frame, worst stretch 28.8. The two mixers matched in five
  comparisons and there were no cuts.
- The fine clock (`partes:`) only runs in one frame out of 30, so its reads cost about 0.04 ms per frame on average.
- PS2 numbers: its FPU has no infinity or NaN. `build_game.py` replaces every `div.s` and `sqrt.s` in the game with a version that has
  those limits, and `psp/src/finitos.c` logs divisions by zero (`finitos:`). If a physics body ends up with an invalid number, it returns
  to its last good position.
- GS MODULATE (texture x color / 0x80) is done by the GE by doubling the result, so colors above 0x80 are not lost.
- Deferred GS state: registers are only recorded and applied when drawing (`state_sync`). Resolved textures stay in a table (`g_bind`,
  `gs_mem.c`). With `GS_COUNT` set to 1 (`gs_psp.c`) a `cuenta:` line appears every 60 frames.
- GS alpha test with `AFAIL = FB_ONLY` (a transparent pixel is painted but does not write Z): two GE passes.
- 16-bit Z with 16 times more detail (`Z_GAIN`): before, close layers such as shadow, reflection and ground fought each other.
- Texts shaped like an address: `fix_pointers` took "%s!" for a PS2 pointer and crashed the game when scoring a stunt. It now skips them
  (`main.c`).
- Logic (`psp/src/logica.c`, `math_vfpu.c`): the heaviest race functions are rewritten, matrices go to the VFPU and variables that were
  registers become locals. `PSP_PERFIL=a,b` counts passes per block between those frames and `psp/tools/perfil.py` produces
  `calientes.txt`, which orders the link.
- Texts (`psp/src/texto.c`): each phrase is measured once and the packet is built directly at its destination. The disc is read in a
  separate thread.
- `AUTO_TRACE=1 link_game.py` logs what is drawn for each nearby car (`auto f…`) and the long thin triangles with the program that sends
  them (`gigante f…`).
- Fix: `track_collide_obb_terrain` read outside the collision grid when the car left it (garbage on PS2, a crash on PSP). `build_game.py`
  keeps the cells inside the grid.
- Drawings that use a framebuffer as a texture (`tbp < 0x1500`) are skipped: here the GS memory does not have the drawn frame and garbage
  appeared on top.
- Graphics diagnostics. During a race a full GS frame is dumped to `gsdump.bin`, next to the EBOOT; `psp/tools/gsdump.py` groups it by
  state (context, TEX0, ALPHA, TEST, ZBUF) with screen, z and color ranges. VU1 memory is also dumped on entry to each program
  (`vu1mem_XXX.bin`). `psp/tools/vu1_host.c` runs the same VU1 interpreter on a computer over that dump and traces registers and XGKICK.
- The sky is drawn with the same matrices in all its groups: with one offset per group, GE rounding left dots between them. On the tracks
  tested, the game used neither GS fog nor the `REGION` modes of `CLAMP`.
- Flares are drawn directly from the game's packet. 8 and 4-bit textures are reordered word by word. When the race starts or the camera
  jumps, the scene is converted over about three frames.
- Wall searches for cars and camera only read cells inside the map, and a camera with invalid numbers returns to its last good position
  (`finitos.c`). Linking with `NAN_PRUEBA=1` breaks cars and camera on purpose to test it.
- The clock of a power-up has room for 12 segments and sometimes the game asks for 13: on the PSP that overwrote the stack and crashed. It
  is capped at 12 (`overrides.c`).
- Linking with `AUTOPILOTO=1` (tests only): the AI drives and goes through tracks according to `piloto.txt`; options in
  `psp/src/piloto.c`.
- Pacing in the log: `ritmo` (FPS and frames over 33 ms every 300 race frames) and `lento` (breakdown of the frames over budget). In
  PPSSPP races run at 30 FPS.
- Still missing:
  - A stable 30 FPS. On a PSP-2000 with version 0.1.0: True Grits averages 23.5 FPS (minimum 17.1), Car Go 28.5 (14.9) and DA3 30.6
    (28.5).
  - The start of the race decodes many textures in one frame.
  - The original memory card (progress is saved separately, see "Saving").
  - Stretches with a lot of scenery draw up to 72,000 vertices and FPS drop by half there.
  - Effects that read the previous frame as a texture, and the shadows of track objects.

## Sound

- The audio module on the disc (`MODULES/AUDIO.IRX`) is loaded from the user's `disc.iso` and its MIPS code runs directly on the PSP,
  inside a minimal IOP (`psp/src/snd_irx.c`). It decides banks, priorities, engines, music and voice.
- `snd_spu.c` acts as the SPU2: ADPCM voices with envelopes, mixed at 22050 Hz and upsampled to 44100. `snd_psp.c` has the mixer thread
  and the SIF functions the game uses.
- The module works at about 60 frames per second even when the game is slow: the mixer thread gives it its own frames and interpolates
  cars and cameras. Without that, engine pitch jumped with every game frame.
- Low-pitched voices go through a filter equivalent to the SPU2's; with linear interpolation, idling engines buzzed. Decoded samples are
  kept in 832 KB of volatile memory.
- Linking with `SND_DUMP=1` records `sonido.raw` and `sonido.rec`, and `SND_LENTO=N` simulates a slow game. `snd_host` replays the
  recording on a computer.
- The original audio module takes voices away from a sound without telling it, and the owner reads address 0: RAM on PS2, an exception on
  PSP. It also starts notes on a voice it has already lost. `fix_module` (`snd_irx.c`) patches it in memory. If the module fails for
  another reason, that call is abandoned; after 4 failures in one minute the game goes on without sound. In `snd_host` it can be provoked
  with `SND_PRESION`, `SND_BAJAS`, `SND_ESTIRA`, `SND_ATRAPA` and `-DSND_ORIGINAL`. The mixer uses internal memory 0x11C00-0x13FFF.
- Reverb: the game sets one per track and zone (outdoor echo, stronger in tunnels and bridges). The echo runs at 22050 Hz and the room
  modes at 5512 Hz, inside the end of the SPU RAM, with no extra memory. Music stays dry, as on PS2. Linking with `SND_REVERB=0` removes it
  and `SND_REVERB=2` raises the room modes to 11025 Hz. The log records the mode and its cost per block.
- `snd_host` with `SND_REG=1` lists the SPU2 registers the module writes; `SND_PISTA` and `SND_ZONA` try other settings. The game does not
  use pitch modulation or noise.
- It uses the console's 4 MB of volatile memory. If the module, the memory or the channel is missing, the game goes on without sound.
- Since 0.1.3 the mixer runs on the Media Engine, the second processor. `rumble_me.prx` (`psp/me`, kernel) boots it with a function of the
  game once the first menu is up; the intro movies need Sony's own program there, and it does not come back until the game exits.
  - `psp/src/snd_me_core.c` compiles `snd_spu.c` a second time with its state, decoded samples and reverb in the 2 MB of memory private to
    that processor. `psp/src/snd_me.c` is the CPU side: every SPU2 order goes to the CPU copy and to a queue, and after each block the Media
    Engine returns what the audio module may ask for (envelope, position and end of each voice).
  - The first 400 blocks are mixed by both and compared sample by sample while the CPU's are played. If all match, the Media Engine takes
    over. Without the module, in an emulator, after a mismatch or 60 ms without an answer, the CPU mixes as before. After sleep it boots again.
  - The two processors do not see each other's caches: shared data is read uncached or flushed by hand, and `snd_me_core.c` must not have
    global variables.
  - `ME_HILO=1` when linking makes a CPU thread play the Media Engine, to test the queue in an emulator. `SND_ME=1 ./snd_host ...` does it on
    a PC. A recorded race comes out bit for bit the same as mixing on the CPU with the same decoded samples.
  - On a PSP-2000 the sound thread went from about 7.5 % to 1.1 % of the CPU. On SE1, work per frame went from 28.9 to 27.2 ms and the
    average from 29.2 to 29.5 FPS. MA1 runs at 30 FPS with 24.5 ms. Sleep during a race is not tested yet.
  - The boot steps come from [psp-media-engine-custom-core](https://github.com/mcidclan/psp-media-engine-custom-core) (mcidclan, MIT; notice in
    `psp/me`).
- Every 10 s the log records the mixing cost, voices, cuts and extra frames (`sonido:`).
- `psp/tools/snd_host.c` runs the same module on a computer and saves a WAV; usage is at the top of the file.

## Testing on a real PSP

You need a PSP with 64 MB (2000 or later) and custom firmware. Copy to `ms0:/PSP/GAME/RUMBLEPSP/`:

- `EBOOT.PBP`, generated by `link_game.py`;
- `SLUS_201.74`, the executable from your disc;
- `disc.iso`, your disc image with 2048-byte sectors;
- `rumble_crash.prx` (optional), also generated by `link_game.py`. If the game crashes, it leaves the instruction, the registers and the
  last functions in `crash.log`. To translate an `EPC`: base = `ps2_image` from the log minus the one from `psp-nm rumble.elf`, then
  `psp-addr2line -f -e rumble.elf <EPC - base>`.

- `rumble_vram.prx` (optional), also generated by `link_game.py`. It opens the 4 MB of video memory on a PSP-2000 or later. Without it the
  game runs with 2 MB. Its only custom firmware import is declared in `psp/vram/sysctrl.S`, because the Windows compiler (`pspdev-win` v2)
  has neither `systemctrl.h` nor `libpspsystemctrl_kernel.a`. The `.prx` is byte-for-byte the same as when linked with that library.
  The same goes for `kubridge.h`: declare the function where it is used and import it in `psp/src/kubridge.S`. After adding a header or
  library, run `psp/windows/setup.ps1` too: WSL has files that the Windows compiler lacks, which broke the Windows builder from 0.1.2 to 0.1.4.
- `rumble_me.prx` (optional), also generated by `link_game.py`. It moves the sound mixing to the Media Engine. Without it the CPU mixes.

To get an icon, background and music in the console menu, `psp/tools/caratula.py` builds them from the art on your disc (the music needs a
WAV from `snd_host` and [atracdenc](https://github.com/dcherednik/atracdenc)). Then link with `CARATULA=<folder>`:

```bash
python3 psp/tools/caratula.py disc.iso work/caratula --musica musica.wav --atracdenc atracdenc
CARATULA=$PWD/work/caratula python3 psp/tools/link_game.py ...
```

The screens that showed the PS2 controller show a PSP. Those images come from your disc and go next to the EBOOT:

```bash
python3 psp/tools/pantallas.py disc.iso pantallas.bin
python3 psp/tools/pantallas_es.py disc.iso pantallas_es.bin   # the same in Spanish
```

Without `pantallas.bin` the game works, but the loading tips show the original controller.

### Videos

The logo, the intro, the credits and the ending are MPEG-2, too heavy for the PSP's CPU. They are converted on your computer from your
disc and go next to the EBOOT:

```bash
python3 psp/tools/videos.py disc.iso videos   # needs ffmpeg and Pillow; about 91 MB
```

With `--solo EAGAMES,INTRO` you get only the startup ones (23 MB), and `--calidad` adjusts the size. `psp/src/video.c` plays them at 30 FPS
with the console's JPEG decoder and the original sound. START or Cross skips them. Without the `videos` folder the game starts without
them. Tested only in PPSSPP.

### Logs

`log.txt` stays in the same folder, and the one from the previous time in `log_previous.txt`. The first line has the version
(`psp/VERSION`), and `psp/tools/fps_summary.py log.txt` prints the FPS per track. It is saved every 2 seconds, so after a hang it shows
what happened almost to the end. At startup it records firmware, clock and memory. PPSSPP does not imitate everything: on the console the
port turns off FPU exceptions and flushes the cache before creating the `sceGu` list.

PPSSPP also lets through instructions that power off the console (an `mfc0` in `timer_init` killed the boot). `link_game.py` checks the
final code and rejects the EBOOT if any are left. To look for misaligned accesses, compile and link in another folder with
`PSP_OPT="-O2 -fsanitize=alignment"`: each place appears in the log as `DESALINEADO`.

The first time it opens on a console, the port causes an error on purpose to check that `crash.log` works (the game goes on and the log
says `la caja negra funciona`). It leaves `prueba_caja3.txt` and does not repeat it. The log records the FPS every 5 seconds (`fps:`).
Diagnostic variables for `link_game.py`: `GU_CHECK=1` checks the data the GE reads and `GE_SERIE=1` makes the CPU and the GE take turns.

The port saves an image to `capturas/` every 10 s (`aNN.bmp`, the last 60) and the screenshots you take with L + Select (`fNNN.bmp`). The
log records the frame of each one.

If the whole console freezes there is no `crash.log` and the end of `log.txt` is lost. That is what `caja.bin` is for: during races, every
second it stores frame, stage, VU1 program, last functions and battery. Read it with `psp/tools/caja.py caja.bin`. If a helper thread fails
(sound, disc, watchdog), it is recorded in `crash.log` and the game goes on without it.

The decompilation uses an empty `asm` to capture values the original read from a register without writing it. In the port they were
garbage that changed with every build (physics, collisions, HUD, particles): `build_game.py` sets them to 0 (`live_in`).

The controls are in the README.

### Language

The game is in English and Spanish. It starts in English, whatever the console language, and you change it in Game Options > Language; the
choice is stored in `opciones.txt` (`idioma=en` or `idioma=es`). The translations are in `psp/src/textos_es.inc`; `psp/src/idioma.c`
composes the accented letters the font lacks and discards a translation if its formats (`%s`, `%d`) do not match the original's.
`python3 psp/tools/idioma.py disc.iso SLUS_201.74` checks that none is missing and that they fit.

### Saving

Progress loads by itself when the game opens and saves by itself in the menus when something changes: records, unlocks, cups won, names,
options and buttons. A championship in progress is not kept, same as in the original. "Load and Save" works by hand.

- `guardado.bin` is the save and `guardado.bak` the previous version. If the first one is damaged, the backup is used.
- `opciones.txt` has the port's own options (`key=value`). Nothing is unlocked by default. `unlock=all` opens every car, track and cup when
  entering the menu (`todo=si` does the same); it becomes part of the save, so back up `guardado.bin` first.
- To start from zero, delete `guardado.bin`, `guardado.bak` and `guardado.tmp`. The code is in `psp/src/guardar.c`.

## Rules

- Releases: write `docs/releases/<version>.md`, then push the tag `v<version>`. `release.yml` publishes it, source code only.
- The repo is public and generic: no personal data and nobody's paths.
- No game files (ELF, ISO, BIN, CUE) or build output are committed.
- `config.toml` is in `.gitignore`.

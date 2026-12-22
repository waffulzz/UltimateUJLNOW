# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

**UltimateUJLNOW**: a static-recompilation port of the arcade game **Um Jammer Lammy NOW!** (NanaOn-Sha/Namco,
Namco System 12, MAME set `ujlnow`) to modern platforms. The arcade program is translated MIPS → C and compiled
against a hand-written System 12 hardware layer, with enhancements on top. Headline goals:

1. Higher internal resolution (beyond the board's native output).
2. Widescreen and ultrawide.
3. Console-style controller glyphs replacing the cabinet's button art.
4. Ports to multiple platforms (desktop first, like the sister project).

The control scheme matches the console game, except that the cabinet guitar's **J** and **C** buttons (Joe / Chin)
take the place of L and R. Glyph replacement and input mapping must keep that J/C ↔ L/R correspondence.

Status: playable in the desktop frontend `ujlnow` (OpenGL; high-resolution renderer up to 8x, widescreen) (attract, coin, title, mode select, Stage 1,
continue / game over), with XA music and the C352 sound effects from an emulated H8 sub-CPU. See
docs/ARCHITECTURE.md "Runtime and board HLE" and its to-do. No tests yet; when you add them, follow the
conventions of the sister project (below) unless there's a reason to differ.
`docs/ARCHITECTURE.md` is the running engineering notebook (board data map, addresses, to-do): read the relevant
section before touching a subsystem and add a note when you learn something non-obvious.

## Commands

The board ROMs are extracted (gitignored) to `roms/ujlnow/`, and one CloneCD image of the arcade CD to `roms/cd/`.

```bash
bash tools/prepare.sh                                           # extract ROM images, analyze, generate C into build/gen
cmake -S . -B build/cmake -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++   # SDL3: submodule third_party/SDL (-DUJL_SYSTEM_SDL=ON = the system's)
cmake --build build/cmake                                        # ujlnow (window) and ujlnow_probe (about 20 s)
build/cmake/ujlnow roms/ujlnow   # (no ROMDIR = the setup screen's files)                                   # play: 5 coin (2 per credit), Enter start, Q/W = J/C,
                                                                 # S X Z A = triangle circle cross square, F11 fullscreen,
                                                                 # F1/Esc settings (ujlnow.ini),
                                                                 # F2 VRAM viewer, F3 test switch (operator menu)
build/cmake/ujlnow_probe roms/ujlnow -t 15 -shot                 # headless run; shots in build/shots/tNNN.bmp
build/cmake/ujlnow_probe roms/ujlnow -t 60 -wav -press 20:coin -press 21:coin -press 26:start   # scripted input
python -I tools/h8dis.py roms/ujlnow/ul1vera.11s 100 40 --swap  # disassemble the sub-CPU (H8) program
python -I tools/romtool.py extract roms/ujlnow build/rom        # prog.bin, unpacked overlays ov/ovNN.bin, rom0/rom1.bin
python -I tools/romtool.py dis build/rom/prog.bin bfc00000 bfc2131c 64   # disassemble (image, load base, addr, count)
python -I tools/psxdisc.py ls "roms/cd/Samsung SH-224FB - CloneCD - UJL NOW - PLAYSTATION.img"
```

After changing gen.py, analyze.py, mips.py, seeds or overrides: `tools/prepare.sh`, then `python -I tools/ci_recomp_bundle.py pack` and commit
`ci/recomp.tar.gz` with it; the GitHub Actions builds (Windows, Linux, macOS, iOS; `ci/README.md`) reject a stale bundle.

Probe options: `-shot`, `-wav` (build/probe.wav), `-video SEC N` (build/video.mp4 with -wav, needs ffmpeg), `-press T:button` (start select up down left right triangle
circle cross square l1 r1 ..., `coin`; `p2:` prefix for player 2). Env vars: `PROBE_WATCH=lo,hi` (phys
write-watch, `PROBE_WATCH_N`, `PROBE_WATCH_JUMPS=1` skips +1 steps, `=2` reports only changed values), `PROBE_STACK_AT=s1,s2`, `PROBE_RAMDUMP_AT=t1,t2,...` (seconds, or vblanks if >= 1000), `PROBE_VRAM_AT=sec`,
`PROBE_PRIMS_AT=sec[,all]`, `PROBE_CAPTURE_AT=sec[,seconds]`, `PROBE_COUNT_FN=addr`, `PROBE_UPLOADS=1`, `PROBE_TURBO=1`, `UJL_BOARD_LOG=1` (every board access),
`UJL_FLASH_LOG=1`, `UJL_CD=image`, `UJL_CDXA_LOG=1`, `UJL_CDXA_READS=1`, `UJL_CDXA_WRITES=1`, `UJL_SH2_DUMP=path`,
`UJL_UPLOAD_STACK=WxH@X,Y`, `UJL_XA_STATS=1`, `UJL_XA_POS_HEARD=1` (old, late song clock), `UJL_SUBCPU=hle`, `UJL_XA_VOL_LOG=1`, `UJL_SOUND_PEAK=1`, `UJL_VOL=master,music,sfx` (0..1), `UJL_GUITAR_BOTH=0/1`, `UJL_H8_TRACE=frame`, `UJL_H8_PC=1`, `UJL_SOUND_LOG=1`,
`UJL_TEST_AT=sec` / `UJL_TEST_UNTIL=sec` (test switch on / off), `UJL_RAW_XOR="sec:word:mask,..."` / `UJL_SYS_PRESS="sec:mask,..."` (flip raw
switch bits), `UJL_FREE_PLAY=0` (coin flow in a blank EEPROM), `UJL_CREDIT_TEXT=1` (show the credit text),
`UJL_AUTOPLAY=1/2/3` (Autoplay / Auto-COOL / Auto-FEVER, also in the frontend), `UJL_AUTOPLAY_LOG=1/2`, `UJL_AUTOPLAY_UNTIL=sec` (turn it off then); frontend `UJL_FPS=1`, `UJL_MENU_SHOT=N` (open the settings at vblank N, save build/menu_shot.bmp, exit),
`UJL_INPUT="T:button,..."` (`p2:` prefix for player 2) + `UJL_SHOT="T,..."` (scripted presses and window shots to build/shot_T.bmp, seconds),
`UJL_WINDOW=WxH`, `UJL_CONSOLE_DISC=image` (console L/R glyphs, also in the probe), `UJL_GLYPHS_FLIP="T,..."`, `UJL_TURBO=1` (fast-forward), `UJL_LAG=N,MS` (simulated load), `UJL_DROP_SHOTS=1` / `UJL_WIDE_TRACE=1` (drops to 4:3), `UJL_WIDE_CULL=1` (edge pop-in fix off), `UJL_CULL_LOG=1`, `UJL_WIDE_KEEP43=px`, `UJL_SETUP_DROP="a;b"` + `UJL_SETUP_SHOTS=1/save` (setup screen), `UJL_TWO_PLAYER=0..3`, `UJL_AUTOPLAY_P2=1`, `UJL_DISCORD=1` + `UJL_DISCORD_IPC_PATH=socket` (presence in scripted runs / to a fake Discord), `UJL_VRAM=1` (open the VRAM viewer), `UJL_RENDERER=0/1`, `UJL_ASPECT=0..5` (4:3 16:9 16:10 21:9 32:9 auto), `UJL_SCALE=N`, `UJL_AA=0..3` (run tests from a scratch directory: the frontend
writes ujlnow.ini and ujlnow_eeprom.bin there; if an X11 window never maps, use `SDL_VIDEO_DRIVER=wayland`). A missing function at a guest address goes in `tools/recomp/seeds.txt` (`ADDR@ovNN.bin` for an
overlay), native replacements in `tools/recomp/overrides.txt`; then `tools/prepare.sh` and rebuild.

## Hard rules

- Read `CLAUDE.local.md` too when it exists (local, gitignored): it holds further source restrictions.
- `../UltimateUJL` is a separate sister project: read and reuse its code and notes freely, but **never edit it**.
  Copy code into this repo instead.
- Never commit or ship ROM/CD data, extracted assets, or game text (captions, lyrics). Read assets from the user's
  own ROM set and CD at runtime; keep only offsets and structure in code.
- Git commits are authored as **waffulzz**, the same as UltimateUJL. Only commit when the user asks.

## Source data

`UJLNOW-CDMEDIA.zip` (≈4.5 GB, the Internet Archive "UJLNOW-CDMEDIA" bundle) is nested archives. Extract what you
need into a scratch or gitignored directory; don't unpack the whole thing into the repo. Relevant members:

- `ujlnow.zip`: the MAME ROM set: `ul1-a.chd` (the CD) and ten `ul1*` board ROMs.
  - `ul1vera.2l` / `ul1vera.2p`: main program, interleaved (UltimateUJL found routines at program offsets in this
    interleaved image).
  - `ul1rom0l/0u/1l/1u`: flash ROMs with game data, charts and overlays.
  - `ul1vera.11s`: sound MCU program (word-swapped, LE16 wave table at 0x96ee).
  - `ul1wave0/1`: sound wave ROMs (linear signed 8-bit or Namco mu-law samples).
  - `ul1spro.10c`: role not yet confirmed.
- `UJLNOW - CD image (...)`: four redundant dumps of the arcade CD (CloneCD/ImgBurn); no SYSTEM.CNF. Contains
  `MOVIE/AM01..06.IKI` (Joe Chin cutscenes), `MOVIE/NAMCO.IKI`, `ASOBI.IKI`, `XA/JOE1..6.XA`, and `S*/` stage folders
  laid out like the console disc (e.g. `/S1/ST1.XA` matches the console file sector for sector, with its own endings).
- `MAME for UJL NOW.zip`: a Windows MAME build that runs the set. It is the behavioural reference for verifying the
  recomp.
- `UJL-NOW-Manual.pdf`, `Cool Commands (fevers).PNG`, picture archives: reference for cabinet controls, button art
  and operator settings.

## Sister project: `../UltimateUJL`

A finished static recompilation of the PS1 Um Jammer Lammy (JP disc). Its `AGENTS.md` (build, test harness, shell
gotchas) and `docs/ARCHITECTURE.md` (engineering notebook) are the best starting points. Pieces that transfer here:

- **Recompiler** `tools/recomp/` (`analyze.py`, `gen.py`): one C function per MIPS function, guest registers in `CPU`,
  indirect calls through `call_indirect`, `SAFEPOINT` on backward branches; `symbols_*.txt` names functions,
  `overrides_*.txt` replaces or pre-hooks them. System 12 uses a PS1-family R3000A CPU with GTE, so this applies
  almost directly; the board's memory map, flash-ROM overlays and sub-CPU sound differ.
- **Runtime** `src/runtime/`: PS1 GPU/GTE/DMA/timers, CD and XA. The GPU path (`gpu.c` → `gpu_rec.c` recorded stream →
  `src/frontend/hw_renderer.cpp` OpenGL replay at N× scale) and the widescreen technique (GTE projection squeeze via
  `g_gte_xscale`, un-squeezing GTE-tagged 3D primitives, pillarboxing 2D) are the model for goals 1 and 2.
- **Arcade knowledge already gathered**: `arcade_audio.c` (wave ROM decoding and sample mapping), `arcade_stage1*.c`
  (decoding board overlay files 1..6 and data file 17 from the flash ROMs, chart/bar-grid/face-program formats),
  `arcade_movies.c`, `asset_zip.c` (streaming nested ZIP/ZIP64, including this exact CDMEDIA bundle). Read the
  "Arcade Stage 1 restoration" section of its `docs/ARCHITECTURE.md` before reverse-engineering board data.
- Its testing approach: a headless deterministic probe (software renderer, scripted button presses, BMP/WAV dumps,
  env-var watchpoints) plus a disc-free CI smoke test that recompiles a synthetic executable, which forbids the
  runtime from referencing generated functions directly.

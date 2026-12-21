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

Status: the game boots in the headless probe through its hardware checks and draws; see docs/ARCHITECTURE.md "Runtime and board HLE" for where it stops. No frontend or tests yet. When you add them, follow the conventions of the
sister project (below) unless there's a reason to differ, and update this file with the real commands.
`docs/ARCHITECTURE.md` is the running engineering notebook (board data map, addresses, to-do): read the relevant
section before touching a subsystem and add a note when you learn something non-obvious.

## Commands

The board ROMs are extracted (gitignored) to `roms/ujlnow/`, and one CloneCD image of the arcade CD to `roms/cd/`.

```bash
bash tools/prepare.sh                                           # extract ROM images, analyze, generate C into build/gen
cmake -S . -B build/cmake -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++   # needs SDL3 (system package)
cmake --build build/cmake                                        # ujlnow_probe (about 20 s)
build/cmake/ujlnow_probe roms/ujlnow -t 15 -shot                 # headless run; shots in build/shots/tNNN.bmp
python -I tools/romtool.py extract roms/ujlnow build/rom        # prog.bin, unpacked overlays ov/ovNN.bin, rom0/rom1.bin
python -I tools/romtool.py dis build/rom/prog.bin bfc00000 bfc2131c 64   # disassemble (image, load base, addr, count)
python -I tools/psxdisc.py ls "roms/cd/Samsung SH-224FB - CloneCD - UJL NOW - PLAYSTATION.img"
```

Probe env vars: `PROBE_WATCH=lo,hi` (phys write-watch, `PROBE_WATCH_N`), `PROBE_STACK_AT=s1,s2`,
`PROBE_RAMDUMP_AT=sec`, `PROBE_TURBO=1`, `UJL_BOARD_LOG=1` (every board access), `UJL_FLASH_LOG=1`. A missing
function at a guest address goes in `tools/recomp/seeds.txt` (then `tools/prepare.sh` and rebuild).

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

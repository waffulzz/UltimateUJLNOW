# UltimateUJLNOW engineering notes

Running notebook: findings, addresses, root causes, to-do. Read the relevant section before touching a subsystem;
add a note when you learn something non-obvious. Keep game text (captions, lyrics, menu wording) out of this file;
record offsets and structure only.

## Board data map (2026-12-21)

Tools: `python -I tools/romtool.py extract roms/ujlnow build/rom` writes `prog.bin`, `ov/ovNN.bin`, `rom0.bin`,
`rom1.bin`. `python -I tools/romtool.py dis IMAGE BASE ADDR [N]` disassembles. `tools/psxdisc.py ls IMAGE` lists
the CD (copied from UltimateUJL; works on the CloneCD `.img`).

### Program ROM (ul1vera.2l + ul1vera.2p, 4 MB, mapped at 0x1fc00000)

- Byte-interleaved: even bytes from `.2l`, odd bytes from `.2p` (1900 `jr ra` vs 0 for other orders).
- 0x00000: Sony PS-X ROM monitor / realtime kernel (BIOS, "COH-100"), PS1-compatible.
- 0x20000: Namco System 12 boot stage ("COH-OS 4.0", hot start, DIP switch read, `ram clear` / `copy mode` /
  `jump adr` log lines). Linked to run from ROM at 0x1fc2xxxx; header entry word 0x1fc2131c.
- 0x24000: copy descriptor: mode 1 (plain copy, not NLZ), src 0x1fc28000, dst 0x80010000, size 0x3e0000, entry
  0x80010000. So everything from ROM 0x28000 lands in main RAM (4 MB) before the game starts.
- 0x28000..0x9e600 → RAM 0x80010000..0x80086600: main game executable (code + data). Confirmed by lui/addiu string
  references (delta 0x7ffe8000). Contains the CD path table, coin/test-menu strings, sound-test names.
  The path table still lists console files that are not on the arcade CD (`\S0\S0.IKI`, `\S8\*`, `\CM\*`).
- 0xc0000 (RAM 0x800a8000): packed overlay directory. u32 offsets relative to 0xc0000; file k spans [k]..[k+1],
  first entry 0x400. 43 files, last ends at ROM 0x3bc678. Each file: u32 unpacked size, u32 packed end, then
  LZSS (4 KB window, initial cursor 4078, flag byte LSB-first, 1 = literal, copy = 12-bit position + 4-bit len+3).
  UltimateUJL: file 0 is the menu, files 1..6 the six Stage 1 variants; overlays run at 0x80311898.
  Unpacked sizes 160–310 KB. Mapping of the other files to stages/modes: to do.

### Flash ROMs

- `ul1rom0l` + `ul1rom0u`: byte-interleaved 16 MB image. Directory at offset 0: u32 start offsets, file k spans
  [k]..[k+1]. 26 files, used to 0xf08680. Files 0..13 are small (18–32 KB, header `10 00 00 00 08 00 00 00`),
  14..15 medium, 16..25 large (1.2–2.5 MB, header `01 00 00 00 <count>`): likely per-stage model/texture/animation
  archives. UltimateUJL: file 17 holds the Stage 1 models, textures and animations.
- `ul1rom1l` + `ul1rom1u`: interleaved the same way gives no directory at offset 0; data up to 0x615120. Role: to do.

### Sound

- `ul1vera.11s`: sound MCU program (word-swapped; LE16 wave table at 0x96ee, 1820 entries) per UltimateUJL.
- `ul1wave0` / `ul1wave1`: C352 waves (linear signed 8-bit or Namco mu-law).
- `ul1spro.10c`: role not confirmed.

### CD (CloneCD image, no SYSTEM.CNF)

Movies and streamed audio only: `/LOGO.IKI`, `/TITLE.IKI`, `/MOVIE/{NAMCO,ASOBI,AM01..06}.IKI`,
`/S1..S7/ST*.XA` (Form 2), `/XA/JOE1..6.XA`. `/S0` is empty. All code is in the program ROM; all textures and
models are in flash.

### Graphics leads

- `GUI_L.TIM` / `GUI_R.TIM` are the J and C input graphics (drawn in the style of the console L/R glyphs).
  Replacement console glyphs come from the console disc (user, 2026-12-21); deferred until rendering works.
- The arcade content is based on the North American console release, with Stage 1 finished and some lines
  re-tuned for the guitar controller.

## Recompiler (2026-12-21)

`tools/prepare.sh` runs everything: `romtool.py extract` → `analyze.py` → `gen.py` into `build/gen`.
`analyze.py` / `gen.py` / `mips.py` are UltimateUJL's, plus `--raw HEXBASE HEXENTRY` for a headerless RAM image.

- Main image: `build/rom/main.bin` (ROM 0x28000..0x9e600) at 0x80010000, entry 0x80010000. Analysis: 1550
  functions, 18 jump tables, 118 unresolved `jr` (go through `call_indirect`), 15 BIOS stubs (A0/B0/C0, standard
  PsyQ: threads, events, etc.). Highest code address 0x8007d5b4; the rest is data.
- Entry 0x80010000 is `j 0x8003fd0c`: PsyQ crt0. Clears 0x800865e8..0x80311898 (BSS ends at the overlay slot),
  sets sp from a table, calls main.
- 43 overlays at 0x80311898, 79–190 functions each; each has a unique 32-byte signature. The main program reads
  shared overlay tables just below the slot (0x803114e0..0x80311878) and calls 0x80311898 as the overlay entry.
- Known noise: pointer heuristics treat some data at 0x80018eac..0x80076588 as functions and emit `cpu_invalid`
  (never executed). Tighten with a code-range limit later.
- `src/runtime/recomp.h` is UltimateUJL's ABI with RAM widened to 4 MB (`PSX_RAM_MASK`). The board copies 0x3e0000
  bytes to RAM, so the packed overlay blob (RAM 0x800a8000..0x803a4678) overlaps the overlay slot: either the
  unpacker reads from ROM (0x1fcc0000) or unpacked overlays overwrite later packed ones. Check before writing the
  overlay loader HLE.
- Status: all generated C passes `clang -fsyntax-only`. No runtime yet.

## To do

1. Map overlay files 0..42 and flash files 0..25 to stages/modes; find the TIM archive holding `GUI_L/GUI_R`.
2. Runtime: port UltimateUJL's runtime (cpu, bios HLE, mem, gpu, gte, spu) to the board; HLE the boot ROM (load
   the 0x3e0000 image, jump to 0x80010000) rather than recompiling it.
3. System 12 hardware layer: memory map, flash bank switching, the board's CD (ATAPI?) interface, sound MCU link,
   I/O board (coins, test/service, guitar J/C and buttons). Use the bundled MAME build as the reference.

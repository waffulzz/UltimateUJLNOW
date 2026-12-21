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

## Runtime and board HLE (2026-12-21)

Runtime = UltimateUJL's PS1 layer (cpu, bios HLE, mem/DMA/timers, gte, gpu + soft/rec backends, mdec, sio) with the
console-game hooks removed, RAM widened to 4 MB, plus `boot.c` (does what the boot ROM does: copy 0x3e0000 bytes
from program ROM 0x28000 to RAM 0x80010000, jump to the entry) and `board.c` (System 12 space). `unmapped.c` logs
PS1 CD/SPU access (none seen so far). Probe: `build/cmake/ujlnow_probe roms/ujlnow -t SECS [-shot]`.

Board map as the game uses it (main program addresses in parentheses):
- 0x1f018000: watchdog kick (written in every busy loop). 0x1f008000 / 0x1f010000: board control, written 0.
- 0x1f080000..0x1f083fff: sub-CPU shared RAM. Boot (8002b8cc): game writes 0x3163 to +0x3002, waits for 0x7601.
  A 0x3163 written to +0x3000..+0x3fff is a request the sub-CPU clears when done (+0x3a00, +0x30f0, +0x306a,
  +0x305e, +0x3078 so far). 8002c5c4 calibrates three analog channels by successive approximation (trial values
  +0x3052/4/6, samples +0x307a/c/e). HLE acks requests at once.
- Inputs: raw switch words at shared +0x3140 / +0x3142, active high, mapped by the {raw, logical} table at
  8006a008 into records at 800a4d90 (14 bytes each: +2 prev, +4 current, +6 pressed, +8 released). Boot check
  800347e4 -> "ERROR 03/04/05" (F_800346d0 draws them): raw 0x0004 in each word and 0x2000 in word 1 must be set
  (connected-hardware sense lines, held set by the HLE); raw 0x1000 in word 1 skips the check.
- Flash DMA (8002bd70, 8002bec4): 0x1f000000 = chip select (8/a/c/e for flash address bits 24..27, table
  8001110c); writing (addr >> 16) & 0xff to 0x1f700000 + (addr & 0xffff) latches the address; DMA channel 5 to RAM
  (started in mode 0 without the trigger bit) streams from it. Chip 0 = rom0 pair, chip 1 = rom1 pair. Transfers
  are split at 16 MB. `UJL_FLASH_LOG=1` logs each latch.
- 0x1f140000: AT28C16 EEPROM (2 KB operator settings), byte n at +2n; written and verified by readback (8002c0e4).
- 0x1f7d8000: 16550-style UART, registers 2 bytes apart (+0 data, +6 LCR, +0xa LSR bit 5 = THR empty). The game
  sends 4-byte packets (8002b758), first `55 00 00 00`; peer probably the cabinet I/O / guitar. Nothing received yet.
- CD-XA daughterboard ("Xapcb", `cdxa.c`): an SH-2 with its own RAM, the CD drive (IDE) and XA audio.
  0x1f7c0000..0x1f7cffff is SH-2 RAM (16-bit, big-endian: the main CPU writes byte 0 of each pair to +1). Bring-up
  80040e00 (debug strings "SH2 Reset", "SH2 Trf Program", "SH2 Cram Boot", "SH2 Sram Boot", "Ready Wait"): upload
  0x9000 bytes of SH-2 program (80042fac), status word 0x1f7c9000 = 0x16a, strobe 0x1f7d6002 -> wait for 0; set
  0x1f7d601a, strobe -> wait for 0x317; write 0x530 -> wait for 0x7f6 (80042ee4 polls 768 frames). On failure it
  retries 8 times ("Xapcb can't reboot") and the CD driver init 80042c9c never runs, which leaves the movie ring
  pointer (gp+0x2f0) at 0, and a later ring clear wipes the program's jump table at 8001b06c.
  `UJL_SH2_DUMP=path` saves the uploaded SH-2 program.
  Command queue: 32 slots x 16 bytes at 0x1f7c90e4: +0 id, +2 command (1..27, issued by 80041524 / 800417d4),
  +6/+8 params, +0xc u32 (halves swapped), +4 written last with a request code (0x1af3 most; 0x312b, 0x31be, 0x3300,
  0x3500, 0x3505, 0x3b37, 0x3c83 ...). Poller 80041c98: +4 = 0x1af3 done (result read from mailbox fields such as
  +0x62/+0x64/+0x6a/+0xb0), 0x1a42 error, 0 aborted, else pending. HLE completes every request at once and logs it
  (`UJL_CDXA_LOG=1`). Seen at boot: cmd 12 (0x3b37), cmd 8 (0x3505), cmd 0 (0x3300, p6 = 8), cmd 3 (0x3500).
  Files are named by path in the main program (`\MOVIE\NAMCO.IKI`, `\S1\ST1.XA`, ...) and resolved libcd-style
  to BCD positions (80046910 = CdPosToInt).
  Movie streaming: the IRQ callback 80045dc0 (registered at 80042cb8, IRQ 10) copies STR sectors the SH-2 left in
  its RAM at 0x1f7c0000 + 0x800 k (header: +0 magic 0x0160, +2 channel & 0x7c00, +4 sector in frame, +6 sectors
  per frame, +8 u32 frame) into a 64 x 2016-byte ring at 0x802efd98 for the MDEC player (80045a48, waited on by
  8001fcf4).
- 0x1f7d7000: XA board volume. 0x1f7f8000..: more board registers (written 0 at init, 80041434). 0x1f7e0000/+0xe:
  accessed like ATAPI data/status. Not emulated yet.
- DMA5 source follows the expansion-1 base 0x1f801000: 0x1f200000 = flash, 0x1f300000 = program ROM (8002bffc
  reads the overlay directory at ROM 0xc0000 and packed overlays this way).
- Resource loader 8001e56c: descriptor type 1 = dev-host PC file (PCopen retried forever), 2 = flash (8002bf78),
  3 = flash + LZSS (8001dd1c alloc, 8002bffc read, 8001e06c unpack; the unpacker has no output bound).

Status: boots through sub-CPU setup, flash loads, the CD-XA bring-up, EEPROM, UART, calibration and the hardware
check, loads the menu overlay (ov00) and starts the first movie, then waits for movie sectors (8001fcf4). Next:
HLE the board's CD side: ISO9660 lookup and sector reads from the CloneCD image, STR streaming into SH-2 RAM with
IRQ 10, XA audio.

## To do

1. Map overlay files 0..42 and flash files 0..25 to stages/modes; find the TIM archive holding `GUI_L/GUI_R`.
2. CD-XA board CD side (sector reads, movie streaming, XA audio), then
   sub-CPU sound (C352 waves), UART peer, real input mapping, EEPROM persistence.
3. System 12 hardware layer: memory map, flash bank switching, the board's CD (ATAPI?) interface, sound MCU link,
   I/O board (coins, test/service, guitar J/C and buttons). Use the bundled MAME build as the reference.

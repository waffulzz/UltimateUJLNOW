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
- `ul1spro.10c`: nearly all 0xFF (a "G-CON SYSTEM NAMCO" fragment); not needed.
- The sub-CPU (H8/3002) program and its sound data share `ul1vera.11s`: code from 0 (reset 0x100), sound data
  header at 0x8000 (0x800e, wave table 0x96ee, more tables at 0xe50e/0xe694/0xe5ce/0xe79c/0xe7b4).

### CD (CloneCD image, no SYSTEM.CNF)

Movies and streamed audio only: `/LOGO.IKI`, `/TITLE.IKI`, `/MOVIE/{NAMCO,ASOBI,AM01..06}.IKI`,
`/S1..S7/ST*.XA` (Form 2), `/XA/JOE1..6.XA`. `/S0` is empty. All code is in the program ROM; all textures and
models are in flash.

### Graphics leads

- Flash image 0 starts its texture archives with tables of {u32 size, char name[16]}; the TIMs follow back to back
  (4-byte aligned). In-song HUD: table 0x64690, data 0x66680. Menu and tutorial: table 0x83690, data 0x85680.
- Button art: see "Console button glyphs" below.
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
- 0x1f080000..0x1f08ffff: sub-CPU shared RAM (see "Sub-CPU" below). Boot (8002b8cc): game writes 0x3163 to +0x3002, waits for 0x7601.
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

Status (2026-12-21): attract (movies with XA audio), coin, title, mode select, Stage 1 (teacher and player
turns), fail animation, CONTINUE / GAME OVER all run, with C352 sound. Desktop frontend `ujlnow`.

### CD-XA streaming and the song clock

- File search: request 0x3300, path (`\XA\JOE5.XA`) at mailbox +0x304; answer start sector at +0x2ec and size
  at +0x2f0 (u32, high half first). Stream read: request 0x3500 (DsRead2 80042ae8), LBA in slot +0xc, slot +8 =
  drive speed (1 double: movies; 0 single: the 8-channel mono 37.8 kHz song files, 9.375 sectors/s per channel;
  streaming those at double speed played the music twice too fast). Cmd 13 =
  set filter (file/channel at mailbox +0x62/+0x64), cmd 7/8/9 stop.
- Sector delivery: buffers at 0x1f7c0000 + 0x808 k (8-byte prefix = subheader, then 2048 user bytes in the main
  CPU's byte order), count at mailbox +0xbc, streaming flag +0xb4; IRQ 10, acked by writing 1 to 0x1f7d601e.
  Form-2 audio sectors matching the filter are decoded (audio.c) instead of delivered.
- Song clock (800425c0): +0x88 = disc sector of the block after the one being heard (the SH-2 decodes one buffer ahead and
  sets it at decode time: interrupt 0xb9c, decoder 0x2cfc, store 0x2dc6 in the UJL_SH2_DUMP image), +0x8e frames played of
  the heard one, +0x94 its length. We first reported the heard block: the clock ran 107 ms late, so autoplay, the notes on
  screen and judging were all late. Measured in Stage 1, guitar notes against music beats: 115 ms late before, within 10 ms
  after; the console game within 5 ms. `UJL_XA_POS_HEARD=1` = the old way.
  the game adds 8 * played / len. +0x78 is taken as-is when >= +0x88. Stage start waits for bit 0x8 in
  0x802b075c (set by 8001edd0 once position - start >= 2).

### Inputs and operator settings

- 2 coins per credit by default (EEPROM image at 0x802c5628, +0x23 coins/credit, +0x25 free play; the game writes
  its defaults, "UJL PASS v1.2", when the EEPROM is blank).
- Coins: counters at shared +0x32c0 / +0x32c2 (also +0x3200 / +0x3202); a counter that went up is a coin. +0x3006
  is a busy flag the per-frame reader 8002bb3c waits on. System switches at +0x3380.
- Paying for a game or continue (8002c3d8): the game writes the coins spent to +0x3300 / +0x3302 (+0x3240 /
  +0x3242 for the second counters), sets its last-seen count (0x802c548e) to counter - N, and waits for the request
  to read 0; the reader only copies a counter while its request is 0. The I/O side must subtract N and clear the
  request (subcpu_on_write does, at the write). Before that, board_vblank kept rewriting the old count, so the
  game's copy went back up and every spent credit returned as a coin: an extra continue, and after game over the
  title held with CREDIT 1 instead of moving on to the attract movies (found with PROBE_WATCH=2c548e,2c5490
  PROBE_WATCH_JUMPS=2, which reports only writes that change the value).
- The H8 builds +0x3140.. from a table of device pointers at H8 0x084900 that its serial I/O-board driver (SCI0,
  board names "namco ltd.;I/O CYBER LEAD;..." at 0x25a6) fills in. With no I/O board the pointers stay 0 and the
  words are left alone, so the runtime still writes inputs and coins there (board_vblank).

### Operator menu (test mode)

- Test switch: +0x3380 bit 15 (copied to 0x802c5488; 8002c9a4 tests it). Frontend F3 / Settings > Cabinet;
  `UJL_TEST_AT=sec` in the probe. Navigation: player 1 Up / Down (raw 0x2000 / 0x1000 in word 0, logical
  0x1000 / 0x4000) choose, Circle (raw 0x0200) enters. Word 1 still holds 0x2000 on as a sense line, so player 2's
  Up / Down aren't sent.
- MAIN MENU: COIN OPTIONS (GAME COST 1..9 coins, CONTINUE COST, FREE PLAY), GAME OPTIONS (GAME LEVEL easy /
  normal / hard, BATTLE POINT 100..500, SOUND IN ATTRACT, SUB TITLE japanese / english), MONITOR TEST,
  I/O TEST (input, output), SOUND OPTIONS (volume 0..127, SE / BGM / special requests), ADS DATA (bookkeeping),
  DATA CLEAR (ads data, defaults, all).
- Defaults for a blank EEPROM: 80031e24 checks the signature, then 80031b64..80031c68 fill each group;
  80031c48 = coin options (+0x23 game cost 2, +0x24 continue 1, +0x25 free play 0). filter_coin_defaults makes
  free play default on. The frontend keeps the EEPROM in ujlnow_eeprom.bin (saved a second after the last change
  and on exit); the probe starts blank.
- Credit text: formatters called through a table fill a string and return its centring offset (8002d92c credits,
  8002da34 continue credits, 8002dbac / 8002dcf0 free play or insert coins, 8002dc80 continue cost; 8002db78
  PRESS START). filter_credit_text blanks them while "Hide credit text" is on (default).
- With free play, Start on the title goes straight into the game (how-to-play, then Stage 1).
- Option bytes (image at 0x802c5628): +0x1c game level, +0x1d battle point, +0x1e sound in attract, +0x1f subtitles
  (5 Japanese, the game's default; 0 English, our default (filter_coin_defaults); 80031eb8 resets anything else). English captions are on the CD/ROMs:
  SUB TITLE = ENGLISH makes the attract movies' captions English. In the menu an option is changed with Circle,
  then Up/Down, then Circle.
- Stage order (8001d550, table at 0x80010014): Easy 1 2 3, Normal 2 4 5, Hard 5 6 7. A game is three rounds; Battle ends when
  a player has won two, so it often never reaches the third. On any course the third round becomes Stage 7 when rounds 1
  and 2 both ended at COOL (rating 0..3 at 0x8009852e, both players in the two-meter mode). Checked by autoplay on Easy:
  GOOD -> Stage 3, COOL -> Stage 7. Overlays 6n-5..6n belong to stage n.
- GAME LEVEL (0..2, default 1) is how much a line's score loses for wrong-button and off-beat presses (800215a8 scores a
  line and counts them). 8003227c copies the level's row of the table at 0x8006c710 to 0x800a4f00: seven {factor, divide}
  byte pairs, indexed by how many different buttons the line uses. Factor for 1 to 6 buttons: level 0 x1 x1 x1 /2 /2 /3,
  level 1 x3 x2 x1 x1 /2 /2, level 2 x3 x3 x2 x1 x1 /2. The operator menu calls them EASY / NORMAL / HARD; not the course choice in the game. NORMAL is
  the console's fixed rule exactly (its phrase_score 80018354: x3 x2 x1 x1 /2 /2). Read from code, not tested in play.

### Console button glyphs (glyphs.c)

- **The note symbols the games draw are one sheet**, `PARA555.TIM`: 4 bpp, 192x128 at VRAM (832,318), palettes
  (832,502); large symbols in columns 0..2 and small ones in 4..6 of rows 0..1. The L / R notes use palettes (832,267)
  and (832,270). Arcade: flash image 0 at 0x7c1a0. Console: in the boot program (not an archive), at a different offset
  per release, byte-identical in the Japanese, USA and European ones. The two differ only in the four J/L and C/R cells.
- `GUI_L` / `GUI_R` (VRAM 908,288 / 908,304) are a trap: on the console discs they say "L1" / "R1", are uploaded, and
  the timeline never draws them (checked with a primitive capture of the retail game). In the arcade ROMs they say
  J / C. There is no L or R art in the arcade ROMs at all.
- Large J / C pictures without a console counterpart: `SW_J` (mode select prompt, flash 0xf5f60), `GT_J` and `GT_C`
  (tutorial guitar, 0x9eaa8 and 0x9e628). glyphs.c wipes the letter out of the arcade picture (flood fill from the edge
  finds the border) and draws the sheet's letter enlarged in the picture's own palette.
- Applied in VRAM: after an upload, a rectangle that holds exactly the arcade picture gets the console one; the setting
  swaps what is there. J / C inside the pre-rendered how-to-play movie can't change.
- Setting: Game > Button symbols (`console_glyphs`), on when a console disc is set. Probe: `UJL_CONSOLE_DISC=image`.

### Setup screen and files (frontend discs.cpp, from UltimateUJL)

- Without a ROM folder on the command line, `ujlnow` uses arcade_roms / arcade_cd / console_disc from ujlnow.ini and
  shows the setup screen when there is no `setup_done` or an arcade file is gone. With ROMDIR it skips setup (CD in
  ROMDIR/../cd); console_disc still applies.
- Files are identified by content: ROM set by CRC-32 of the ten ROMs, arcade CD by its movie/XA files, console discs by
  boot program name (any region). `ujlnow.zip` or the whole CDMEDIA bundle (nested ZIP/ZIP64) is unpacked to
  `arcade/import-*` beside the ini (arcade_media.c, asset_zip.c; inflate from third_party/miniz). The CHD isn't read.
- Changing the console disc in Manage files applies at once; the arcade files need a restart.
- Testing: `UJL_SETUP_DROP="a;b"`, `UJL_SETUP_SHOTS=1` (build/setup_pN.bmp, then quit) or `=save` (then play).

### Two players and Discord (frontend)

- Player 2: Settings > Controllers > Player 2 (Off / Second controller, the default / Keyboard), as UltimateUJL,
  with Swap player 1 and player 2. g_pad_buttons[1] feeds the board's input word 1 (+0x3142); coins per player
  (Back on that player's controller; keys 5 and 6). Checked in the probe: player 2's Start at mode select turns
  SOLO into TEAM and Stage 1 starts with Lammy and Rammy. Word 1 keeps raw 0x2000 / 0x1000 for the boot check's
  sense lines, so player 2's Up / Down never reach the game (the songs don't use them).
- Player 2 = Autoplay: g_autoplay_p2 makes autoplay drive whichever player reads port 1 (level_for: g_autoplay's
  level, at least Autoplay; player 1 keeps g_autoplay), and player 1's Start also presses player 2's so it joins
  (Team). Any game with it on counts as autoplayed: no hi-score entry (hook_rank_insert), and the watermark shows
  ("AUTOPLAY (P2)" when player 1 plays). The COOL checks still read player 1's meter (0x80098530): player 2's
  meter isn't mapped, so Auto-COOL / Auto-FEVER for player 2 follow player 1's rating. Probe: UJL_AUTOPLAY_P2=1
  (press p2:start yourself); frontend: UJL_TWO_PLAYER=0..3.
- Discord Rich Presence: discord_rpc.cpp from UltimateUJL (local IPC socket, own thread, no SDK), with the scene
  read from the arcade: operator menu (g_board_test), "Stage N" (u16 at 0x800a4ec0: 1 / 2 in autoplayed RAM dumps
  of Stages 1 / 2, not checked further), a stage (song_players() in autoplay.c: chart cursor valid
  and a player's input source <= 1; "2 players" when both), the rating from the meter at 0x80098530, Autoplay,
  movies (g_mdec_decodes moved in the last 3 s), else "In the arcade". Settings > Discord (on by default; the
  Application ID defaults to UltimateUJL's application until this project has its own). Scripted runs keep it off
  unless UJL_DISCORD=1; UJL_DISCORD_IPC_PATH points it at a fake Discord for tests.

### Sub-CPU (H8/3002) and C352 (h8.c, c352.c)

- H8/300H interpreter, advanced mode, 16.9344 MHz, run in 16 slices per vblank with IRQ1 pulsed at vblank.
  Map: 0x000000 program (ul1vera.11s, word-swapped), 0x080000..0x08ffff shared RAM (64 KB: the main CPU's
  0x1f080000 window; stack at 0x088000 down, work RAM at 0x084000+), 0x280000 C352 (word registers),
  0x300000/0x300002 switch inputs (unused by this program), 0x300010/0x300030 wait-state writes.
  On-chip: SYSCR = 3 (UE = 0, so UI is a second mask level), IER = 0x02 (IRQ1 only), IPRA = 0x04 (ITU0
  priority 1), ITU0 / ITU1 overflow handlers reload TCNT with 0xbb18. IRQ flags clear on acceptance. SCI status
  reads "transmit ready, nothing received"; A/D completes at once; ports 7/8/A/B as MAME does.
- Main loop 0x1fe: answers the 0x3163 -> 0x7601 handshake at +0x3002, handles requests, waits for IRQ1 at 0x18a6.
- Sound commands from the main CPU: +0x100 + 2 ch = id | 0x4000 (8002c198), volumes at +0x200 + 2 ch (8002c244),
  +0x580 = 0x5a5a. Ids above the limit the H8 publishes at +0x3fe are refused by the main CPU.
- C352 output at 88.2 kHz (33.8688 MHz / 384; 88.8 kHz played the 14 kHz guitar samples about 13 cents sharp: the
  H8 writes freq 0x28a7 for them), 32 voices, mixed into the 44.1 kHz output with the XA audio.
- `UJL_SUBCPU=hle` replaces the H8 with the old shared-RAM HLE (requests acked at once, no sound).
  `UJL_H8_TRACE=frame` traces 4000 instructions from that frame, `UJL_H8_PC=1` logs the PC every 10 frames,
  `UJL_SOUND_LOG=1` logs main-CPU writes to shared RAM. `tools/h8dis.py IMAGE ADDR COUNT --swap` disassembles.

### Frontend (src/frontend/main.cpp)

SDL3 window with an OpenGL 4.1 core context (3.3 fallback); Dear ImGui (third_party/imgui, v1.92.9b from
UltimateUJL, SDL3 + OpenGL3 backends) draws the game picture (background draw list) and the settings window, laid
out like UltimateUJL's: F1/Esc/Guide, stock dark style, sections Display / Audio / Game (Autoplay) / Cabinet /
Controllers / Debug; the game keeps running without input while it is open. Settings: ujlnow.ini in the working
directory. Volumes go to audio.c's g_vol_master / g_vol_music (XA) / g_vol_sfx (C352).
- The guest's threads run on their own host threads, one at a time, and the runtime calls host_vblank from whichever
  is running: the GL context is bound for each call and released after (a context is current on one thread only;
  calling GL from a guest thread without it crashed in glBindTexture).
- Testing without a keyboard: `UJL_INPUT="T:button,..."` (seconds; coin, start, face buttons, l1/r1, d-pad),
  `UJL_SHOT="T,..."` (window to build/shot_T.bmp, exits after the last), `UJL_WINDOW=WxH`, and `UJL_RENDERER`,
  `UJL_SCALE`, `UJL_AA` override the settings. Run from a scratch directory: the frontend writes ujlnow.ini on exit.

### High-resolution renderer (src/frontend/hw_renderer.cpp)

UltimateUJL's renderer, adapted to the board's 1024x1024 VRAM: gpu_rec.c records every primitive, upload, fill and
copy of a frame (the software raster is skipped while recording, as there), host_vblank takes the stream after
gpu_rec_vblank and hw_replay draws it into an RGBA8 VRAM texture at N x (1024N x 1024N; the raw 16-bit word is kept
losslessly so CLUT indices survive), with render-to-texture through a read copy, two-pass semi-transparency, MSAA,
"smooth" texture filtering, sub-pixel GTE vertices and the thin-geometry fix. Changes from the console version:
VRAM_H = 1024 for targets, dirty masks and wraps; in the shaders and texture_source the texture page Y adds
512 * texpage bit 11 and CLUT Y is 10 bits (as gpu_soft.c). The 24-bit movies (and Renderer = Software) show the
native frame from g_vram. Settings > Display: Renderer, Internal resolution (Auto = window height / 240, up to 6x;
max by GL_MAX_TEXTURE_SIZE), Textures, Sub-pixel precision, Solid thin geometry, Keep UI pixel-sharp,
Anti-aliasing. No VRAM readbacks seen in attract, mode select and Stage 1 (gpu.c logs them; they would need the
software raster kept on, `UJL_SOFT_RASTER=1`). Checked against the software renderer at 4x and 5x: attract
(notice, Namco logo, movies), mode select, Stage 1, continue. The widescreen code (wide twins, GTE squeeze) came
along and is wired up: see Widescreen below.

### Widescreen

UltimateUJL's technique, unchanged: Settings > Display > Aspect ratio (4:3, 16:9, 16:10, 21:9, 32:9, Auto = window,
default Auto; hardware renderer only; "Stretch UI to fill" too). host_vblank sets g_gte_xscale = 4096 * (4/3) /
aspect (gte.c squeezes projected X about OFX, so the game draws a wider view) and hw_set_widescreen; the renderer
keeps a wide twin of each displayed 320x240 buffer (both of the board's buffers, 0,0 and 0,256, fit its 2 slots),
draws GTE-tagged 3D un-squeezed and 2D centered, and the frontend shows the twin at the chosen aspect. Movies (IKI,
24bpp and the 15bpp how-to-play stream) and 2D screens (title, notice) stay 4:3. Checked at 16:9 and 21:9: guitar
tutorial and mode select (3D stage wide, HUD centered). Stage 1 gameplay not yet looked at in widescreen.
Frontend tests: `UJL_ASPECT=0..5`.

- **Random drops to 4:3 under load (fixed, gte.c gte_fresh)**: projected points expired after 2 vblanks, so when a busy
  host made a game frame take 3+, the whole frame was tagged 2D: squeezed into the middle, margins cleared, sub-pixel
  positions lost. Points projected since the display flip before last now count too. Reproduce with `UJL_LAG=20,70`;
  `UJL_GTE_AGE_VBLANKS=1` is the old rule. `UJL_WIDE_TRACE=1` logs every wide / 4:3 change with what was drawn before it.
- **The title is held at 4:3** (main.cpp): its logo is 3D that flies in from outside the frame, which switched the picture to
  wide for a second. The title routine is 80312294 in ov00 and draws through 80312114 once a frame; `hook_title_frame` there
  sets board_title_shown(). Don't use the u32 at 0x800865f4 for this: it looks like a scene number (15 on the first title)
  but is the id of the last CD command, wraps after 32, and held the picture at 4:3 in the middle of Stages 2 and 6.
- 4:3 pictures between scenes (loading, white flash) still clear the margins, as intended.

**Edge pop-in (fixed: gte.c wide_keep, gpu.c emit_wide).** The game has no whole-object screen test in the stage code we
read; its polygon loops (80037114, 800374a8, 8005536c..80057f08) skip a polygon when FLAG bit 31 is set after RTPT / RTPS:
view X past 16 bits (bit 24, distant scenery to the side), SXY past +-1023 (14/13), closer than H/2 (17) or Z out of range
(18). In 4:3 those are off screen; at 21:9 they were on it (Stages 5, 6 and 7 lose about ten times more than 1 and 2). With
the squeeze on, a front-facing polygon that shows in the wide view and covers under 1500 native px in the 4:3 view is kept:
errors cleared, NCLIP forced to front, SZ raised to H/2 + 1 (the ordering table index comes from it, and the game never sees
less). Its corners' homogeneous positions are stored by packet address, and gpu.c clips it to the draw area + 32 px and
emits ordinary triangles. Polygons that the 4:3 view would show stay dropped: keeping them puts wood chips, crowd heads and
water right against the camera over the picture. 4:3 output is bit-identical. `UJL_WIDE_CULL=1` = off, `UJL_CULL_LOG=1` =
totals per second, `UJL_WIDE_KEEP43=px` = the 1500 limit.

### Jitter, gaps and specks

- **Full-precision projection** (g_gte_precise, now on; `UJL_GTE_PRECISE=0` for the old way): the GTE truncates view
  positions to whole units before projecting. Besides moving points, it flipped back-face tests: the tutorial guitar's
  triangle count wobbled (1059..1067 a frame), now a steady 1068. Offsets over a pixel are used only for points found by
  packet address, never for the lookup by integer SXY.
- **Exact matrices** (filter_mtx in gte.c, hooks in overrides.txt; `UJL_GTE_EXACT=0`): the library's matrix products truncate at
  every level of a hierarchy, differently for each part. The exact product is kept under the rounded one's value, so
  copies of a matrix find it too, and rtp uses it. The guest's numbers don't change. Shifts parts by about 0.1 native
  pixels; measured frame-to-frame wobble hardly changed, so it matters for joints, not motion.
- **Specks on solid models**: "Solid thin geometry" also widened the bevels of closed models (the guitar's buttons). It now
  skips slivers that share a long edge with a normal-sized triangle, directly or through other slivers.
- `PROBE_CAPTURE_AT=sec[,seconds]` writes every primitive with its sub-pixel offsets to build/capture.txt.

### Autoplay (src/runtime/autoplay.c)

Watermark (update_mark, autoplay_mark; names in main.cpp): it follows the performance, not the setting. A song autoplay
played keeps a mark ("AUTOPLAY'D") after the setting is turned off, until the next song starts (SONG_TIME jumps back, then
runs while a player reads the controls). After a won full game the game replays the last song: both input sources
(0x80098468 + 84p, +36) are 4, and the mark the song ended with stays. The sources and the chart cursor keep their values
after the replay or a game over, so the title screen (hook_title_frame) clears it. `UJL_AUTOPLAY_LOG=1` logs both. Checked:
whole set (kept through the replay, gone at the title), off mid Stage 7 (AUTOPLAY'D, also on the replay), off in Stage 1
then game over, off between songs (Stage 2 unmarked).


Settings > Game > Autoplay (not saved), `UJL_AUTOPLAY=1/2/3` (Autoplay / Auto-COOL / Auto-FEVER),
`UJL_AUTOPLAY_LOG=1` (windows, meter, fever bits; =2 every press and its timing). Ported from UltimateUJL, whose
notes describe the scorer and the planners: the board program runs the same rhythm engine, so only the addresses
changed (found from per-second RAM dumps of Stage 1, `PROBE_RAMDUMP_AT`):
- song time 0x802cdb7c (song_time_get 0x8003bb20: the max of 0x800a4edc), 24 units per slot, steps 7/5 per logic
  frame. Chart cursor 0x8009855c (0x80098558 = chart start), records {s16 slot, u16 code} as on the console.
- player block 0x80098468 + 84p: +12/+14 fever range, +20/+22 answer window (32767 closed; opens 4 slots before the
  line's first note), +36 input source (0 = the controls, 5 = nobody), +41 fever bits, +43 the 32-slot fever ring,
  +76 fever timer, +80 fever table (COOL windows only; the console's six 32-byte records, Stage 1 at 0x80325610).
  fever_ring_press 0x80020a34 and fever_check 0x80020b60 match the console's. The console block is 96 bytes: the
  fields after +20 sit 12 bytes earlier here.
- meter 0x80098530: starts at 4, +2 per missed line (Stage 1 without input: 4 -> 6 at the first line), COOL <= 2.
- tick grid 0x802b0800 + 396p (6 + ((stamp + 12) / 4) mod 384 = button id; the copy loop at 0x80021034). Presses
  are stamped about 8 units earlier than the console's solo prediction (as in its 2P), so the press-time correction
  settles near -5; without it, fever presses were filed a slot early.
- Presses go in through g_pad_buttons in board_vblank (ORed with the player's own). The attract loop is movies only,
  so nothing there is driven.
Checked (probe): Stage 1 Autoplay stays GOOD (meter 4) to the end; Auto-COOL reaches COOL at slot 175 and stays;
Auto-FEVER stacks all six fevers in the first COOL section (slots 268-316) and holds them; STAGE CLEAR (5198 with
Auto-COOL), then Stage 2 loads and plays.
- Ranking: after game over (or the last stage) the game shows NAME entry and SOLO HI-SCORE. rank_insert 0x800344f8
  (table, score, level, ?), called only from ov00, inserts into the tables at 0x802c5680 + 60 * table (five
  {char name[4], u32 score, u32 level}, highest first; defaults MAT 550, KIR 500, ...) and returns the place, or
  -1, which skips the name entry. hook_rank_insert (overrides.txt) zeroes the score for a game autoplay played even
  in part. A game spans several songs, so g_autoplay_used is cleared at the first song after a ranking, not per
  song as on the console. Checked: Auto-COOL Stage 1 (5192), autoplay off (`UJL_AUTOPLAY_UNTIL=230`), Stage 2
  failed -> GAME OVER -> title, no name entry, table unchanged; without the hook 5192 took first place.

### Output mix and the CD-XA volume (MB87078)

The CD-XA board's audio goes through an MB87078 electronic volume that the main CPU writes at
0x1f7f8000..0x1f7f80ff (routine around 80041434): the data is the address's word offset, and writes alternate
between the control latch (D0-1 channel, D2 EN, D3 C0 = 0 dB, D4 C32 = -32 dB) and the 6-bit gain latch (0x3f =
0 dB, 0.5 dB steps) of the channel last selected; channels 0/1 are the XA left/right (cdxa.c volume_write, MAME's
mb87077.cpp model; `UJL_XA_VOL_LOG=1` logs the decoded gains). The game plays a stage song at -8.5 dB and the
continue screen at -14.5 dB, and sets EN = 0 (silence) when Lammy fails, while the stream runs on until CONTINUE
(the stop comes then). Before this was emulated the AWFUL mix (channel 6) played through the fail scene.
Stage songs move the XA channel filter with the rank (Stage 1: channel 2, 4 at BAD, 6 at AWFUL).

Balance: the C352 goes in at 1/4 against the XA, matching the guitar-to-music ratio measured in MAME (whose CD-XA
gain is tuned on speaking lines heard through both); audio.c then applies a master gain of 1.4 and a soft limiter
above 24000 (the C352's layered guitar voices sum past 16 bits; hard clipping sounded bit-crushed). The C352
samples are kept as int32 (`UJL_SOUND_PEAK=1` logs the peak per second). An XA stop flushes buffered audio.
In two-player songs the game pans each guitar to its player's speaker (three voices per guitar, about 13 dB between the
sides; solo is centred). "Both guitars on both speakers" (g_guitar_both, ini guitar_both, default on; UJL_GUITAR_BOTH=0/1)
plays every voice on both sides at its louder side's level while song_players() == 3; solo output doesn't change.
`UJL_VOL=master,music,sfx` (0..1) records one source alone. Stage 1 solo: guitar 1.9 dB under the music (console: 3.9 dB).
After GAME OVER the title screen with credits left re-triggers a C352 tune (id 0x790) every two seconds.

MAME reference: `MAME for UJL NOW.zip` in the CDMEDIA bundle (MAME 0.258 as ujl.exe) runs headless under wine
with the set's zip in its roms folder: `wine ujl.exe ujlnow -rompath roms -video none -nothrottle -skip_gameinfo
-seconds_to_run N -autoboot_script S.lua -wavwrite out.wav` (about 2-3x real time). The Lua script drives inputs
(ports :IN0/:IN1, e.g. "Coin 1", "1 Player Start", "P1 Circle") from emu.register_frame_done and can poll
memory with space:read_u16 (write taps don't fire on this CPU core). Its settings make the game English.

### Frame pacing (VSync)

The game runs at 30 fps: its frame loops call VSync(2) (8004b37c; Vcount at 0x8007fda4). libetc's wait helper
v_wait (8004b4f4) polls with an iteration-count timeout that expires long before a vblank in recompiled code, so
VSync returned at once and the logic ran 200+ times a second (everything 3x speed or more, captions and banners
skipped). tools/recomp/overrides.txt replaces v_wait with the runtime's hle_vsync_wait, as UltimateUJL does.
`PROBE_COUNT_FN=addr` counts calls to a guest function per second by a0.

### GPU: 2 MB VRAM

System 12's GPU has 1024x1024 VRAM. Texture page bit 11 selects the lower 512 lines; CLUT Y, transfer and fill Y
and the display start are 10 bits. Stage textures go up to y = 763; with 512 lines they wrapped onto the menu and
continue-screen textures (garbled banners).

### Overlays

The Stage 1 variants (ov01..ov06) share most code; overlay signatures must differ from every other overlay at
the same offset (gen.py), or the wrong overlay's functions are chosen. Stage 1 runs as ov04 here.

## To do

1. Autoplay in 2P: map player 2's meter (Auto-COOL for player 2), and Battle (versus/co-op mode and meter addresses).
2. (done: the song clock matches the music, see "CD-XA streaming and the song clock".)
3. EEPROM persistence, test/service switches (+0x3380), UART peer.
4. Map overlay files 0..42 and flash files 0..25 to stages/modes.
5. Goals: check widescreen in every stage (Stages 1 to 3 seen so far).

## Platforms (Windows, macOS, iOS)

- **Threads:** the game runs on its own thread; the window, events, GL and ImGui stay on the main thread, which macOS,
  iOS and Windows require. `host_vblank` (whichever guest thread is running) signals the main thread and waits while
  `vblank_frame` does the whole frame, so the frontend can still touch any game state without locks.
- **Files:** everything the frontend writes is relative to the working directory. `platform_data_dir()` (platform.h) says
  where to go first: the program's folder on Windows and macOS, `~/.local/share/waffulzz/UltimateUJLNOW` in an
  AppImage, Documents on iOS. Not with a ROM folder on the command line. The log is `ujlnow.log` there.
- **Windows:** `assets/icon/ujlnow.manifest` makes the process code page UTF-8, so `fopen` takes SDL's UTF-8 paths.
- **iOS** follows UltimateUJL (its docs/ARCHITECTURE.md, "iOS"): GLES 3.0 with rewritten shaders, the view's own
  framebuffer and renderbuffer (`bind_window_fb`), no GL in the background (`lifecycle_watch`), paths stored relative
  to Documents, document picker (`platform_ios.mm`). Picked ZIPs are imported from the app's tmp folder and deleted.
  Defaults there: original textures, no MSAA, Auto resolution up to 2x (3x on a Mac), as measured for UltimateUJL.
- **Touch controls** (`touch_pad.cpp`) are UltimateUJL's without L2, R2 and Select. The shoulder buttons say J and C, or
  L and R while the console symbols are on.
- **CI:** `ci/README.md`. The generated C is the committed `ci/recomp.tar.gz`.

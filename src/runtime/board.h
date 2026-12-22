/* Namco System 12 board hardware outside the PS1 chipset: flash ROM banks, sub-CPU shared RAM, board registers. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

extern uint8_t *g_prog_rom;   /* 4 MB program ROM image at 0x1fc00000 */
extern uint8_t *g_flash[2];   /* ul1rom0l/0u and ul1rom1l/1u, 16 MB each, byte-interleaved */

uint8_t *rom_load(const char *dir, const char *name, size_t *size);   /* boot.c: a ROM of the set (any case) */
extern char g_arcade_cd[2048];      /* cdxa.c: arcade CD image path; empty = ROMDIR/../cd */

/* glyphs.c: console L / R in place of the cabinet's J / C */
extern char g_console_disc[2048];   /* console disc image, any region; empty = none */
extern int g_console_glyphs;        /* the setting: show L / R when the art is loaded */
bool glyphs_init(const char *disc); /* read the art (after the flash ROMs are loaded); false = none, J / C stay */
bool glyphs_ready(void);
void glyphs_uploaded(int x, int y, int w, int h);   /* gpu.c: these VRAM words were just written */
void glyphs_apply(void);            /* after changing g_console_glyphs: update what is already in VRAM */
bool board_flash_init(const char *rom_dir);
/* 0x1f000000..0x1f7fffff and 0x1fa00000.. board space; returns 1 if the address is the board's */
int board_read(uint32_t phys, int size, uint32_t *out);
int board_write(uint32_t phys, uint32_t v, int size);
void board_vblank(void);
/* DMA channel 5 (PIO) from the flash ROMs: next word at the latched flash address */
uint32_t board_dma5_read(void);

/* cdxa.c: CD-XA daughterboard (SH-2 RAM 0x1f7c0000, control 0x1f7d6000) */
int cdxa_read(uint32_t p, int size, uint32_t *out);
int cdxa_write(uint32_t p, uint32_t v, int size);
void cdxa_open_disc(const char *rom_dir); /* UJL_CD=path, else the first .img/.bin in ROMDIR/../cd */
extern int g_board_coin[2]; /* coins waiting to be inserted (one per frame) */
extern int g_hide_credit_text;   /* board.c: blank the CREDIT / FREE PLAY / INSERT COIN text (default 1) */
extern int g_free_play_default;   /* board.c: free play on in a fresh EEPROM (default 1) */
void board_eeprom_load(const char *path);   /* keep the operator settings in this file */
void board_eeprom_save(void);
extern int g_board_test;
extern uint16_t g_board_sys;   /* board.c: operator panel switches held (+0x3380 bits) */   /* board.c: test switch (operator menu) */
/* autoplay.c */
int board_title_shown(void);   /* the title screen drew itself within the last few vblanks */
extern int g_guitar_both;   /* two players: play both guitars on both speakers (else one per side, as the cabinet) */
int song_players(void);   /* bit p: player p plays the song now */
extern int g_autoplay, g_autoplay_used;   /* 0 off, 1 Autoplay, 2 Auto-COOL, 3 Auto-FEVER */
extern int g_autoplay_p2;   /* autoplay.c: player 2 played by autoplay (Player 2 = Autoplay) */
void autoplay_vblank(uint16_t out[2]);
enum { MARK_NONE, MARK_AUTOPLAY, MARK_COOL, MARK_FEVER, MARK_P2, MARK_WAS };   /* WAS: played by autoplay, now switched off */
int autoplay_mark(void);   /* the watermark to show, also on the replay of an autoplayed song */
extern float g_vol_master, g_vol_music, g_vol_sfx; /* audio.c: user volumes, 0..1 */
#ifdef __cplusplus
}
#endif

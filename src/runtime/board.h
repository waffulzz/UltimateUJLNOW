/* Namco System 12 board hardware outside the PS1 chipset: flash ROM banks, sub-CPU shared RAM, board registers. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

extern uint8_t *g_prog_rom;   /* 4 MB program ROM image at 0x1fc00000 */
extern uint8_t *g_flash[2];   /* ul1rom0l/0u and ul1rom1l/1u, 16 MB each, byte-interleaved */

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

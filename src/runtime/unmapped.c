/* PS1 devices System 12 may not have (CD controller, SPU): log accesses until the board's use of them is known. */
#include "psx.h"

static void seen(const char *dev, uint32_t off, int write, uint32_t v) {
    static int n;
    if (n++ < 64) rt_log("%s: %s %03x %s %08x ra=%08x", dev, write ? "write" : "read", off, write ? "=" : "", v, g_cpu->r[31]);
}

uint8_t cd_read(uint32_t reg) { seen("cd", reg, 0, 0); return 0; }
void cd_write(uint32_t reg, uint8_t v) { seen("cd", reg, 1, v); }
uint32_t cd_dma_read_word(void) { seen("cd", 0x100, 0, 0); return 0; }

uint16_t spu_read(uint32_t off) { seen("spu", off, 0, 0); return 0; }
void spu_write(uint32_t off, uint16_t v) { seen("spu", off, 1, v); }
void spu_dma_write(uint32_t w) { seen("spu", 0x200, 1, w); }
uint32_t spu_dma_read(void) { seen("spu", 0x200, 0, 0); return 0; }

/* Namco System 12 board space. Registers are added here as the game's accesses show what it needs; every
   unknown access is logged once per address (UJL_BOARD_LOG=1 logs all of them). */
#include "psx.h"
#include "board.h"
#include <stdlib.h>
#include <SDL3/SDL.h>

uint8_t *g_flash[2];

static uint8_t *load_pair(const char *dir, const char *lo, const char *hi) {
    char p1[1024], p2[1024];
    SDL_snprintf(p1, sizeof p1, "%s/%s", dir, lo);
    SDL_snprintf(p2, sizeof p2, "%s/%s", dir, hi);
    size_t n1 = 0, n2 = 0;
    uint8_t *a = SDL_LoadFile(p1, &n1), *b = SDL_LoadFile(p2, &n2), *out = NULL;
    if (a && b && n1 == 0x800000 && n2 == 0x800000 && (out = malloc(0x1000000)))
        for (size_t i = 0; i < 0x800000; i++) { out[i * 2] = a[i]; out[i * 2 + 1] = b[i]; }
    else rt_log("cannot read flash pair %s + %s", p1, p2);
    SDL_free(a); SDL_free(b);
    return out;
}

bool board_flash_init(const char *dir) {
    g_flash[0] = load_pair(dir, "ul1rom0l.ic12", "ul1rom0u.ic11");
    g_flash[1] = load_pair(dir, "ul1rom1l.ic10", "ul1rom1u.ic9");
    return g_flash[0] && g_flash[1];
}

/* ---- unknown-access log: first access per (address, direction), plus a count ---- */
typedef struct { uint32_t addr; uint8_t write; uint32_t n, last; } Seen;
static Seen seen[512];
static int nseen;
static int log_all = -1;

static void note(uint32_t p, int write, uint32_t v, int size) {
    if (log_all < 0) log_all = getenv("UJL_BOARD_LOG") != NULL;
    if (!log_all && (p & 0xFFFF0000u) == 0x1F7C0000u) p &= 0xFFFFF000u; /* 0x1f7c block: tables/uploads, one entry per 4 KB */
    for (int i = 0; i < nseen; i++)
        if (seen[i].addr == p && seen[i].write == write) {
            seen[i].n++; seen[i].last = v;
            if (log_all) rt_log("board: %s%d %08x %s %08x ra=%08x", write ? "write" : "read", size * 8, p, write ? "=" : "->", v, g_cpu->r[31]);
            return;
        }
    if (nseen < 512) seen[nseen++] = (Seen){p, (uint8_t)write, 1, v};
    rt_log("board: first %s%d %08x %s %08x ra=%08x", write ? "write" : "read", size * 8, p, write ? "=" : "->", v, g_cpu->r[31]);
}

void board_dump_seen(void) {
    for (int i = 0; i < nseen; i++)
        rt_log("board: %-5s %08x x%u last %08x", seen[i].write ? "write" : "read", seen[i].addr, seen[i].n, seen[i].last);
}

static uint32_t rom_read(const uint8_t *img, uint32_t off, uint32_t size_bytes, int size) {
    if (off + (uint32_t)size > size_bytes) return 0xFFFFFFFFu;
    uint32_t v = 0;
    memcpy(&v, img + off, (size_t)size);
    return v;
}

/* ---- sub-CPU (H8/3002, sound and I/O) shared RAM, 0x1f080000..0x1f083fff ----
   HLE: plain RAM the game and a simulated sub-CPU both see. Known protocol (main program 8002b8cc):
   the game writes 0x3163 to +0x3002 and waits for 0x7601 there (sub-CPU ready). 8002b7b0 then writes 0x3163
   ("request") to +0x3a00, +0x30f0 and +0x306a and 8002b8cc waits until +0x30f0 and +0x306a read 0: the sub-CPU
   acknowledges a request by clearing it. Same at +0x305e and +0x3078 (8002c5c4: a successive-approximation
   calibration of three analog channels: trial values to +0x3052/4/6, 8 samples read from +0x307a/c/e). */
#define SHARED_BASE 0x1F080000u
#define SHARED_SIZE 0x4000u
static uint8_t shared[SHARED_SIZE];

static uint16_t sh16(uint32_t off) { uint16_t v; memcpy(&v, shared + off, 2); return v; }
static void sh16w(uint32_t off, uint16_t v) { memcpy(shared + off, &v, 2); }

static void subcpu_on_write(uint32_t off) {
    if (off == 0x3002 && sh16(0x3002) == 0x3163) { sh16w(0x3002, 0x7601); return; }
    /* any other 0x3163 in the command area is a request; acknowledge it at once (log each new one) */
    if (off >= 0x3000 && off < 0x4000 && !(off & 1) && sh16(off) == 0x3163) {
        static uint16_t seen_req[64]; static int nreq;
        int known = 0;
        for (int i = 0; i < nreq; i++) known |= seen_req[i] == off;
        if (!known && nreq < 64) { seen_req[nreq++] = (uint16_t)off; rt_log("subcpu: request at +%04x (ra=%08x)", off, g_cpu->r[31]); }
        sh16w(off, 0);
    }
}

/* ---- flash ROM DMA (main program 8002bd70) ----
   0x1f000000: chip select, 8/0xa/0xc/0xe for flash address bits 24..27 = 0..3 (table at 8001110c).
   0x1f700000 + (addr & 0xffff) written with (addr >> 16) & 0xff latches the 24-bit address within the chip.
   DMA channel 5 to RAM then streams words from there. Chip 0 = ul1rom0l/0u, chip 1 = ul1rom1l/1u. */
static uint32_t flash_cs = 8, flash_addr;

uint32_t board_dma5_read(void) {
    extern uint32_t mem_exp1_base(void);
    int chip = ((int)flash_cs - 8) / 2;
    uint32_t v = 0xFFFFFFFFu;
    /* the DMA source follows the expansion-1 base (0x1f801000): 0x1f200000 = flash, 0x1f300000 = program ROM
       (8002bffc reads the overlay directory and packed overlays this way). */
    if (mem_exp1_base() == 0x1F300000u) {
        memcpy(&v, g_prog_rom + (flash_addr & 0x3FFFFCu), 4);
        flash_addr += 4;
        return v;
    }
    if (chip >= 0 && chip < 2 && flash_addr + 4 <= 0x1000000u) memcpy(&v, g_flash[chip] + flash_addr, 4);
    else { static int n; if (n++ < 8) rt_log("board: flash DMA from chip select %x addr %06x", flash_cs, flash_addr); }
    flash_addr += 4;
    return v;
}

/* ---- UART at 0x1f7d8000 (16550-style, registers 2 bytes apart): +0 data, +2 IER, +4 IIR/FCR, +6 LCR, +8 MCR,
   +0xa LSR (bit 0 data ready, bit 5 transmitter empty), +0xc MSR. The game sends 4-byte packets (8002b758);
   the peer is probably the cabinet I/O / guitar board. Transmit always completes; nothing is received yet. */
static uint8_t uart_lcr, uart_rx[256];
static int uart_rx_head, uart_rx_tail;
static uint8_t uart_tx_log[64];
static int uart_tx_n;

static void uart_tx(uint8_t b) {
    static int lines;
    uart_tx_log[uart_tx_n++] = b;
    if (uart_tx_n == 4 || uart_tx_n == 64) {
        if (lines++ < 40 || log_all > 0) {
            char hex[200]; int k = 0;
            for (int i = 0; i < uart_tx_n; i++) k += snprintf(hex + k, sizeof hex - (size_t)k, " %02x", uart_tx_log[i]);
            rt_log("uart: tx%s", hex);
        }
        uart_tx_n = 0;
    }
}

static uint32_t uart_read(uint32_t off) {
    switch (off) {
    case 0x0: if (uart_lcr & 0x80) return 0;
        if (uart_rx_head != uart_rx_tail) { uint8_t b = uart_rx[uart_rx_tail]; uart_rx_tail = (uart_rx_tail + 1) & 255; return b; }
        return 0;
    case 0x6: return uart_lcr;
    case 0xa: return 0x60u | (uart_rx_head != uart_rx_tail);
    case 0xc: return 0xB0; /* CTS, DSR, DCD */
    default: return 0;
    }
}

static void uart_write(uint32_t off, uint32_t v) {
    if (off == 0x6) uart_lcr = (uint8_t)v;
    else if (off == 0x0 && !(uart_lcr & 0x80)) uart_tx((uint8_t)v);
}

/* ---- EEPROM (AT28C16, 2 KB operator settings) at 0x1f140000: byte n at +2n, low half of each halfword.
   The game writes and verifies by reading back (8002c0e4). Kept in memory; persisting comes later. */
#define EEPROM_BASE 0x1F140000u
static uint8_t eeprom[2048];

int board_read(uint32_t p, int size, uint32_t *out) {
    if (cdxa_read(p, size, out)) return 1;
    if (p - EEPROM_BASE < 0x1000u) { *out = eeprom[(p - EEPROM_BASE) >> 1]; return 1; }
    if (p - 0x1F7D8000u < 0x10u) { *out = uart_read(p - 0x1F7D8000u); return 1; }
    if (p - SHARED_BASE < SHARED_SIZE) {
        uint32_t off = p - SHARED_BASE, v = 0;
        if (off + (uint32_t)size <= SHARED_SIZE) memcpy(&v, shared + off, (size_t)size);
        *out = v;
        if (log_all > 0) note(p, 0, v, size);
        return 1;
    }
    if (p == 0x1F000000u) { *out = flash_cs; return 1; }
    if (p >= 0x1FC00000u && p < 0x1FC00000u + 0x400000u) { /* program ROM */
        *out = rom_read(g_prog_rom, p - 0x1FC00000u, 0x400000u, size);
        return 1;
    }
    if ((p >= 0x1F000000u && p < 0x1F800000u) || (p >= 0x1FA00000u && p < 0x1FC00000u)) {
        *out = 0;
        note(p, 0, 0, size);
        return 1;
    }
    return 0;
}

int board_write(uint32_t p, uint32_t v, int size) {
    if (cdxa_write(p, v, size)) return 1;
    if (p - SHARED_BASE < SHARED_SIZE) {
        uint32_t off = p - SHARED_BASE;
        if (off + (uint32_t)size <= SHARED_SIZE) memcpy(shared + off, &v, (size_t)size);
        if (log_all > 0) note(p, 1, v, size);
        subcpu_on_write(off);
        return 1;
    }
    if (p == 0x1F018000u) return 1; /* watchdog kick */
    if (p - EEPROM_BASE < 0x1000u) { eeprom[(p - EEPROM_BASE) >> 1] = (uint8_t)v; return 1; }
    if (p - 0x1F7D8000u < 0x10u) { uart_write(p - 0x1F7D8000u, v); return 1; }
    if (p == 0x1F000000u) { flash_cs = v & 0xFFFF; return 1; }
    if (p - 0x1F700000u < 0x10000u) {
        flash_addr = (p - 0x1F700000u) | ((v & 0xFF) << 16);
        static int dbg = -1; if (dbg < 0) dbg = getenv("UJL_FLASH_LOG") != NULL;
        if (dbg) rt_log("flash: cs %x addr %06x v=%x ra=%08x a0=%08x a1=%08x a2=%08x", flash_cs, flash_addr, v, g_cpu->r[31], g_cpu->r[4], g_cpu->r[5], g_cpu->r[6]);
        return 1;
    }
    if ((p >= 0x1F000000u && p < 0x1F800000u) || (p >= 0x1FA00000u && p < 0x1FC00000u)) {
        note(p, 1, v, size);
        return 1;
    }
    return 0;
}

/* ---- inputs: the sub-CPU publishes raw switch words at shared +0x3140 (word 0) and +0x3142 (word 1), active
   high. The game maps them through a 12-entry {raw mask, logical bit} table at 8006a008 (F_8002bab4) into
   per-word records at 800a4d90 (14 bytes: +2 previous, +4 current, +6 pressed, +8 released).
   Boot check 800347e4: raw 0x0004 clear in word 0 = ERROR 03, in word 1 = ERROR 04; with an error, raw 0x2000
   clear in word 1 adds ERROR 05; raw 0x1000 in word 1 skips the check. Treated as "hardware connected" sense
   lines and held set. Button bits: to do (from the test menu's input test). */
#define IN_IDLE0 0x0004u
#define IN_IDLE1 (0x0004u | 0x2000u)

void board_vblank(void) {
    sh16w(0x3140, IN_IDLE0);
    sh16w(0x3142, IN_IDLE1);
}

/* Namco System 12 board space. Registers are added here as the game's accesses show what it needs; every
   unknown access is logged once per address (UJL_BOARD_LOG=1 logs all of them). */
#include "psx.h"
#include "board.h"
static inline uint32_t mem_r32_phys(uint32_t p) { uint32_t v; memcpy(&v, g_ram + (p & PSX_RAM_MASK), 4); return v; }
#include <stdlib.h>
#include <SDL3/SDL.h>

uint8_t *g_flash[2];

static uint8_t *load_pair(const char *dir, const char *lo, const char *hi) {
    size_t n1 = 0, n2 = 0;
    uint8_t *a = rom_load(dir, lo, &n1), *b = rom_load(dir, hi, &n2), *out = NULL;
    if (a && b && n1 == 0x800000 && n2 == 0x800000 && (out = malloc(0x1000000)))
        for (size_t i = 0; i < 0x800000; i++) { out[i * 2] = a[i]; out[i * 2 + 1] = b[i]; }
    else rt_log("cannot read flash pair %s + %s in %s", lo, hi, dir);
    SDL_free(a); SDL_free(b);
    return out;
}

static int subcpu_init(const char *dir);
static int subcpu_lle;
bool board_flash_init(const char *dir) {
    {   const char *e = getenv("UJL_SUBCPU");
        subcpu_lle = !(e && !strcmp(e, "hle")) && subcpu_init(dir); }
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
#define SHARED_SIZE 0x10000u /* 64 KB; the H8 keeps its stack and work RAM above +0x4000 */
static uint8_t shared[SHARED_SIZE];

static uint16_t sh16(uint32_t off) { uint16_t v; memcpy(&v, shared + off, 2); return v; }
static void sh16w(uint32_t off, uint16_t v) { memcpy(shared + off, &v, 2); }

/* ---- sub-CPU emulation (default; UJL_SUBCPU=hle keeps the shared-RAM HLE below instead) ----
   H8/3002 at 16.9344 MHz running ul1vera.11s (word-swapped image). Its map: 0x000000 program ROM, 0x080000
   shared RAM (64 KB; stack at 0x088000 down), 0x280000 C352,
   0x300000/0x300002 switch inputs. IRQ1 is vblank. The C352 (88.2 kHz output) plays the two wave ROMs. */
#include "h8.h"
#include "c352.h"
#define H8_HZ 16934400.0
#define C352_HZ 88200.0 /* 33.8688 MHz / 384: the guitar samples (14 kHz) come out at 14 kHz with the pitch values the H8 writes */
static uint8_t *h8_rom;
static uint8_t *wave_rom;
static uint16_t h8_in[2] = {0xFFFF, 0xFFFF};
static uint8_t h8_dsw = 0xFF, h8_porta, h8_portb;
static int32_t c352_buf[4096 * 2];
static int32_t c352_peak; /* UJL_SOUND_PEAK=1: largest C352 sample per second */
static int c352_n;

static void h8_note(const char *what, uint32_t a, uint32_t v) {
    static uint32_t seen_a[256]; static int n;
    for (int i = 0; i < n; i++) if (seen_a[i] == (a | (what[0] == 'w' ? 0x80000000u : 0))) return;
    if (n < 256) seen_a[n++] = a | (what[0] == 'w' ? 0x80000000u : 0);
    rt_log("h8: %s %06x = %04x (pc %06x)", what, a, v, g_h8_pc);
}
uint16_t h8_bus_read16(uint32_t a) {
    if (a < 0x80000) return (uint16_t)(h8_rom[a] << 8 | h8_rom[a + 1]);
    if (a >= 0x80000 && a < 0x90000) return sh16(a - 0x80000);
    if (a >= 0x280000 && a < 0x288000) return c352_read((a - 0x280000) >> 1);
    if (a == 0x300000) return h8_in[0];
    if (a == 0x300002) return h8_in[1];
    h8_note("read", a, 0);
    return 0xFFFF;
}
uint8_t h8_bus_read8(uint32_t a) { uint16_t w = h8_bus_read16(a & ~1u); return (a & 1) ? (uint8_t)w : (uint8_t)(w >> 8); }
void h8_bus_write16(uint32_t a, uint16_t v) {
    if (a >= 0x80000 && a < 0x90000) { sh16w(a - 0x80000, v); return; }
    if (a >= 0x280000 && a < 0x288000) { c352_write((a - 0x280000) >> 1, v); return; }
    if (a == 0x300010 || a == 0x300030) return;
    h8_note("write", a, v);
}
void h8_bus_write8(uint32_t a, uint8_t v) {
    uint16_t w = h8_bus_read16(a & ~1u);
    w = (a & 1) ? (uint16_t)((w & 0xFF00) | v) : (uint16_t)((w & 0x00FF) | v << 8);
    h8_bus_write16(a & ~1u, w);
}
int h8_bus_port_read(uint32_t a, uint8_t *v) {
    switch (a) {
    case 0xFFFFCE: *v = h8_dsw; return 1;                          /* port 7: DIP switches */
    case 0xFFFFCF: *v = 0x02; return 1;                            /* port 8 */
    case 0xFFFFD3: *v = h8_porta; return 1;                        /* port A */
    case 0xFFFFD6: h8_portb ^= 0x40; *v = h8_portb; return 1;      /* port B: bit 6 toggles */
    }
    return 0;
}
int h8_bus_port_write(uint32_t a, uint8_t v) {
    if (a == 0xFFFFD3) { h8_porta = v; return 1; }
    if (a == 0xFFFFD6) { h8_portb = (uint8_t)((h8_portb & 0x40) | (v & 0xBF)); return 1; }
    return 0;
}

static int subcpu_init(const char *dir) {
    size_t n = 0;
    h8_rom = rom_load(dir, "ul1vera.11s", &n);
    if (!h8_rom || n != 0x80000) { rt_log("subcpu: cannot read ul1vera.11s in %s", dir); SDL_free(h8_rom); h8_rom = NULL; return 0; }
    for (size_t i = 0; i < n; i += 2) { uint8_t t = h8_rom[i]; h8_rom[i] = h8_rom[i + 1]; h8_rom[i + 1] = t; }
    uint8_t *w0, *w1;
    size_t n0 = 0, n1 = 0;
    w0 = rom_load(dir, "ul1wave0.ic2", &n0);
    w1 = rom_load(dir, "ul1wave1.ic1", &n1);
    if (w0 && w1 && n0 == 0x800000 && n1 == 0x800000 && (wave_rom = malloc(0x1000000))) {
        memcpy(wave_rom, w0, 0x800000); memcpy(wave_rom + 0x800000, w1, 0x800000);
    } else rt_log("subcpu: wave ROMs missing; sound effects will be silent");
    SDL_free(w0); SDL_free(w1);
    c352_init(wave_rom, wave_rom ? 0x1000000 : 0);
    h8_reset();
    rt_log("subcpu: H8 emulation (reset pc %06x)", g_h8_pc);
    return 1;
}

int board_subcpu_lle(void) { return subcpu_lle > 0; }

int g_guitar_both = 1;   /* setting: both guitars on both speakers in two-player songs */
/* run one vblank of sub-CPU time in slices, rendering the C352 alongside */
static void subcpu_frame(void) {
    static double h8_carry, c_carry;
    enum { SLICES = 16 };
    h8_irq(1);
    {   static int dbg = -1, fr; if (dbg < 0) dbg = getenv("UJL_H8_PC") != NULL;
        if (dbg && fr++ < 600 && fr % 10 == 0) rt_log("h8: frame %d pc %06x shared 3002=%04x", fr, g_h8_pc, sh16(0x3002)); }
    c352_n = 0;
    {   /* two players: the game pans each guitar to its player's speaker of the cabinet; UJL_GUITAR_BOTH=0/1 overrides */
        static int env = -2;
        if (env == -2) { const char *e = getenv("UJL_GUITAR_BOTH"); env = e ? atoi(e) != 0 : -1; }
        g_c352_center = (env >= 0 ? env : g_guitar_both) && song_players() == 3;
    }
    {
        static int on = -1, fr; if (on < 0) on = getenv("UJL_SOUND_PEAK") != NULL;
        if (on && ++fr % 60 == 0) { rt_log("c352: peak %d", c352_peak); c352_peak = 0; }
    }
    for (int s = 0; s < SLICES; s++) {
        h8_carry += H8_HZ / 59.94 / SLICES;
        uint64_t n = (uint64_t)h8_carry; h8_carry -= (double)n;
        h8_run(n);
        c_carry += C352_HZ / 59.94 / SLICES;
        int k = (int)c_carry; c_carry -= k;
        for (int i = 0; i < k && c352_n < 4096; i++) {
            int32_t lr[2];
            c352_render(lr);
            c352_buf[c352_n * 2] = lr[0];
            c352_buf[c352_n * 2 + 1] = lr[1];
            if (abs(lr[0]) > c352_peak) c352_peak = abs(lr[0]);
            if (abs(lr[1]) > c352_peak) c352_peak = abs(lr[1]);
            c352_n++;
        }
    }
}

/* add this frame's C352 output, resampled to n frames, into an interleaved stereo mix */
void board_mix_sound(int32_t *mix, int n) {
    /* box filter: each output sample averages the chip samples it covers (about 2), so the C352's images above
       22 kHz are attenuated instead of aliasing into the audible band */
    if (c352_n < 1 || n <= 0) return;
    for (int i = 0; i < n; i++) {
        int a = (int)((int64_t)i * c352_n / n), b = (int)((int64_t)(i + 1) * c352_n / n);
        if (b <= a) b = a + 1;
        if (b > c352_n) b = c352_n;
        int64_t l = 0, r = 0;
        for (int k = a; k < b; k++) { l += c352_buf[k * 2]; r += c352_buf[k * 2 + 1]; }
        /* C352 at 1/4 against the XA: the guitar-to-music balance measured in MAME, whose CD-XA gain is matched
           on speaking lines heard through both */
        mix[i * 2] += (int32_t)(l / (b - a) / 4);
        mix[i * 2 + 1] += (int32_t)(r / (b - a) / 4);
    }
}

static uint16_t coin_count[2];   /* the coin counters at shared +0x32c0 / +0x32c2 (board_vblank) */

static void subcpu_on_write(uint32_t off) {
    {   /* UJL_SOUND_LOG=1: sound commands (+0x100 play, +0x200 volume, +0x580) */
        static int on = -1; if (on < 0) on = getenv("UJL_SOUND_LOG") != NULL;
        if (on && !(off & 1) && off != 0x3006)
            rt_log("sound: +%03x = %04x (ra=%08x)", off, sh16(off), g_cpu->r[31]);
    }
    /* Coin payment (8002c3d8, when a game starts or continues): the game writes the coins it spends to +0x3300 /
       +0x3302 (players 1/2; +0x3240 / +0x3242 for the second counters at +0x3200 / +0x3202, which we leave at 0),
       keeps counter - N as its last-seen count, and waits for the request to read 0 before it reads the counter
       again. The I/O side subtracts N from the counter and clears the request. Without the subtraction the counter
       stayed at its old value, the game's count went back up to it and every paid credit came back as a coin. */
    if ((off == 0x3300 || off == 0x3302) && sh16(off)) {
        int p = (off - 0x3300) / 2;
        uint16_t n = sh16(off);
        coin_count[p] = coin_count[p] > n ? (uint16_t)(coin_count[p] - n) : 0;
        sh16w(0x32C0 + 2u * (uint32_t)p, coin_count[p]);
        sh16w(off, 0);
        return;
    }
    if ((off == 0x3240 || off == 0x3242) && sh16(off)) { sh16w(off, 0); return; }
    if (subcpu_lle > 0) return;
    if (off == 0x3002 && sh16(0x3002) == 0x3163) {
        sh16w(0x3002, 0x7601);
        sh16w(0x03FE, 0x07FF); /* highest sound id the sound program accepts (8002c2a8; ids above it are refused) */
        return;
    }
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
   The game writes and verifies by reading back (8002c0e4). A blank EEPROM (no "UJL PASS v1.2" signature at
   +0) gets the defaults (80031e24 -> 80031b64..80031c68). The frontend keeps it in a file (board_eeprom_load);
   the probe starts blank every run. */
#define EEPROM_BASE 0x1F140000u
static uint8_t eeprom[2048];
static char eeprom_path[1024];
static int eeprom_dirty, eeprom_quiet;
int g_free_play_default = 1;
/* the title screen's per-frame drawing ran (overrides.txt) */
extern uint32_t g_gpu_frame;
static uint32_t title_frame;
void hook_title_frame(CPU *c, uint32_t fn) { (void)c; (void)fn; title_frame = g_gpu_frame + 1; }
int board_title_shown(void) { return title_frame && g_gpu_frame + 1 - title_frame <= 12; }

int g_hide_credit_text = 1;

void board_eeprom_load(const char *path) {
    snprintf(eeprom_path, sizeof eeprom_path, "%s", path);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t n = fread(eeprom, 1, sizeof eeprom, f);
    fclose(f);
    rt_log("board: EEPROM loaded from %s (%zu bytes)", path, n);
}

void board_eeprom_save(void) {
    if (!eeprom_path[0] || !eeprom_dirty) return;
    FILE *f = fopen(eeprom_path, "wb");
    if (!f) return;
    fwrite(eeprom, 1, sizeof eeprom, f);
    fclose(f);
    eeprom_dirty = 0;
}

/* Credit text formatters (called through a table, each fills the string at a0 and returns its centring offset):
   8002d92c CREDIT(S) n (n/m) or FREE PLAY, 8002da34 CONTINUE CREDIT(S), 8002dbac FREE PLAY / INSERT (n) MORE COIN(S)
   / INSERT COIN(S), 8002dcf0 the same for continues, 8002dc80 CONTINUE n COIN(S). PRESS START (8002db78) stays.
   g_hide_credit_text blanks them (the frontend's "Hide credit text"; UJL_CREDIT_TEXT=1 shows them). */
int filter_credit_text(CPU *c, uint32_t fn) {
    (void)fn;
    static int env = -2;
    if (env == -2) { const char *e = getenv("UJL_CREDIT_TEXT"); env = e ? atoi(e) : -1; }
    if (env == 1 || (env < 0 && !g_hide_credit_text)) return 0;
    mem_w8(c->r[4], 0);
    c->r[2] = 0;
    return 1;
}

/* Coin option defaults (80031c48): game cost 2 coins, continue 1 coin, free play off. Free play defaults on here
   (g_free_play_default), and subtitles English; the operator menu still changes both. */
int filter_coin_defaults(CPU *c, uint32_t fn) {
    (void)c; (void)fn;
    mem_w8(0x802c5628u + 0x23, 2);
    mem_w8(0x802c5628u + 0x24, 1);
    const char *e = getenv("UJL_FREE_PLAY");   /* probe: UJL_FREE_PLAY=0 for the coin flow */
    mem_w8(0x802c5628u + 0x25, (e ? atoi(e) : g_free_play_default) ? 1 : 0);
    /* runs after the game-option defaults (80031bc8 sets +0x1f subtitles to 5 = Japanese): English (0) instead */
    mem_w8(0x802c5628u + 0x1f, 0);
    return 1;
}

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
    if (p - EEPROM_BASE < 0x1000u) {
        uint8_t *b = &eeprom[(p - EEPROM_BASE) >> 1];
        if (*b != (uint8_t)v) { *b = (uint8_t)v; eeprom_dirty = 1; eeprom_quiet = 0; }
        return 1;
    }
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
   high, and the per-frame reader 8002bb3c (after waiting for +0x3006 to read 0) also takes system switches from
   +0x3380 and coin counters from +0x32c0 / +0x32c2 (+0x3200 / +0x3202 too); a counter that went up is a coin.
   The game maps raw words through a 12-entry {raw mask, logical bit} table at 8006a008 (F_8002bab4) into libetc
   pad bits (start 0x800, select 0x100, up 0x1000, down 0x4000, L1 0x4 = J, R1 0x8 = C, triangle 0x10,
   circle 0x20, cross 0x40, square 0x80) kept per word at 800a4d90 (14 bytes: +2 prev, +4 current, +6 pressed,
   +8 released). Boot check 800347e4 ("ERROR 03/04/05"): logical 0x200 (raw 0x0004) must be on in both words and
   logical 0x1000 (raw 0x2000) in word 1, or logical 0x4000 (raw 0x1000) in word 1 skips the check. Those are held
   on as connected-hardware sense lines.
   Host input: g_pad_buttons[] (PS1 hardware order, active low; libetc order is its byte swap) and
   g_board_coin[] (coins to insert). */
#define IN_IDLE0 0x0004u
#define IN_IDLE1 (0x0004u | 0x2000u)
int g_board_coin[2];
int g_board_test;   /* test switch held (operator menu) */
uint16_t g_board_sys;   /* other system switches held (operator panel), +0x3380 bits */

/* word 1 holds raw 0x0004 / 0x2000 on as sense lines (and 0x1000 would skip the boot check), so player 2's Up/Down
   aren't sent; player 1's word only keeps 0x0004 for the runtime. Player 1's Up/Down are the operator menu's
   UP/DOWN SELECT. */
static uint16_t raw_from_pad(uint16_t hw_active_low, int word) {
    uint16_t pressed = (uint16_t)~hw_active_low;
    uint16_t logical = (uint16_t)(pressed << 8 | pressed >> 8);
    uint16_t raw = 0;
    for (int i = 0; i < 12; i++) {
        uint32_t e = mem_r32_phys(0x6A008u + 4u * (uint32_t)i);
        uint16_t r = (uint16_t)e, l = (uint16_t)(e >> 16);
        if ((logical & l) && r != 0x0004u && (word == 0 || (r != 0x2000u && r != 0x1000u))) raw |= r;
    }
    return raw;
}

void board_vblank(void) {
    extern void audio_vblank(void);
    extern void cdxa_vblank(void);
    if (subcpu_lle > 0) subcpu_frame();
    if (eeprom_dirty && ++eeprom_quiet == 60) board_eeprom_save();   /* a second after the last change */
    audio_vblank();
    cdxa_vblank();
    /* inputs and coins: also with the emulated H8, whose switch reader only copies from I/O-board devices it
       found on its serial port (none here), so these words are left to us */
    if (subcpu_lle <= 0) sh16w(0x3006, 0);
    uint16_t ap[2];
    autoplay_vblank(ap);   /* autoplay.c: presses for the players it drives */
    uint16_t w0 = (uint16_t)(IN_IDLE0 | raw_from_pad((uint16_t)(g_pad_buttons[0] & ~ap[0]), 0));
    uint16_t w1 = (uint16_t)(IN_IDLE1 | raw_from_pad((uint16_t)(g_pad_buttons[1] & ~ap[1]), 1));
    {   /* UJL_RAW_XOR="sec:word:mask,...": flip raw switch bits for 6 vblanks (probing the operator panel) */
        static const char *e = (const char *)1; static unsigned vbx;
        if (e == (const char *)1) e = getenv("UJL_RAW_XOR");
        vbx++;
        for (const char *q = e; q && *q;) {
            unsigned at = (unsigned)(atof(q) * 60); int word = 0; unsigned m = 0;
            const char *c = strchr(q, ':');
            if (c && sscanf(c + 1, "%d:%x", &word, &m) == 2 && vbx >= at && vbx < at + 6) { if (word) w1 ^= (uint16_t)m; else w0 ^= (uint16_t)m; }
            q = strchr(q, ','); if (q) q++;
        }
    }
    sh16w(0x3140, w0);
    sh16w(0x3142, w1);
    {   /* system switches (+0x3380, copied to 0x802c5488): bit 15 = test switch (8002c9a4). g_board_test: the frontend's
           operator-menu toggle; UJL_TEST_AT=sec turns it on from that second (probe) */
        static int test_at = -2; static unsigned vb;
        if (test_at == -2) { const char *e = getenv("UJL_TEST_AT"); test_at = e ? atoi(e) * 60 : -1; }
        vb++;
        static int test_until = -2;
        if (test_until == -2) { const char *e = getenv("UJL_TEST_UNTIL"); test_until = e ? atoi(e) * 60 : -1; }
        if (test_at >= 0 && vb >= (unsigned)test_at && (test_until < 0 || vb < (unsigned)test_until)) g_board_test = 1;
        else if (test_at >= 0 && test_until >= 0 && vb == (unsigned)test_until) g_board_test = 0;
        uint16_t sys = (uint16_t)((g_board_test ? 0x8000u : 0) | g_board_sys);
        {   /* UJL_SYS_PRESS="sec:mask,...": hold extra system-switch bits for 6 vblanks (probing the panel) */
            static const char *e = (const char *)1;
            if (e == (const char *)1) e = getenv("UJL_SYS_PRESS");
            for (const char *q = e; q && *q;) {
                unsigned at = (unsigned)(atof(q) * 60); const char *c = strchr(q, ':');
                if (c && vb >= at && vb < at + 6) sys |= (uint16_t)strtoul(c + 1, NULL, 16);
                q = strchr(q, ','); if (q) q++;
            }
        }
        sh16w(0x3380, sys);
    }
    for (int p = 0; p < 2; p++)
        if (g_board_coin[p] > 0) { g_board_coin[p]--; coin_count[p]++; }
    sh16w(0x32C0, coin_count[0]);
    sh16w(0x32C2, coin_count[1]);
}

#include <math.h>
/* CD-XA daughterboard ("Xapcb"): an SH-2 with its own RAM, a CD drive (IDE) and XA audio output.
   The main CPU sees:
     0x1f7c0000..0x1f7cffff  SH-2 RAM, 16-bit wide, big-endian byte order. The game uploads 0x9000 bytes of SH-2
                             program at 0 (80042fac: "SH2 Trf Program") and uses 0x9000.. as a mailbox / command
                             queue (+0 status word, +0x60/+0x6a/+0x98/+0xa0 parameters, 32 command slots of 16
                             bytes at +0xe4, +0x486a.. four version words).
     0x1f7d6000..0x1f7d601f  board control: +0 / +0x18 reset lines, +2 boot strobe, +0x1a select SRAM boot,
                             +0x10, +0x12 more control.
     0x1f7d7000              volume.
   Bring-up (80040e00): write 0x16a to the status word, strobe +2 ("SH2 Cram Boot"), wait for status 0; select SRAM
   boot (+0x1a = 1), strobe again ("SH2 Sram Boot"), wait for 0x317; write 0x530, wait for 0x7f6 ("Ready Wait").
   HLE: the SH-2 program is not run; the handshake values are produced here. Command servicing: to do. */
#include "psx.h"
#include "board.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define XA_RAM_BASE 0x1F7C0000u
#define XA_RAM_SIZE 0x10000u
#define XA_MBOX     0x9000u
#define XA_CTL_BASE 0x1F7D6000u

static uint8_t xa_ram[XA_RAM_SIZE];   /* stored as the SH-2 sees it: big-endian halfwords */
static int sram_boot;

static uint16_t ram16(uint32_t off) { return (uint16_t)(xa_ram[off & ~1u] << 8 | xa_ram[(off & ~1u) + 1]); }
static void ram16w(uint32_t off, uint16_t v) { xa_ram[off & ~1u] = (uint8_t)(v >> 8); xa_ram[(off & ~1u) + 1] = (uint8_t)v; }

static void put32(uint32_t off, uint32_t v) { ram16w(off, (uint16_t)(v >> 16)); ram16w(off + 2, (uint16_t)v); }

static void dump_program(void) {
    const char *path = getenv("UJL_SH2_DUMP");
    if (!path) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(xa_ram, 1, XA_MBOX, f);
    fclose(f);
    rt_log("cdxa: SH-2 program written to %s", path);
}

/* Command queue: 32 slots of 16 bytes at mailbox +0xe4: +0 id, +2 command (1..27), +4 state, +6/+8/+0xc params.
   The main CPU fills a slot and writes a request code to +4 last (0x1af3 for most commands; 0x312b, 0x31be,
   0x3500, 0x3505, 0x3c83 ... for some). The poller (80041c98) reads +4: 0x1af3 = done (result copied by command
   from mailbox fields), 0x1a42 = error, 0 = aborted, anything else = still pending.
   HLE: complete every request at once and log it. */
#define XA_SLOTS 0x90E4u
#define XA_DONE  0x1AF3u

/* ---- streaming. A stream read (request 0x3500, from DsRead2 80042ae8: +0xc = start sector) runs at 2x speed.
   Data sectors go to SH-2 RAM buffers at 0x808 k (8-byte prefix, then the 2048 user bytes, in the main CPU's byte
   order); mailbox +0xbc = buffers filled, +0xb4 = streaming. IRQ 10 runs the game's callback (80045dc0), which
   copies them, clears +0xbc and acks by writing 1 to 0x1f7d601e. XA audio sectors (Mode 2 Form 2, audio) whose
   file / channel match the filter (mailbox +0x62 / +0x64, set by Setfilter) are played. */
#define MB_FILE   0x9062u
#define MB_CHAN   0x9064u
#define MB_STREAM 0x90B4u
#define MB_NBUF   0x90BCu
#define BUF_STRIDE 0x808u
#define MAX_BUFS  16
#define SECTOR_2X (PSX_CLOCK / 150)
#define SECTOR_1X (PSX_CLOCK / 75)
/* Read request 0x3500: slot +8 = 1 reads at double speed (movies, stereo XA), 0 at single speed (the 8-channel
   mono 37.8 kHz song files such as \S1\ST1.XA, which play at 75 sectors/s: 9.375 sectors per channel). */
static uint32_t sector_time = SECTOR_2X;

void audio_xa_sector(const uint8_t *s, uint32_t lba);
int audio_xa_position(uint32_t *lba, uint32_t *played, uint32_t *total);
uint32_t audio_xa_stride(void);
void audio_xa_reset(void);
bool disc_ready(void);

static int streaming, irq_pending;
static uint32_t stream_lba, stream_gen;
static uint64_t next_at;
static int log_on = -1;
#define QCAP 32
static uint8_t queue[QCAP][2352];
static int qn;

static void put_sector(int k, const uint8_t *sec) {
    uint8_t *b = xa_ram + BUF_STRIDE * (uint32_t)k;
    for (int i = 0; i < 8; i++) b[i ^ 1] = sec[16 + i];                 /* prefix: subheader (guess) */
    for (int i = 0; i < 2048; i++) b[(8 + i) ^ 1] = sec[24 + i];        /* main CPU reads natural byte order */
}

static void flush(void) {
    if (irq_pending || !qn) return;
    int n = qn < MAX_BUFS ? qn : MAX_BUFS;
    for (int k = 0; k < n; k++) put_sector(k, queue[k]);
    memmove(queue, queue[n], (size_t)(qn - n) * 2352);
    qn -= n;
    ram16w(MB_NBUF, (uint16_t)n);
    irq_pending = 1;
    irq_raise(IRQ_LIGHTPEN); /* IRQ 10 */
}

static void stream_tick(void *ctx) {
    if ((uintptr_t)ctx != stream_gen || !streaming) return;
    if (qn < QCAP) {
        uint8_t *sec = queue[qn];
        uint32_t lba = stream_lba++;
        disc_read_sector(lba, sec);
        uint8_t file = sec[16], chan = sec[17], sub = sec[18];
        if ((sub & 0x24) == 0x24) {
            int take = file == (uint8_t)ram16(MB_FILE) && (chan & 31) == (ram16(MB_CHAN) & 31);
            if (take) audio_xa_sector(sec, lba);
            {   /* UJL_XA_STATS=1: audio sectors per second, taken / seen, by channel */
                static int on = -1, n_take, n_all; static uint32_t chans; static uint64_t t0;
                if (on < 0) on = getenv("UJL_XA_STATS") != NULL;
                if (on) {
                    n_all++; n_take += take; chans |= 1u << (chan & 31);
                    if (g_now - t0 > PSX_CLOCK) {
                        rt_log("xa: %d/%d audio sectors taken, channels %08x, filter file %d chan %d, coding %02x, lba %u",
                               n_take, n_all, chans, ram16(MB_FILE), ram16(MB_CHAN), sec[19], lba);
                        n_take = n_all = 0; chans = 0; t0 = g_now;
                    }
                }
            }
        } else qn++;
        flush();
    } /* else: the game is behind; hold the drive this tick */
    next_at += sector_time;
    if (next_at + sector_time * 8 < g_now) next_at = g_now;
    sched_add(next_at, stream_tick, ctx, EV_CD_SECTOR);
}

static void stream_start(uint32_t lba, int double_speed) {
    sector_time = double_speed ? SECTOR_2X : SECTOR_1X;
    streaming = 1;
    stream_lba = lba;
    stream_gen++;
    qn = 0;
    irq_pending = 0;
    ram16w(MB_STREAM, 1);
    audio_xa_reset();
    next_at = g_now + SECTOR_2X * 3;
    sched_add(next_at, stream_tick, (void *)(uintptr_t)stream_gen, EV_CD_SECTOR);
}

void audio_xa_reset(void);
static void stream_stop(void) {
    if (streaming) audio_xa_reset(); /* drop buffered audio: the stop is audible at once, as on the drive */
    streaming = 0;
    stream_gen++;
    qn = 0;
    ram16w(MB_STREAM, 0);
}

static void stream_ack(void) {
    irq_pending = 0;
    flush();
}

/* File search (800419d8, request 0x3300): path at mailbox +0x304 (two characters per halfword, first in the high
   byte, so natural order in SH-2 RAM); answer = start sector at +0x2ec and size at +0x2f0 (u32, high half first). */
#define MB_PATH  0x9304u
#define MB_POS   0x92ECu
#define MB_SIZE  0x92F0u
bool disc_find_file(const char *path, uint32_t *lba, uint32_t *size);
static void search_file(void) {
    char path[257];
    int i = 0;
    for (; i < 256 && xa_ram[MB_PATH + i]; i++) path[i] = (char)xa_ram[MB_PATH + i];
    path[i] = 0;
    uint32_t lba = 0, size = 0;
    bool ok = disc_find_file(path, &lba, &size);
    if (log_on < 0) log_on = getenv("UJL_CDXA_LOG") != NULL;
    if (log_on || !ok) rt_log("cdxa: search %s -> %s sector %u size %u", path, ok ? "found" : "NOT FOUND", lba, size);
    put32(MB_POS, ok ? lba : 0);
    put32(MB_SIZE, ok ? size : 0);
}

/* Play position (read by 800425c0, the song clock): +0x88 = disc sector of the XA block AFTER the one being heard: the
   SH-2 plays from two buffers, and its end-of-buffer interrupt (0xb9c) starts one and decodes the next block into the
   other, setting +0x88 there (0x2dc6). Reporting the heard block ran the song clock 107 ms behind the music. +0x8e =
   frames of the heard block played, +0x94 = its length; the game adds 8 * played / length (the 8-channel interleave). +0x78 is
   compared first: when it is >= +0x88 the game uses it as the position as-is. Refreshed every vblank. */
void cdxa_vblank(void) {
    uint32_t lba, played, total;
    if (audio_xa_position(&lba, &played, &total)) {
        put32(0x9078, 0);
        static int old = -1;   /* UJL_XA_POS_HEARD=1: the old way, to compare */
        if (old < 0) old = getenv("UJL_XA_POS_HEARD") != NULL;
        put32(0x9088, old ? lba : lba + audio_xa_stride());
        put32(0x908C, played);
        put32(0x9094, total ? total : 1);
    } else if (streaming) {
        put32(0x9078, stream_lba);
        put32(0x9088, stream_lba);
    }
}

static void slot_written(uint32_t slot) {
    uint16_t state = ram16(slot + 4);
    {   static int on = -1; if (on < 0) on = getenv("UJL_CDXA_ALLCMD") != NULL;
        if (on) rt_log("cdxa: slot id %04x cmd %u state %04x p6 %04x p8 %04x (ra=%08x)", ram16(slot), ram16(slot + 2), state,
                       ram16(slot + 6), ram16(slot + 8), g_cpu->r[31]); }
    if (state == 0 || state == XA_DONE || state == 0x1A42u) return;
    uint16_t cmd = ram16(slot + 2);
    uint32_t pc = (uint32_t)ram16(slot + 12) << 16 | ram16(slot + 14);
    if (log_on < 0) log_on = getenv("UJL_CDXA_LOG") != NULL;
    static int n;
    if (n++ < 200 || log_on)
        rt_log("cdxa: cmd %2u id %04x req %04x p6 %04x p8 %04x pc %08x (ra=%08x)", cmd, ram16(slot), state,
               ram16(slot + 6), ram16(slot + 8), pc, g_cpu->r[31]);
    if (log_on) rt_log("cdxa:   slot %04x %04x %04x %04x %04x %04x %04x %04x", ram16(slot), ram16(slot + 2), ram16(slot + 4),
                       ram16(slot + 6), ram16(slot + 8), ram16(slot + 10), ram16(slot + 12), ram16(slot + 14));
    if (state == 0x3500u) stream_start(pc, ram16(slot + 8) != 0);
    else if (state == 0x3300u) search_file();
    else if (cmd == 8 || cmd == 9 || cmd == 7) stream_stop();
    ram16w(slot + 4, XA_DONE);
}

static void mbox_written(uint16_t v) {
    if (v == 0x0530) ram16w(XA_MBOX, 0x07F6);
}

static void ctl_written(uint32_t off, uint32_t v) {
    {   static int on = -1; if (on < 0) on = getenv("UJL_XA_CTL_LOG") != NULL;
        if (on) rt_log("cdxa: ctl +%02x = %04x (ra=%08x)", off, v & 0xFFFF, g_cpu->r[31]); }
    switch (off) {
    case 0x1a: sram_boot = v & 1; break;
    case 0x1e: if (v & 1) stream_ack(); break;
    case 0x02:
        if (v & 1) {
            if (sram_boot) dump_program();
            ram16w(XA_MBOX, sram_boot ? 0x0317 : 0x0000);
        }
        break;
    default: break;
    }
}

int cdxa_read(uint32_t p, int size, uint32_t *out) {
    if (p - XA_RAM_BASE < XA_RAM_SIZE) {
        uint32_t off = p - XA_RAM_BASE;
        {   /* UJL_CDXA_READS=1: first read of each mailbox field (outside the command slots) */
            static int on = -1; static uint8_t seen[0x1000];
            if (on < 0) on = getenv("UJL_CDXA_READS") != NULL;
            if (on && off >= XA_MBOX && off < XA_MBOX + 0x1000 && !(off - XA_SLOTS < 0x200) && !seen[off - XA_MBOX]) {
                seen[off - XA_MBOX] = 1;
                rt_log("cdxa: read +%03x (ra=%08x)", off - XA_MBOX, g_cpu->r[31]);
            }
        }
        /* main CPU byte lanes: address bit 0 = 0 is the SH-2's low byte (offset +1 in big-endian order) */
        if (size == 1) *out = xa_ram[off ^ 1];
        else if (size == 2) *out = ram16(off);
        else *out = (uint32_t)ram16(off) | (uint32_t)ram16(off + 2) << 16;
        return 1;
    }
    if (p - XA_CTL_BASE < 0x20u) { *out = 0; return 1; }
    return 0;
}

/* ---- MB87078 electronic volume (0x1f7f8000..0x1f7f80ff): the data is the word offset of the address, and writes
   alternate between the control latch (D0-1 channel, D2 EN, D3 C0 = 0 dB, D4 C32 = -32 dB) and the 6-bit gain
   latch (0x3f = 0 dB, 0.5 dB steps), which applies to the channel last selected. Channels 0/1 set the XA output
   (left/right). The game mutes them when Lammy fails, while the stream runs on until CONTINUE. */
void audio_xa_gain(int ch, float g);
static unsigned vol_toggle;
static uint8_t vol_control;
static void volume_write(uint32_t off) {
    uint8_t d = (uint8_t)((off >> 1) & 0xFF);
    vol_toggle ^= 1;
    if (vol_toggle) { vol_control = d & 0x1F; return; }
    unsigned ch = vol_control & 3, idx;
    if (!(vol_control & 0x04)) idx = 65;          /* EN = 0: -infinity */
    else if (vol_control & 0x10) idx = 64;        /* C32: -32 dB */
    else if (vol_control & 0x08) idx = 0;         /* C0: 0 dB */
    else idx = ~d & 0x3F;
    float g = idx >= 65 ? 0.0f : powf(10.0f, -0.5f * (float)idx / 20.0f);
    static int on = -1; if (on < 0) on = getenv("UJL_XA_VOL_LOG") != NULL;
    if (on) rt_log("cdxa: volume ch%u = %s%.1f dB (ra=%08x)", ch, idx >= 65 ? "-inf " : "", idx >= 65 ? 0.0 : -0.5 * idx, g_cpu->r[31]);
    audio_xa_gain((int)ch, g);
}

int cdxa_write(uint32_t p, uint32_t v, int size) {
    if (p - 0x1F7F8000u < 0x100u) { volume_write(p - 0x1F7F8000u); return 1; }
    if (p - XA_RAM_BASE < XA_RAM_SIZE) {
        uint32_t off = p - XA_RAM_BASE;
        {   /* UJL_CDXA_WRITES=1: mailbox writes outside the command slots */
            static int on = -1;
            if (on < 0) { const char *e = getenv("UJL_CDXA_WRITES"); on = e ? (*e == '2' ? 2 : 1) : 0; }
            if (on == 2 || (on && ((off >= XA_MBOX + 0x1000) || (off >= XA_MBOX && off < XA_MBOX + 0x1000 && !(off - XA_SLOTS < 0x200) && off != MB_NBUF))))
                rt_log("cdxa: write %05x = %04x (ra=%08x)", off, v & 0xFFFF, g_cpu->r[31]);
        }
        if (size == 1) xa_ram[off ^ 1] = (uint8_t)v;
        else if (size == 2) ram16w(off, (uint16_t)v);
        else { ram16w(off, (uint16_t)v); ram16w(off + 2, (uint16_t)(v >> 16)); }
        if (off == XA_MBOX && size >= 2) mbox_written((uint16_t)v);
        if (off - XA_SLOTS < 32u * 16u && ((off - XA_SLOTS) & 15u) == 4u && size >= 2) slot_written(off - 4u);
        return 1;
    }
    if (p - XA_CTL_BASE < 0x20u) { ctl_written(p - XA_CTL_BASE, v); return 1; }
    if (p - 0x1F7D7000u < 0x10u) {   /* volume */
        static int on = -1; if (on < 0) on = getenv("UJL_XA_VOL_LOG") != NULL;
        if (on) rt_log("cdxa: volume +%x = %04x size %d (ra=%08x)", p - 0x1F7D7000u, v, size, g_cpu->r[31]);
        return 1;
    }
    return 0;
}

#include <SDL3/SDL.h>
char g_arcade_cd[2048];   /* the arcade CD image the setup screen chose; empty = look next to the ROM folder */
void cdxa_open_disc(const char *rom_dir) {
    const char *env = getenv("UJL_CD");
    if (env) { if (!disc_open(env)) rt_log("cdxa: cannot open %s", env); return; }
    if (g_arcade_cd[0]) { if (!disc_open(g_arcade_cd)) rt_log("cdxa: cannot open %s", g_arcade_cd); return; }
    char dir[1024];
    SDL_snprintf(dir, sizeof dir, "%s/../cd", rom_dir);
    int n = 0;
    char **list = SDL_GlobDirectory(dir, "*.img", 0, &n);
    if (!list || !n) { SDL_free(list); list = SDL_GlobDirectory(dir, "*.bin", 0, &n); }
    if (list && n) {
        char path[1200];
        SDL_snprintf(path, sizeof path, "%s/%s", dir, list[0]);
        disc_open(path);
    } else rt_log("cdxa: no CD image (set UJL_CD or put it in %s)", dir);
    SDL_free(list);
}

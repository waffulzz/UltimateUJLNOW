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

#define XA_RAM_BASE 0x1F7C0000u
#define XA_RAM_SIZE 0x10000u
#define XA_MBOX     0x9000u
#define XA_CTL_BASE 0x1F7D6000u

static uint8_t xa_ram[XA_RAM_SIZE];   /* stored as the SH-2 sees it: big-endian halfwords */
static int sram_boot;

static uint16_t ram16(uint32_t off) { return (uint16_t)(xa_ram[off & ~1u] << 8 | xa_ram[(off & ~1u) + 1]); }
static void ram16w(uint32_t off, uint16_t v) { xa_ram[off & ~1u] = (uint8_t)(v >> 8); xa_ram[(off & ~1u) + 1] = (uint8_t)v; }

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

static void slot_written(uint32_t slot) {
    uint16_t state = ram16(slot + 4);
    if (state == 0 || state == XA_DONE || state == 0x1A42u) return;
    static int n;
    if (n++ < 200 || getenv("UJL_CDXA_LOG"))
        rt_log("cdxa: cmd %2u id %04x req %04x p6 %04x p8 %04x pc %04x%04x (ra=%08x)", ram16(slot + 2), ram16(slot),
               state, ram16(slot + 6), ram16(slot + 8), ram16(slot + 12), ram16(slot + 14), g_cpu->r[31]);
    ram16w(slot + 4, XA_DONE);
}

static void mbox_written(uint16_t v) {
    if (v == 0x0530) ram16w(XA_MBOX, 0x07F6);
}

static void ctl_written(uint32_t off, uint32_t v) {
    switch (off) {
    case 0x1a: sram_boot = v & 1; break;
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
        /* main CPU byte lanes: address bit 0 = 0 is the SH-2's low byte (offset +1 in big-endian order) */
        if (size == 1) *out = xa_ram[off ^ 1];
        else if (size == 2) *out = ram16(off);
        else *out = (uint32_t)ram16(off) | (uint32_t)ram16(off + 2) << 16;
        return 1;
    }
    if (p - XA_CTL_BASE < 0x20u) { *out = 0; return 1; }
    return 0;
}

int cdxa_write(uint32_t p, uint32_t v, int size) {
    if (p - XA_RAM_BASE < XA_RAM_SIZE) {
        uint32_t off = p - XA_RAM_BASE;
        if (size == 1) xa_ram[off ^ 1] = (uint8_t)v;
        else if (size == 2) ram16w(off, (uint16_t)v);
        else { ram16w(off, (uint16_t)v); ram16w(off + 2, (uint16_t)(v >> 16)); }
        if (off == XA_MBOX && size >= 2) mbox_written((uint16_t)v);
        if (off - XA_SLOTS < 32u * 16u && ((off - XA_SLOTS) & 15u) == 4u && size >= 2) slot_written(off - 4u);
        return 1;
    }
    if (p - XA_CTL_BASE < 0x20u) { ctl_written(p - XA_CTL_BASE, v); return 1; }
    if (p == 0x1F7D7000u) return 1; /* volume */
    return 0;
}

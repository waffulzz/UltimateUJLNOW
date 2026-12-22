#include <stdio.h>
#include <math.h>
/* Audio mixer: XA-ADPCM from the CD-XA board (decoder adapted from UltimateUJL's cdrom.c) resampled to 44.1 kHz
   stereo and handed to the frontend once per vblank (host_audio_push). The board's own sound chip joins later. */
#include "psx.h"
#include <stdlib.h>

#define OUT_RATE 44100
void host_audio_push(const int16_t *lr, int frames);
void board_mix_sound(int32_t *mix, int n);

/* XA input ring, stereo frames at the source rate */
#define XA_RING 65536
static int16_t xa_ring[XA_RING][2];
static uint32_t xa_w, xa_r;          /* frame counters (wrap with the ring) */
static int xa_rate = 37800;
static uint32_t xa_frac;             /* 16.16 position between xa_r and xa_r+1 */
static int xa_volume = 256;          /* 0..256 */

static const int xa_pos[4] = {0, 60, 115, 98};
static const int xa_neg[4] = {0, 0, -52, -55};
static int32_t xa_hist[2][2];

/* Which sector is playing: one entry per decoded sector (its disc sector and first ring frame). */
#define SEGS 64
static struct { uint32_t lba, start, frames; } seg[SEGS];
static uint32_t seg_w, seg_r;
static uint32_t cur_lba, cur_played, cur_total = 2016;
static int have_pos;

void audio_xa_reset(void) { memset(xa_hist, 0, sizeof xa_hist); xa_r = xa_w; xa_frac = 0; seg_r = seg_w; have_pos = 0; }

/* the XA sector being heard: its disc sector, frames played of it and its length (source-rate frames) */
/* disc distance from the block being heard to the next one of its channel (8 in the 8-channel song files) */
uint32_t audio_xa_stride(void) {
    static uint32_t stride = 8;
    if (seg_w - seg_r >= 2) {
        uint32_t d = seg[(seg_r + 1) % SEGS].lba - seg[seg_r % SEGS].lba;
        if (d >= 1 && d <= 32) stride = d;
    }
    return stride;
}
int audio_xa_position(uint32_t *lba, uint32_t *played, uint32_t *total) {
    if (!have_pos) return 0;
    *lba = cur_lba; *played = cur_played; *total = cur_total;
    return 1;
}

static void track_position(void) {
    while (seg_w != seg_r) {
        uint32_t i = seg_r % SEGS;
        uint32_t into = xa_r - seg[i].start;
        if (into < seg[i].frames) { cur_lba = seg[i].lba; cur_played = into; cur_total = seg[i].frames; have_pos = 1; return; }
        if (seg_w - seg_r == 1) { cur_lba = seg[i].lba; cur_played = seg[i].frames; cur_total = seg[i].frames; have_pos = 1; return; }
        seg_r++;
    }
}
void audio_xa_volume(int v) { xa_volume = v < 0 ? 0 : v > 256 ? 256 : v; }
/* the CD-XA board's MB87078 electronic volume, channel 0 = left, 1 = right (0..1); applied with a short ramp */
static float xa_gain_target[2] = {1, 1}, xa_gain[2] = {1, 1};
/* user volumes (frontend menu): master, music (XA) and sound chip (C352), 0..1 */
float g_vol_master = 1.0f, g_vol_music = 1.0f, g_vol_sfx = 1.0f;
void audio_xa_gain(int ch, float g) { if (ch >= 0 && ch < 2) xa_gain_target[ch] = g; }

/* s: a full 2352-byte Mode 2 Form 2 sector */
void audio_xa_sector(const uint8_t *s, uint32_t lba) {
    uint8_t coding = s[16 + 3];
    int stereo = (coding & 3) == 1;
    int rate = (coding & 0x0C) ? 18900 : 37800;
    int bits8 = (coding & 0x30) == 0x10;
    static int16_t out[18 * 8 * 28 * 2];
    int nout = 0;
    const uint8_t *g = s + 24;
    for (int grp = 0; grp < 18; grp++, g += 128) {
        int units = bits8 ? 4 : 8;
        for (int u = 0; u < units; u++) {
            uint8_t prm = g[4 + u];
            int shift = prm & 0x0F, filt = (prm >> 4) & 3;
            int ch = stereo ? (u & 1) : 0;
            int32_t *h = xa_hist[ch];
            for (int j = 0; j < 28; j++) {
                int32_t smp;
                if (bits8) smp = (int16_t)((uint16_t)g[16 + j * 4 + u] << 8);
                else {
                    uint8_t b = g[16 + j * 4 + (u >> 1)];
                    smp = (int16_t)((uint16_t)((u & 1) ? (b >> 4) : (b & 15)) << 12);
                }
                smp >>= shift > 12 ? 9 : shift;
                smp += (h[0] * xa_pos[filt] + h[1] * xa_neg[filt] + 32) >> 6;
                if (smp > 32767) smp = 32767;
                if (smp < -32768) smp = -32768;
                h[1] = h[0];
                h[0] = smp;
                if (stereo) out[(grp * (units / 2) * 28 + (u >> 1) * 28 + j) * 2 + ch] = (int16_t)smp;
                else out[grp * units * 28 + u * 28 + j] = (int16_t)smp;
            }
        }
        nout = stereo ? (grp + 1) * (units / 2) * 28 : (grp + 1) * units * 28;
    }
    xa_rate = rate;
    if (seg_w - seg_r >= SEGS) seg_r++;
    seg[seg_w % SEGS].lba = lba;
    seg[seg_w % SEGS].start = xa_w;
    seg[seg_w % SEGS].frames = (uint32_t)nout;
    seg_w++;
    for (int i = 0; i < nout; i++) {
        if (xa_w - xa_r >= XA_RING - 1) break; /* ring full: drop */
        int16_t l = stereo ? out[i * 2] : out[i], r = stereo ? out[i * 2 + 1] : out[i];
        xa_ring[xa_w % XA_RING][0] = l;
        xa_ring[xa_w % XA_RING][1] = r;
        xa_w++;
    }
}

/* master stage: the XA arrives at the game's MB87078 setting (-8.5 dB in a stage) and the C352 at 1/4, so the
   mix is brought up; peaks above the knee are compressed smoothly toward full scale instead of hard-clipped (the
   C352's layered guitar voices sum past 16 bits, and hard clipping sounded bit-crushed) */
#define MASTER_GAIN 1.4f
#define KNEE 24000.0f
static inline int16_t limit16(int32_t x) {
    float v = (float)x * MASTER_GAIN, a = fabsf(v);
    if (a > KNEE) {
        float room = 32767.0f - KNEE, over = a - KNEE;
        a = KNEE + room * over / (over + room);   /* approaches 32767, never reaches it */
        v = v < 0 ? -a : a;
    }
    return (int16_t)lrintf(v);
}

/* called once per vblank: produce one frame's worth of output */
void audio_vblank(void) {
    static double carry;
    static int16_t buf[2048 * 2];
    carry += (double)OUT_RATE / 59.94;
    int n = (int)carry;
    carry -= n;
    if (n > 2048) n = 2048;
    uint32_t step = (uint32_t)(((uint64_t)xa_rate << 16) / OUT_RATE);
    static int32_t mix[2048 * 2];
    memset(mix, 0, sizeof mix);
    for (int i = 0; i < n; i++) {
        int32_t l = 0, r = 0;
        if (xa_w - xa_r >= 2) {
            const int16_t *a = xa_ring[xa_r % XA_RING], *b = xa_ring[(xa_r + 1) % XA_RING];
            int32_t f = (int32_t)(xa_frac >> 4);
            l = a[0] + (((b[0] - a[0]) * f) >> 12);
            r = a[1] + (((b[1] - a[1]) * f) >> 12);
            for (int c = 0; c < 2; c++) {   /* about 5 ms to settle: no clicks on a cut */
                float d = xa_gain_target[c] - xa_gain[c];
                xa_gain[c] += fabsf(d) < 0.005f ? d : d * 0.005f * OUT_RATE / 1000.0f / 5.0f;
            }
            l = (int32_t)((l * xa_volume >> 8) * xa_gain[0]);
            r = (int32_t)((r * xa_volume >> 8) * xa_gain[1]);
            xa_frac += step;
            xa_r += xa_frac >> 16;
            xa_frac &= 0xFFFF;
        }
        mix[i * 2] = l;
        mix[i * 2 + 1] = r;
    }
    {   /* UJL_VOL="master,music,sfx" (0..1): set the user volumes, e.g. to measure one source alone */
        static int init;
        if (!init) { init = 1; const char *e = getenv("UJL_VOL"); if (e) sscanf(e, "%f,%f,%f", &g_vol_master, &g_vol_music, &g_vol_sfx); }
    }
    if (g_vol_music != 1.0f) for (int i = 0; i < n * 2; i++) mix[i] = (int32_t)(mix[i] * g_vol_music);
    if (g_vol_sfx != 1.0f) {
        static int32_t fx[2048 * 2];
        memset(fx, 0, sizeof(int32_t) * (size_t)n * 2);
        board_mix_sound(fx, n);
        for (int i = 0; i < n * 2; i++) mix[i] += (int32_t)(fx[i] * g_vol_sfx);
    } else board_mix_sound(mix, n);   /* the board's C352 (sub-CPU sound) */
    if (g_vol_master != 1.0f) for (int i = 0; i < n * 2; i++) mix[i] = (int32_t)(mix[i] * g_vol_master);
    for (int i = 0; i < n * 2; i++) buf[i] = limit16(mix[i]);
    track_position();
    host_audio_push(buf, n);
}

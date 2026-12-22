/* Namco C352: 32-voice 8-bit linear / mu-law PCM player, driven by the H8 sound program. Wave data is the board's
   two wave ROMs (ul1wave0/1, 8 MB each) read at runtime. Voice registers (8 words each): front volume (L<<8|R),
   rear volume, frequency (16.16 step per chip sample), flags, bank, start, end, loop. Word 0x202 executes the
   key-on/key-off flags of every voice. Output at the chip rate (clock / 332). */
#include "c352.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

enum {
    F_BUSY = 0x8000, F_KEYON = 0x4000, F_KEYOFF = 0x2000, F_LOOPTRG = 0x1000, F_LOOPHIST = 0x0800, F_FM = 0x0400,
    F_PHASERL = 0x0200, F_PHASEFL = 0x0100, F_PHASEFR = 0x0080, F_LDIR = 0x0040, F_LINK = 0x0020, F_NOISE = 0x0010,
    F_MULAW = 0x0008, F_FILTER = 0x0004, F_LOOP = 0x0002, F_REVERSE = 0x0001
};

typedef struct {
    uint32_t pos, counter;
    int16_t sample, last_sample;
    uint16_t vol_f, vol_r;
    uint8_t curr_vol[4];
    uint16_t freq, flags, wave_bank, wave_start, wave_end, wave_loop;
} Voice;

static Voice v[32];
unsigned g_c352_keyons;
static uint16_t control, random_seed = 0x1234;
static int16_t mulaw[256];
static const uint8_t *wave;
static uint32_t wave_mask;

void c352_init(const uint8_t *rom, uint32_t size) {
    wave = rom;
    wave_mask = size ? size - 1 : 0;
    int j = 0;
    for (int i = 0; i < 128; i++) {
        mulaw[i] = (int16_t)(j << 5);
        if (i < 16) j += 1;
        else if (i < 24) j += 2;
        else if (i < 48) j += 4;
        else if (i < 100) j += 8;
        else j += 16;
    }
    for (int i = 0; i < 128; i++) mulaw[i + 128] = (int16_t)((~mulaw[i]) & 0xFFE0);
    memset(v, 0, sizeof v);
}

static void fetch_sample(Voice *c) {
    c->last_sample = c->sample;
    if (c->flags & F_NOISE) {
        random_seed = (uint16_t)((random_seed >> 1) ^ ((-(random_seed & 1)) & 0xFFF6));
        c->sample = (int16_t)random_seed;
        return;
    }
    int8_t s = wave ? (int8_t)wave[c->pos & wave_mask] : 0;
    c->sample = (c->flags & F_MULAW) ? mulaw[(uint8_t)s] : (int16_t)(s * 256);
    uint16_t pos = (uint16_t)c->pos;
    if ((c->flags & F_LOOP) && (c->flags & F_REVERSE)) {
        if ((c->flags & F_LDIR) && pos == c->wave_loop) c->flags &= (uint16_t)~F_LDIR;
        else if (!(c->flags & F_LDIR) && pos == c->wave_end) c->flags |= F_LDIR;
        c->pos += (c->flags & F_LDIR) ? (uint32_t)-1 : 1;
    } else if (pos == c->wave_end) {
        if ((c->flags & F_LINK) && (c->flags & F_LOOP)) {
            c->pos = (uint32_t)c->wave_start << 16 | c->wave_loop;
            c->flags |= F_LOOPHIST;
        } else if (c->flags & F_LOOP) {
            c->pos = (c->pos & 0xFF0000) | c->wave_loop;
            c->flags |= F_LOOPHIST;
        } else {
            c->flags |= F_KEYOFF;
            c->flags &= (uint16_t)~F_BUSY;
            c->sample = 0;
        }
    } else c->pos += (c->flags & F_REVERSE) ? (uint32_t)-1 : 1;
}

static inline void ramp(Voice *c, int ch, uint8_t target) {
    int d = (int)c->curr_vol[ch] - target;
    if (d) c->curr_vol[ch] = (uint8_t)(c->curr_vol[ch] + (d > 0 ? -1 : 1));
}

int g_c352_center;

void c352_render(int32_t *lr) {
    int32_t out[4] = {0, 0, 0, 0};
    for (int i = 0; i < 32; i++) {
        Voice *c = &v[i];
        int32_t s = 0;
        if (c->flags & F_BUSY) {
            /* the 16.16 counter advances by freq per chip sample; one new sample each time it wraps */
            uint32_t next = c->counter + c->freq;
            if (next & 0x10000) fetch_sample(c);
            c->counter = next & 0xFFFF;
            s = c->sample;
            if (!(c->flags & F_FILTER)) s = c->last_sample + (int32_t)(((int64_t)c->counter * (c->sample - c->last_sample)) >> 16);
        }
        out[0] += (((c->flags & F_PHASEFL) ? -s : s) * c->curr_vol[0]) >> 8;
        out[2] += (((c->flags & F_PHASERL) ? -s : s) * c->curr_vol[2]) >> 8;
        out[1] += (((c->flags & F_PHASEFR) ? -s : s) * c->curr_vol[1]) >> 8;
        out[3] += (((c->flags & F_PHASEFR) ? -s : s) * c->curr_vol[3]) >> 8;
        uint8_t fl = (uint8_t)(c->vol_f >> 8), fr = (uint8_t)c->vol_f, rl = (uint8_t)(c->vol_r >> 8), rr = (uint8_t)c->vol_r;
        if (g_c352_center) { fl = fr = fl > fr ? fl : fr; rl = rr = rl > rr ? rl : rr; }
        ramp(c, 0, fl);
        ramp(c, 1, fr);
        ramp(c, 2, rl);
        ramp(c, 3, rr);
    }
    lr[0] = out[0] + out[2];
    lr[1] = out[1] + out[3];
}

uint16_t c352_read(uint32_t w) {
    if (w < 0x100) {
        Voice *c = &v[w >> 3];
        switch (w & 7) {
        case 0: return c->vol_f;   case 1: return c->vol_r;
        case 2: return c->freq;    case 3: return c->flags;
        case 4: return c->wave_bank; case 5: return c->wave_start;
        case 6: return c->wave_end; default: return c->wave_loop;
        }
    }
    if (w == 0x200) return control;
    return 0;
}

void c352_write(uint32_t w, uint16_t d) {
    if (w < 0x100) {
        Voice *c = &v[w >> 3];
        switch (w & 7) {
        case 0: c->vol_f = d; break;   case 1: c->vol_r = d; break;
        case 2: c->freq = d; break;    case 3: c->flags = d; break;
        case 4: c->wave_bank = d; break; case 5: c->wave_start = d; break;
        case 6: c->wave_end = d; break; default: c->wave_loop = d; break;
        }
        return;
    }
    if (w == 0x200) { control = d; return; }
    if (w == 0x202) {
        for (int i = 0; i < 32; i++) {
            Voice *c = &v[i];
            if (c->flags & F_KEYON) {
                g_c352_keyons++;
                {   static int on = -1; if (on < 0) on = getenv("UJL_C352_LOG") != NULL;
                    extern uint32_t g_gpu_frame;
                    if (on) fprintf(stderr, "c352: vb %u key-on v%02d flags %04x freq %04x vol %04x/%04x bank %02x start %04x end %04x loop %04x\n",
                                    g_gpu_frame, i, c->flags, c->freq, c->vol_f, c->vol_r, c->wave_bank, c->wave_start, c->wave_end, c->wave_loop); }
                c->pos = (uint32_t)c->wave_bank << 16 | c->wave_start;
                c->sample = c->last_sample = 0;
                c->counter = 0xFFFF;
                c->flags |= F_BUSY;
                c->flags &= (uint16_t)~(F_KEYON | F_LOOPHIST);
                memset(c->curr_vol, 0, sizeof c->curr_vol);
            } else if (c->flags & F_KEYOFF) {
                c->flags &= (uint16_t)~(F_BUSY | F_KEYOFF);
                c->counter = 0xFFFF;
            }
        }
    }
}

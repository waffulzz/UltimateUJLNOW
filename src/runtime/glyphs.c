/* Console button glyphs: L and R in place of the cabinet guitar's J (Joe) and C (Chin).

   The art comes from the player's own console disc. Every release (Japan, USA, Europe) carries the same note symbol
   sheet as a TIM in its boot program (4 bpp, 192x128 at VRAM 832,318, palettes at 832,502), at a different offset. The
   arcade's sheet has the same layout, place and palettes and differs only in the four J / C cells, so those are copied
   over as they are. (The discs' GUI_L / GUI_R textures say "L1" / "R1"; the console game never draws them. The
   arcade's GUI_L / GUI_R get the sheet's plain letters.)

   The mode select prompt and the tutorial guitar have large J / C pictures with no console counterpart. For those the
   letter is wiped from the arcade picture (keeping its border, background and arrow) and the console's letter is drawn
   enlarged in the nearest colors of that picture's own palette.

   Applied in VRAM: when an upload leaves exactly the arcade's picture in its place, the console version replaces it.
   Turning the setting on or off swaps whatever is in VRAM the same way. */
#include "psx.h"
#include "gpu.h"
#include "board.h"
#include <SDL3/SDL.h>
#include <stdlib.h>

char g_console_disc[2048];
int g_console_glyphs = 1;

enum { SHEET, GUI_L, GUI_R, PROMPT_J, GUITAR_J, GUITAR_C, NPICS };
/* offsets of the arcade TIMs in flash image 0, and the VRAM rectangle each one must name */
static const struct { uint32_t at; uint16_t x, y, w, h; } k_pics[NPICS] = {
    {0x7c1a0, 832, 318, 48, 128}, {0x74520, 908, 288, 4, 16}, {0x74760, 908, 304, 4, 16},
    {0xf5f60, 360, 288, 8, 32},   {0x9eaa8, 568, 381, 8, 46}, {0x9e628, 568, 349, 8, 32},
};
static uint16_t *arc[NPICS], *con[NPICS];   /* arcade and console pixels, w * h words */
static bool ready;

bool glyphs_ready(void) { return ready; }

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* the pixel block of a 4 bpp TIM at t (n bytes available) that uploads to x,y,w,h; NULL if it is anything else */
static const uint8_t *tim_pixels(const uint8_t *t, size_t n, int x, int y, int w, int h) {
    if (n < 20 || rd32(t) != 0x10 || rd32(t + 4) != 8) return NULL;
    uint32_t c = rd32(t + 8);
    if (c < 12 || c > 0x10000 || n < 8 + (size_t)c + 12 + (size_t)(w * h * 2)) return NULL;
    const uint8_t *p = t + 8 + c;
    if (rd16(p + 4) != x || rd16(p + 6) != y || rd16(p + 8) != w || rd16(p + 10) != h) return NULL;
    return p + 12;
}

/* 4 bpp pixels in a w-word-wide picture */
static int px_get(const uint16_t *p, int w, int x, int y) { return p[y * w + x / 4] >> (4 * (x & 3)) & 15; }
static void px_set(uint16_t *p, int w, int x, int y, int v) {
    uint16_t *q = p + y * w + x / 4;
    *q = (uint16_t)((*q & ~(15 << (4 * (x & 3)))) | v << (4 * (x & 3)));
}

/* The console sheet, from the disc's boot program. */
static uint16_t *console_sheet(const char *disc) {
    uint8_t *cnf = NULL, *exe = NULL;
    uint32_t n = 0, size = 0;
    char boot[64] = "";
    if (disc_image_read_file(disc, "SYSTEM.CNF", &cnf, &n) && n) {   /* BOOT = cdrom:\SCUS_944.48;1 */
        cnf[n - 1] = 0;
        const char *p = strchr((char *)cnf, ':');
        int k = 0;
        for (p = p ? p + 1 : ""; *p == '\\' || *p == '/'; p++) {}
        while (*p > ' ' && *p != ';' && k < 63) boot[k++] = *p++;
        boot[k] = 0;
    }
    free(cnf);
    if (!boot[0] || !disc_image_read_file(disc, boot, &exe, &size)) return NULL;
    uint16_t *out = NULL;
    int w = k_pics[SHEET].w, h = k_pics[SHEET].h;
    for (uint32_t i = 0; i + 20 < size && !out; i += 4) {
        const uint8_t *p = tim_pixels(exe + i, size - i, k_pics[SHEET].x, k_pics[SHEET].y, w, h);
        if (p && (out = malloc((size_t)(w * h * 2)))) memcpy(out, p, (size_t)(w * h * 2));
    }
    free(exe);
    return out;
}

/* ---- the large pictures */
enum { SHEET_BG = 3 };   /* the sheet's transparent index */
typedef struct { float r, g, b; } Rgb;
static Rgb rgb(uint16_t c) { return (Rgb){(float)(c & 31), (float)(c >> 5 & 31), (float)(c >> 10 & 31)}; }

/* Everything the picture's edge doesn't reach through `outside` indices is the panel with the letter on it: make it
   plain panel. Only rows above y1 (the tutorial's J has an arrow below). */
static void wipe_letter(uint16_t *p, int w, int h, uint32_t outside, int panel, int y1) {
    static uint8_t seen[64 * 64];
    int W = w * 4;
    memset(seen, 0, sizeof seen);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < W; x++)
            if ((x == 0 || y == 0 || x == W - 1 || y == h - 1) && (outside >> px_get(p, w, x, y) & 1)) seen[y * W + x] = 1;
    for (bool more = true; more;) {
        more = false;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < W; x++) {
                if (seen[y * W + x] || !(outside >> px_get(p, w, x, y) & 1)) continue;
                if ((x && seen[y * W + x - 1]) || (x < W - 1 && seen[y * W + x + 1]) || (y && seen[(y - 1) * W + x]) ||
                    (y < h - 1 && seen[(y + 1) * W + x])) seen[y * W + x] = more = true;
            }
    }
    for (int y = 0; y < y1; y++)
        for (int x = 0; x < W; x++) if (!seen[y * W + x]) px_set(p, w, x, y, panel);
}

/* Draw the sheet's large letter (cell column `cell`, 1 = L, 0 = R) into p at x0,y0,dw,dh: bilinear, then the nearest
   of the picture's palette colors. `fill` / `line` are the letter's own colors. */
static void draw_letter(uint16_t *p, int w, const uint16_t *pal, const uint16_t *sheet, int cell, uint16_t fill_c,
                        float x0, float y0, float dw, float dh) {
    int lx = 16, ly = 16, hx = -1, hy = -1;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++)
            if (px_get(sheet, 48, cell * 16 + x, 16 + y) != SHEET_BG) {
                lx = SDL_min(lx, x); hx = SDL_max(hx, x); ly = SDL_min(ly, y); hy = SDL_max(hy, y);
            }
    if (hx < 0) return;
    int fill = cell == 1 ? 1 : 2;   /* L: palette 832,267, 1 = letter, 2 = outline; R: 832,270, the other way round */
    Rgb cf = rgb(fill_c);
    float sx = (float)(hx - lx + 1) / dw, sy = (float)(hy - ly + 1) / dh;
    for (int y = (int)y0; y < (int)(y0 + dh + 0.999f); y++)
        for (int x = (int)x0; x < (int)(x0 + dw + 0.999f); x++) {
            float u = ((float)x + 0.5f - x0) * sx - 0.5f, v = ((float)y + 0.5f - y0) * sy - 0.5f;
            int iu = (int)SDL_floorf(u), iv = (int)SDL_floorf(v);
            float a = 0, r = 0, g = 0, b = 0;
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) {
                    int xx = iu + i, yy = iv + j;
                    float k = (i ? u - iu : 1 - (u - iu)) * (j ? v - iv : 1 - (v - iv));
                    if (xx < 0 || yy < 0 || xx > hx - lx || yy > hy - ly) continue;
                    int t = px_get(sheet, 48, cell * 16 + lx + xx, 16 + ly + yy);
                    if (t == SHEET_BG) continue;
                    a += k;
                    if (t == fill) { r += k * cf.r; g += k * cf.g; b += k * cf.b; }   /* the outline is black */
                }
            if (a <= 0.05f) continue;
            Rgb under = rgb(pal[px_get(p, w, x, y)]);
            r += (1 - a) * under.r; g += (1 - a) * under.g; b += (1 - a) * under.b;
            int best = 0;
            float bd = 1e9f;
            for (int i = 0; i < 16; i++) {
                if (!pal[i]) continue;   /* transparent */
                Rgb q = rgb(pal[i]);
                float d = (q.r - r) * (q.r - r) + (q.g - g) * (q.g - g) + (q.b - b) * (q.b - b);
                if (d < bd) { bd = d; best = i; }
            }
            px_set(p, w, x, y, best);
        }
}

/* the palette entry of `pal` nearest to c, as the letter's color (so a flat letter stays one color) */
static uint16_t nearest(const uint16_t *pal, uint16_t c) {
    Rgb a = rgb(c);
    float bd = 1e9f;
    uint16_t best = c;
    for (int i = 0; i < 16; i++) {
        Rgb q = rgb(pal[i]);
        float d = (q.r - a.r) * (q.r - a.r) + (q.g - a.g) * (q.g - a.g) + (q.b - a.b) * (q.b - a.b);
        if (pal[i] && d < bd) { bd = d; best = pal[i]; }
    }
    return best;
}

static void swap_all(bool on);

bool glyphs_init(const char *disc) {
    bool had = ready;
    if (had) swap_all(false);
    ready = false;
    for (int i = 0; i < NPICS; i++) { free(arc[i]); free(con[i]); arc[i] = con[i] = NULL; }
    if (!disc || !disc[0] || !g_flash[0]) return false;
    uint16_t *sheet = console_sheet(disc);
    if (!sheet) { rt_log("glyphs: no console symbol sheet on %s", disc); return false; }
    uint16_t pal[NPICS][16];
    for (int i = 0; i < NPICS; i++) {
        size_t n = (size_t)(k_pics[i].w * k_pics[i].h * 2);
        const uint8_t *t = g_flash[0] + k_pics[i].at;
        const uint8_t *p = tim_pixels(t, 0x1000000 - k_pics[i].at, k_pics[i].x, k_pics[i].y, k_pics[i].w, k_pics[i].h);
        arc[i] = p ? malloc(n) : NULL;
        con[i] = p ? malloc(n) : NULL;
        if (!arc[i] || !con[i]) { rt_log("glyphs: arcade picture %d not found", i); free(sheet); return false; }
        memcpy(arc[i], p, n);
        memcpy(con[i], p, n);
        for (int k = 0; k < 16; k++) pal[i][k] = rd16(t + 20 + k * 2);
    }
    /* the sheet: L and R, large (columns 0, 1) and small (4, 5) of the second row */
    for (int y = 16; y < 32; y++)
        for (int c = 0; c < 6; c++)
            if (c < 2 || c > 3) memcpy(con[SHEET] + y * 48 + c * 4, sheet + y * 48 + c * 4, 8);
    for (int y = 0; y < 16; y++) {
        memcpy(con[GUI_L] + y * 4, sheet + (16 + y) * 48 + 4, 8);
        memcpy(con[GUI_R] + y * 4, sheet + (16 + y) * 48, 8);
    }
    uint16_t yellow = pal[GUI_L][1], blue = pal[GUI_R][2];
    wipe_letter(con[PROMPT_J], 8, 32, 1 << 0xf | 1 << 4 | 1 << 5 | 1 << 6, 1, 32);
    draw_letter(con[PROMPT_J], 8, pal[PROMPT_J], sheet, 1, nearest(pal[PROMPT_J], yellow), 5, 4, 23, 24);
    wipe_letter(con[GUITAR_J], 8, 46, 1 << 9 | 1 << 0xa | 1 << 0xc | 1 << 0xd | 1 << 0xe, 8, 29);
    draw_letter(con[GUITAR_J], 8, pal[GUITAR_J], sheet, 1, nearest(pal[GUITAR_J], yellow), 5, 5, 22, 23);
    wipe_letter(con[GUITAR_C], 8, 32, 1 | 1 << 1 | 1 << 4 | 1 << 5 | 1 << 6 | 1 << 7 | 1 << 9 | 1 << 0xa | 1 << 0xe | 1 << 0xf,
                0xb, 32);
    draw_letter(con[GUITAR_C], 8, pal[GUITAR_C], sheet, 0, nearest(pal[GUITAR_C], blue), 5, 5, 22, 23);
    free(sheet);
    ready = true;
    rt_log("glyphs: console L / R from %s", disc);
    if (had) glyphs_apply();
    return true;
}

/* ---- VRAM */
static bool in_vram(const uint16_t *p, int i) {
    for (int y = 0; y < k_pics[i].h; y++)
        if (memcmp(g_vram + (k_pics[i].y + y) * 1024 + k_pics[i].x, p + y * k_pics[i].w, k_pics[i].w * 2u)) return false;
    return true;
}
static void swap_one(int i, bool on) {
    const uint16_t *from = on ? arc[i] : con[i], *to = on ? con[i] : arc[i];
    if (!in_vram(from, i)) return;
    for (int y = 0; y < k_pics[i].h; y++)
        memcpy(g_vram + (k_pics[i].y + y) * 1024 + k_pics[i].x, to + y * k_pics[i].w, k_pics[i].w * 2u);
    if (g_gpu_backend.vram_write) g_gpu_backend.vram_write(k_pics[i].x, k_pics[i].y, k_pics[i].w, k_pics[i].h);
}
static void swap_all(bool on) { for (int i = 0; i < NPICS; i++) swap_one(i, on); }

void glyphs_uploaded(int x, int y, int w, int h) {
    if (!ready || !g_console_glyphs) return;
    for (int i = 0; i < NPICS; i++)
        if (x < k_pics[i].x + k_pics[i].w && k_pics[i].x < x + w && y < k_pics[i].y + k_pics[i].h && k_pics[i].y < y + h)
            swap_one(i, true);
}

void glyphs_apply(void) { if (ready && g_vram) swap_all(g_console_glyphs != 0); }

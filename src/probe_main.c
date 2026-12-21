/* Headless boot probe: runs the game with no window, software renderer, and prints per-second stats.
   ujlnow_probe [ROMDIR] [-t SECS] [-shot] [-burst SEC N] [-press T:BTN ...] [-v]
   Shots: build/shots/tNNN.bmp (per second), bNNNNN.bmp (burst, per vblank). */
#include "runtime/psx.h"
#include "runtime/gpu.h"
#include <stdlib.h>
#include <SDL3/SDL.h>

bool rt_boot(const char *rom_dir);
void rt_run(void);
void gpu_soft_install(void);
void board_dump_seen(void);
void bios_dump_threads(void);
extern int g_cur_thread;

static int frames, max_seconds = 10, shots, burst_from = -1, burst_n = 0;
static uint32_t prims_sec;

void host_audio_push(const int16_t *lr, int n) { (void)lr; (void)n; }

typedef struct { int frame; uint16_t bit; int port; } Press;
static Press presses[4096];
static int npress;
static uint16_t btn_bit(const char *n) {
    static const char *names[] = {"select","l3","r3","start","up","right","down","left","l2","r2","l1","r1","triangle","circle","cross","square"};
    for (int i = 0; i < 16; i++) if (!strcmp(n, names[i])) return (uint16_t)(1u << i);
    return 0;
}

static void dump_frame(int t) {
    const GpuDisplay *d = &g_gpu_display;
    int w = d->hres, h = d->vres;
    if (w <= 0 || h <= 0) return;
    SDL_Surface *sf = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_XBGR8888);
    for (int y = 0; y < h; y++) {
        uint32_t *dst = (uint32_t *)((uint8_t *)sf->pixels + y * sf->pitch);
        int vy = (d->disp_y + y) & 511;
        for (int x = 0; x < w; x++) {
            uint32_t r, g, b;
            if (d->depth24) {
                const uint8_t *row = (const uint8_t *)&g_vram[vy * 1024];
                int bx = d->disp_x * 2 + x * 3;
                r = row[bx & 2047]; g = row[(bx + 1) & 2047]; b = row[(bx + 2) & 2047];
            } else {
                uint16_t c = g_vram[vy * 1024 + ((d->disp_x + x) & 1023)];
                r = (c & 31) << 3; g = ((c >> 5) & 31) << 3; b = ((c >> 10) & 31) << 3;
            }
            dst[x] = r | g << 8 | b << 16;
        }
    }
    char path[128];
    SDL_snprintf(path, sizeof path, t >= 10000 ? "build/shots/b%05d.bmp" : "build/shots/t%03d.bmp", t);
    SDL_SaveBMP(sf, path);
    SDL_DestroySurface(sf);
}

static void finish(void) {
    rt_dump_stack("probe end");
    bios_dump_threads();
    board_dump_seen();
    rt_log("dicr=%08x dpcr=%08x istat=%03x imask=%03x", mmio_read(0x1F8010F4, 4), mmio_read(0x1F8010F0, 4), g_istat, g_imask);
    rt_log("[probe] done");
}

void host_vblank(void) {
    frames++;
    if (getenv("PROBE_TURBO")) { extern uint64_t g_load_turbo_until; g_load_turbo_until = g_now + PSX_CLOCK; }
    {   /* PROBE_RAMDUMP_AT=sec: main RAM to build/ram_<sec>.bin */
        const char *e = getenv("PROBE_RAMDUMP_AT");
        if (e && frames == atoi(e) * 60) {
            char fn[64]; SDL_snprintf(fn, sizeof fn, "build/ram_%d.bin", atoi(e));
            FILE *f = fopen(fn, "wb"); if (f) { fwrite(g_ram, 1, PSX_RAM_SIZE, f); fclose(f); }
        }
    }
    {   /* PROBE_WATCH=lo,hi (phys hex): write-watch armed from boot (PROBE_WATCH_AT=sec to delay) */
        const char *w = getenv("PROBE_WATCH"), *wa = getenv("PROBE_WATCH_AT");
        unsigned lo, hi;
        if (w && frames == (wa ? (int)(atof(wa) * 60) : 1) && sscanf(w, "%x,%x", &lo, &hi) == 2) { g_watch_lo = lo; g_watch_hi = hi; rt_log("watch: armed %06x-%06x", lo, hi); }
    }
    {   /* PROBE_STACK_AT=s1,s2,...: dump the guest stack at those seconds */
        const char *sa = getenv("PROBE_STACK_AT");
        for (const char *p = sa; p && *p;) { if (frames == (int)(atof(p) * 60)) rt_dump_stack("stack-at"); while (*p && *p != ',') p++; if (*p) p++; }
    }
    if (burst_from >= 0 && frames >= burst_from && frames < burst_from + burst_n) dump_frame(10000 + frames);
    {   /* hold each scripted press for 6 frames */
        uint16_t held[2] = {0, 0};
        for (int i = 0; i < npress; i++)
            if (frames >= presses[i].frame && frames < presses[i].frame + 6) held[presses[i].port] |= presses[i].bit;
        g_pad_buttons[0] = (uint16_t)~held[0];
        g_pad_buttons[1] = (uint16_t)~held[1];
    }
    prims_sec += g_gpu_prims_frame;
    g_gpu_prims_frame = 0;
    if (frames % 60 == 0) {
        rt_log("[probe] t=%ds prims/s=%u uploads/s=%u (%u px) disp=%dx%d@%d,%d en=%d thread=%d",
               frames / 60, prims_sec, g_gpu_uploads, g_gpu_upload_px, g_gpu_display.hres, g_gpu_display.vres,
               g_gpu_display.disp_x, g_gpu_display.disp_y, g_gpu_display.enabled, g_cur_thread);
        g_gpu_uploads = g_gpu_upload_px = 0;
        prims_sec = 0;
        if (shots) dump_frame(frames / 60);
    }
    if (frames >= max_seconds * 60) { finish(); exit(0); }
}

int main(int argc, char **argv) {
    const char *roms = "roms/ujlnow";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) g_log_level = 2;
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) max_seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-shot")) shots = 1;
        else if (!strcmp(argv[i], "-xscale") && i + 1 < argc) g_gte_xscale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-burst") && i + 2 < argc) { burst_from = (int)(atof(argv[i + 1]) * 60); burst_n = atoi(argv[i + 2]); i += 2; }
        else if (!strcmp(argv[i], "-press") && i + 1 < argc && npress < 4096) {
            char name[32] = {0}; float t = 0;
            if (sscanf(argv[++i], "%f:%31s", &t, name) == 2) {
                int port = !strncmp(name, "p2:", 3);
                const char *b = name + (port ? 3 : 0);
                if (btn_bit(b)) presses[npress++] = (Press){(int)(t * 60), btn_bit(b), port};
                if (port) g_pad2_connected = 1;
            }
        }
        else roms = argv[i];
    }
    if (!SDL_Init(0)) { fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
    SDL_CreateDirectory("build/shots");
    if (!rt_boot(roms)) return 1;
    gpu_soft_install();
    rt_run();
    finish();
    return 0;
}

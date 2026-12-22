/* Headless boot probe: runs the game with no window, software renderer, and prints per-second stats.
   ujlnow_probe [ROMDIR] [-t SECS] [-shot] [-burst SEC N] [-video SEC N] [-press T:BTN ...] (BTN: start select up down left right l1(J) r1(C) triangle circle cross square coin, p2: prefix) [-v]
   Shots: build/shots/tNNN.bmp (per second), bNNNNN.bmp (burst, per vblank). */
#include "runtime/psx.h"
#include "runtime/gpu.h"
#include "runtime/board.h"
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

/* -wav: all audio to build/probe.wav (44.1 kHz stereo) */
static FILE *wav;
static uint32_t wav_frames;
static void wav_header(void) {
    uint32_t data = wav_frames * 4, riff = 36 + data, fmt = 16, rate = 44100, bps = rate * 4;
    uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
    fseek(wav, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, wav); fwrite(&riff, 4, 1, wav); fwrite("WAVEfmt ", 1, 8, wav); fwrite(&fmt, 4, 1, wav);
    fwrite(&pcm, 2, 1, wav); fwrite(&ch, 2, 1, wav); fwrite(&rate, 4, 1, wav); fwrite(&bps, 4, 1, wav);
    fwrite(&align, 2, 1, wav); fwrite(&bits, 2, 1, wav); fwrite("data", 1, 4, wav); fwrite(&data, 4, 1, wav);
    fseek(wav, 0, SEEK_END);
}
void host_audio_push(const int16_t *lr, int n) {
    if (!wav) return;
    fwrite(lr, 4, (size_t)n, wav);
    wav_frames += (uint32_t)n;
}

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
        int vy = (d->disp_y + y) & 1023;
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

/* -video SEC N: N vblanks from SEC, scaled to 640x480 RGB24, piped to ffmpeg (build/video_raw.mp4); the audio of
   the same span is cut from the WAV and muxed into build/video.mp4 at the end (needs -wav). */
static FILE *video;
static int video_from = -1, video_n;
static void video_frame(void) {
    static uint8_t px[640 * 480 * 3];
    const GpuDisplay *d = &g_gpu_display;
    int w = d->hres, h = d->vres;
    memset(px, 0, sizeof px);
    if (w > 0 && h > 0 && d->enabled)
        for (int y = 0; y < 480; y++) {
            int vy = (d->disp_y + y * h / 480) & 1023;
            for (int x = 0; x < 640; x++) {
                int sx = x * w / 640;
                uint8_t *o = &px[(y * 640 + x) * 3];
                if (d->depth24) {
                    const uint8_t *row = (const uint8_t *)&g_vram[vy * 1024];
                    int bx = d->disp_x * 2 + sx * 3;
                    o[0] = row[bx & 2047]; o[1] = row[(bx + 1) & 2047]; o[2] = row[(bx + 2) & 2047];
                } else {
                    uint16_t c = g_vram[vy * 1024 + ((d->disp_x + sx) & 1023)];
                    o[0] = (uint8_t)((c & 31) << 3); o[1] = (uint8_t)(((c >> 5) & 31) << 3); o[2] = (uint8_t)(((c >> 10) & 31) << 3);
                }
            }
        }
    fwrite(px, 1, sizeof px, video);
}

static void finish(void) {
    if (video) {
        pclose(video); video = NULL;
        char cmd[512];
        SDL_snprintf(cmd, sizeof cmd, "ffmpeg -loglevel error -y -i build/video_raw.mp4 -ss %.4f -t %.4f -i build/probe.wav "
                     "-c:v copy -c:a aac -b:a 192k -shortest build/video.mp4", video_from / 59.94, video_n / 59.94);
        if (system(cmd) == 0) rt_log("[probe] wrote build/video.mp4");
        else rt_log("[probe] muxing failed: %s", cmd);
    }
    rt_dump_stack("probe end");
    bios_dump_threads();
    board_dump_seen();
    rt_log("dicr=%08x dpcr=%08x istat=%03x imask=%03x", mmio_read(0x1F8010F4, 4), mmio_read(0x1F8010F0, 4), g_istat, g_imask);
    if (wav) { wav_header(); fclose(wav); wav = NULL; rt_log("[probe] wrote build/probe.wav"); }
    rt_log("[probe] done");
}

void host_vblank(void) {
    frames++;
    if (getenv("PROBE_TURBO")) { extern uint64_t g_load_turbo_until; g_load_turbo_until = g_now + PSX_CLOCK; }
    {   /* PROBE_CAPTURE_AT=sec[,seconds]: every primitive to build/capture.txt ("F <vblank> <display y>" lines between) */
        extern FILE *g_gpu_capture;
        extern uint32_t g_gpu_frame;
        static int from = -1, to;
        if (from < 0) { double a = 0, b = 1; const char *e = getenv("PROBE_CAPTURE_AT"); from = 0;
                        if (e) { sscanf(e, "%lf,%lf", &a, &b); from = (int)(a * 60); to = from + (int)(b * 60); } }
        if (from && (int)g_gpu_frame >= from && !g_gpu_capture && to) g_gpu_capture = fopen("build/capture.txt", "w");
        if (g_gpu_capture) fprintf(g_gpu_capture, "F %u %d\n", g_gpu_frame, g_gpu_display.disp_y);
        if (to && (int)g_gpu_frame >= to && g_gpu_capture) { fclose(g_gpu_capture); g_gpu_capture = NULL; to = 0; }
    }
    {   /* PROBE_RAMDUMP_AT=frame[,frame...]: main RAM to build/ram_<frame>.bin (frames = vblanks; values < 1000
           are seconds) */
        const char *e = getenv("PROBE_RAMDUMP_AT");
        for (const char *q = e; q && *q; ) {
            int v = atoi(q), at = v < 1000 ? v * 60 : v;
            if (frames == at) {
                char fn[64]; SDL_snprintf(fn, sizeof fn, "build/ram_%d.bin", v);
                FILE *f = fopen(fn, "wb"); if (f) { fwrite(g_ram, 1, PSX_RAM_SIZE, f); fclose(f); }
            }
            q = strchr(q, ','); if (q) q++;
        }
    }
    {   /* PROBE_PRIMS_AT=sec: log textured prims near the top of the screen for one frame (=sec,all for every prim) */
        extern int g_gpu_dump_prims;
        const char *e = getenv("PROBE_PRIMS_AT");
        if (e) g_gpu_dump_prims = frames == (int)(atof(e) * 60) ? (strstr(e, "all") ? 2 : 1) : 0;
    }
    {   /* PROBE_UPLOADS=1: log every CPU->VRAM upload with its time */
        extern int g_gpu_log_uploads;
        static int on = -1; if (on < 0) on = getenv("PROBE_UPLOADS") != NULL;
        g_gpu_log_uploads = on;
    }
    {   /* PROBE_VRAM_AT=sec: raw VRAM (1024x1024 16-bit) to build/vram_<sec>.bin */
        const char *e = getenv("PROBE_VRAM_AT");
        if (e && frames == (int)(atof(e) * 60)) {
            char fn[64]; SDL_snprintf(fn, sizeof fn, "build/vram_%s.bin", e);
            FILE *f = fopen(fn, "wb"); if (f) { fwrite(g_vram, 2, 1024 * 1024, f); fclose(f); }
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
    if (video_from >= 0 && frames >= video_from && frames < video_from + video_n) {
        if (!video) video = popen("ffmpeg -loglevel error -y -f rawvideo -pix_fmt rgb24 -s 640x480 -framerate 60000/1001 -i - "
                                  "-c:v libx264 -preset fast -crf 18 -pix_fmt yuv420p build/video_raw.mp4", "w");
        if (video) video_frame();
    }
    if (burst_from >= 0 && frames >= burst_from && frames < burst_from + burst_n) dump_frame(10000 + frames);
    {   /* hold each scripted press for 6 frames */
        uint16_t held[2] = {0, 0};
        for (int i = 0; i < npress; i++)
            if (frames >= presses[i].frame && frames < presses[i].frame + 6) held[presses[i].port] |= presses[i].bit;
        for (int i = 0; i < npress; i++)
            if (!presses[i].bit && frames == presses[i].frame) g_board_coin[presses[i].port]++;
        g_pad_buttons[0] = (uint16_t)~held[0];
        g_pad_buttons[1] = (uint16_t)~held[1];
    }
    prims_sec += g_gpu_prims_frame;
    g_gpu_prims_frame = 0;
    if (frames % 60 == 0) {
        {   /* PROBE_COUNT_FN=addr: calls per second by a0 */
            static int init; if (!init) { init = 1; const char *e = getenv("PROBE_COUNT_FN"); if (e) g_count_fn = (uint32_t)strtoul(e, NULL, 16); }
            if (g_count_fn) { rt_log("[probe] calls %08x a0=0:%u 1:%u 2:%u 3:%u other:%u", g_count_fn, g_count_hits[0], g_count_hits[1], g_count_hits[2], g_count_hits[3], g_count_hits[4]); memset(g_count_hits, 0, sizeof g_count_hits); }
        }
        {   /* libetc Vcount (VSync's vblank counter) per second */
            static uint32_t lastv; uint32_t v; memcpy(&v, g_ram + 0x7FDA4, 4);
            rt_log("[probe] vcount +%u", v - lastv); lastv = v; }
        { extern unsigned g_c352_keyons; static unsigned last; if (g_c352_keyons != last) rt_log("[probe] c352 key-ons: %u", g_c352_keyons - last); last = g_c352_keyons; }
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
        else if (!strcmp(argv[i], "-wav")) { wav = fopen("build/probe.wav", "wb"); if (wav) wav_header(); }
        else if (!strcmp(argv[i], "-xscale") && i + 1 < argc) g_gte_xscale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-video") && i + 2 < argc) { video_from = (int)(atof(argv[i + 1]) * 60); video_n = atoi(argv[i + 2]); i += 2; }
        else if (!strcmp(argv[i], "-burst") && i + 2 < argc) { burst_from = (int)(atof(argv[i + 1]) * 60); burst_n = atoi(argv[i + 2]); i += 2; }
        else if (!strcmp(argv[i], "-press") && i + 1 < argc && npress < 4096) {
            char name[32] = {0}; float t = 0;
            if (sscanf(argv[++i], "%f:%31s", &t, name) == 2) {
                int port = !strncmp(name, "p2:", 3);
                const char *b = name + (port ? 3 : 0);
                if (btn_bit(b)) presses[npress++] = (Press){(int)(t * 60), btn_bit(b), port};
                else if (!strcmp(b, "coin")) presses[npress++] = (Press){(int)(t * 60), 0, port};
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

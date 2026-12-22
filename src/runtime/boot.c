/* Boot: build the board's program image from the user's ROM set, do what the System 12 boot ROM does (copy the
   game into RAM), and jump into recompiled code. The boot ROM itself is not recompiled. */
#include "psx.h"
#include "board.h"
#include "recomp_funcs.h"
#include <stdlib.h>
#include <SDL3/SDL.h>

void gpu_init(void);
void mdec_init(void);

static CPU g_cpu_state;

/* Boot ROM copy descriptor (program ROM 0x24000): plain copy of 0x3e0000 bytes from 0x1fc28000 to 0x80010000,
   then jump to 0x80010000. */
#define BOOT_COPY_SRC  0x28000u
#define BOOT_COPY_DST  0x00010000u
#define BOOT_COPY_SIZE 0x3e0000u

uint8_t *g_prog_rom; /* 4 MB program ROM image (ul1vera.2l/2p interleaved), mapped at 0x1fc00000 */

/* A board ROM from the ROM folder; the name's case may differ (sets extracted elsewhere). SDL_free the result. */
typedef struct { const char *want; char found[256]; } RomName;
static SDL_EnumerationResult SDLCALL match_rom(void *ud, const char *dir, const char *name) {
    RomName *r = ud;
    (void)dir;
    if (SDL_strcasecmp(name, r->want)) return SDL_ENUM_CONTINUE;
    SDL_strlcpy(r->found, name, sizeof r->found);
    return SDL_ENUM_SUCCESS;
}
uint8_t *rom_load(const char *dir, const char *name, size_t *n) {
    char path[2048];
    SDL_snprintf(path, sizeof path, "%s/%s", dir, name);
    uint8_t *d = SDL_LoadFile(path, n);
    if (d) return d;
    RomName r = {name, ""};
    if (!SDL_EnumerateDirectory(dir, match_rom, &r) || !r.found[0]) return NULL;
    SDL_snprintf(path, sizeof path, "%s/%s", dir, r.found);
    return SDL_LoadFile(path, n);
}

static uint8_t *read_rom(const char *dir, const char *name, size_t want) {
    size_t n = 0;
    uint8_t *d = rom_load(dir, name, &n);
    if (!d) { rt_log("cannot read %s in %s: %s", name, dir, SDL_GetError()); return NULL; }
    if (n != want) { rt_log("%s: %zu bytes, expected %zu", name, n, want); SDL_free(d); return NULL; }
    return d;
}

/* Two byte lanes -> one interleaved image (even bytes from lo, odd from hi). */
static uint8_t *interleave(const char *dir, const char *lo_name, const char *hi_name, size_t lane) {
    uint8_t *lo = read_rom(dir, lo_name, lane), *hi = read_rom(dir, hi_name, lane);
    uint8_t *out = lo && hi ? malloc(lane * 2) : NULL;
    if (out)
        for (size_t i = 0; i < lane; i++) { out[i * 2] = lo[i]; out[i * 2 + 1] = hi[i]; }
    SDL_free(lo); SDL_free(hi);
    return out;
}

bool rt_boot(const char *rom_dir) {
    g_prog_rom = interleave(rom_dir, "ul1vera.2l", "ul1vera.2p", 0x200000);
    if (!g_prog_rom) return false;
    if (!board_flash_init(rom_dir)) return false;
    glyphs_init(getenv("UJL_CONSOLE_DISC") ? getenv("UJL_CONSOLE_DISC") : g_console_disc);
    g_ram = (uint8_t *)calloc(PSX_RAM_SIZE, 1);
    uint32_t n = BOOT_COPY_SIZE;
    if (BOOT_COPY_DST + n > PSX_RAM_SIZE) n = PSX_RAM_SIZE - BOOT_COPY_DST;
    if (BOOT_COPY_SRC + n > 0x400000u) n = 0x400000u - BOOT_COPY_SRC;
    memcpy(g_ram + BOOT_COPY_DST, g_prog_rom + BOOT_COPY_SRC, n);
    if (memcmp(g_ram + (RECOMP_ENTRY_ADDR & PSX_RAM_MASK), g_prog_rom + BOOT_COPY_SRC, 8)) {
        rt_log("program ROM does not match this build");
        return false;
    }
    rt_log("boot: copied %u bytes to %08x, entry %08x", n, 0x80000000u | BOOT_COPY_DST, RECOMP_ENTRY_ADDR);

    CPU *c = &g_cpu_state;
    memset(c, 0, sizeof *c);
    g_cpu = c;
    c->r[29] = c->r[30] = 0x803FFFF0u;
    c->cop0[12] = 0x40000000u; /* COP2 usable, interrupts off */
    c->budget = 2000;
    gpu_init();
    mdec_init();
    bios_init(c);
    clock_init();
    cdxa_open_disc(rom_dir);
    return true;
}

void rt_run(void) {
    RECOMP_ENTRY(g_cpu);
    rt_log("main returned");
}

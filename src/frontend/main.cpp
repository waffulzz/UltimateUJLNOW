/* UltimateUJLNOW desktop frontend: SDL3 + OpenGL window. The game picture comes from the high-resolution renderer
   (hw_renderer.cpp replays the GPU commands gpu_rec.c records, at N x the board's resolution) or from the software
   renderer (native 320x240; also always for the 24-bit movies). Keyboard and gamepad input
   mapped onto the cabinet (iOS: also touch controls, touch_pad.cpp), audio through an SDL audio stream, and an ImGui settings menu (Esc / F1 / gamepad Guide)
   laid out like UltimateUJL's; the game keeps running behind it without input. Settings are kept in ujlnow.ini in the working
   directory (the program's folder on Windows and macOS, see platform.h).
   Threads: the window, events, GL and ImGui stay on the main thread, as macOS, iOS and Windows require; the game runs
   on its own and hands over at every vblank (host_vblank waits while the main thread runs vblank_frame).
   ujlnow [ROMDIR]          without ROMDIR, the files chosen in the setup screen (discs.cpp), which runs the first time;
                            with it, that ROM folder and the CD image in ROMDIR/../cd (or UJL_CD).

   Keys: arrows = up/down/left/right, S = triangle, X = circle, Z = cross, A = square, Q = J (L1), W = C (R1),
         Enter or 1 = start, Backspace = select, 5 = coin, F11 = fullscreen, Esc / F1 = menu.
   Gamepad: face buttons as on the console, LB = J, RB = C, Start = start, Back = coin, left trigger = select,
         Guide = menu. */
#include "runtime/psx.h"
#include "runtime/gpu.h"
#include "runtime/board.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "platform.h"
#include "touch_pad.h"
#include "app_icon.h"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_opengl3.h"
#include "gl_funcs.h"
#include "hw_renderer.h"
extern "C" {
#include "gpu_rec.h"
}
#include "discord_rpc.h"
#include "discs.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cfloat>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

extern "C" {
bool rt_boot(const char *rom_dir);
void rt_run(void);
SDL_Thread *rt_create_thread(SDL_ThreadFunction fn, const char *name, void *data);
void gpu_soft_install(void);
void host_audio_push(const int16_t *lr, int n);
void host_vblank(void);
}

static SDL_Window *win;
static SDL_GLContext gl_ctx;
static GLuint tex_frame;            /* the native frame (software renderer, movies) */
static int tex_w, tex_h;
static bool hw_ok, hw_have_frame;   /* GL renderer available / has replayed a frame since the last (re)start */
static GpuDisplay hw_disp;          /* display state of the last replayed frame */
static int max_scale = 8;
static SDL_AudioStream *audio;
static std::vector<SDL_Gamepad *> g_pads;   /* in connection order */
static uint32_t frame_px[640 * 512];

/* ---- settings (ujlnow.ini) */
struct Settings {
    bool fullscreen = false;
    int filter = 1;          /* 0 nearest, 1 linear */
    bool integer_scale = false;
    int aspect = 5;          /* 0 4:3, 1 16:9, 2 16:10, 3 21:9, 4 32:9, 5 auto (the window); widescreen needs the hw renderer */
    bool stretch_ui = false; /* widescreen: stretch 2D (HUD, menus) too instead of pillarboxing it */
    bool show_fps = false;
    int vol_master = 100, vol_music = 100, vol_sfx = 100;
    int renderer = 1;        /* 0 software (native), 1 hardware (high resolution) */
    int res_scale = 0;       /* 0 auto (match the window), else N x 320x240 */
#if UJL_IOS   /* UltimateUJL measured both as far too slow on phones: tile GPUs reload the whole VRAM target */
    int textures = 0, aa = 0;
#else
    int textures = 1;        /* 0 original (sharp pixels), 1 smooth */
    int aa = 2;              /* MSAA 1 << aa samples */
#endif
    bool subpixel = true, thin_fix = true, ui_sharp = true;
    bool hide_credits = true;   /* blank the CREDIT / FREE PLAY / INSERT COIN text */
    bool guitar_both = true;    /* two players: both guitars on both speakers instead of one per side */
    bool console_glyphs = true; /* L / R for J / C, when a console disc was added */
    int two_player = 1;         /* TWO_P_*: what plays player 2 */
    bool discord = true;        /* Discord Rich Presence */
    int touch = UJL_IOS ? TOUCH_AUTO : TOUCH_NEVER;   /* on-screen controller */
    int touch_layout = 0;       /* 0 over the picture (full screen), 1 the picture between the buttons */
};
static Settings g_set;
#ifndef UJL_DISCORD_CLIENT_ID
#define UJL_DISCORD_CLIENT_ID ""
#endif
static char g_discord_id[32] = UJL_DISCORD_CLIENT_ID;   /* the Discord application shown as "Playing ..." */
enum { TWO_P_OFF, TWO_P_SECOND_PAD, TWO_P_KEYBOARD, TWO_P_AUTO };
static const char *INI = "ujlnow.ini";
/* the setup screen's text keys (discs.cpp) */
static std::map<std::string, std::string> g_ini_text = {{"arcade_roms", ""}, {"arcade_cd", ""}, {"console_disc", ""}, {"setup_done", ""}};
std::string g_base_dir;   /* where ujlnow.ini is: the working directory */
static void settings_save();
std::string ini_get(const char *key) { return g_ini_text[key]; }
void ini_set(const char *key, const std::string &val) { g_ini_text[key] = val; settings_save(); }

static void settings_apply_audio() {
    g_vol_master = g_set.vol_master / 100.0f;
    g_vol_music = g_set.vol_music / 100.0f;
    g_vol_sfx = g_set.vol_sfx / 100.0f;
    g_guitar_both = g_set.guitar_both;
}

static void settings_env() {   /* testing: UJL_RENDERER=0/1, UJL_SCALE=N (0 auto), UJL_AA=0..3 override the settings */
    if (const char *e = getenv("UJL_RENDERER")) g_set.renderer = atoi(e) ? 1 : 0;
    if (const char *e = getenv("UJL_SCALE")) g_set.res_scale = SDL_clamp(atoi(e), 0, 8);
    if (const char *e = getenv("UJL_AA")) g_set.aa = SDL_clamp(atoi(e), 0, 3);
    if (const char *e = getenv("UJL_ASPECT")) g_set.aspect = SDL_clamp(atoi(e), 0, 5);
    if (const char *e = getenv("UJL_TWO_PLAYER")) g_set.two_player = SDL_clamp(atoi(e), 0, 3);
}

static void settings_load() {
    FILE *f = fopen(INI, "r");
    if (!f) { settings_env(); return; }
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        char key[64]; int v;
        if (const char *eq = strchr(line, '=')) {   /* paths: everything after "= " */
            std::string k(line, (size_t)(eq - line)), t(eq + 1);
            while (!k.empty() && k.back() == ' ') k.pop_back();
            while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
            if (!t.empty() && t[0] == ' ') t.erase(0, 1);
            auto it = g_ini_text.find(k);
            if (it != g_ini_text.end()) { it->second = t; continue; }
        }
        char id[32];
        if (sscanf(line, " discord_client_id = %31[0-9]", id) == 1) { SDL_strlcpy(g_discord_id, id, sizeof g_discord_id); continue; }
        if (sscanf(line, " %63[^= ] = %d", key, &v) != 2) continue;
        std::string k = key;
        if (k == "fullscreen") g_set.fullscreen = v != 0;
        else if (k == "filter") g_set.filter = v ? 1 : 0;
        else if (k == "integer_scale") g_set.integer_scale = v != 0;
        else if (k == "aspect") g_set.aspect = SDL_clamp(v, 0, 5);
        else if (k == "stretch_ui") g_set.stretch_ui = v != 0;
        else if (k == "show_fps") g_set.show_fps = v != 0;
        else if (k == "volume_master") g_set.vol_master = SDL_clamp(v, 0, 100);
        else if (k == "volume_music") g_set.vol_music = SDL_clamp(v, 0, 100);
        else if (k == "volume_sfx") g_set.vol_sfx = SDL_clamp(v, 0, 100);
        else if (k == "renderer") g_set.renderer = v ? 1 : 0;
        else if (k == "res_scale") g_set.res_scale = SDL_clamp(v, 0, 8);
        else if (k == "textures") g_set.textures = v ? 1 : 0;
        else if (k == "aa") g_set.aa = SDL_clamp(v, 0, 3);
        else if (k == "subpixel") g_set.subpixel = v != 0;
        else if (k == "thin_fix") g_set.thin_fix = v != 0;
        else if (k == "ui_sharp") g_set.ui_sharp = v != 0;
        else if (k == "guitar_both") g_set.guitar_both = v != 0;
        else if (k == "hide_credits") g_set.hide_credits = v != 0;
        else if (k == "console_glyphs") g_set.console_glyphs = v != 0;
        else if (k == "two_player") g_set.two_player = SDL_clamp(v, 0, 3);
        else if (k == "touch_controls") g_set.touch = SDL_clamp(v, 0, 2);
        else if (k == "touch_layout") g_set.touch_layout = v ? 1 : 0;
        else if (k == "discord_presence") g_set.discord = v != 0;
    }
    fclose(f);
    settings_env();
}

static void settings_save() {
    FILE *f = fopen(INI, "w");
    if (!f) return;
    fprintf(f, "# UltimateUJLNOW settings\nfullscreen = %d\nfilter = %d\ninteger_scale = %d\naspect = %d\nshow_fps = %d\n"
               "volume_master = %d\nvolume_music = %d\nvolume_sfx = %d\nguitar_both = %d\nrenderer = %d\nres_scale = %d\ntextures = %d\naa = %d\n"
               "subpixel = %d\nthin_fix = %d\nui_sharp = %d\nhide_credits = %d\nstretch_ui = %d\ntwo_player = %d\ndiscord_presence = %d\ndiscord_client_id = %s\n",
            g_set.fullscreen, g_set.filter, g_set.integer_scale, g_set.aspect, g_set.show_fps,
            g_set.vol_master, g_set.vol_music, g_set.vol_sfx, g_set.guitar_both, g_set.renderer, g_set.res_scale, g_set.textures, g_set.aa,
            g_set.subpixel, g_set.thin_fix, g_set.ui_sharp, g_set.hide_credits, g_set.stretch_ui, g_set.two_player, g_set.discord, g_discord_id);
    fprintf(f, "console_glyphs = %d\ntouch_controls = %d\ntouch_layout = %d\n", g_set.console_glyphs, g_set.touch, g_set.touch_layout);
    for (auto &t : g_ini_text) fprintf(f, "%s = %s\n", t.first.c_str(), t.second.c_str());
    fclose(f);
}

/* ---- Discord Rich Presence (discord_rpc.cpp, from UltimateUJL). Scripted test runs (UJL_INPUT / UJL_SHOT /
   UJL_MENU_SHOT) keep it off unless UJL_DISCORD=1; UJL_DISCORD_CLIENT_ID overrides the ID without saving it. */
static void discord_apply() {
    bool scripted = (getenv("UJL_INPUT") || getenv("UJL_SHOT") || getenv("UJL_MENU_SHOT")) && !getenv("UJL_DISCORD");
    const char *env_id = getenv("UJL_DISCORD_CLIENT_ID");
    discord_rpc_configure(g_set.discord && !scripted, env_id ? env_id : g_discord_id);
}

/* ---- input. PS1 hardware button bits (active low in g_pad_buttons) */
enum { B_SELECT = 0x0001, B_START = 0x0008, B_UP = 0x0010, B_RIGHT = 0x0020, B_DOWN = 0x0040, B_LEFT = 0x0080,
       B_L2 = 0x0100, B_R2 = 0x0200, B_L1 = 0x0400, B_R1 = 0x0800, B_TRI = 0x1000, B_CIR = 0x2000, B_CRO = 0x4000,
       B_SQU = 0x8000 };

struct KeyBind { SDL_Scancode key, alt; uint16_t bit; const char *what; };
static const KeyBind key_binds[] = {
    {SDL_SCANCODE_UP, SDL_SCANCODE_UNKNOWN, B_UP, "Up"},
    {SDL_SCANCODE_DOWN, SDL_SCANCODE_UNKNOWN, B_DOWN, "Down"},
    {SDL_SCANCODE_LEFT, SDL_SCANCODE_UNKNOWN, B_LEFT, "Left"},
    {SDL_SCANCODE_RIGHT, SDL_SCANCODE_UNKNOWN, B_RIGHT, "Right"},
    {SDL_SCANCODE_S, SDL_SCANCODE_UNKNOWN, B_TRI, "Triangle"},
    {SDL_SCANCODE_X, SDL_SCANCODE_UNKNOWN, B_CIR, "Circle"},
    {SDL_SCANCODE_Z, SDL_SCANCODE_UNKNOWN, B_CRO, "Cross"},
    {SDL_SCANCODE_A, SDL_SCANCODE_UNKNOWN, B_SQU, "Square"},
    {SDL_SCANCODE_Q, SDL_SCANCODE_UNKNOWN, B_L1, "J (Joe) / L"},
    {SDL_SCANCODE_W, SDL_SCANCODE_UNKNOWN, B_R1, "C (Chin) / R"},
    {SDL_SCANCODE_RETURN, SDL_SCANCODE_1, B_START, "Start"},
    {SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_UNKNOWN, B_SELECT, "Select"},
};

struct PadBind { SDL_GamepadButton btn; uint16_t bit; const char *name; };
static const PadBind pad_binds[] = {
    {SDL_GAMEPAD_BUTTON_DPAD_UP, B_UP, "D-pad up"}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, B_DOWN, "D-pad down"},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, B_LEFT, "D-pad left"}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, B_RIGHT, "D-pad right"},
    {SDL_GAMEPAD_BUTTON_NORTH, B_TRI, "Top face button"}, {SDL_GAMEPAD_BUTTON_EAST, B_CIR, "Right face button"},
    {SDL_GAMEPAD_BUTTON_SOUTH, B_CRO, "Bottom face button"}, {SDL_GAMEPAD_BUTTON_WEST, B_SQU, "Left face button"},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, B_L1, "Left bumper (L1)"},
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, B_R1, "Right bumper (R1)"}, {SDL_GAMEPAD_BUTTON_START, B_START, "Start"},
};

static uint16_t keyboard_buttons() {
    const bool *k = SDL_GetKeyboardState(NULL);
    uint16_t b = 0;
    for (const KeyBind &kb : key_binds)
        if (k[kb.key] || (kb.alt != SDL_SCANCODE_UNKNOWN && k[kb.alt])) b |= kb.bit;
    return b;
}

static uint16_t gamepad_buttons(SDL_Gamepad *pad) {
    uint16_t b = 0;
    for (const PadBind &pb : pad_binds)
        if (SDL_GetGamepadButton(pad, pb.btn)) b |= pb.bit;
    if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000) b |= B_SELECT;
    return b;
}

/* Which player each input source plays (0 player 1, 1 player 2), as UltimateUJL: Second controller = the second
   connected controller is player 2, the first one, any further ones and the keyboard player 1. Keyboard = the
   keyboard is player 2 and every controller player 1. Off = everything plays player 1. */
static int pad_port(size_t i) { return g_set.two_player == TWO_P_SECOND_PAD && i == 1 ? 1 : 0; }
static int pad_port_of(SDL_JoystickID id) {
    for (size_t i = 0; i < g_pads.size(); i++) if (SDL_GetGamepadID(g_pads[i]) == id) return pad_port(i);
    return 0;
}
static uint16_t g_touch_held;   /* on-screen controller, this vblank (always player 1) */
static int keyboard_port() { return g_set.two_player == TWO_P_KEYBOARD ? 1 : 0; }
static void poll_ports(bool keyboard, uint16_t held[2]) {   /* buttons held per player, active high */
    held[0] = held[1] = 0;
    for (size_t i = 0; i < g_pads.size(); i++) held[pad_port(i)] |= gamepad_buttons(g_pads[i]);
    if (keyboard) held[keyboard_port()] |= keyboard_buttons();
    held[0] |= g_touch_held;
}

/* ---- menu state */
static bool menu_open, quit_requested;
static DiscSetup g_discs;       /* the files in use; Manage files may change them mid-session */
static bool show_vram;          /* VRAM viewer (F2) */
static int vram_view_src = 1;   /* 0 native (g_vram), 1 the renderer's upscaled VRAM */

static void set_fullscreen(bool on) {
    if (UJL_IOS) return;   /* always fullscreen */
    g_set.fullscreen = on;
    SDL_SetWindowFullscreen(win, on);
}

static bool menu_focus_req;
static void toggle_menu() {
    menu_open = !menu_open;
    if (menu_open) menu_focus_req = true;
    else settings_save();
}

static void handle_pad_event(const SDL_Event &e) {   /* controllers coming and going */
    switch (e.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        if (SDL_Gamepad *g = SDL_OpenGamepad(e.gdevice.which)) {
            bool have = false;
            for (SDL_Gamepad *o : g_pads) have |= o == g;
            if (!have) { g_pads.push_back(g); fprintf(stderr, "gamepad connected: %s\n", SDL_GetGamepadName(g)); }
        }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        for (size_t i = 0; i < g_pads.size(); i++)
            if (SDL_GetGamepadID(g_pads[i]) == e.gdevice.which) {
                fprintf(stderr, "gamepad disconnected: %s\n", SDL_GetGamepadName(g_pads[i]));
                SDL_CloseGamepad(g_pads[i]);
                g_pads.erase(g_pads.begin() + (long)i);
                break;
            }
        break;
    default: break;
    }
}

/* The SDL3 backend takes the pointer position only from motion events. A tap has none before its press, so ImGui
   clicked wherever the previous tap had been: give it the press position first. */
static void imgui_process_event(const SDL_Event &e) {
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
        ImGuiIO &io = ImGui::GetIO();
        io.AddMouseSourceEvent(e.button.which == SDL_TOUCH_MOUSEID ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
        io.AddMousePosEvent(e.button.x, e.button.y);
    }
    ImGui_ImplSDL3_ProcessEvent(&e);
}

/* iOS: an app in the background is killed for any GL call and may be terminated without warning. This is an SDL event
   watch, so it runs the moment UIKit announces the change (from the event queue it would come a frame late). The main
   thread then stops drawing (vblank_frame), which stops the game too. Never fires on the desktop. */
static std::atomic<bool> g_app_background{false};
static bool SDLCALL lifecycle_watch(void *, SDL_Event *e) {
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND && !g_app_background.exchange(true)) {
        if (audio) SDL_PauseAudioStreamDevice(audio);
        glFinish();   /* while it is still allowed */
        settings_save();
        board_eeprom_save();
    } else if (e->type == SDL_EVENT_TERMINATING) {
        settings_save();
        board_eeprom_save();
    } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        g_app_background = false;
        if (audio) SDL_ResumeAudioStreamDevice(audio);
    }
    return true;
}

/* The window's own framebuffer: 0 on desktop GL. On iOS UIKit's view owns one, and presenting shows whatever
   renderbuffer is bound, which has to be the view's (the renderer leaves its own bound). */
static GLuint g_window_fbo, g_window_rb;
static void bind_window_fb() {
#if UJL_IOS
    glBindFramebuffer(GL_FRAMEBUFFER, g_window_fbo);
    glBindRenderbuffer(GL_RENDERBUFFER, g_window_rb);
#else
    if (ujl_glBindFramebuffer) ujl_glBindFramebuffer(GL_FRAMEBUFFER, 0);
#endif
}

/* The part of the window clear of a phone's camera cutout, rounded corners and home indicator (window points). */
static SDL_Rect safe_area() {
    SDL_Rect sa{0, 0, 0, 0};
    int w = 0, h = 0;
    SDL_GetWindowSize(win, &w, &h);
    if (!SDL_GetWindowSafeArea(win, &sa) || sa.w <= 0 || sa.h <= 0) sa = SDL_Rect{0, 0, w, h};
    return sa;
}

static void handle_event(const SDL_Event &e) {
    imgui_process_event(e);
    touchpad_event(e);
    switch (e.type) {
    case SDL_EVENT_QUIT: quit_requested = true; break;
    case SDL_EVENT_DROP_FILE:
        if (!wizard_active()) wizard_open(false, g_discs);
        wizard_drop_file(e.drop.data);
        break;
    case SDL_EVENT_KEY_DOWN:
        if (e.key.repeat) break;
        if (e.key.scancode == SDL_SCANCODE_ESCAPE || e.key.scancode == SDL_SCANCODE_F1) toggle_menu();
        else if (e.key.scancode == SDL_SCANCODE_F11) set_fullscreen(!g_set.fullscreen);
        else if (e.key.scancode == SDL_SCANCODE_F2) show_vram = !show_vram;
        else if (e.key.scancode == SDL_SCANCODE_F3) g_board_test = !g_board_test;   /* the cabinet's test switch */
        else if (e.key.scancode == SDL_SCANCODE_5 && !ImGui::GetIO().WantCaptureKeyboard) g_board_coin[keyboard_port()]++;
        else if (e.key.scancode == SDL_SCANCODE_6 && !ImGui::GetIO().WantCaptureKeyboard) g_board_coin[1]++;
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED: handle_pad_event(e); break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) toggle_menu();
        else if (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK && !menu_open && !wizard_active()) g_board_coin[pad_port_of(e.gbutton.which)]++;
        break;
    default: break;
    }
}

/* ---- video */
static void upload_frame() {
    const GpuDisplay *d = &g_gpu_display;
    int w = d->hres, h = d->vres;
    if (w <= 0 || h <= 0 || w > 640 || h > 512) return;
    if (!tex_frame) glGenTextures(1, &tex_frame);
    glBindTexture(GL_TEXTURE_2D, tex_frame);
    if (w != tex_w || h != tex_h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        tex_w = w; tex_h = h;
    }
    GLint f = g_set.filter ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
    if (d->enabled) {
        for (int y = 0; y < h; y++) {
            uint32_t *dst = frame_px + y * w;
            int vy = (d->disp_y + y) & 1023;
            for (int x = 0; x < w; x++) {
                uint32_t r, g, b;
                if (d->depth24) {
                    const uint8_t *row = (const uint8_t *)&g_vram[vy * 1024];
                    int bx = d->disp_x * 2 + x * 3;
                    r = row[bx & 2047]; g = row[(bx + 1) & 2047]; b = row[(bx + 2) & 2047];
                } else {
                    uint16_t c = g_vram[vy * 1024 + ((d->disp_x + x) & 1023)];
                    r = (c & 31) << 3 | (c & 31) >> 2;
                    g = ((c >> 5) & 31) << 3 | ((c >> 5) & 31) >> 2;
                    b = ((c >> 10) & 31) << 3 | ((c >> 10) & 31) >> 2;
                }
                dst[x] = r | g << 8 | b << 16 | 0xFF000000u;
            }
        }
    } else memset(frame_px, 0, sizeof frame_px);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, frame_px);
}

/* where the game picture goes in the window: 4:3 (the cabinet monitor) or stretched, optionally whole multiples of
   the 320x240 grid */
static const float k_aspects[] = {4.0f / 3.0f, 16.0f / 9.0f, 16.0f / 10.0f, 21.0f / 9.0f, 32.0f / 9.0f, 0.0f};

/* the picture's rectangle in the window for a picture of aspect `aspect` (4:3 native, wider for the wide twin) */
static SDL_FRect game_rect(int ww, int wh, float aspect = 4.0f / 3.0f) {
    float w = (float)ww, h = w / aspect;
    if (h > wh) { h = (float)wh; w = h * aspect; }
    if (g_set.integer_scale && aspect < 4.0f / 3.0f + 0.01f) {
        int k = SDL_min(ww / 320, wh / 240);
        if (k >= 1) { w = 320.0f * k; h = 240.0f * k; }
    }
    return {(ww - w) / 2, (wh - h) / 2, w, h};
}

static float fps_value;

/* the settings window, laid out like UltimateUJL's: one window, stock ImGui style, sections under SeparatorText */
static void draw_menu() {
#if UJL_IOS
    {
        SDL_Rect sa = safe_area();
        ImGui::SetNextWindowPos(ImVec2(sa.x + sa.w * 0.5f, sa.y + sa.h * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(std::min(ImGui::GetFontSize() * 34, (float)sa.w - 16), (float)sa.h - 12), ImGuiCond_Appearing);
    }
#else
    ImGui::SetNextWindowSize(ImVec2(420, 0), ImGuiCond_FirstUseEver);
#endif
    if (menu_focus_req) { ImGui::SetNextWindowFocus(); menu_focus_req = false; }
    bool open = true;
    ImGui::Begin(UJL_IOS ? "UltimateUJLNOW Settings" : "UltimateUJLNOW Settings  (F1 / Esc)", &open, UJL_IOS ? ImGuiWindowFlags_NoCollapse : 0);
    // Controller: B/Circle or Start closes the window, unless that B is closing a combo list or ending an edit
    static bool settings_busy;
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !settings_busy && !ImGui::IsAnyItemActive() &&
        (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false)))
        open = false;

    ImGui::SeparatorText("Display");
    if (!UJL_IOS) {
        bool fs = g_set.fullscreen;
        if (ImGui::Checkbox("Fullscreen (F11)", &fs)) set_fullscreen(fs);
        if (ImGui::BeginItemTooltip()) {
            ImGui::TextUnformatted("Borderless fullscreen on the display the window is on.");
            ImGui::EndTooltip();
        }
    }
    if (!hw_ok) ImGui::BeginDisabled();
    if (ImGui::Combo("Renderer", &g_set.renderer, "Software (original 320x240)\0Hardware (high resolution)\0")) {
        gpu_rec_set_enabled(g_set.renderer == 1);
        hw_have_frame = false;
    }
    if (!hw_ok) ImGui::EndDisabled();
    if (!hw_ok && ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("The high-resolution renderer needs OpenGL 3.3.");
        ImGui::EndTooltip();
    }
    if (g_set.renderer == 1 && hw_ok) {
        const char *items[] = {"Auto (match window)", "1x (320x240)", "2x (640x480)", "3x (960x720)", "4x (1280x960)",
                               "5x (1600x1200)", "6x (1920x1440)", "7x (2240x1680)", "8x (2560x1920)"};
        ImGui::Combo("Internal resolution", &g_set.res_scale, items, 1 + max_scale);
        if (ImGui::Combo("Textures", &g_set.textures, "Original (sharp pixels)\0Smooth (vector-like HQ)\0"))
            hw_set_smooth(g_set.textures);
        if (ImGui::Checkbox("Sub-pixel precision (no polygon jitter)", &g_set.subpixel)) hw_set_subpixel(g_set.subpixel);
        if (ImGui::BeginItemTooltip()) {
            ImGui::TextUnformatted("The GPU snaps projected 3D vertices to whole pixels, so models wobble.\n"
                                   "This draws them at the precise position the GTE computed.");
            ImGui::EndTooltip();
        }
        if (ImGui::Checkbox("Solid thin geometry", &g_set.thin_fix)) hw_set_thin_fix(g_set.thin_fix);
        if (ImGui::BeginItemTooltip()) {
            ImGui::TextUnformatted("3D parts thinner than an original pixel are drawn one original pixel wide,\n"
                                   "as on the board, so they don't flicker at high resolution.");
            ImGui::EndTooltip();
        }
        if (g_set.textures == 1 && ImGui::Checkbox("Keep UI pixel-sharp", &g_set.ui_sharp)) hw_set_ui_sharp(g_set.ui_sharp);
        if (g_set.textures == 1 && ImGui::BeginItemTooltip()) {
            ImGui::TextUnformatted("2D art drawn at its original size (HUD, menus, prompts, captions)\n"
                                   "is upscaled with nearest neighbour; only scaled art is smoothed.");
            ImGui::EndTooltip();
        }
        if (ImGui::Combo("Anti-aliasing", &g_set.aa, "Off\0" "2x MSAA\0" "4x MSAA\0" "8x MSAA\0")) {
            hw_set_msaa(1 << g_set.aa);
            gpu_rec_request_resync();
            hw_have_frame = false;
        }
        if (g_set.aa && hw_msaa() < (1 << g_set.aa))
            ImGui::TextDisabled("Using %dx (limited by GPU memory at this resolution).", hw_msaa());
        if (g_set.aa && !hw_sprite_edge_aa())
            ImGui::TextDisabled("Sprite edges need OpenGL 4: only polygon edges are smoothed.");
        ImGui::TextDisabled("Rendering at %dx. Movies always play at their original resolution.", hw_scale());
    }
    if (ImGui::Combo("Aspect ratio", &g_set.aspect,
                     "4:3 (original)\0" "16:9\0" "16:10\0" "21:9 (ultrawide)\0" "32:9 (super ultrawide)\0" "Auto (match window)\0"))
        gpu_rec_request_resync();
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("Widescreen shows more of the 3D stage at the sides (hardware renderer only).\n"
                               "2D art (HUD, menus) stays 4:3 in the middle; movies stay 4:3.");
        ImGui::EndTooltip();
    }
    if (g_set.aspect != 0 && ImGui::Checkbox("Stretch UI to fill (for sadists)", &g_set.stretch_ui)) gpu_rec_request_resync();
    ImGui::BeginDisabled(g_set.aspect != 0);
    ImGui::Checkbox("Integer scaling", &g_set.integer_scale);
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("Whole multiples of 320x240 only: every original pixel the same size, with a border.");
        ImGui::EndTooltip();
    }
    ImGui::EndDisabled();
    ImGui::Combo("Scaling filter", &g_set.filter, "Nearest (sharp)\0Linear (smooth)\0");
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("How the original-resolution picture (software renderer, movies) is scaled to the window.");
        ImGui::EndTooltip();
    }
    ImGui::Checkbox("Show FPS", &g_set.show_fps);

    ImGui::SeparatorText("Audio");
    {
        bool ch = false;
        ch |= ImGui::SliderInt("Volume", &g_set.vol_master, 0, 100);
        ch |= ImGui::SliderInt("Music", &g_set.vol_music, 0, 100);
        if (ImGui::BeginItemTooltip()) {
            ImGui::TextUnformatted("The CD audio: songs, voices and movies.");
            ImGui::EndTooltip();
        }
        ch |= ImGui::SliderInt("Guitar and effects", &g_set.vol_sfx, 0, 100);
        if (ImGui::BeginItemTooltip()) {
            ImGui::TextUnformatted("The board's sound chip: your guitar notes and the game's sound effects.");
            ImGui::EndTooltip();
        }
        ch |= ImGui::Checkbox("Both guitars on both speakers", &g_set.guitar_both);
        if (ImGui::BeginItemTooltip()) {
            ImGui::TextUnformatted("For two players. Off: player 1's guitar plays on the left and player 2's on the\nright, like the arcade cabinet.");
            ImGui::EndTooltip();
        }
        if (ch) settings_apply_audio();
    }

    ImGui::SeparatorText("Game");
    // Autoplay: plays player 1's part through the controls (runtime autoplay.c); not saved, off at start
    ImGui::Combo("Autoplay", &g_autoplay, "Off\0Autoplay (follows the chart, GOOD)\0Auto-COOL (freestyles to COOL)\0Auto-FEVER (COOL, then fever codes)\0");
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("Autoplay plays each line exactly as the teacher does, which keeps the rating at GOOD.\n"
                               "Auto-COOL adds its own rhythm to every line to reach COOL, then freestyles\n"
                               "through COOL mode. Auto-FEVER plays like Auto-COOL, then enters the stage's\n"
                               "fever codes in COOL mode.\n"
                               "A watermark shows while it plays, and AUTOPLAY'D for the rest of the song if you\n"
                               "turn it off. The replay after a full game shows it too. A game played with it on,\n"
                               "even for part of it, doesn't enter the hi-score table. Off every time the game starts.");
        ImGui::EndTooltip();
    }

    ImGui::BeginDisabled(!glyphs_ready());
    {
        int g = glyphs_ready() && g_set.console_glyphs ? 1 : 0;
        if (ImGui::Combo("Button symbols", &g, "Arcade (J and C)\0Console (L and R)\0")) {
            g_set.console_glyphs = g != 0;
            g_console_glyphs = g;
            glyphs_apply();
        }
    }
    ImGui::EndDisabled();
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted(glyphs_ready() ? "What the notes, the mode select prompt and the tutorial's guitar show for the J (Joe)\n"
                                                "and C (Chin) switches. L and R come from your PlayStation disc."
                                              : "Needs Um Jammer Lammy for PlayStation, any region: add it under Files below.");
        ImGui::EndTooltip();
    }

    ImGui::SeparatorText("Cabinet");
    if (ImGui::Checkbox("Hide credit text", &g_set.hide_credits)) g_hide_credit_text = g_set.hide_credits;
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("Hides CREDIT, FREE PLAY and INSERT COIN(S). PRESS START still shows.");
        ImGui::EndTooltip();
    }
    if (ImGui::Button("Insert coin")) g_board_coin[0]++;
    ImGui::SameLine();
    ImGui::TextDisabled(UJL_IOS ? "(Back on a controller)" : "(5 / Back)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("Free play is on by default; the operator menu's COIN OPTIONS sets the coin costs.");
        ImGui::EndTooltip();
    }
    {
        bool test = g_board_test != 0;
        if (ImGui::Checkbox("Operator menu (test switch)", &test)) g_board_test = test;
        if (!UJL_IOS) { ImGui::SameLine(); ImGui::TextDisabled("(F3)"); }
        if (ImGui::BeginItemTooltip()) {
            ImGui::TextUnformatted("The cabinet's test switch. In the menu: Up/Down choose, Circle enters.\n"
                                   "Turn it off to go back to the game. Settings are kept in ujlnow_eeprom.bin.");
            ImGui::EndTooltip();
        }
    }

    ImGui::SeparatorText("Controllers");
    ImGui::Combo("Player 2", &g_set.two_player, "Off (every controller plays player 1)\0Second controller\0Keyboard (controllers play player 1)\0Autoplay\0");
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("Who plays player 2 (Battle and Team, or joining a game with player 2's Start).\n"
                               "Second controller: the first controller connected (with the keyboard) is player 1,\n"
                               "the second one player 2. Player 2's coin: Back on their controller, or 6.\n"
                               "Autoplay: the computer plays player 2 and joins when you press Start (Team).\n"
                               "A game played with it doesn't go on the hi-score list, and a watermark shows.");
        ImGui::EndTooltip();
    }
    if (g_pads.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.3f, 1), UJL_IOS ? "No controller connected" : "No controller detected (keyboard only)");
    for (size_t i = 0; i < g_pads.size(); i++)
        ImGui::BulletText("%s%s", SDL_GetGamepadName(g_pads[i]),
                          g_set.two_player == TWO_P_OFF ? "" : pad_port(i) ? "  (player 2)" : "  (player 1)");
    if (g_set.two_player == TWO_P_SECOND_PAD) {
        if (g_pads.size() >= 2) {
            if (ImGui::Button("Swap player 1 and player 2")) std::swap(g_pads[0], g_pads[1]);
        } else ImGui::TextDisabled("Connect a second controller for player 2");
    } else if (g_set.two_player == TWO_P_KEYBOARD) ImGui::BulletText("Keyboard  (player 2)");
    else if (g_set.two_player == TWO_P_AUTO) ImGui::BulletText("Autoplay  (player 2)");
    ImGui::Combo("Touch controls", &g_set.touch, "Auto (while no controller is connected)\0Always\0Never\0");
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("On-screen buttons for touch screens. They play player 1.");
        ImGui::EndTooltip();
    }
    if (g_set.touch != TOUCH_NEVER) ImGui::Combo("Touch layout", &g_set.touch_layout, "Over the picture (full screen)\0Beside the picture\0");
    ImGui::TextDisabled("(?)");
    ImGui::SameLine();
    ImGui::TextUnformatted("J and C on the guitar play the part of L and R");
    if (ImGui::BeginItemTooltip()) {
        if (ImGui::BeginTable("binds", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
            ImGui::TableSetupColumn("Button");
            ImGui::TableSetupColumn("Keyboard");
            ImGui::TableSetupColumn("Controller");
            ImGui::TableHeadersRow();
            for (const KeyBind &kb : key_binds) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(kb.what);
                ImGui::TableNextColumn();
                if (kb.alt != SDL_SCANCODE_UNKNOWN)
                    ImGui::Text("%s / %s", SDL_GetScancodeName(kb.key), SDL_GetScancodeName(kb.alt));
                else ImGui::TextUnformatted(SDL_GetScancodeName(kb.key));
                ImGui::TableNextColumn();
                const char *g = kb.bit == B_SELECT ? "Left trigger (L2)" : "";
                for (const PadBind &pb : pad_binds)
                    if (pb.bit == kb.bit) g = pb.name;
                ImGui::TextUnformatted(g);
            }
            const char *extra[][3] = {{"Coin", "5 (player 2: 6)", "Back / Select"}, {"Settings", "F1 / Esc", "Guide / Home"},
                                      {"Fullscreen", "F11", ""}};
            for (auto &r : extra) {
                ImGui::TableNextRow();
                for (int c = 0; c < 3; c++) { ImGui::TableNextColumn(); ImGui::TextUnformatted(r[c]); }
            }
            ImGui::EndTable();
        }
        ImGui::EndTooltip();
    }
    {
        static const char *names[16] = {"Select", "L3", "R3", "Start", "Up", "Right", "Down", "Left",
                                        "L2", "R2", "J/L", "C/R", "Tri", "Circle", "Cross", "Square"};
        // what the controller and keyboard send, also while this window keeps them from the game
        uint16_t held[2];
        poll_ports(true, held);
        for (int p = 0; p < (g_set.two_player == TWO_P_OFF ? 1 : 2); p++) {
            std::string t;
            for (int b = 0; b < 16; b++) if (held[p] & (1u << b)) { t += names[b]; t += ' '; }
            if (g_set.two_player == TWO_P_OFF) ImGui::Text("Held: %s", t.empty() ? "-" : t.c_str());
            else ImGui::Text("Player %d held: %s", p + 1, t.empty() ? "-" : t.c_str());
        }
    }

    ImGui::SeparatorText("Files");
    {
        const struct { const char *name; const std::string &p; } rows[] = {
            {"Arcade ROM set", g_discs.roms}, {"Arcade CD", g_discs.cd}, {"PlayStation disc", g_discs.console}};
        for (auto &r : rows) {
            ImGui::BulletText("%s:", r.name);
            ImGui::SameLine();
            ImGui::TextDisabled("%s", r.p.empty() ? "not added" : "added");
            if (!r.p.empty() && ImGui::BeginItemTooltip()) { ImGui::TextUnformatted(r.p.c_str()); ImGui::EndTooltip(); }
        }
        if (ImGui::Button("Manage files...") && !wizard_active()) wizard_open(false, g_discs);
    }

#if !UJL_IOS   /* no Discord client to talk to there */
    ImGui::SeparatorText("Discord");
    if (ImGui::Checkbox("Show what I'm playing on Discord", &g_set.discord)) discord_apply();
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("Your Discord status shows the stage you're playing, 2 players, your rating,\n"
                               "movies and the operator menu. Needs the Discord desktop app.");
        ImGui::EndTooltip();
    }
    ImGui::BeginDisabled(!g_set.discord);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
    if (ImGui::InputText("Application ID", g_discord_id, sizeof g_discord_id, ImGuiInputTextFlags_CharsDecimal)) discord_apply();
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("The ID of a Discord application (discord.com/developers/applications).\n"
                               "Its name is what Discord shows after \"Playing\".");
        ImGui::EndTooltip();
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled("%s", discord_rpc_status().c_str());
#endif

    ImGui::SeparatorText("Debug");
    ImGui::Text("Display %dx%d @ %d,%d  %s", g_gpu_display.hres, g_gpu_display.vres,
                g_gpu_display.disp_x, g_gpu_display.disp_y, g_gpu_display.depth24 ? "24bpp" : "15bpp");
    ImGui::Checkbox("VRAM viewer", &show_vram);
    if (!UJL_IOS) {
        ImGui::SameLine();
        ImGui::TextDisabled("(F2)");
        if (ImGui::Button("Quit")) quit_requested = true;
    }
    ImGui::Separator();
    if (!UJL_IOS) ImGui::TextDisabled("F3: Operator menu (coin, game and subtitle options)");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("UltimateUJLNOW is a fan project. It is not associated with or endorsed by Sony, NanaOn-Sha, "
                        "Rodney Greenblat or Namco.");
    ImGui::PopTextWrapPos();
    touchpad_drag_scroll();
    settings_busy = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) || ImGui::IsAnyItemActive();
    ImGui::End();
    if (!open) toggle_menu();
}

/* What to show: the replayed high-resolution frame, or the native frame (software renderer, 24-bit movies). */
static bool use_hw_view() { return g_set.renderer == 1 && hw_ok && hw_have_frame && !hw_disp.depth24 && hw_disp.enabled; }

/* VRAM viewer: the board's 1024x1024 VRAM. "Upscaled" shows the hardware renderer's VRAM texture (everything it drew,
   at N x); "Native" shows g_vram, which holds uploads only while the hardware renderer records (the software raster
   is skipped then). The texture's alpha is the mask bit, so blending is off while it is drawn. */
static void vram_no_blend(const ImDrawList *, const ImDrawCmd *) { glDisable(GL_BLEND); }
static void draw_vram_viewer() {
    static GLuint tex;
    static std::vector<uint32_t> rgba;
    bool hw = g_set.renderer == 1 && hw_ok;
    int src = hw ? vram_view_src : 0;
    GLuint show = 0;
    if (src == 1) show = hw_vram_texture();
    else {
        if (!tex) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1024, 1024, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        rgba.resize(1024 * 1024);
        for (int i = 0; i < 1024 * 1024; i++) {
            uint16_t c = g_vram[i];
            uint32_t r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
            rgba[i] = (r << 3 | r >> 2) | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2) << 16 | 0xFF000000u;
        }
        glBindTexture(GL_TEXTURE_2D, tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1024, 1024, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        show = tex;
    }
    ImGui::SetNextWindowSize(ImVec2(700, 760), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("VRAM (F2)", &show_vram)) { ImGui::End(); return; }
    if (hw) {
        ImGui::RadioButton("Upscaled", &vram_view_src, 1);
        ImGui::SameLine();
        ImGui::RadioButton("Native", &vram_view_src, 0);
        ImGui::SameLine();
    }
    const GpuDisplay &d = g_gpu_display;
    ImGui::Text("1024x1024%s  display %dx%d at %d,%d", src == 1 ? " (renderer)" : "", d.hres, d.vres, d.disp_x, d.disp_y);
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float side = std::max(64.0f, std::min(avail.x, avail.y));
    ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddCallback(vram_no_blend, nullptr);
    dl->AddImage((ImTextureID)(intptr_t)show, at, ImVec2(at.x + side, at.y + side));
    dl->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    float k = side / 1024.0f;   /* outline the displayed area */
    dl->AddRect(ImVec2(at.x + d.disp_x * k, at.y + d.disp_y * k),
                ImVec2(at.x + (d.disp_x + d.hres) * k, at.y + (d.disp_y + d.vres) * k), IM_COL32(255, 255, 0, 200));
    ImGui::Dummy(ImVec2(side, side));
    if (ImGui::IsItemHovered()) {
        ImVec2 m = ImGui::GetMousePos();
        int x = (int)((m.x - at.x) / k), y = (int)((m.y - at.y) / k);
        if (x >= 0 && x < 1024 && y >= 0 && y < 1024)
            ImGui::SetTooltip("%d,%d  page %d,%d  %04x", x, y, x / 64, y / 256, g_vram[y * 1024 + x]);
    }
    ImGui::End();
}

static void render(bool with_game) {
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    int ww, wh;
    SDL_GetWindowSizeInPixels(win, &ww, &wh);
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    float px2pt = ww > 0 ? ds.x / (float)ww : 1.0f;
    HwView view{};
    bool hwv = use_hw_view();
    if (hwv) hw_view(hw_disp, &view);   /* true: the wide twin, at view.aspect */
    SDL_FRect r = game_rect(ww, wh, hwv && view.aspect > 0.0f ? view.aspect : 4.0f / 3.0f);
    ImVec2 p0(r.x * px2pt, r.y * px2pt), p1((r.x + r.w) * px2pt, (r.y + r.h) * px2pt);
    if (touchpad_visible() && g_set.touch_layout == 1) {   /* between the touch buttons */
        float w, h;
        touchpad_fit(r.w / r.h, &p0.x, &p0.y, &w, &h);
        p1 = ImVec2(p0.x + w, p0.y + h);
    }
    ImVec2 ui0 = p0, ui1 = p1;   /* where overlays go: the picture, inside the safe area, clear of the touch buttons */
    {
        SDL_Rect sa = safe_area();
        TouchRect fr = touchpad_free_rect();
        ui0 = ImVec2(std::max({p0.x, (float)sa.x, fr.x0}), std::max({p0.y, (float)sa.y, fr.y0}));
        ui1 = ImVec2(std::min({p1.x, (float)(sa.x + sa.w), fr.x1}), std::min({p1.y, (float)(sa.y + sa.h), fr.y1}));
        if (ui1.x <= ui0.x || ui1.y <= ui0.y) { ui0 = p0; ui1 = p1; }
    }
    if (with_game) {
        ImDrawList *bg = ImGui::GetBackgroundDrawList();
        if (hwv)
            bg->AddImage((ImTextureID)(intptr_t)view.tex, p0, p1, ImVec2(view.u0, view.v0), ImVec2(view.u1, view.v1));
        else if (tex_frame && g_gpu_display.enabled)
            bg->AddImage((ImTextureID)(intptr_t)tex_frame, p0, p1);
    }
    if (menu_open) draw_menu();
    if (show_vram) draw_vram_viewer();
    if (wizard_active() && wizard_draw(win) == WIZ_DONE) {
        if (wizard_result().console != g_discs.console) glyphs_init(wizard_result().console.c_str());   /* live */
        g_discs = wizard_result();
    }
    if (g_set.show_fps) {
        ImGui::SetNextWindowPos(UJL_IOS ? ImVec2(ui0.x + 8, ui0.y + 8) : ImVec2(8, 8));
        ImGui::SetNextWindowBgAlpha(0.5f);
        ImGui::Begin("fps", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::Text("%.1f FPS", fps_value);
        if (use_hw_view()) ImGui::Text("%dx (%dx%d)", hw_scale(), 320 * hw_scale(), 240 * hw_scale());
        ImGui::End();
    }
    if (int mark = autoplay_mark()) {   // watermark over the game picture's bottom-right corner: an autoplayed song or its replay
        static const char *const names[] = {"", "AUTOPLAY", "AUTO-COOL", "AUTO-FEVER", "AUTOPLAY (P2)", "AUTOPLAY'D"};
        const char *wm = names[mark];
        float fs = std::max(16.0f, (p1.y - p0.y) / 22.0f);
        ImVec2 sz = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0f, wm);
        ImVec2 at(ui1.x - sz.x - fs * 0.6f, ui1.y - sz.y - fs * 0.5f);
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(ImVec2(at.x - fs * 0.3f, at.y - fs * 0.15f), ImVec2(at.x + sz.x + fs * 0.3f, at.y + sz.y + fs * 0.15f),
                          IM_COL32(0, 0, 0, 110), fs * 0.25f);
        dl->AddText(ImGui::GetFont(), fs, at, IM_COL32(255, 255, 255, 190), wm);
    }
    touchpad_draw(ImGui::GetForegroundDrawList());
    ImGui::Render();
    bind_window_fb();
    glViewport(0, 0, ww, wh);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

/* the window's back buffer to a BMP (testing) */
static void save_window_bmp(const char *path) {
    int ww, wh;
    SDL_GetWindowSizeInPixels(win, &ww, &wh);
    SDL_Surface *sf = SDL_CreateSurface(ww, wh, SDL_PIXELFORMAT_ABGR8888);
    if (!sf) return;
    std::vector<uint8_t> px((size_t)ww * wh * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, ww, wh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    for (int y = 0; y < wh; y++) memcpy((uint8_t *)sf->pixels + (size_t)y * sf->pitch, &px[(size_t)(wh - 1 - y) * ww * 4], (size_t)ww * 4);
    SDL_SaveBMP(sf, path);
    SDL_DestroySurface(sf);
}

static void shutdown_and_exit() {
    wizard_cancel_import();
    settings_save();
    board_eeprom_save();
    discord_rpc_shutdown();   // clear the activity now rather than when Discord notices the closed pipe
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_Quit();
    exit(0);
}

void host_audio_push(const int16_t *lr, int n) {
    if (audio) {
        /* keep latency bounded: if the device fell far behind, drop instead of queueing seconds of audio */
        if (SDL_GetAudioStreamQueued(audio) > 44100 * 4 / 4) SDL_ClearAudioStream(audio);
        SDL_PutAudioStreamData(audio, lr, n * 4);
    }
}

/* The window's size once it has held for half a second: a fullscreen transition or a live resize would otherwise
   reallocate the render targets over and over. */
static int settled_w, settled_h;
static void settle_window_size() {
    static int pend_w, pend_h;
    static uint64_t pend_t;
    int fw, fh;
    SDL_GetWindowSizeInPixels(win, &fw, &fh);
    uint64_t now = SDL_GetTicks();
    if (fw != pend_w || fh != pend_h) { pend_w = fw; pend_h = fh; pend_t = now; }
    if ((pend_w != settled_w || pend_h != settled_h) && now - pend_t >= 500) { settled_w = pend_w; settled_h = pend_h; }
}

/* internal scale: the setting, or Auto = enough for the window's height, up to what UltimateUJL measured as smooth on
   Apple's GPUs (their GL loads and stores the whole VRAM target on every switch) and 6x elsewhere */
#if UJL_IOS && TARGET_OS_SIMULATOR
static const int auto_cap = 1;   /* a CPU rasterizer */
#elif UJL_IOS
static const int auto_cap = 2;
#elif defined(__APPLE__)
static const int auto_cap = 3;
#else
static const int auto_cap = 6;
#endif
static int want_scale() {
    if (g_set.res_scale) return std::min(g_set.res_scale, max_scale);
    int ww = settled_w, wh = settled_h;
    if (!wh) SDL_GetWindowSizeInPixels(win, &ww, &wh);
    int h = std::min(wh, ww * 3 / 4);
    return std::max(1, std::min({max_scale, auto_cap, (h + 239) / 240}));
}

/* Testing without a person at the keyboard:
   UJL_INPUT="T:button,..."  presses at second T (coin, start, triangle circle cross square l1 r1, up down left right;
                              "p2:" prefix for player 2),
                              held for 6 vblanks;
   UJL_LAG="N,MS"            the host stalls MS ms every N vblanks (load);
   UJL_TURBO=1               as fast as the host can; UJL_DROP_SHOTS=1 saves the window when a wide picture drops to 4:3;
   UJL_GLYPHS_FLIP="T,..."   turns the console button symbols off / on at those seconds;
   UJL_SHOT="T,..."          saves the window at second T to build/shot_T.bmp (T may be fractional); exits after the last. */
static uint32_t vb_count;
static uint16_t script_buttons, script_buttons2;
static void test_script() {
    static std::vector<std::pair<uint32_t, std::string>> ev;
    static bool init;
    if (!init) {
        init = true;
        if (const char *e = getenv("UJL_INPUT")) {
            std::string all = e;
            size_t pos = 0;
            while (pos < all.size()) {
                size_t c = all.find(',', pos);
                std::string it = all.substr(pos, c == std::string::npos ? std::string::npos : c - pos);
                size_t k = it.find(':');
                if (k != std::string::npos) ev.push_back({(uint32_t)(atof(it.c_str()) * 60), it.substr(k + 1)});
                if (c == std::string::npos) break;
                pos = c + 1;
            }
        }
    }
    vb_count++;
    if (const char *e = getenv("UJL_GLYPHS_FLIP"))   /* "T,...": flip Button symbols at those seconds */
        for (const char *q = e; q && *q;) {
            if (vb_count == (uint32_t)(atof(q) * 60)) { g_console_glyphs = !g_console_glyphs; glyphs_apply(); }
            q = strchr(q, ',');
            if (q) q++;
        }
    static const struct { const char *n; uint16_t b; } names[] = {
        {"start", B_START}, {"select", B_SELECT}, {"triangle", B_TRI}, {"circle", B_CIR}, {"cross", B_CRO},
        {"square", B_SQU}, {"l1", B_L1}, {"r1", B_R1}, {"up", B_UP}, {"down", B_DOWN}, {"left", B_LEFT}, {"right", B_RIGHT}};
    script_buttons = script_buttons2 = 0;
    for (auto &e : ev) {
        if (vb_count < e.first || vb_count >= e.first + 6) continue;
        bool p2 = e.second.compare(0, 3, "p2:") == 0;   /* "p2:start": player 2 */
        std::string b = p2 ? e.second.substr(3) : e.second;
        if (b == "coin") { if (vb_count == e.first) g_board_coin[p2]++; continue; }
        for (auto &n : names) if (b == n.n) (p2 ? script_buttons2 : script_buttons) |= n.b;
    }
}
extern int g_hw_margin_drops;
static void test_shots() {
    {   /* UJL_DROP_SHOTS=1: save the window whenever a wide picture drops to 4:3 (build/drop_SEC.bmp, first 40) */
        static int on = -1, seen, saved;
        if (on < 0) on = getenv("UJL_DROP_SHOTS") != NULL;
        if (on && g_hw_margin_drops != seen && saved < 40) {
            seen = g_hw_margin_drops; saved++;
            char fn[64];
            SDL_snprintf(fn, sizeof fn, "build/drop_%07.2f.bmp", vb_count / 60.0);
            save_window_bmp(fn);
        }
    }
    static std::vector<double> at;
    static bool init;
    if (!init) {
        init = true;
        if (const char *e = getenv("UJL_SHOT"))
            for (const char *q = e; q && *q;) { at.push_back(atof(q)); q = strchr(q, ','); if (q) q++; }
    }
    if (at.empty()) return;
    for (size_t i = 0; i < at.size(); i++)
        if (vb_count == (uint32_t)(at[i] * 60)) {
            char fn[64];
            SDL_snprintf(fn, sizeof fn, "build/shot_%g.bmp", at[i]);
            save_window_bmp(fn);
            if (i + 1 == at.size()) { quit_requested = true; }
        }
}

/* The handover: the runtime calls host_vblank at every emulated vblank, on whichever guest thread is running (each has
   its own host thread, one runs at a time). It waits there while the main thread does the frame, so vblank_frame may
   touch any game state. */
static SDL_Semaphore *vb_ready, *vb_done;
static std::atomic<bool> game_returned{false};
void host_vblank(void) {
    SDL_SignalSemaphore(vb_ready);
    SDL_WaitSemaphore(vb_done);
}
static int SDLCALL game_thread(void *) {
    rt_run();
    game_returned = true;
    SDL_SignalSemaphore(vb_ready);
    return 0;
}

static void vblank_frame() {
    SDL_Event e;
    do {
        while (SDL_PollEvent(&e)) handle_event(e);
        if (quit_requested) shutdown_and_exit();
        if (g_app_background) SDL_Delay(50);
    } while (g_app_background);
    if (touchpad_take_menu()) toggle_menu();
    settle_window_size();
    {
        int ww = 0, wh = 0;
        SDL_GetWindowSize(win, &ww, &wh);
        SDL_Rect sa = safe_area();
        bool playing = !menu_open && !wizard_active();
        bool pad_on = playing && (g_set.touch == TOUCH_ALWAYS || (g_set.touch == TOUCH_AUTO && g_pads.empty()));
        bool lr = g_console_glyphs && glyphs_ready();
        touchpad_shoulder_labels(lr ? "L" : "J", lr ? "R" : "C");
        touchpad_update((float)ww, (float)wh, TouchRect{(float)sa.x, (float)sa.y, (float)(sa.x + sa.w), (float)(sa.y + sa.h)},
                        pad_on, playing && (UJL_IOS || g_set.touch != TOUCH_NEVER));
        g_touch_held = touchpad_held();
    }
    test_script();
    discord_rpc_frame(false);   /* rate-limited inside (every 500 ms) */
    gpu_rec_vblank();
    {   /* UJL_LAG="N,MS": the host stalls MS ms every N vblanks, as under load (testing) */
        static int every = -1, ms;
        if (every < 0) { every = 0; if (const char *e = getenv("UJL_LAG")) sscanf(e, "%d,%d", &every, &ms); }
        if (every && vb_count % every == 0) SDL_Delay(ms);
    }
    {   /* UJL_TURBO=1: run as fast as the host can (testing) */
        static int turbo = -1;
        extern uint64_t g_load_turbo_until, g_now;
        if (turbo < 0) turbo = getenv("UJL_TURBO") != NULL;
        if (turbo) g_load_turbo_until = g_now + PSX_CLOCK;
    }
    {   /* widescreen: the GTE squeezes projected X by (4/3)/aspect so the game draws a wider view, and the renderer
           draws the displayed frame buffer into a wide twin (3D un-squeezed, 2D pillarboxed). Auto follows the window. */
        float asp = k_aspects[g_set.aspect];
        if (asp == 0.0f) {
            TouchRect fr = touchpad_free_rect();
            if (touchpad_visible() && g_set.touch_layout == 1 && fr.y1 > fr.y0) asp = (fr.x1 - fr.x0) / (fr.y1 - fr.y0);
            else asp = settled_h > 0 ? (float)settled_w / settled_h : 4.0f / 3.0f;
        }
        if (asp < 4.0f / 3.0f + 0.01f || g_set.renderer != 1 || !hw_ok) asp = 0.0f;
        /* The title is a 4:3 screen, but its logo is 3D that flies in from outside the 4:3 frame, which made the picture
           go wide for a second. (Stretch UI fills the screen with 2D anyway.) */
        if (board_title_shown() && !g_set.stretch_ui) asp = 0.0f;
        static float last_asp = -1.0f;
        if (std::fabs(asp - last_asp) > 1e-4f) {
            fprintf(stderr, "aspect: %.3f -> %.3f (window %dx%d)\n", last_asp, asp, settled_w, settled_h);
            last_asp = asp;
        }
        if (hw_ok) hw_set_widescreen(asp, g_set.stretch_ui);
        g_gte_xscale = asp > 0.0f ? (int32_t)std::lround(4096.0 * (4.0 / 3.0) / asp) : 4096;
    }
    if (g_set.renderer == 1 && hw_ok) {
        int sc = want_scale();
        if (sc != hw_scale()) { hw_set_scale(sc); gpu_rec_request_resync(); hw_have_frame = false; }
        const uint8_t *cmds;
        size_t n = gpu_rec_take(&cmds);
        if (n && hw_replay(cmds, n, &hw_disp)) hw_have_frame = true;
    }
    if (!use_hw_view()) upload_frame();
    {   /* FPS: emulated vblanks per wall-clock second (UJL_FPS=1 also logs it every 5 s) */
        static int n, logn; static uint64_t t0, tl;
        static int log_on = -1;
        if (log_on < 0) log_on = getenv("UJL_FPS") != NULL;
        uint64_t now = SDL_GetTicksNS();
        if (!t0) t0 = tl = now;
        n++; logn++;
        if (now - t0 >= 1000000000ull) { fps_value = (float)(n / ((now - t0) / 1e9)); n = 0; t0 = now; }
        if (log_on && logn == 300) { SDL_Log("fps: %.2f", logn / ((now - tl) / 1e9)); logn = 0; tl = now; }
    }
    render(true);
    test_shots();
    SDL_GL_SwapWindow(win);
    {   /* UJL_MENU_SHOT=N: open the menu at vblank N, save the window to build/menu_shot.bmp and exit (testing) */
        static int at = -2, frame;
        if (at == -2) { const char *e = getenv("UJL_MENU_SHOT"); at = e ? atoi(e) : -1; }
        if (at >= 0 && ++frame == at) {
            menu_open = true;
            for (int i = 0; i < 4; i++) render(true);   /* let ImGui lay the window out */
            save_window_bmp("build/menu_shot.bmp");
            quit_requested = true; shutdown_and_exit();
        }
    }
    /* while the settings window is open the game keeps running but gets no input */
    {
        uint16_t held[2];
        poll_ports(!ImGui::GetIO().WantCaptureKeyboard, held);
        if (menu_open || wizard_active()) held[0] = held[1] = 0;
        /* Player 2 = Autoplay: player 1's Start also presses player 2's, so player 2 joins (Team) */
        if (g_set.two_player == TWO_P_AUTO) held[1] = (uint16_t)((held[0] | script_buttons) & B_START);
        g_autoplay_p2 = g_set.two_player == TWO_P_AUTO;
        g_pad_buttons[0] = (uint16_t)~(held[0] | script_buttons);
        g_pad_buttons[1] = (uint16_t)~(held[1] | script_buttons2);
    }
}

/* First-run setup, before the game boots: the setup screen in its own frame loop. False = the player quit.
   Testing: UJL_SETUP_DROP="a;b" drops those files on it; UJL_SETUP_SHOTS=1 saves each page to build/setup_pN.bmp and
   quits without saving, =save saves and starts the game instead. */
static bool run_setup(const DiscSetup &start) {
    wizard_open(true, start);
    if (const char *drops = getenv("UJL_SETUP_DROP")) {
        std::string all = drops;
        for (size_t a = 0; a < all.size();) {
            size_t b = std::min(all.find(';', a), all.size());
            while (wizard_busy()) { SDL_Delay(10); ImGui_ImplOpenGL3_NewFrame(); ImGui_ImplSDL3_NewFrame(); ImGui::NewFrame(); wizard_draw(win); ImGui::Render(); }
            if (b > a) wizard_drop_file(all.substr(a, b - a).c_str());
            a = b + 1;
        }
    }
    const char *shots = getenv("UJL_SETUP_SHOTS");
    int frame = 0;
    WizardResult r = WIZ_RUNNING;
    while (r == WIZ_RUNNING) {
        if (shots) wizard_set_page(frame / 20);
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            imgui_process_event(e);
            if (e.type == SDL_EVENT_QUIT) r = WIZ_QUIT;
            if (e.type == SDL_EVENT_DROP_FILE) wizard_drop_file(e.drop.data);
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F11 && !e.key.repeat) set_fullscreen(!g_set.fullscreen);
            if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED) handle_pad_event(e);
        }
        if (r != WIZ_RUNNING) break;
        if (g_app_background) { SDL_Delay(50); continue; }
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        r = wizard_draw(win);
        ImGui::Render();
        int ww, wh;
        SDL_GetWindowSizeInPixels(win, &ww, &wh);
        bind_window_fb();
        glViewport(0, 0, ww, wh);
        glClearColor(0.06f, 0.06f, 0.08f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        if (shots && !wizard_busy() && frame % 20 == 19) {
            char fn[48];
            SDL_snprintf(fn, sizeof fn, "build/setup_p%d.bmp", frame / 20);
            save_window_bmp(fn);
            if (frame / 20 >= 3) r = !strcmp(shots, "save") && wizard_finish() ? WIZ_DONE : WIZ_QUIT;
        }
        if (!wizard_busy()) frame++;
        SDL_GL_SwapWindow(win);
        SDL_Delay(8);   /* no vsync (interval 0) */
    }
    wizard_cancel_import();
    return r == WIZ_DONE;
}

int main(int argc, char **argv) {
    {   /* where the player's files are (platform.h); a ROM folder on the command line may be relative, so stay then */
        std::string dir = argc > 1 && !UJL_IOS ? "" : platform_data_dir();
        std::error_code ec;
        if (!dir.empty()) {
            std::filesystem::current_path(std::filesystem::path(dir), ec);
            if (ec) fprintf(stderr, "%s: %s\n", dir.c_str(), ec.message().c_str());
            /* started without a terminal: the log goes beside the settings */
            if (!getenv("UJL_LOG_STDERR") && freopen("ujlnow.log", "w", stderr)) setvbuf(stderr, nullptr, _IONBF, 0);
        }
    }
#if UJL_IOS
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");   /* dimmed; the first swipe from the bottom doesn't leave the game */
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    if (char *cwd = SDL_GetCurrentDirectory()) { g_base_dir = cwd; SDL_free(cwd); }
    settings_load();
    settings_apply_audio();
    float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    if (scale <= 0 || UJL_IOS) scale = 1;   /* iOS: window points, sized below */
#if UJL_IOS   /* OpenGL ES 3.0; hw_renderer.cpp turns its shaders into GLSL ES */
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
#else
    /* OpenGL 4.1 core where available (sprite-edge anti-aliasing uses gl_SampleMask), else 3.3 */
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#ifdef __APPLE__
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
#endif
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    int win_w = (int)(960 * scale), win_h = (int)(720 * scale);
    if (const char *e = getenv("UJL_WINDOW")) sscanf(e, "%dx%d", &win_w, &win_h);   /* testing: window size in pixels */
    win = SDL_CreateWindow("UltimateUJLNOW", win_w, win_h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_OPENGL |
                           (UJL_IOS ? SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS : 0));
    if (!win) { fprintf(stderr, "window: %s\n", SDL_GetError()); return 1; }
    if (SDL_Surface *ic = SDL_CreateSurfaceFrom(k_app_icon_w, k_app_icon_h, SDL_PIXELFORMAT_ABGR8888, (void *)k_app_icon_rgba, k_app_icon_w * 4)) {
        SDL_SetWindowIcon(win, ic);
        SDL_DestroySurface(ic);
    }
    gl_ctx = SDL_GL_CreateContext(win);
    if (!gl_ctx && !UJL_IOS) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        gl_ctx = SDL_GL_CreateContext(win);
    }
    if (!gl_ctx) { fprintf(stderr, "OpenGL: %s\n", SDL_GetError()); return 1; }
    SDL_GL_MakeCurrent(win, gl_ctx);
    SDL_GL_SetSwapInterval(0);   /* the runtime paces itself to the emulated vblank */
#if UJL_IOS
    g_window_fbo = (GLuint)SDL_GetNumberProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_UIKIT_OPENGL_FRAMEBUFFER_NUMBER, 0);
    g_window_rb = (GLuint)SDL_GetNumberProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_UIKIT_OPENGL_RENDERBUFFER_NUMBER, 0);
#endif
    SDL_AddEventWatch(lifecycle_watch, NULL);
    if (g_set.fullscreen && !UJL_IOS) SDL_SetWindowFullscreen(win, true);
    hw_ok = ujl_gl_load();
    if (hw_ok) {
        GLint mts = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &mts);
        max_scale = std::max(1, std::min(8, (int)mts / 1024));
        hw_ok = hw_init(1, 1 << g_set.aa);
        hw_set_smooth(g_set.textures);
        hw_set_subpixel(g_set.subpixel);
        hw_set_thin_fix(g_set.thin_fix);
        hw_set_ui_sharp(g_set.ui_sharp);
    }
    if (!hw_ok) g_set.renderer = 0;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = NULL;   /* window placement is not worth a file; settings live in ujlnow.ini */
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui::StyleColorsDark();   /* stock style and font, as in UltimateUJL */
    if (scale > 1) { ImGui::GetStyle().ScaleAllSizes(scale); ImGui::GetStyle().FontScaleDpi = scale; }
    ImGui_ImplSDL3_InitForOpenGL(win, gl_ctx);
#if UJL_IOS
    {   /* finger-sized widgets; a drag inside a window scrolls it, only title bars move windows */
        ImGuiStyle &st = ImGui::GetStyle();
        st.ScaleAllSizes(1.5f);
        st.FontScaleMain = 1.35f;
        st.ScrollbarSize = 26;
        st.GrabMinSize = 22;
        io.ConfigWindowsMoveFromTitleBarOnly = true;
    }
    ImGui_ImplOpenGL3_Init("#version 300 es");
#else
    ImGui_ImplOpenGL3_Init("#version 330 core");
#endif

    SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, 44100};
    audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (audio) SDL_ResumeAudioStreamDevice(audio);
    else SDL_Log("audio: %s", SDL_GetError());
    /* The player's files. With a ROM folder on the command line that is used, with the CD beside it (the development
       layout). Otherwise the ini's; the setup screen runs first when there are none yet or they are gone. */
    g_discs = discs_from_ini();
    if (argc > 1) {
        g_discs.roms = argv[1];
        g_discs.cd.clear();
    } else {
        bool scripted = getenv("UJL_INPUT") || getenv("UJL_SHOT") || getenv("UJL_MENU_SHOT");
        if (ini_get("setup_done") != "1" || !g_discs.complete()) {
            discs_search(g_discs);
            if (!(scripted && g_discs.complete())) {
                if (!run_setup(g_discs)) { SDL_Quit(); return 0; }
                g_discs = wizard_result();
            }
        }
    }
    SDL_strlcpy(g_arcade_cd, g_discs.cd.c_str(), sizeof g_arcade_cd);
    SDL_strlcpy(g_console_disc, g_discs.console.c_str(), sizeof g_console_disc);
    g_console_glyphs = g_set.console_glyphs;
    if (!rt_boot(g_discs.roms.c_str())) {
        ini_set("setup_done", "");   /* ask again next time */
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "UltimateUJLNOW",
                                 "Could not load the arcade ROMs. Start the game again to choose them.", win);
        return 1;
    }
    g_hide_credit_text = g_set.hide_credits;
    discord_apply();
    if (getenv("UJL_VRAM")) show_vram = true;   /* testing: open the VRAM viewer */
    board_eeprom_load("ujlnow_eeprom.bin");   /* operator settings, next to ujlnow.ini */
    gpu_rec_install();   /* software rasterizer + recorder; recording only with the hardware renderer */
    gpu_rec_set_enabled(g_set.renderer == 1);
    vb_ready = SDL_CreateSemaphore(0);
    vb_done = SDL_CreateSemaphore(0);
    if (!rt_create_thread(game_thread, "game", NULL)) { fprintf(stderr, "game thread: %s\n", SDL_GetError()); return 1; }
    for (;;) {
        if (!SDL_WaitSemaphoreTimeout(vb_ready, 50)) { SDL_PumpEvents(); continue; }   /* a long load: stay responsive */
        if (game_returned) break;
        vblank_frame();
        SDL_SignalSemaphore(vb_done);
    }
    shutdown_and_exit();
    return 0;
}

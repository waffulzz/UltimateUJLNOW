// Identifying the player's files, and the setup screen. From UltimateUJL.
//
// Every file is identified from its contents, never its name:
//   UJL NOW! ROM set       CRC-32 of each of the ten board ROMs (MAME set "ujlnow"), in a folder, or imported from
//                          ujlnow.zip or the whole UJLNOW-CDMEDIA.zip (which also holds the CD)
//   UJL NOW! arcade CD     no SYSTEM.CNF; its arcade movie and Joe Chin XA files
//   Um Jammer Lammy        any PlayStation release: the boot program is one of the known names. Optional: button glyphs.
// The choices are kept in ujlnow.ini (arcade_roms, arcade_cd, console_disc; setup_done after the first run).
#include "discs.h"

#include <SDL3/SDL.h>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>

#include "imgui.h"
#include "arcade_media.h"
#include "platform.h"
#include "touch_pad.h"

extern "C" {
bool disc_image_pvd(const char *path, uint8_t pvd[2048]);
bool disc_image_read_file(const char *path, const char *file, uint8_t **data, uint32_t *size);
bool disc_image_has_file(const char *path, const char *file);
}

// ---------------------------------------------------------------- helpers
static bool path_is(const std::string &p, SDL_PathType t) {
    SDL_PathInfo info;
    return !p.empty() && SDL_GetPathInfo(p.c_str(), &info) && info.type == t;
}
static bool is_file(const std::string &p) { return path_is(p, SDL_PATHTYPE_FILE); }
static bool is_dir(const std::string &p) { return path_is(p, SDL_PATHTYPE_DIRECTORY); }

static std::string lower(std::string s) {
    for (char &c : s) c = (char)tolower((unsigned char)c);
    return s;
}
static std::string ext_of(const std::string &p) {
    size_t dot = p.find_last_of('.'), sep = p.find_last_of("/\\");
    if (dot == std::string::npos || (sep != std::string::npos && dot < sep)) return "";
    return lower(p.substr(dot));
}
static std::string dir_of(const std::string &p) { return p.substr(0, p.find_last_of("/\\") + 1); }
static std::string base_of(const std::string &p) { return p.substr(p.find_last_of("/\\") + 1); }
static std::string strip_ext(const std::string &p) { return p.substr(0, p.size() - ext_of(p).size()); }

// The names in one folder (SDL_GlobDirectory would walk every folder below it too).
static SDL_EnumerationResult SDLCALL add_name(void *ud, const char *, const char *name) {
    static_cast<std::vector<std::string> *>(ud)->push_back(name);
    return SDL_ENUM_CONTINUE;
}
static std::vector<std::string> names_in(const std::string &dir) {
    std::vector<std::string> v;
    SDL_EnumerateDirectory(dir.c_str(), add_name, &v);
    std::sort(v.begin(), v.end());
    return v;
}

// A .cue or .ccd names (or sits next to) the image data; everything else is the data itself.
static std::string resolve_image(const std::string &path) {
    std::string e = ext_of(path);
    if (e != ".cue" && e != ".ccd") return path;
    if (e == ".cue") {
        if (FILE *f = fopen(path.c_str(), "rb")) {
            char line[1024];
            while (fgets(line, sizeof line, f)) {
                const char *q = strstr(line, "FILE \"");
                if (!q) continue;
                q += 6;
                const char *end = strchr(q, '"');
                if (!end) continue;
                std::string cand = dir_of(path) + std::string(q, end);
                if (is_file(cand)) { fclose(f); return cand; }
                break;   // only the first FILE is the data track; a stale name falls through to the sibling search
            }
            fclose(f);
        }
    }
    for (const char *x : {".bin", ".img", ".BIN", ".IMG"})
        if (is_file(strip_ext(path) + x)) return strip_ext(path) + x;
    return path;
}

// ---------------------------------------------------------------- identification
const char *disc_region(const std::string &boot) {
    std::string b = lower(boot);
    if (b == "scps_180.11") return "Japan";
    if (b == "scus_944.48") return "USA";
    if (b == "sces_017.53") return "Europe";
    return "";
}

DiscInfo disc_identify(const std::string &path) {
    DiscInfo r;
    r.path = resolve_image(path);
    uint8_t pvd[2048];
    if (!disc_image_pvd(r.path.c_str(), pvd)) return r;
    uint8_t *cnf = nullptr;
    uint32_t sz = 0;
    if (disc_image_read_file(r.path.c_str(), "SYSTEM.CNF", &cnf, &sz)) {
        std::string s((const char *)cnf, std::min<uint32_t>(sz, 2048));
        free(cnf);
        size_t b = s.find("BOOT");
        size_t colon = b == std::string::npos ? b : s.find(':', b);
        if (colon != std::string::npos) {
            size_t i = colon + 1;
            while (i < s.size() && (s[i] == '\\' || s[i] == '/')) i++;
            while (i < s.size() && s[i] != ';' && !isspace((unsigned char)s[i])) r.boot += s[i++];
        }
        r.kind = *disc_region(r.boot) ? DISC_CONSOLE : DISC_PS1_OTHER;
        return r;
    }
    if (disc_image_has_file(r.path.c_str(), "MOVIE/AM01.IKI") && disc_image_has_file(r.path.c_str(), "MOVIE/NAMCO.IKI") &&
        disc_image_has_file(r.path.c_str(), "XA/JOE1.XA"))
        r.kind = DISC_ARCADE_CD;
    else
        r.kind = !memcmp(pvd + 8, "PLAYSTATION", 11) ? DISC_PS1_OTHER : DISC_UNKNOWN;
    return r;
}

static const int k_nroms = 10;

static RomCheck romset_check_dir(const std::string &dir_in) {
    RomCheck rc;
    std::string dir = dir_in;
    if (!dir.empty() && dir.back() != '/' && dir.back() != '\\') dir += '/';
    rc.path = dir;
    std::vector<std::string> names = names_in(dir), missing, bad;
    std::vector<uint8_t> buf(1 << 20);
    for (int i = 0; i < k_nroms; i++) {
        const ArcadeRomFile &rom = arcade_rom_files[i];
        std::string found;
        for (const std::string &n : names) if (lower(n) == rom.name) found = dir + n;
        if (found.empty()) { missing.push_back(rom.name); continue; }
        FILE *f = fopen(found.c_str(), "rb");
        uint32_t crc = 0, total = 0;
        size_t got;
        while (f && (got = fread(buf.data(), 1, buf.size(), f)) > 0) { crc = asset_crc32(crc, buf.data(), got); total += (uint32_t)got; }
        if (f) fclose(f);
        if (crc != rom.crc || total != rom.size) bad.push_back(rom.name);
    }
    auto list = [](const std::vector<std::string> &v) {
        std::string s;
        for (size_t i = 0; i < v.size(); i++) s += (i ? ", " : "") + v[i];
        return s;
    };
    rc.ok = missing.empty() && bad.empty();
    if (rc.ok) rc.message = "All " + std::to_string(k_nroms) + " ROM files verified.";
    else if (missing.size() == (size_t)k_nroms) rc.message = "That isn't the UJL NOW! ROM set (no ul1*.* ROM files in it).";
    else {
        if (!missing.empty()) rc.message += "Missing: " + list(missing) + ". ";
        if (!bad.empty()) rc.message += "Different from the known dump: " + list(bad) + ".";
    }
    return rc;
}

RomCheck romset_check(const std::string &path) {
    if (is_dir(path)) return romset_check_dir(path);
    if (is_file(path)) return romset_check_dir(dir_of(path));   // a file inside the ROM folder
    RomCheck rc;
    rc.message = "That file or folder doesn't exist.";
    return rc;
}

// ---------------------------------------------------------------- ujlnow.ini
// iOS moves the app's data container when the app is reinstalled or updated, so paths inside Documents are stored
// relative to it there.
static std::string path_to_ini(const std::string &p) {
#if UJL_IOS
    if (!g_base_dir.empty() && p.compare(0, g_base_dir.size(), g_base_dir) == 0) return "./" + p.substr(g_base_dir.size());
#endif
    return p;
}
static std::string path_from_ini(const std::string &p) {
#if UJL_IOS
    if (p.compare(0, 2, "./") == 0) return g_base_dir + p.substr(2);
#endif
    return p;
}

DiscSetup discs_from_ini() {
    DiscSetup s;
    s.roms = path_from_ini(ini_get("arcade_roms"));
    s.cd = path_from_ini(ini_get("arcade_cd"));
    s.console = path_from_ini(ini_get("console_disc"));
    if (!is_dir(s.roms)) s.roms.clear();
    if (!is_file(s.cd)) s.cd.clear();
    if (!is_file(s.console)) s.console.clear();
    return s;
}

void discs_to_ini(const DiscSetup &s) {
    ini_set("arcade_roms", path_to_ini(s.roms));
    ini_set("arcade_cd", path_to_ini(s.cd));
    ini_set("console_disc", path_to_ini(s.console));
}

// Look where people put them: this folder, the program's, two above it, and roms/ (the source tree's layout).
void discs_search(DiscSetup &s) {
    std::vector<std::string> dirs = {g_base_dir};
    const char *exe = SDL_GetBasePath();
    std::string d = exe ? exe : "";
    for (int up = 0; up < 3 && d.size() > 1; up++) {
        dirs.push_back(d);
        size_t cut = d.find_last_of("/\\", d.size() - 2);
        if (cut == std::string::npos) break;
        d = d.substr(0, cut + 1);
    }
    std::vector<std::string> all;
    for (const std::string &x : dirs)
        for (const char *sub : {"", "roms/", "roms/ujlnow/", "roms/cd/", "ujlnow/", "Inbox/"})
            if (is_dir(x + sub) && std::find(all.begin(), all.end(), x + sub) == all.end()) all.push_back(x + sub);
    for (const std::string &x : all) {
        if (!s.roms.empty() && !s.cd.empty() && !s.console.empty()) return;
        bool rom = false;
        for (const std::string &n : names_in(x)) {
            std::string e = ext_of(n);
            rom |= lower(n) == arcade_rom_files[0].name;
            if (e != ".bin" && e != ".img" && e != ".iso") continue;
            DiscInfo di = disc_identify(x + n);
            if (di.kind == DISC_ARCADE_CD && s.cd.empty()) s.cd = di.path;
            if (di.kind == DISC_CONSOLE && s.console.empty()) s.console = di.path;
        }
        if (rom && s.roms.empty()) {
            RomCheck rc = romset_check_dir(x);
            if (rc.ok) s.roms = rc.path;
        }
    }
}

// ---------------------------------------------------------------- setup screen
enum { SLOT_ROMS, SLOT_CD, SLOT_CONSOLE, SLOT_COUNT };
enum { PAGE_WELCOME, PAGE_ARCADE, PAGE_CONSOLE, PAGE_SUMMARY };
static const ImVec4 k_green(0.45f, 0.85f, 0.45f, 1), k_grey(0.6f, 0.6f, 0.6f, 1), k_red(1.0f, 0.45f, 0.4f, 1),
    k_yellow(0.95f, 0.8f, 0.35f, 1);

static struct Wizard {
    bool active = false, first_run = false;
    int page = 0;
    // Controller navigation: which footer button takes focus on the next draw, and whether a popup or edit was busy
    // last frame (its B mustn't also go back a page).
    enum { FOCUS_NONE, FOCUS_PRIMARY, FOCUS_BACK } focus = FOCUS_PRIMARY;
    bool nav_busy = false;
    DiscSetup s, start;
    std::string msg[SLOT_COUNT];
    bool msg_err[SLOT_COUNT] = {};
} W;

// ZIPs are unpacked on their own thread so the window stays responsive.
struct ArcadeImport {
    SDL_Thread *thread = nullptr;
    std::atomic<bool> done{false}, cancel{false};
    std::atomic<uint64_t> bytes{0}, total{0};
    std::string source, destination, error;
    int slot = SLOT_ROMS;
    bool ok = false, has_cd = false;
};
static ArcadeImport *g_import;
static bool import_progress(void *user, uint64_t done, uint64_t total) {
    auto *job = static_cast<ArcadeImport *>(user);
    job->bytes.store(done);
    job->total.store(total);
    return !job->cancel.load();
}
static int SDLCALL import_thread(void *user) {
    auto *job = static_cast<ArcadeImport *>(user);
    job->ok = arcade_media_import(job->source.c_str(), job->destination.c_str(), &job->has_cd, import_progress, job);
    if (!job->ok) job->error = SDL_GetError();
    job->done.store(true, std::memory_order_release);
    return 0;
}

// File dialogs may answer on another thread: picks are queued under a lock and handled in wizard_draw.
struct Pick { int slot; std::string path; };
static std::vector<Pick> g_picks;
static SDL_Mutex *g_pick_mtx;
static void SDLCALL on_wizard_pick(void *ud, const char *const *files, int) {
    if (!files) return;
    SDL_LockMutex(g_pick_mtx);
    for (int i = 0; files[i]; i++) g_picks.push_back({(int)(intptr_t)ud, files[i]});
    SDL_UnlockMutex(g_pick_mtx);
}

static void set_msg(int slot, const std::string &m, bool err) {
    W.msg[slot] = m;
    W.msg_err[slot] = err;
}

// Put a picked or dropped file where it belongs, whatever slot it was picked for. slot = where errors are shown.
static void wizard_assign(int slot, const std::string &path) {
    if (g_import) return;
    if (ext_of(path) == ".zip") {
        auto *job = new ArcadeImport;
        job->source = path;
        job->slot = slot;
        SDL_CreateDirectory((g_base_dir + "arcade").c_str());
        job->destination = g_base_dir + "arcade/import-" + std::to_string(SDL_GetPerformanceCounter());
        g_import = job;
        job->thread = SDL_CreateThread(import_thread, "Arcade import", job);
        if (!job->thread) { set_msg(slot, SDL_GetError(), true); delete job; g_import = nullptr; }
        return;
    }
    DiscInfo d = is_dir(path) ? DiscInfo() : disc_identify(path);
    fprintf(stderr, "setup: %s -> kind %d (data %s, boot %s)\n", path.c_str(), d.kind, d.path.c_str(),
            d.boot.empty() ? "-" : d.boot.c_str());
    switch (d.kind) {
    case DISC_ARCADE_CD:
        W.s.cd = d.path;
        set_msg(SLOT_CD, "Found the UJL NOW! arcade CD.", false);
        if (slot != SLOT_CD) set_msg(slot, "That's the arcade CD, so it was added there.", false);
        return;
    case DISC_CONSOLE:
        W.s.console = d.path;
        set_msg(SLOT_CONSOLE, "Found Um Jammer Lammy (" + std::string(disc_region(d.boot)) + ").", false);
        if (slot != SLOT_CONSOLE) set_msg(slot, "That's the PlayStation game, so it was added on the next page.", false);
        return;
    case DISC_PS1_OTHER:
        set_msg(slot, d.boot.empty() ? "That's a PlayStation disc, but not one the port uses."
                                     : "That's a PlayStation disc, but not Um Jammer Lammy (it boots " + d.boot + ").", true);
        return;
    case DISC_UNKNOWN: set_msg(slot, "That's a CD image, but not one the port uses.", true); return;
    default: break;
    }
    RomCheck rc = romset_check(path);
    fprintf(stderr, "setup: ROM set %s: %s\n", rc.ok ? "ok" : "rejected", rc.message.c_str());
    if (rc.ok) {
        W.s.roms = rc.path;
        set_msg(SLOT_ROMS, rc.message, false);
        if (slot != SLOT_ROMS) set_msg(slot, "That's the ROM set, so it was added there.", false);
    } else if (slot == SLOT_ROMS || rc.message.rfind("That isn't", 0) != 0) set_msg(slot, rc.message, true);
    else set_msg(slot, "That file isn't a disc image the port can read. Use a raw .bin or .img image "
                       "(2352-byte sectors), or the .cue/.ccd next to it.", true);
}

void wizard_open(bool first_run, const DiscSetup &start) {
    W = Wizard();
    W.active = true;
    W.first_run = first_run;
    W.page = first_run ? PAGE_WELCOME : PAGE_ARCADE;
    W.s = W.start = start;
}
bool wizard_active() { return W.active; }
bool wizard_busy() { return g_import != nullptr; }
void wizard_cancel_import() {
    if (!g_import) return;
    g_import->cancel.store(true);
    SDL_WaitThread(g_import->thread, nullptr);
    delete g_import;
    g_import = nullptr;
}
bool wizard_finish() {
    if (!W.active || !W.s.complete() || g_import) return false;
    discs_to_ini(W.s);
    ini_set("setup_done", "1");
    W.active = false;
    return true;
}
void wizard_set_page(int page) { W.page = std::max(0, std::min(page, (int)PAGE_SUMMARY)); }
const DiscSetup &wizard_result() { return W.s; }
void wizard_drop_file(const char *path) {
    if (W.active && path) wizard_assign(W.page == PAGE_CONSOLE ? SLOT_CONSOLE : SLOT_ROMS, path);
}

static void open_dialog(SDL_Window *win, int slot) {
    static const SDL_DialogFileFilter roms[] = {
        {"UJL NOW! ROM set or CDMEDIA bundle", "zip;ic1;ic2;ic9;ic10;ic11;ic12;10c;11s;2l;2p"}, {"All files", "*"}};
    static const SDL_DialogFileFilter cd[] = {{"Disc image or CDMEDIA bundle", "bin;img;iso;cue;ccd;zip"}, {"All files", "*"}};
    static const SDL_DialogFileFilter console[] = {{"Disc image", "bin;img;iso;cue;ccd"}, {"All files", "*"}};
    const std::string &cur = slot == SLOT_ROMS ? W.s.roms : slot == SLOT_CD ? W.s.cd : W.s.console;
    std::string start_dir = !cur.empty() ? dir_of(cur) : g_base_dir;
    if (!g_pick_mtx) g_pick_mtx = SDL_CreateMutex();
    platform_open_file_dialog(on_wizard_pick, (void *)(intptr_t)slot, win, slot == SLOT_ROMS ? roms : slot == SLOT_CD ? cd : console, 2,
                              start_dir.c_str(), UJL_IOS && slot != SLOT_CONSOLE);   // iOS: the ten ROM files, or .cue + .bin
}

static void draw_path_status(const std::string &path) {
    if (path.empty()) { ImGui::TextColored(k_grey, "Not added"); return; }
    ImGui::TextColored(k_green, "Added");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", base_of(path.back() == '/' || path.back() == '\\' ? path.substr(0, path.size() - 1) : path).c_str());
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted(path.c_str());
        ImGui::EndTooltip();
    }
}

static void draw_slot(SDL_Window *win, int slot, const char *title, const char *about, std::string &path) {
    ImGui::PushID(slot);
    ImGui::SeparatorText(title);
    ImGui::TextWrapped("%s", about);
    draw_path_status(path);
    if (ImGui::Button(path.empty() ? "Choose..." : "Change...")) open_dialog(win, slot);
    if (slot == SLOT_ROMS && platform_can_pick_folders()) {
        ImGui::SameLine();
        if (ImGui::Button("Choose folder...")) {
            if (!g_pick_mtx) g_pick_mtx = SDL_CreateMutex();
            SDL_ShowOpenFolderDialog(on_wizard_pick, (void *)(intptr_t)slot, win, (path.empty() ? g_base_dir : path).c_str(), false);
        }
    }
    if (!path.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Remove")) { path.clear(); set_msg(slot, "", false); }
    }
    if (!W.msg[slot].empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, W.msg_err[slot] ? k_red : k_green);
        ImGui::TextWrapped("%s", W.msg[slot].c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    ImGui::PopID();
}

static bool big_button(const char *label, bool enabled = true) {
    ImGui::BeginDisabled(!enabled);
    bool r = ImGui::Button(label, ImVec2(ImGui::GetFontSize() * 9, 0));
    ImGui::EndDisabled();
    return r;
}

WizardResult wizard_draw(SDL_Window *win) {
    if (!W.active) return WIZ_CLOSED;
    if (g_import && g_import->done.load(std::memory_order_acquire)) {
        SDL_WaitThread(g_import->thread, nullptr);
        if (g_import->ok) {
            W.s.roms = g_import->destination + "/";
            if (g_import->has_cd) W.s.cd = g_import->destination + "/arcade.img";
            set_msg(SLOT_ROMS, "Imported and verified all 10 ROM files.", false);
            if (g_import->has_cd) set_msg(SLOT_CD, "Imported the arcade CD from the same ZIP.", false);
            else if (W.s.cd.empty()) set_msg(SLOT_CD, "That ZIP has only the ROM set. The CD image is still needed.", true);
        } else set_msg(g_import->slot, g_import->cancel.load() ? "Import cancelled." : g_import->error, true);
        // iOS: a picked ZIP is the app's own temporary copy; one the player put in the app's folder is theirs
        if (UJL_IOS && g_import->source.compare(0, g_base_dir.size(), g_base_dir) != 0) SDL_RemovePath(g_import->source.c_str());
        fprintf(stderr, "setup: import %s\n", g_import->ok ? g_import->has_cd ? "ok (ROMs + CD)" : "ok (ROMs)" : g_import->error.c_str());
        delete g_import;
        g_import = nullptr;
    }
    if (g_pick_mtx) {
        SDL_LockMutex(g_pick_mtx);
        std::vector<Pick> picks;
        picks.swap(g_picks);
        SDL_UnlockMutex(g_pick_mtx);
        for (const Pick &pk : picks) wizard_assign(pk.slot, pk.path);
    }

    ImVec2 ds = ImGui::GetIO().DisplaySize;
    float fs = ImGui::GetFontSize();
    SDL_Rect sa{0, 0, (int)ds.x, (int)ds.y};   // clear of a phone's camera cutout; the whole window elsewhere
    if (!SDL_GetWindowSafeArea(win, &sa) || sa.w <= 0 || sa.h <= 0) sa = SDL_Rect{0, 0, (int)ds.x, (int)ds.y};
    const float margin = UJL_IOS ? 12.0f : 48.0f;
    ImVec2 size(std::min(fs * 56, (float)sa.w - margin), std::min(fs * 44, (float)sa.h - margin));
    ImGuiCond cond = W.first_run ? ImGuiCond_Always : ImGuiCond_Appearing;
    ImGui::SetNextWindowPos(ImVec2(sa.x + sa.w * 0.5f, sa.y + sa.h * 0.5f), cond, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size, cond);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
    if (W.first_run) flags |= ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove;
    bool open = true;
    ImGui::Begin(W.first_run ? "UltimateUJLNOW setup###setup" : "Manage files###setup", W.first_run || g_import ? nullptr : &open, flags);
    if (g_import) {
        ImGui::TextUnformatted("Unpacking and checking...");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) g_import->cancel.store(true);
        uint64_t total = g_import->total.load(), bytes = g_import->bytes.load();
        ImGui::ProgressBar(total ? (float)((double)bytes / (double)total) : 0.0f);
    }
    // B/Circle: back a page, or (Manage files, first page) close. Not on the first run's first page: it would quit.
    const bool pad_back = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !g_import && !W.nav_busy &&
                          !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    ImGui::BeginDisabled(g_import != nullptr);
    float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2;
    ImGui::BeginChild("page", ImVec2(0, -footer), ImGuiChildFlags_NavFlattened);
    const int first_page = W.first_run ? PAGE_WELCOME : PAGE_ARCADE;
    if (W.page != PAGE_WELCOME) ImGui::TextDisabled("Step %d of 3", W.page);
    switch (W.page) {
    case PAGE_WELCOME:
        ImGui::SeparatorText("Welcome to UltimateUJLNOW");
        ImGui::TextWrapped("This port runs the arcade game from your own files. No game data comes with it, so the next "
                           "steps ask where they are.");
        ImGui::Spacing();
        ImGui::TextColored(k_yellow, "Required");
        ImGui::Bullet(); ImGui::TextWrapped("Um Jammer Lammy NOW! ROM set: ujlnow.zip, or a folder with the ul1*.* files.");
        ImGui::Bullet(); ImGui::TextWrapped("Um Jammer Lammy NOW! arcade CD: a raw .img or .bin image.");
        ImGui::Bullet(); ImGui::TextWrapped("Or UJLNOW-CDMEDIA.zip, which has both.");
        ImGui::TextColored(k_yellow, "Optional");
        ImGui::Bullet(); ImGui::TextWrapped("Um Jammer Lammy for PlayStation, from any region: L and R button symbols "
                                            "in place of the cabinet guitar's J and C.");
        ImGui::Spacing();
#if UJL_IOS
        ImGui::TextWrapped("Choose the files on the next pages, which copies them into this app's folder, or copy them there "
                           "yourself (Files app: On My iPhone/iPad > Ultimate UJL NOW, or Finder's file sharing). ZIPs are "
                           "unpacked there (about 700 MB with the CD, and room for the ZIP itself meanwhile). All of this "
                           "can be changed later in the menu (top left) > Files.");
#else
        ImGui::TextWrapped("You can also drag files onto this window. Loose files are read where they are every time the "
                           "game starts, so keep them there. ZIPs are unpacked into the \"arcade\" folder next to the "
                           "settings (about 700 MB with the CD). All of this can be changed later in Settings (F1) > Files.");
#endif
        break;
    case PAGE_ARCADE:
        ImGui::TextWrapped("Both are required. UJLNOW-CDMEDIA.zip adds the two together.");
        if (UJL_IOS && ImGui::Button("Look in the app's folder")) {   // after copying files in with the Files app
            discs_search(W.s);
            if (W.s.roms.empty())
                for (const std::string &n : names_in(g_base_dir))
                    if (ext_of(n) == ".zip" && lower(n).find("ujlnow") != std::string::npos) { wizard_assign(SLOT_ROMS, g_base_dir + n); break; }
            if (!g_import)
                set_msg(SLOT_ROMS, W.s.complete() ? "Found the ROM set and the CD." : !W.s.roms.empty() ? "Found the ROM set, but not the CD." :
                        !W.s.cd.empty() ? "Found the CD, but not the ROM set." : "Nothing found there yet.", !W.s.complete());
        }
        draw_slot(win, SLOT_ROMS, "Arcade ROM set",
                  "Choose ujlnow.zip, UJLNOW-CDMEDIA.zip, or the folder with the ul1*.* board ROMs.", W.s.roms);
        draw_slot(win, SLOT_CD, "Arcade CD",
                  "The CD's music and movies. Choose its .img or .bin image (or the .cue/.ccd next to it).", W.s.cd);
        break;
    case PAGE_CONSOLE:
        ImGui::TextWrapped("Optional. Skip this page if you don't have it.");
        draw_slot(win, SLOT_CONSOLE, "Um Jammer Lammy for PlayStation",
                  "Any version works: Japan, USA or Europe. Its L and R button symbols replace the cabinet's J and C. "
                  "Choose the .bin or .img image (or the .cue/.ccd next to it).", W.s.console);
        break;
    case PAGE_SUMMARY: {
        ImGui::SeparatorText(!W.s.complete() ? "Something is missing" : W.first_run ? "All set" : "Summary");
        const struct { const char *name; const std::string &p; const char *none; bool need; } rows[] = {
            {"Arcade ROM set", W.s.roms, "Missing (required)", true}, {"Arcade CD", W.s.cd, "Missing (required)", true},
            {"PlayStation disc", W.s.console, "Not added (J and C symbols stay)", false}};
        if (ImGui::BeginTable("sum", 2, ImGuiTableFlags_SizingFixedFit)) {
            for (auto &r : rows) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(r.name);
                ImGui::TableNextColumn();
                if (r.p.empty()) ImGui::TextColored(r.need ? k_red : k_grey, "%s", r.none);
                else draw_path_status(r.p);
            }
            ImGui::EndTable();
        }
        ImGui::Spacing();
        if (!W.first_run && (W.s.roms != W.start.roms || W.s.cd != W.start.cd))
            ImGui::TextColored(k_yellow, "Restart the game to use the new arcade files.");
        break;
    }
    }
    touchpad_drag_scroll();
    ImGui::EndChild();
    ImGui::Separator();
    WizardResult res = WIZ_RUNNING;
    const int focus = W.focus;
    W.focus = Wizard::FOCUS_NONE;
    if (W.page > first_page) {
        if (focus == Wizard::FOCUS_BACK) ImGui::SetKeyboardFocusHere();
        if (big_button("Back") || pad_back) {
            W.page--;
            W.focus = W.page > first_page ? Wizard::FOCUS_BACK : Wizard::FOCUS_PRIMARY;
        }
    } else if (W.first_run) {
        if (UJL_IOS) ImGui::Dummy(ImVec2(0, 0));   // iOS apps don't quit themselves
        else if (big_button("Quit")) res = WIZ_QUIT;
    } else if (big_button("Cancel") || pad_back) open = false;
    ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - fs * 9);
    if (focus == Wizard::FOCUS_PRIMARY) ImGui::SetKeyboardFocusHere();
    if (W.page < PAGE_SUMMARY) {
        if (big_button("Next", W.page != PAGE_ARCADE || W.s.complete())) { W.page++; W.focus = Wizard::FOCUS_PRIMARY; }
    } else if (big_button(W.first_run ? "Start game" : "Save", W.s.complete())) {
        if (wizard_finish()) res = WIZ_DONE;
    }
    if (focus == Wizard::FOCUS_PRIMARY) ImGui::SetItemDefaultFocus();
    ImGui::EndDisabled();
    W.nav_busy = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) || ImGui::IsAnyItemActive();
    ImGui::End();
    if (!open) { W.active = false; return WIZ_CLOSED; }
    if (res == WIZ_QUIT) W.active = false;
    return res;
}

// Identifying the player's files, and the setup screen (first run, and Settings > Files > Manage files). From
// UltimateUJL, with the roles turned round: here the arcade ROM set and CD are required and a console disc is optional.
#pragma once
#include <string>
#include <vector>

struct SDL_Window;

// main.cpp: ujlnow.ini access and the folder it is in (with a trailing separator)
std::string ini_get(const char *key);
void ini_set(const char *key, const std::string &val);
extern std::string g_base_dir;

enum DiscKind {
    DISC_UNREADABLE,  // not a raw 2352-byte-sector image (or no file)
    DISC_ARCADE_CD,   // the UJL NOW! arcade CD
    DISC_CONSOLE,     // Um Jammer Lammy for PlayStation, any region
    DISC_PS1_OTHER,   // some other PlayStation disc
    DISC_UNKNOWN,     // an ISO 9660 image that isn't any of the above
};
struct DiscInfo {
    DiscKind kind = DISC_UNREADABLE;
    std::string path;   // the image data file (.cue/.ccd resolved)
    std::string boot;   // boot executable name from SYSTEM.CNF
};
DiscInfo disc_identify(const std::string &path);
const char *disc_region(const std::string &boot);   // "Japan", "USA", "Europe" or ""

// The ROM set as a folder, or any file inside that folder. `path` is set to the folder. (ZIPs are imported.)
struct RomCheck { bool ok = false; std::string path, message; };
RomCheck romset_check(const std::string &path);

// ujlnow.ini arcade_roms / arcade_cd / console_disc
struct DiscSetup {
    std::string roms, cd, console;
    bool complete() const { return !roms.empty() && !cd.empty(); }
};
DiscSetup discs_from_ini();     // files that no longer exist come back empty
void discs_to_ini(const DiscSetup &s);
void discs_search(DiscSetup &s);   // fill in what's missing from the folders around the program

enum WizardResult { WIZ_RUNNING, WIZ_DONE, WIZ_QUIT, WIZ_CLOSED };
void wizard_open(bool first_run, const DiscSetup &start);
bool wizard_active();
bool wizard_busy();
void wizard_cancel_import();
WizardResult wizard_draw(SDL_Window *win);   // inside an ImGui frame. WIZ_DONE: saved to the ini
void wizard_drop_file(const char *path);
const DiscSetup &wizard_result();
bool wizard_finish();
void wizard_set_page(int page);              // testing (UJL_SETUP_SHOTS): 0 welcome, 1 arcade, 2 console, 3 summary

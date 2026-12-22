// Host platform differences for the frontend (from UltimateUJL).
//
// Every writable file (ujlnow.ini, ujlnow.log, ujlnow_eeprom.bin, arcade/) is relative to the working directory;
// main.cpp moves there first when platform_data_dir() names a folder.
// iOS/iPadOS (UJL_IOS): the app's Documents folder, which Info.plist exposes in the Files app and Finder. SDL has no
// file dialog there, so platform_ios.mm presents UIKit's document picker and copies what was picked into Documents.
#pragma once
#include <SDL3/SDL.h>
#include <string>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#ifndef UJL_IOS
#if defined(__APPLE__) && TARGET_OS_IOS
#define UJL_IOS 1
#else
#define UJL_IOS 0
#endif
#endif

// Folder for the player's files, with a trailing separator; empty = the working directory as it is.
std::string platform_data_dir();

// Open-file dialog. The callback gets a null-terminated list (empty = cancelled), maybe on another thread.
// iOS: filters and start_dir are ignored; the callback gets copies, in Documents (ZIPs: in the app's tmp folder).
void platform_open_file_dialog(SDL_DialogFileCallback cb, void *ud, SDL_Window *win,
                               const SDL_DialogFileFilter *filters, int nfilters, const char *start_dir, bool many);

// Can folders be picked? (Not on iOS: a picked folder outside the app is only readable through a security scope.)
bool platform_can_pick_folders();

#if !UJL_IOS
inline std::string platform_data_dir() {
#if defined(_WIN32) || defined(__APPLE__)
    // Next to the program: opened from Finder or a shortcut, the working directory is somewhere else.
    const char *bp = SDL_GetBasePath();
    return bp ? bp : "";
#else
    // An AppImage may be started from anywhere and its own folder is read-only: ~/.local/share/...
    if (SDL_getenv("APPIMAGE")) {
        char *pp = SDL_GetPrefPath("waffulzz", "UltimateUJLNOW");
        std::string s = pp ? pp : "";
        SDL_free(pp);
        return s;
    }
    return "";
#endif
}
inline void platform_open_file_dialog(SDL_DialogFileCallback cb, void *ud, SDL_Window *win,
                                      const SDL_DialogFileFilter *filters, int nfilters, const char *start_dir, bool many) {
    SDL_ShowOpenFileDialog(cb, ud, win, filters, nfilters, start_dir, many);
}
inline bool platform_can_pick_folders() { return true; }
#endif

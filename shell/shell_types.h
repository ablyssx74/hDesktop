// The themes' own settings and kinds, shared by hDesktop and SnakeTracker (each keeps them in its own settings file, or a
// shared one): which theme is in use, the widgets chosen for each, and where the Themes tab puts their checkboxes.
#ifndef SHELL_TYPES_H
#define SHELL_TYPES_H

#include <InterfaceDefs.h>
#include <Rect.h>
#include <SupportDefs.h>

// What the program that has the themes is called, and where its program file is (the names of the windows, the menus' own entry
// for its settings): the program defines them before it includes these headers.
#ifndef SHELL_NAME
#define SHELL_NAME "hDesktop"
#endif
#ifndef SHELL_APP_PATH
#define SHELL_APP_PATH HdPath("/boot/system/apps/hdesktop")
#endif

#include <algorithm>
#include <set>
#include <string>

// Config > Themes: the dock (the default), or the desktop of QNX Neutrino in its place (qnx_theme.h)
enum { kThemeDefault = 0, kThemeQnx = 1, kThemeQnxDark = 2, kThemeXp = 3, kThemeXpDark = 4, kThemeEleven = 5, kThemeElevenDark = 6,
    kThemeOcean = 7, kThemeCount = 8 };
int32 gTheme = kThemeDefault;
// the wallpaper's colour for the selectors (shell_wallpaper.h finds it); the Deskbar of SnakeTracker follows it too
rgb_color gWallpaperAccent = {70, 110, 200, 255};
volatile bool gHaveWallpaperAccent = false;
std::set<std::string> gFavoritePaths;   // the Start menus' favourites (program paths)
static std::string gUserDecorator;     // the window decorator in use before a theme brought its own (see SwitchWindowDecorator)
static inline bool IsQnxTheme(int32 theme) { return theme == kThemeQnx || theme == kThemeQnxDark; }
static inline bool IsXpTheme(int32 theme) { return theme == kThemeXp || theme == kThemeXpDark; }
// a theme with a desktop of its own, in place of the dock
static inline bool IsElevenTheme(int32 theme) { return theme == kThemeEleven || theme == kThemeElevenDark; }
static inline bool IsOceanTheme(int32 theme) { return theme == kThemeOcean; }      // ("Animated Desktop": ocean_theme.h)
static inline bool IsShellTheme(int32 theme) {
    return IsQnxTheme(theme) || IsXpTheme(theme) || IsElevenTheme(theme) || IsOceanTheme(theme);
}
const float kQnxShelfWidth = 150.0f, kQnxBarHeight = 28.0f, kXpBarHeight = 30.0f,
    kElevenBarHeight = 48.0f, kOceanBarHeight = 104.0f;
struct QnxDeskbarState { int32 location = -1; bool expanded = false, autoHide = false; };
static QnxDeskbarState gQnxDeskbar;     // how the Deskbar was before it was hidden (location -1: it is where it was)
bool gHideDeskbar[kThemeCount] = { false, true, true, true, true, true, true, true };
// the widgets on the XP style and 11 style taskbars, chosen for each theme (Config > Themes)
enum { kWidgetCpu = 1, kWidgetEyes = 2, kWidgetWorkspaces = 4, kWidgetAppCpu = 8, kWidgetTitles = 16, kWidgetCount = 5 };
// The CPU indicator and the workspace switcher are the system's own, as in the dock's tray (ProcessController and
// Workspaces), unless the theme's drop-down says "hDesktop style" (these bits, kept with the widgets').
enum { kWidgetCpuOwn = 32, kWidgetWorkspacesOwn = 64 };
// The XP style and 11 style themes' two wallpaper choices, also kept with them: the taskbar's background is the wallpaper
// behind it, and the selector (the lit rows and the program in front) takes the wallpaper's colour. Both are on unless
// switched off, so these bits mean "off".
enum { kThemeBarPlain = 512, kThemeSelectorPlain = 1024 };
// Where a widget's checkbox goes in the Themes tab for a theme (its left and the label's line); false: not for that theme.
static bool ThemeWidgetPlace(int32 theme, int widget, float& x, float& line) {
    static const int qnx[] = { 1, 3, 4 }, taskbar[] = { 0, 1, 2, 3, 4 };
    const bool isQnx = theme == 1 || theme == 2;       // (kThemeQnx and its dark one)
    if (theme <= 0 || theme == 7) return false;      // (7: the ocean pier has none yet)
    const int count = isQnx ? 3 : 5;
    for (int place = 0; place < count; ++place) {
        if ((isQnx ? qnx : taskbar)[place] != widget) continue;
        if (isQnx) {                                                 // (their CD Player row comes first)
            x = place % 2 == 0 ? 145.0f : 342.0f;
            line = 95.0f + (place / 2) * 24.0f;
        } else if (widget == 0 || widget == 2) {                     // a row each, with a drop-down beside them
            x = 145.0f;
            line = widget == 0 ? 63.0f : 95.0f;
        } else {
            x = widget == 3 ? 342.0f : 145.0f;
            line = widget == 4 ? 151.0f : 127.0f;
        }
        return true;
    }
    return false;
}
int32 gThemeWidgets[kThemeCount] = {};  // "Hide the Deskbar", chosen for each theme
// someone new to hDesktop starts with its own CPU graph in every theme
static const bool gThemeWidgetDefaults = (std::fill(gThemeWidgets, gThemeWidgets + kThemeCount, kWidgetCpuOwn), true);
static std::set<std::string> gQnxClosedGroups = { "Demos" };   // the shelf's closed groups (guarded by gDockedLock)
static std::string gQnxMediaApp;   // the signature of the CD Player's program as chosen, or empty (guarded by gDockedLock)
// Whether the theme in use is an XP style or 11 style one with this wallpaper choice on (not switched `off`).
static inline bool TaskbarThemeHas(int32 off) {
    return (IsXpTheme(gTheme) || IsElevenTheme(gTheme)) && (gThemeWidgets[gTheme] & off) == 0;
}

#endif

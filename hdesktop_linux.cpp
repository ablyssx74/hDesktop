/*
 * Copyright 2026, Kris Beazley hDesktop@epluribusunix.net
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * hdesktop_linux.cpp -- the Wayland port of hDesktop's dock.
 *
 * The Haiku build (hdesktop.cpp) talks to app_server, the roster, Deskbar and
 * Tracker directly. None of that exists on Linux, and Wayland deliberately
 * gives ordinary clients no way to see or steer other applications' windows,
 * so this port is built on the compositor-specific protocols that docks and
 * panels use instead:
 *
 *   dock / drawer / settings surfaces  zwlr_layer_shell_v1 (KWin, Hyprland, Sway,
 *                                      niri, labwc, Wayfire, COSMIC ...)
 *   taskbar (list/raise/minimize/close) zwlr_foreign_toplevel_manager_v1 (wlroots
 *                                      family, Hyprland) or
 *                                      org_kde_plasma_window_management (KWin)
 *   workspace switcher                 org_kde_plasma_virtual_desktop_management,
 *                                      ext_workspace_manager_v1, or the Hyprland /
 *                                      Sway IPC sockets
 *   system tray                        StatusNotifierItem + com.canonical.dbusmenu
 *                                      over D-Bus
 *   volume                             PulseAudio API (served by pipewire-pulse)
 *   icons                              freedesktop icon theme spec + .desktop files
 *
 * The dock itself is still drawn with legacy OpenGL exactly like the Haiku
 * build (same layout math, hover magnification and open/close effects), just
 * through EGL on a layer surface instead of SDL2. Menus, the app drawer and the
 * settings panel are drawn with cairo/pango into shared-memory buffers.
 *
 * GNOME/Mutter implements neither layer-shell nor a toplevel-management
 * protocol, so hDesktop can't run there.
 */

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <wayland-client.h>
#include <wayland-cursor.h>
#include <wayland-egl.h>
#include <EGL/egl.h>
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>

#include <cairo.h>
#include <pango/pangocairo.h>
#include <librsvg/rsvg.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include "linux/trayicons.h"
#include <glib.h>
#include <glib-unix.h>
#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>
#include <pulse/pulseaudio.h>
#include <pulse/glib-mainloop.h>
#include <curl/curl.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>

#include "xdg-shell-client-protocol.h"
// The generated header names a parameter `namespace`, a C++ keyword.
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "plasma-window-management-client-protocol.h"
#include "org-kde-plasma-virtual-desktop-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "zkde-screencast-unstable-v1-client-protocol.h"

// The version comes from the VERSION file: Makefile.linux passes it in (-DAPP_LOCAL_VERSION="v1.0.62").
#ifndef APP_LOCAL_VERSION
#error "APP_LOCAL_VERSION is not set: build with Makefile.linux, which takes it from the VERSION file"
#endif

// Linux input event codes (linux/input-event-codes.h), spelled out so the
// build doesn't depend on kernel headers being installed.
#ifndef BTN_LEFT
#define BTN_LEFT   0x110
#define BTN_RIGHT  0x111
#define BTN_MIDDLE 0x112
#endif

// Mirrors the SDL_BUTTON_* numbering the Haiku build's click handlers use.
enum MouseButton { kButtonNone = 0, kButtonLeft = 1, kButtonMiddle = 2, kButtonRight = 3 };

// =========================================================================
// DEBUG LOGGING (-d / --debug)
// =========================================================================
static bool gDebugEnabled = false;

static void DebugLog(const char* fmt, ...) {
    if (!gDebugEnabled) return;
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[hdesktop] ");
    vfprintf(stderr, fmt, args);
    va_end(args);
    fflush(stderr);
}

static void WarnLog(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[hdesktop] ");
    vfprintf(stderr, fmt, args);
    va_end(args);
    fflush(stderr);
}

static uint64_t NowMs() {
    return static_cast<uint64_t>(g_get_monotonic_time() / 1000);
}

// =========================================================================
// SETTINGS
// =========================================================================
// Same options as the Haiku build's ConfigView, minus the ones that only mean
// something on app_server (window preview thumbnails and the direct
// framebuffer capture behind them). Stored as a plain key file in
// $XDG_CONFIG_HOME/hdesktop/settings.ini instead of a flattened BMessage.
enum DockLocation {
    kDockLocationBottom = 0,
    kDockLocationTop    = 1
};

enum IconEffect {
    kEffectNone = 0,
    kEffectBounce,
    kEffectSpin,
    kEffectIllusion,
    kEffectWobble,
    kEffectExplode,        // opening it runs backwards: "Implode"
    kEffectMelt,
    kEffectTornado,
    kEffectBubbles,
    kEffectCount
};

static const char* const kEffectNames[kEffectCount] = {
    "None", "Bounce", "Spin", "Illusion", "Wobble", "Explode", "Melt", "Tornado", "Bubbles"
};

struct Settings {
    bool   autoHide = false;
    bool   showSystemTray = true;
    bool   notificationServer = true; // own org.freedesktop.Notifications and draw toasts
    bool   windowPreviews = false;    // KWin: window thumbnails in the hover list (PipeWire screencast)
    bool   snakeTrail = true;         // menu selector stays joined across submenus
    bool   snakeFlat = true;          // menu selector in one flat colour (off: light top / dark bottom edges)
    bool   keepAboveWindows = true;   // Haiku: "auto-raise" (floating feel on hover)
    bool   reserveSpace = true;       // Wayland only: exclusive zone so maximized windows stop at the dock
    bool   titlePopup = true;         // Haiku mode title overlay: clickable window list popup
    bool   titleLabel = false;        // SDL mode title overlay: single label + hover auto-focus
    bool   workspaceSwitcher = true;
    bool   showClock = true;
    bool   showVolume = true;
    bool   showCpuGraph = true;
    bool   clock24h = false;
    int    dockLocation = kDockLocationBottom;
    float  baseIconSize = 48.0f;
    float  iconZoom = 1.8f;           // peak hover magnification (1.0 = none); 1.8 was the fixed value
    float  dockAlpha = 0.32f;
    int    dockColor[3] = {216, 216, 216}; // backplate RGB; Haiku's default panel grey
    int    accentColor[3] = {70, 110, 200}; // selector / highlight color (menus, sliders, checkboxes...)
    int    drawerTransparency = 0;                // how see-through the drawer's panel is, in percent
    bool   menuColorAuto = true;                  // the menus' and the drawer's panel color follows the selector color...
    int    menuColor[3] = {185, 200, 234};        // ...unless it is set here (Settings > Menu & Drawer Color)
    int    effectDurationMs = 750;
    int    dockShelf = 1;                      // Dock Style: 0 the upright panel, 1 a flat shelf that mirrors the icons
    bool   dockFollowWallpaper = true;         // the dock's panel is the wallpaper behind it, softly blurred
    bool   accentFollowWallpaper = true;       // the selector colour is taken from the wallpaper
    int    previewWidth = 180;        // window preview card width (logical px); height follows 180:110
    int    openEffect = kEffectSpin;
    int    closeEffect = kEffectMelt;
    std::vector<std::string> docked;     // desktop file ids of the apps docked to hDesktop, in the order they were docked
    std::map<std::string, std::string> customIcons;   // "Choose Icon...": app (desktop file id, or app_id) -> picture
    // the separators between the dock's parts: the two the dock starts with ("launchers", "trash") that were taken out,
    // and those put in elsewhere ("after:<part>")
    std::set<std::string> separatorsOff, separatorsOn;
    std::set<std::string> favorites;  // desktop file ids, e.g. "org.kde.dolphin.desktop"
    std::string output;               // wl_output name to put the dock on; empty = compositor's choice
    std::string iconTheme;            // empty = follow the desktop's theme
    // Config > Look > Icon Theme: one of the themes shared with the Haiku build and SnakeTracker; empty = "My icons"
    std::string snakeTheme;
    bool snakeThemeDesktop = true;    // the desktop's other programs get it too
    std::string snakeThemeBefore;     // the desktop's own theme while one of those is in its place
    // Click actions for widgets whose Haiku targets (Time / Media preferences,
    // Tracker) have no single Linux equivalent. Empty = auto-detect.
    std::string clockCommand;
    std::string mixerCommand;
    std::string terminalCommand;
    bool   checkForUpdates = true;
    // Config > Themes: what stands at the foot of the screen (a ShellTheme)
    int    theme = 0;
    bool   themeBarFollows = true;      // a theme's taskbar is the wallpaper behind it, softly blurred
    bool   themeSelectorFollows = true; // ... and its selector takes the wallpaper's colour
    std::string plasmaPanels;           // the Plasma panels a theme moved out of its way: "id:hiding;..."
    std::set<std::string> themeShelfClosed = {"Games"};   // the groups and panels of the QNX shelf that are closed
    bool   haikuFrames = true;          // Default theme: the Haiku window frames (b6+r, shipped), not the user's own
    std::string userFrames;             // KWin's window decoration before a theme brought its own: "library|theme"
    // Wallpaper (KDE Plasma): rotates the desktop picture from folders or an online source
    bool   wallpaperOn = false;
    std::set<std::string> wallpaperSources = {"folders"};   // any of: folders, bing, wikimedia, wallhaven, picsum, artic
    std::vector<std::string> wallpaperFolders;
    int    wallpaperInterval = 2;              // index into kWallpaperMinutes
    bool   wallpaperRandom = true;             // folders: random order (off: in order)
    int    wallpaperFill = 0;                  // index into kWallpaperFills
    bool   wallpaperPerWorkspace = false;      // a picture of its own on each workspace
    int    wallpaperIndex = 0;                 // next picture of a folder in order
};

enum ShellTheme { kShellDock = 0, kShellXp, kShellXpDark, kShellEleven, kShellElevenDark, kShellQnx, kShellQnxDark, kShellThemeCount };

// The picture each workspace has when "a picture of its own on each workspace" is on: workspace id -> file (kept between runs)
static std::map<std::string, std::string> gWallpaperByWorkspace;

namespace Wallpaper { static void WorkspaceChanged(); }
static bool OnKdePlasma();
static void RedrawConfigPanel();   // (defined with the rest of the wallpaper code, further down)

static const int kWallpaperMinutes[] = {1, 5, 15, 30, 60, 360, 1440};
static const int kWallpaperIntervals = sizeof(kWallpaperMinutes) / sizeof(kWallpaperMinutes[0]);
// Plasma's FillMode values for "Fill", "Fit", "Stretch" and "Tile"
static const int kWallpaperFillModes[] = {2, 1, 0, 3};

static Settings gSettings;

namespace SnakeWallpaperColor {

struct Rgb { uint8_t red, green, blue; };

struct Lab {
    float l, a, b;
};

struct Sample {        // (outside the function: gcc 2 takes no local type for a vector)
    float r, g, b;
    Lab lab;
};

static inline float
Linear(float c)
{
    c /= 255.0f;
    return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static inline Lab
ToLab(float red, float green, float blue)
{
    const float r = Linear(red), g = Linear(green), b = Linear(blue);
    const float x = (0.4124f * r + 0.3576f * g + 0.1805f * b) / 0.95047f;
    const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    const float z = (0.0193f * r + 0.1192f * g + 0.9505f * b) / 1.08883f;
    const float fx = x > 0.008856f ? cbrtf(x) : 7.787f * x + 16.0f / 116.0f;
    const float fy = y > 0.008856f ? cbrtf(y) : 7.787f * y + 16.0f / 116.0f;
    const float fz = z > 0.008856f ? cbrtf(z) : 7.787f * z + 16.0f / 116.0f;
    Lab lab = { 116.0f * fy - 16.0f, 500.0f * (fx - fy), 200.0f * (fy - fz) };
    return lab;
}

static inline float
Distance(const Lab& one, const Lab& two)
{
    const float l = one.l - two.l, a = one.a - two.a, b = one.b - two.b;
    return sqrtf(l * l + a * a + b * b);
}

static inline float
Channel(float p, float q, float t)
{
    if (t < 0)
        t += 1;
    if (t > 1)
        t -= 1;
    if (t < 1.0f / 6)
        return p + (q - p) * 6 * t;
    if (t < 0.5f)
        return q;
    if (t < 2.0f / 3)
        return p + (q - p) * (2.0f / 3 - t) * 6;
    return p;
}

// The color with its hue kept, its lightness and saturation in a range that makes a selector.
static inline Rgb
Readable(float red, float green, float blue)
{
    const float r = red / 255, g = green / 255, b = blue / 255;
    const float high = std::max(r, std::max(g, b)), low = std::min(r, std::min(g, b));
    float lightness = (high + low) / 2, saturation = 0, hue = 0;
    if (high > low) {
        const float span = high - low;
        saturation = lightness > 0.5f ? span / (2 - high - low) : span / (high + low);
        if (high == r)
            hue = (g - b) / span + (g < b ? 6 : 0);
        else if (high == g)
            hue = (b - r) / span + 2;
        else
            hue = (r - g) / span + 4;
        hue /= 6;
    }
    lightness = std::min(0.66f, std::max(0.42f, lightness));
    if (saturation > 0.08f)
        saturation = std::max(0.55f, saturation);
    const float q = lightness < 0.5f ? lightness * (1 + saturation) : lightness + saturation - lightness * saturation;
    const float p = 2 * lightness - q;
    Rgb color;
    color.red = (uint8_t)(Channel(p, q, hue + 1.0f / 3) * 255 + 0.5f);
    color.green = (uint8_t)(Channel(p, q, hue) * 255 + 0.5f);
    color.blue = (uint8_t)(Channel(p, q, hue - 1.0f / 3) * 255 + 0.5f);
    return color;
}

// The color a picture (B, G, R, x) suggests. False when it has none worth taking (it is nearly without color).
static inline bool
Suggest(const uint8_t* bits, int width, int height, int stride, Rgb* color)
{
    if (width < 4 || height < 4)
        return false;
    // a grid of samples, each the mean of a few pixels
    const int columns = std::min(width, 160), rows = std::min(height, 90);
    std::vector<Sample> samples;
    samples.reserve((size_t)columns * rows);
            for (int row = 0; row < rows; row++) {
        for (int column = 0; column < columns; column++) {
            const int left = column * width / columns, right = std::max(left + 1, (column + 1) * width / columns);
            const int top = row * height / rows, bottom = std::max(top + 1, (row + 1) * height / rows);
            const int stepX = std::max(1, (right - left) / 4), stepY = std::max(1, (bottom - top) / 4);
            float r = 0, g = 0, b = 0;
            int count = 0;
            for (int y = top; y < bottom; y += stepY) {
                for (int x = left; x < right; x += stepX) {
                    const uint8_t* pixel = bits + y * stride + x * 4;
                    b += pixel[0];
                    g += pixel[1];
                    r += pixel[2];
                    count++;
                }
            }
            Sample sample = { r / count, g / count, b / count, { 0, 0, 0 } };
            sample.lab = ToLab(sample.r, sample.g, sample.b);
            samples.push_back(sample);
        }
    }

    // eight groups of alike colors, started far apart
    const int kGroups = 8;
    Lab centers[kGroups];
    centers[0] = samples[0].lab;
    for (int k = 1; k < kGroups; k++) {
        float farthest = -1;
        for (size_t i = 0; i < samples.size(); i += 7) {
            float nearest = 1e9f;
            for (int j = 0; j < k; j++)
                nearest = std::min(nearest, Distance(samples[i].lab, centers[j]));
            if (nearest > farthest) {
                farthest = nearest;
                centers[k] = samples[i].lab;
            }
        }
    }
    std::vector<int> group(samples.size(), 0);
    int counts[kGroups];
    float sums[kGroups][6];
    for (int turn = 0; turn < 12; turn++) {
        for (int k = 0; k < kGroups; k++) {
            counts[k] = 0;
            for (int c = 0; c < 6; c++)
                sums[k][c] = 0;
        }
        for (size_t i = 0; i < samples.size(); i++) {
            int best = 0;
            float nearest = 1e9f;
            for (int k = 0; k < kGroups; k++) {
                const float distance = Distance(samples[i].lab, centers[k]);
                if (distance < nearest) {
                    nearest = distance;
                    best = k;
                }
            }
            counts[best]++;
            const Sample& s = samples[i];
            const float values[6] = { s.lab.l, s.lab.a, s.lab.b, s.r, s.g, s.b };
            for (int c = 0; c < 6; c++)
                sums[best][c] += values[c];
        }
        for (int k = 0; k < kGroups; k++) {
            if (counts[k] == 0)
                continue;
            centers[k].l = sums[k][0] / counts[k];
            centers[k].a = sums[k][1] / counts[k];
            centers[k].b = sums[k][2] / counts[k];
        }
    }

    Lab mean = { 0, 0, 0 };
    for (int k = 0; k < kGroups; k++) {
        mean.l += sums[k][0] / samples.size();
        mean.a += sums[k][1] / samples.size();
        mean.b += sums[k][2] / samples.size();
    }
    int chosen = -1;
    float most = 0;
    for (int k = 0; k < kGroups; k++) {
        const float share = (float)counts[k] / samples.size();
        if (counts[k] == 0 || share < 0.004f)
            continue;
        const float chroma = hypotf(centers[k].a, centers[k].b);
        const float score = (Distance(centers[k], mean) + 10) * powf(chroma + 4, 1.6f) * powf(share, 0.25f);
        if (score > most) {
            most = score;
            chosen = k;
        }
    }
    if (chosen < 0 || hypotf(centers[chosen].a, centers[chosen].b) < 12.0f) {
        // A muted picture: no color stands out, so the tint it has most of is taken (made as strong as the others by
        // Readable()). A picture in black and white, whose faint casts stay under the limits, has none.
        chosen = -1;
        most = 0;
        for (int k = 0; k < kGroups; k++) {
            const float share = (float)counts[k] / samples.size();
            const float chroma = hypotf(centers[k].a, centers[k].b);
            if (share < 0.03f || chroma < 5.0f)
                continue;
            if (share * chroma > most) {
                most = share * chroma;
                chosen = k;
            }
        }
        if (chosen < 0)
            return false;
    }
    *color = Readable(sums[chosen][3] / counts[chosen], sums[chosen][4] / counts[chosen], sums[chosen][5] / counts[chosen]);
    return true;
}

}    // namespace SnakeWallpaperColor

// The wallpaper behind the dock, for "Dock Background Follows Current Wallpaper", and the colour it suggests for the
// selector. The picture is the one Plasma shows (its settings are read); on other compositors there is none to ask for,
// and the chosen colours stay.
namespace DockWallpaper {

static std::vector<uint8_t> sPixels;                 // the blurred picture of the whole screen, BGRA, small
static int sWidth = 0, sHeight = 0;
static int sSerial = 0;                              // changes when sPixels does; 0: none yet
static float sMean[3] = {0, 0, 0};                   // R, G, B (0..1) of the strip at the dock's edge
static bool sHaveAccent = false;
static SnakeWallpaperColor::Rgb sAccent = {0, 0, 0};
static std::string sSeen;

static bool Panel() { return gSettings.dockFollowWallpaper && sSerial != 0 && !sPixels.empty(); }

struct Source {
    std::string path;
    int fill = 2;                       // Plasma's FillMode
    int ground[3] = {0, 0, 0};
};

// A wallpaper package is a folder: its largest picture.
static std::string PackagePicture(const std::string& folder) {
    const std::string images = folder + (folder.back() == '/' ? "" : "/") + "contents/images";
    GDir* d = g_dir_open(images.c_str(), 0, nullptr);
    if (d == nullptr) return "";
    std::string best;
    long most = -1;
    while (const char* name = g_dir_read_name(d)) {
        long w = 0, h = 0;
        if (sscanf(name, "%ldx%ld", &w, &h) != 2) w = h = 0;
        if (w * h > most) { most = w * h; best = images + "/" + name; }
    }
    g_dir_close(d);
    return best;
}

static Source PlasmaSource() {
    const std::string config = g_get_user_config_dir();
    std::string activity;
    GKeyFile* kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, (config + "/kactivitymanagerdrc").c_str(), G_KEY_FILE_NONE, nullptr)) {
        if (char* value = g_key_file_get_string(kf, "main", "currentActivity", nullptr)) { activity = value; g_free(value); }
    }
    g_key_file_free(kf);
    std::map<std::string, std::map<std::string, std::string>> groups;
    if (FILE* f = fopen((config + "/plasma-org.kde.plasma.desktop-appletsrc").c_str(), "r")) {
        char line[4096];
        std::string group;
        while (fgets(line, sizeof(line), f)) {
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
            if (!text.empty() && text[0] == '[') { group = text; continue; }
            const size_t equals = text.find('=');
            if (equals != std::string::npos) groups[group][text.substr(0, equals)] = text.substr(equals + 1);
        }
        fclose(f);
    }
    Source found;
    int bestRank = -1;
    for (auto& entry : groups) {
        if (entry.second.count("lastScreen") == 0 || entry.second["lastScreen"] != "0") continue;
        auto general = groups.find(entry.first + "[Wallpaper][org.kde.image][General]");
        if (general == groups.end() || general->second.count("Image") == 0) continue;
        const int rank = entry.second["activityId"] == activity ? 1 : 0;
        if (rank <= bestRank) continue;
        bestRank = rank;
        Source s;
        s.path = general->second["Image"];
        if (s.path.compare(0, 7, "file://") == 0) {
            if (char* plain = g_filename_from_uri(s.path.c_str(), nullptr, nullptr)) { s.path = plain; g_free(plain); }
            else s.path = s.path.substr(7);
        }
        if (general->second.count("FillMode")) s.fill = atoi(general->second["FillMode"].c_str());
        if (general->second.count("Color"))
            sscanf(general->second["Color"].c_str(), "%d,%d,%d", &s.ground[0], &s.ground[1], &s.ground[2]);
        found = s;
    }
    struct stat info;
    if (!found.path.empty() && stat(found.path.c_str(), &info) == 0 && S_ISDIR(info.st_mode))
        found.path = PackagePicture(found.path);
    return found;
}

static void MakeBackdrop(const std::vector<uint8_t>& picture, float imageW, float imageH, int pictureW, int pictureH,
        int stride, int fill, const int* ground, float screenW, float screenH) {
    const int shrink = 12;
    const int width = std::max(2, static_cast<int>(screenW) / shrink), height = std::max(2, static_cast<int>(screenH) / shrink);
    const bool usable = !picture.empty();
    const float ownW = (fill == 6 || (fill >= 3 && fill <= 5)) ? static_cast<float>(std::max(1, pictureW)) : imageW;
    const float ownH = (fill == 6 || (fill >= 3 && fill <= 5)) ? static_cast<float>(std::max(1, pictureH)) : imageH;
    const float pictureW_ = usable ? imageW / ownW : 1.0f, pictureH_ = usable ? imageH / ownH : 1.0f;
    imageW = ownW;
    imageH = ownH;
    std::vector<float> small(static_cast<size_t>(width) * height * 3), smooth;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            float sum[3] = { 0.0f, 0.0f, 0.0f };
            for (int j = 0; j < 3; ++j) {
                for (int i = 0; i < 3; ++i) {
                    const float sx = (x + (i + 0.5f) / 3.0f) * screenW / width;
                    const float sy = (y + (j + 0.5f) / 3.0f) * screenH / height;
                    float ix = -1.0f, iy = -1.0f;
                    if (usable) {     // (the picture placed as Plasma's FillMode says)
                        if (fill == 6) {
                            ix = sx - (screenW - imageW) / 2.0f;
                            iy = sy - (screenH - imageH) / 2.0f;
                        } else if (fill == 0) {
                            ix = sx * imageW / screenW;          // stretched
                            iy = sy * imageH / screenH;
                        } else if (fill >= 3 && fill <= 5) {
                            ix = std::fmod(sx - (screenW - imageW) / 2.0f, imageW);
                            iy = std::fmod(sy - (screenH - imageH) / 2.0f, imageH);
                            if (ix < 0.0f) ix += imageW;
                            if (iy < 0.0f) iy += imageH;
                        } else {
                            // (scaled and cropped, or the whole picture shown)
                            const float scale = fill == 1 ? std::min(screenW / imageW, screenH / imageH)
                                : std::max(screenW / imageW, screenH / imageH);
                            ix = (sx - (screenW - imageW * scale) / 2.0f) / scale;
                            iy = (sy - (screenH - imageH * scale) / 2.0f) / scale;
                        }
                    }
                    if (ix >= 0.0f && iy >= 0.0f && ix < imageW && iy < imageH) {
                        const uint8_t* pixel = picture.data()
                            + static_cast<size_t>(iy * pictureH_) * (stride) + static_cast<size_t>(ix * pictureW_) * 4;
                        sum[0] += pixel[0]; sum[1] += pixel[1]; sum[2] += pixel[2];
                    } else {
                        sum[0] += ground[2]; sum[1] += ground[1]; sum[2] += ground[0];
                    }
                }
            }
            for (int c = 0; c < 3; ++c) small[(static_cast<size_t>(y) * width + x) * 3 + c] = sum[c] / 9.0f;
        }
    }
    for (int pass = 0; pass < 3; ++pass) {
        smooth = small;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                for (int c = 0; c < 3; ++c) {
                    float sum = 0.0f;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx)
                            sum += small[(static_cast<size_t>(std::max(0, std::min(height - 1, y + dy))) * width
                                + std::max(0, std::min(width - 1, x + dx))) * 3 + c];
                    smooth[(static_cast<size_t>(y) * width + x) * 3 + c] = sum / 9.0f;
                }
            }
        }
        small.swap(smooth);
    }
    // the veil, darker over a dark picture and lighter over a light one, as judged where the dock is
    const int strip = std::max(1, height / 7);
    const int first = (gSettings.dockLocation == kDockLocationTop) ? 0 : height - strip;
    float mean[3] = { 0.0f, 0.0f, 0.0f };
    for (int y = first; y < first + strip; ++y)
        for (int x = 0; x < width; ++x)
            for (int c = 0; c < 3; ++c) mean[c] += small[(static_cast<size_t>(y) * width + x) * 3 + c];
    for (int c = 0; c < 3; ++c) mean[c] /= static_cast<float>(strip) * width;
    const bool dark = 0.0722f * mean[0] + 0.7152f * mean[1] + 0.2126f * mean[2] < 135.0f;
    const float veil = dark ? 0.0f : 255.0f, strength = dark ? 0.35f : 0.40f;

    sWidth = width;
    sHeight = height;
    sPixels.assign(static_cast<size_t>(width) * height * 4, 255);
    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i)
        for (int c = 0; c < 3; ++c)
            sPixels[i * 4 + c] = static_cast<uint8_t>(small[i * 3 + c] + (veil - small[i * 3 + c]) * strength + 0.5f);
    for (int c = 0; c < 3; ++c) sMean[c] = (mean[2 - c] + (veil - mean[2 - c]) * strength) / 255.0f;
    ++sSerial;
}

// Called a couple of times a second: true when the picture or the colour has changed.
static bool Follow(int screenW, int screenH) {
    if (!gSettings.dockFollowWallpaper && !gSettings.accentFollowWallpaper) {
        const bool had = sHaveAccent || sSerial != 0;
        sSeen.clear();
        sHaveAccent = false;
        sSerial = 0;
        sPixels.clear();
        return had;
    }
    const Source source = PlasmaSource();
    struct stat info;
    const long long changed = !source.path.empty() && stat(source.path.c_str(), &info) == 0 ? info.st_mtime : 0;
    char tail[160];
    const bool wantPicture = gSettings.dockFollowWallpaper || (gSettings.theme != kShellDock && gSettings.themeBarFollows);
    const bool wantAccent = gSettings.accentFollowWallpaper || (gSettings.theme != kShellDock && gSettings.themeSelectorFollows);
    snprintf(tail, sizeof(tail), "|%lld|%d|%d,%d,%d|%d%d|%d|%dx%d", changed, source.fill, source.ground[0], source.ground[1],
        source.ground[2], wantPicture, wantAccent, gSettings.dockLocation, screenW,
        screenH);
    const std::string key = source.path + tail;
    if (key == sSeen) return false;
    sSeen = key;

    std::vector<uint8_t> picture;                     // B, G, R, x
    int width = 0, height = 0;
    int originalW = 0, originalH = 0;
    if (!source.path.empty() && gdk_pixbuf_get_file_info(source.path.c_str(), &originalW, &originalH) != nullptr
            && originalW > 0 && originalH > 0) {
        const int shrink = std::max(1, originalW / 960);
        GdkPixbuf* pb = gdk_pixbuf_new_from_file_at_scale(source.path.c_str(), std::max(1, originalW / shrink),
            std::max(1, originalH / shrink), FALSE, nullptr);
        if (pb != nullptr) {
            width = gdk_pixbuf_get_width(pb);
            height = gdk_pixbuf_get_height(pb);
            const int rowstride = gdk_pixbuf_get_rowstride(pb), n = gdk_pixbuf_get_n_channels(pb);
            const guchar* from = gdk_pixbuf_read_pixels(pb);
            picture.assign(static_cast<size_t>(width) * height * 4, 255);
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x) {
                    const guchar* s = from + static_cast<size_t>(y) * rowstride + x * n;
                    uint8_t* d = &picture[(static_cast<size_t>(y) * width + x) * 4];
                    d[0] = s[2]; d[1] = s[1]; d[2] = s[0];
                }
            g_object_unref(pb);
        }
    }
    // (a picture shown at its own size keeps it, however small it was loaded)
    if (wantPicture && !source.path.empty()) {       // (none known: the chosen colour stays)
        MakeBackdrop(picture, static_cast<float>(width), static_cast<float>(height), originalW, originalH, width * 4,
            source.fill, source.ground, static_cast<float>(screenW), static_cast<float>(screenH));
    } else {
        sSerial = 0;
        sPixels.clear();
    }
    sHaveAccent = wantAccent && !picture.empty()
        && SnakeWallpaperColor::Suggest(picture.data(), width, height, width * 4, &sAccent);
    return true;
}

}  // namespace DockWallpaper

// A dark dock color needs light strokes (dividers, running dot) on it.
static bool DockColorIsDark() {
    if (DockWallpaper::Panel())
        return 0.2126f * DockWallpaper::sMean[0] + 0.7152f * DockWallpaper::sMean[1] + 0.0722f * DockWallpaper::sMean[2] < 0.5f;
    const int* c = gSettings.dockColor;
    return (0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]) / 255.0 < 0.5;
}
static float DockInk() { return DockColorIsDark() ? 0.85f : 0.15f; }

// Text drawn on the dock (clock, CPU graph) goes light when the plate is dark
// or mostly see-through (then the wallpaper shows, usually dark).
static bool DockWantsLightText() { return (gSettings.dockAlpha < 0.35f && !DockWallpaper::Panel()) || DockColorIsDark(); }

static std::string ConfigDir() {
    return std::string(g_get_user_config_dir()) + "/hdesktop";
}

static std::string SettingsPath() {
    return ConfigDir() + "/settings.ini";
}

static void SaveConfiguration() {
    g_mkdir_with_parents(ConfigDir().c_str(), 0755);
    GKeyFile* kf = g_key_file_new();
    const char* g = "Dock";
    g_key_file_set_boolean(kf, g, "auto_hide", gSettings.autoHide);
    g_key_file_set_boolean(kf, g, "system_tray", gSettings.showSystemTray);
    g_key_file_set_boolean(kf, g, "notifications", gSettings.notificationServer);
    g_key_file_set_boolean(kf, g, "window_previews", gSettings.windowPreviews);
    g_key_file_set_boolean(kf, g, "snake_trail", gSettings.snakeTrail);
    g_key_file_set_boolean(kf, g, "snake_flat", gSettings.snakeFlat);
    g_key_file_set_boolean(kf, g, "keep_above_windows", gSettings.keepAboveWindows);
    g_key_file_set_boolean(kf, g, "reserve_space", gSettings.reserveSpace);
    g_key_file_set_boolean(kf, g, "title_popup", gSettings.titlePopup);
    g_key_file_set_boolean(kf, g, "title_label", gSettings.titleLabel);
    g_key_file_set_boolean(kf, g, "workspace_switcher", gSettings.workspaceSwitcher);
    g_key_file_set_boolean(kf, g, "show_clock", gSettings.showClock);
    g_key_file_set_boolean(kf, g, "show_volume", gSettings.showVolume);
    g_key_file_set_boolean(kf, g, "show_cpu_graph", gSettings.showCpuGraph);
    g_key_file_set_boolean(kf, g, "clock_24h", gSettings.clock24h);
    g_key_file_set_integer(kf, g, "dock_location", gSettings.dockLocation);
    g_key_file_set_double(kf, g, "base_icon_size", gSettings.baseIconSize);
    g_key_file_set_double(kf, g, "icon_zoom", gSettings.iconZoom);
    g_key_file_set_double(kf, g, "dock_alpha", gSettings.dockAlpha);
    char colorHex[8];
    snprintf(colorHex, sizeof(colorHex), "#%02x%02x%02x", gSettings.dockColor[0], gSettings.dockColor[1],
        gSettings.dockColor[2]);
    g_key_file_set_string(kf, g, "dock_color", colorHex);
    snprintf(colorHex, sizeof(colorHex), "#%02x%02x%02x", gSettings.accentColor[0], gSettings.accentColor[1],
        gSettings.accentColor[2]);
    g_key_file_set_string(kf, g, "accent_color", colorHex);
    if (gSettings.menuColorAuto) {
        g_key_file_set_string(kf, g, "menu_color", "auto");
    } else {
        snprintf(colorHex, sizeof(colorHex), "#%02x%02x%02x", gSettings.menuColor[0], gSettings.menuColor[1],
            gSettings.menuColor[2]);
        g_key_file_set_string(kf, g, "menu_color", colorHex);
    }
    g_key_file_set_integer(kf, g, "drawer_transparency", gSettings.drawerTransparency);
    g_key_file_set_integer(kf, g, "effect_duration", gSettings.effectDurationMs);
    g_key_file_set_integer(kf, g, "dock_shelf", gSettings.dockShelf);
    g_key_file_set_integer(kf, g, "theme", gSettings.theme);
    g_key_file_set_boolean(kf, g, "theme_bar_follows_wallpaper", gSettings.themeBarFollows);
    g_key_file_set_boolean(kf, g, "theme_selector_follows_wallpaper", gSettings.themeSelectorFollows);
    g_key_file_set_string(kf, g, "theme_plasma_panels", gSettings.plasmaPanels.c_str());
    g_key_file_set_string(kf, g, "theme_user_frames", gSettings.userFrames.c_str());
    g_key_file_set_boolean(kf, g, "haiku_frames", gSettings.haikuFrames);
    std::string shelfClosed;
    for (const std::string& title : gSettings.themeShelfClosed) shelfClosed += title + ";";
    g_key_file_set_string(kf, g, "theme_shelf_closed", shelfClosed.c_str());
    g_key_file_set_boolean(kf, g, "dock_follow_wallpaper", gSettings.dockFollowWallpaper);
    g_key_file_set_boolean(kf, g, "accent_follow_wallpaper", gSettings.accentFollowWallpaper);
    g_key_file_set_integer(kf, g, "preview_width", gSettings.previewWidth);
    g_key_file_set_string(kf, g, "open_effect", kEffectNames[gSettings.openEffect]);
    g_key_file_set_string(kf, g, "close_effect", kEffectNames[gSettings.closeEffect]);
    g_key_file_set_string(kf, g, "output", gSettings.output.c_str());
    g_key_file_set_string(kf, g, "icon_theme", gSettings.iconTheme.c_str());
    g_key_file_set_string(kf, g, "snake_icon_theme", gSettings.snakeTheme.c_str());
    g_key_file_set_boolean(kf, g, "snake_icon_theme_desktop", gSettings.snakeThemeDesktop);
    g_key_file_set_string(kf, g, "icon_theme_before", gSettings.snakeThemeBefore.c_str());
    g_key_file_set_string(kf, g, "clock_command", gSettings.clockCommand.c_str());
    g_key_file_set_string(kf, g, "mixer_command", gSettings.mixerCommand.c_str());
    g_key_file_set_string(kf, g, "terminal_command", gSettings.terminalCommand.c_str());
    g_key_file_set_boolean(kf, g, "check_for_updates", gSettings.checkForUpdates);

    auto saveList = [kf](const char* key, const std::vector<std::string>& values) {
        std::vector<const char*> list;
        for (const auto& value : values) list.push_back(value.c_str());
        g_key_file_set_string_list(kf, "Dock", key, list.data(), list.size());
    };
    saveList("docked", gSettings.docked);
    saveList("separators_off", {gSettings.separatorsOff.begin(), gSettings.separatorsOff.end()});
    saveList("separators_on", {gSettings.separatorsOn.begin(), gSettings.separatorsOn.end()});
    std::vector<std::string> icons;
    for (const auto& icon : gSettings.customIcons) icons.push_back(icon.first + "|" + icon.second);
    saveList("custom_icons", icons);

    std::vector<const char*> favs;
    for (const auto& f : gSettings.favorites) favs.push_back(f.c_str());
    g_key_file_set_string_list(kf, "Drawer", "favorites", favs.data(), favs.size());

    g_key_file_set_boolean(kf, "Wallpaper", "enabled", gSettings.wallpaperOn);
    {
        std::vector<const char*> sources;
        for (const auto& src : gSettings.wallpaperSources) sources.push_back(src.c_str());
        g_key_file_set_string_list(kf, "Wallpaper", "sources", sources.data(), sources.size());
        std::vector<std::string> pairs;
        for (const auto& entry : gWallpaperByWorkspace) pairs.push_back(entry.first + "|" + entry.second);
        std::vector<const char*> pairPointers;
        for (const auto& pr : pairs) pairPointers.push_back(pr.c_str());
        g_key_file_set_string_list(kf, "Wallpaper", "workspace_pictures", pairPointers.data(), pairPointers.size());
    }
    {
        std::vector<const char*> folders;
        for (const auto& f : gSettings.wallpaperFolders) folders.push_back(f.c_str());
        g_key_file_set_string_list(kf, "Wallpaper", "folders", folders.data(), folders.size());
    }
    g_key_file_set_integer(kf, "Wallpaper", "interval", gSettings.wallpaperInterval);
    g_key_file_set_boolean(kf, "Wallpaper", "random", gSettings.wallpaperRandom);
    g_key_file_set_integer(kf, "Wallpaper", "placement", gSettings.wallpaperFill);
    g_key_file_set_boolean(kf, "Wallpaper", "per_workspace", gSettings.wallpaperPerWorkspace);
    g_key_file_set_integer(kf, "Wallpaper", "index", gSettings.wallpaperIndex);

    GError* err = nullptr;
    if (!g_key_file_save_to_file(kf, SettingsPath().c_str(), &err)) {
        WarnLog("could not save settings: %s\n", err ? err->message : "?");
        g_clear_error(&err);
    }
    g_key_file_free(kf);
}

// How long an effect runs: the speed slider's time; Melt, which is slow, four times that (1.8 seconds at least), and
// Tornado and Bubbles three times (1.5 seconds at least).
static uint64_t EffectDurationMs(int kind) {
    const uint64_t base = static_cast<uint64_t>(gSettings.effectDurationMs);
    if (kind == kEffectMelt) return std::max<uint64_t>(1800, base * 4);
    if (kind == kEffectTornado || kind == kEffectBubbles) return std::max<uint64_t>(1500, base * 3);
    return base;
}

static int EffectFromName(const char* name, int fallback) {
    if (name == nullptr) return fallback;
    for (int i = 0; i < kEffectCount; ++i) {
        if (g_ascii_strcasecmp(name, kEffectNames[i]) == 0) return i;
    }
    return fallback;
}

static void LoadConfiguration() {
    GKeyFile* kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, SettingsPath().c_str(), G_KEY_FILE_NONE, nullptr)) {
        g_key_file_free(kf);
        return;
    }
    const char* g = "Dock";
    auto getBool = [&](const char* key, bool& out) {
        GError* e = nullptr;
        gboolean v = g_key_file_get_boolean(kf, g, key, &e);
        if (e == nullptr) out = v; else g_error_free(e);
    };
    auto getInt = [&](const char* key, int& out) {
        GError* e = nullptr;
        int v = g_key_file_get_integer(kf, g, key, &e);
        if (e == nullptr) out = v; else g_error_free(e);
    };
    auto getFloat = [&](const char* key, float& out) {
        GError* e = nullptr;
        double v = g_key_file_get_double(kf, g, key, &e);
        if (e == nullptr) out = static_cast<float>(v); else g_error_free(e);
    };
    auto getString = [&](const char* key, std::string& out) {
        char* v = g_key_file_get_string(kf, g, key, nullptr);
        if (v != nullptr) { out = v; g_free(v); }
    };

    getBool("auto_hide", gSettings.autoHide);
    getBool("system_tray", gSettings.showSystemTray);
    getBool("notifications", gSettings.notificationServer);
    getBool("window_previews", gSettings.windowPreviews);
    getBool("snake_trail", gSettings.snakeTrail);
    getBool("snake_flat", gSettings.snakeFlat);
    getBool("keep_above_windows", gSettings.keepAboveWindows);
    getBool("reserve_space", gSettings.reserveSpace);
    getBool("title_popup", gSettings.titlePopup);
    getBool("title_label", gSettings.titleLabel);
    getBool("workspace_switcher", gSettings.workspaceSwitcher);
    getBool("show_clock", gSettings.showClock);
    getBool("show_volume", gSettings.showVolume);
    getBool("show_cpu_graph", gSettings.showCpuGraph);
    getBool("clock_24h", gSettings.clock24h);
    getInt("dock_location", gSettings.dockLocation);
    getFloat("base_icon_size", gSettings.baseIconSize);
    getFloat("icon_zoom", gSettings.iconZoom);
    getFloat("dock_alpha", gSettings.dockAlpha);
    std::string colorHex;
    getString("dock_color", colorHex);
    unsigned r, gr, b;
    if (colorHex.size() == 7 && sscanf(colorHex.c_str(), "#%02x%02x%02x", &r, &gr, &b) == 3) {
        gSettings.dockColor[0] = static_cast<int>(r);
        gSettings.dockColor[1] = static_cast<int>(gr);
        gSettings.dockColor[2] = static_cast<int>(b);
    }
    getString("accent_color", colorHex);
    if (colorHex.size() == 7 && sscanf(colorHex.c_str(), "#%02x%02x%02x", &r, &gr, &b) == 3) {
        gSettings.accentColor[0] = static_cast<int>(r);
        gSettings.accentColor[1] = static_cast<int>(gr);
        gSettings.accentColor[2] = static_cast<int>(b);
    }
    getString("menu_color", colorHex);
    if (colorHex.size() == 7 && sscanf(colorHex.c_str(), "#%02x%02x%02x", &r, &gr, &b) == 3) {
        gSettings.menuColorAuto = false;
        gSettings.menuColor[0] = static_cast<int>(r);
        gSettings.menuColor[1] = static_cast<int>(gr);
        gSettings.menuColor[2] = static_cast<int>(b);
    } else {
        gSettings.menuColorAuto = true;
    }
    getInt("drawer_transparency", gSettings.drawerTransparency);
    gSettings.drawerTransparency = std::clamp(gSettings.drawerTransparency, 0, 80);
    getInt("effect_duration", gSettings.effectDurationMs);
    getInt("dock_shelf", gSettings.dockShelf);
    getInt("theme", gSettings.theme);
    gSettings.theme = std::clamp(gSettings.theme, 0, kShellThemeCount - 1);
    getBool("theme_bar_follows_wallpaper", gSettings.themeBarFollows);
    getBool("theme_selector_follows_wallpaper", gSettings.themeSelectorFollows);
    getString("theme_plasma_panels", gSettings.plasmaPanels);
    getString("theme_user_frames", gSettings.userFrames);
    getBool("haiku_frames", gSettings.haikuFrames);
    if (g_key_file_has_key(kf, g, "theme_shelf_closed", nullptr)) {
        std::string closed;
        getString("theme_shelf_closed", closed);
        gSettings.themeShelfClosed.clear();
        for (size_t at = 0, end; (end = closed.find(';', at)) != std::string::npos; at = end + 1)
            gSettings.themeShelfClosed.insert(closed.substr(at, end - at));
    }
    gSettings.dockShelf = std::clamp(gSettings.dockShelf, 0, 1);
    // (a dock colour chosen before the wallpaper could be followed stays too)
    gSettings.dockFollowWallpaper = gSettings.dockColor[0] == 216 && gSettings.dockColor[1] == 216
        && gSettings.dockColor[2] == 216;
    getBool("dock_follow_wallpaper", gSettings.dockFollowWallpaper);
    // (a selector colour chosen before the wallpaper's could be followed stays)
    gSettings.accentFollowWallpaper = gSettings.accentColor[0] == 70 && gSettings.accentColor[1] == 110
        && gSettings.accentColor[2] == 200;
    getBool("accent_follow_wallpaper", gSettings.accentFollowWallpaper);
    getInt("preview_width", gSettings.previewWidth);
    std::string effect;
    getString("open_effect", effect);
    gSettings.openEffect = EffectFromName(effect.c_str(), gSettings.openEffect);
    effect.clear();
    getString("close_effect", effect);
    gSettings.closeEffect = EffectFromName(effect.c_str(), gSettings.closeEffect);
    getString("output", gSettings.output);
    getString("icon_theme", gSettings.iconTheme);
    getString("snake_icon_theme", gSettings.snakeTheme);
    getBool("snake_icon_theme_desktop", gSettings.snakeThemeDesktop);
    getString("icon_theme_before", gSettings.snakeThemeBefore);
    getString("clock_command", gSettings.clockCommand);
    getString("mixer_command", gSettings.mixerCommand);
    getString("terminal_command", gSettings.terminalCommand);
    getBool("check_for_updates", gSettings.checkForUpdates);

    auto loadList = [kf](const char* key) {
        std::vector<std::string> values;
        gsize n = 0;
        if (char** list = g_key_file_get_string_list(kf, "Dock", key, &n, nullptr)) {
            for (gsize i = 0; i < n; ++i)
                if (list[i][0] != '\0') values.push_back(list[i]);
            g_strfreev(list);
        }
        return values;
    };
    gSettings.docked = loadList("docked");
    gSettings.customIcons.clear();
    for (const std::string& pair : loadList("custom_icons")) {
        const size_t bar = pair.find('|');
        if (bar != std::string::npos && bar > 0) gSettings.customIcons[pair.substr(0, bar)] = pair.substr(bar + 1);
    }
    {
        const auto off = loadList("separators_off"), on = loadList("separators_on");
        gSettings.separatorsOff = {off.begin(), off.end()};
        gSettings.separatorsOn = {on.begin(), on.end()};
    }

    gsize count = 0;
    char** favs = g_key_file_get_string_list(kf, "Drawer", "favorites", &count, nullptr);
    if (favs != nullptr) {
        gSettings.favorites.clear();
        for (gsize i = 0; i < count; ++i) {
            if (favs[i][0] != '\0') gSettings.favorites.insert(favs[i]);
        }
        g_strfreev(favs);
    }
    {
        const char* w = "Wallpaper";
        GError* e = nullptr;
        gboolean on = g_key_file_get_boolean(kf, w, "enabled", &e);
        if (e == nullptr) gSettings.wallpaperOn = on; else g_clear_error(&e);
        gsize sourceCount = 0;
        char** sources = g_key_file_get_string_list(kf, w, "sources", &sourceCount, nullptr);
        if (sources != nullptr) {
            gSettings.wallpaperSources.clear();
            for (gsize i = 0; i < sourceCount; ++i)
                if (sources[i][0] != '\0') gSettings.wallpaperSources.insert(sources[i]);
            g_strfreev(sources);
        } else if (char* source = g_key_file_get_string(kf, w, "source", nullptr)) {   // (an older file: one source)
            gSettings.wallpaperSources = {source};
            g_free(source);
        }
        if (gSettings.wallpaperSources.empty()) gSettings.wallpaperSources = {"folders"};
        gsize pairCount = 0;
        char** pairs = g_key_file_get_string_list(kf, w, "workspace_pictures", &pairCount, nullptr);
        if (pairs != nullptr) {
            gWallpaperByWorkspace.clear();
            for (gsize i = 0; i < pairCount; ++i) {
                const char* bar = strchr(pairs[i], '|');
                if (bar != nullptr && bar != pairs[i]) gWallpaperByWorkspace[std::string(pairs[i], bar - pairs[i])] = bar + 1;
            }
            g_strfreev(pairs);
        }
        gsize folderCount = 0;
        char** folders = g_key_file_get_string_list(kf, w, "folders", &folderCount, nullptr);
        if (folders != nullptr) {
            gSettings.wallpaperFolders.clear();
            for (gsize i = 0; i < folderCount; ++i)
                if (folders[i][0] != '\0') gSettings.wallpaperFolders.push_back(folders[i]);
            g_strfreev(folders);
        }
        int v = g_key_file_get_integer(kf, w, "interval", &e);
        if (e == nullptr) gSettings.wallpaperInterval = v; else g_clear_error(&e);
        gboolean rnd = g_key_file_get_boolean(kf, w, "random", &e);
        if (e == nullptr) gSettings.wallpaperRandom = rnd; else g_clear_error(&e);
        v = g_key_file_get_integer(kf, w, "placement", &e);
        if (e == nullptr) gSettings.wallpaperFill = v; else g_clear_error(&e);
        gboolean per = g_key_file_get_boolean(kf, w, "per_workspace", &e);
        if (e == nullptr) gSettings.wallpaperPerWorkspace = per; else g_clear_error(&e);
        v = g_key_file_get_integer(kf, w, "index", &e);
        if (e == nullptr) gSettings.wallpaperIndex = v; else g_clear_error(&e);
        gSettings.wallpaperInterval = std::clamp(gSettings.wallpaperInterval, 0, kWallpaperIntervals - 1);
        gSettings.wallpaperFill = std::clamp(gSettings.wallpaperFill, 0, 3);
        gSettings.wallpaperIndex = std::max(0, gSettings.wallpaperIndex);
    }
    g_key_file_free(kf);

    // Same clamps the Haiku sliders enforce.
    gSettings.dockLocation = (gSettings.dockLocation == kDockLocationTop) ? kDockLocationTop : kDockLocationBottom;
    gSettings.baseIconSize = std::clamp(gSettings.baseIconSize, 32.0f, 72.0f);
    gSettings.iconZoom = std::clamp(gSettings.iconZoom, 1.0f, 2.5f);
    gSettings.dockAlpha = std::clamp(gSettings.dockAlpha, 0.0f, 1.0f);
    gSettings.effectDurationMs = std::clamp(gSettings.effectDurationMs, 200, 1500);
    gSettings.previewWidth = std::clamp(gSettings.previewWidth, 120, 360);
    gSettings.titleLabel = false; // Label Mode was retired; the popup list is the title overlay
}

// =========================================================================
// SMALL UTILITIES
// =========================================================================
static std::string ToLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(g_ascii_tolower(c));
    return s;
}

static bool FileExists(const std::string& path) {
    struct stat st;
    return !path.empty() && stat(path.c_str(), &st) == 0;
}

static bool IsDirectory(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

static std::string ReadFile(const std::string& path) {
    char* contents = nullptr;
    gsize len = 0;
    if (!g_file_get_contents(path.c_str(), &contents, &len, nullptr)) return std::string();
    std::string result(contents, len);
    g_free(contents);
    return result;
}

static std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::string HomeDir() {
    return g_get_home_dir();
}

// Whether an executable is on $PATH.
static bool HaveProgram(const char* name) {
    char* found = g_find_program_in_path(name);
    bool ok = (found != nullptr);
    g_free(found);
    return ok;
}

// ---- Programs in scopes of their own ---------------------------------------
// A program started from the dock begins in the dock's systemd unit, and stopping that unit (to restart the dock, say)
// closes everything in it. So each is moved into a scope of its own under app.slice, as KDE's and GNOME's launchers do.
// Without systemd the call just fails, and there is nothing to be closed along with the dock anyway.
static void MoveToOwnScope(pid_t pid, const std::string& name, bool wait) {
    if (pid <= 0) return;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus == nullptr) return;
    // "app-hdesktop-<program>-<pid>.scope", the program's name escaped as systemd does it
    std::string unit = "app-hdesktop-";
    for (unsigned char c : name.substr(0, 60)) {
        if (g_ascii_isalnum(c) || c == '_' || c == '.' || c == ':') unit += static_cast<char>(c);
        else {
            char escaped[8];
            snprintf(escaped, sizeof(escaped), "\\x%02x", c);
            unit += escaped;
        }
    }
    unit += "-" + std::to_string(pid) + ".scope";
    GVariantBuilder properties;
    g_variant_builder_init(&properties, G_VARIANT_TYPE("a(sv)"));
    const guint32 id = static_cast<guint32>(pid);
    g_variant_builder_add(&properties, "(sv)", "PIDs", g_variant_new_fixed_array(G_VARIANT_TYPE_UINT32, &id, 1, sizeof(id)));
    g_variant_builder_add(&properties, "(sv)", "Slice", g_variant_new_string("app.slice"));
    g_variant_builder_add(&properties, "(sv)", "Description", g_variant_new_string((name + " (started by hDesktop)").c_str()));
    g_variant_builder_add(&properties, "(sv)", "CollectMode", g_variant_new_string("inactive-or-failed"));
    GVariant* call = g_variant_new("(ssa(sv)a(sa(sv)))", unit.c_str(), "fail", &properties, nullptr);
    if (wait) {
        GError* error = nullptr;
        GVariant* reply = g_dbus_connection_call_sync(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
            "org.freedesktop.systemd1.Manager", "StartTransientUnit", call, nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000,
            nullptr, &error);
        if (reply != nullptr) g_variant_unref(reply);
        else DebugLog("no scope for %s: %s\n", name.c_str(), error ? error->message : "?");
        g_clear_error(&error);
    } else {
        g_dbus_connection_call(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
            "org.freedesktop.systemd1.Manager", "StartTransientUnit", call, nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000,
            nullptr, nullptr, nullptr);
    }
    g_object_unref(bus);
}

// Runs a shell command fully detached from the dock (double fork + setsid) so
// it never becomes our zombie and survives the dock restarting -- the Linux
// equivalent of the Haiku build's `std::system("... &")` calls.
// XDG_ACTIVATION_TOKEN is passed along when we have one, so compositors with
// focus-stealing prevention (KWin) let the new window take focus.
static void RunDetached(const std::string& command, const std::string& activationToken = std::string()) {
    if (command.empty()) return;
    DebugLog("run: %s\n", command.c_str());
    // (the command waits until it has been moved out of the dock's unit, so that nothing it starts stays behind)
    int report[2] = {-1, -1}, go[2] = {-1, -1};
    if (pipe2(report, O_CLOEXEC) != 0 || pipe2(go, O_CLOEXEC) != 0) {
        if (report[0] >= 0) { close(report[0]); close(report[1]); }
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        pid_t grandchild = fork();
        if (grandchild != 0) {
            if (write(report[1], &grandchild, sizeof(grandchild)) != sizeof(grandchild)) _exit(1);
            _exit(0);
        }
        close(report[1]);
        close(go[1]);
        char ready;
        while (read(go[0], &ready, 1) < 0 && errno == EINTR) {}
        if (!activationToken.empty()) {
            setenv("XDG_ACTIVATION_TOKEN", activationToken.c_str(), 1);
            setenv("DESKTOP_STARTUP_ID", activationToken.c_str(), 1);
        } else {
            unsetenv("XDG_ACTIVATION_TOKEN");
            unsetenv("DESKTOP_STARTUP_ID");
        }
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (!gDebugEnabled) {
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
            }
            if (devnull > 2) close(devnull);
        }
        execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    close(report[1]);
    if (pid > 0) {
        pid_t started = 0;
        if (read(report[0], &started, sizeof(started)) == sizeof(started))
            MoveToOwnScope(started, command.substr(0, command.find(' ')), true);
        if (write(go[1], "g", 1) != 1) DebugLog("run: the command is gone\n");
        int status = 0;
        waitpid(pid, &status, 0);
    }
    close(report[0]);
    close(go[0]);
    close(go[1]);
}

static std::string ShellQuote(const std::string& s) {
    char* q = g_shell_quote(s.c_str());
    std::string r(q);
    g_free(q);
    return r;
}

static bool DesktopIs(const char* name) {
    const char* cur = g_getenv("XDG_CURRENT_DESKTOP");
    if (cur == nullptr) return false;
    std::string lower = ToLower(cur);
    return lower.find(ToLower(name)) != std::string::npos;
}

// =========================================================================
// PANGO / CAIRO TEXT RASTERIZATION
// =========================================================================
// Replaces BFont + BView::DrawString into an offscreen BBitmap. Sizes are
// treated as pixels (like be_plain_font sizes), not points.
struct RGBA {
    double r = 0, g = 0, b = 0, a = 1;
};

// The user's accent color (Settings > Selector Color) and the shades the bevel,
// hover rings and readable text are worked out from it.
static RGBA AccentColor(double alpha = 1.0) {
    if (gSettings.accentFollowWallpaper && DockWallpaper::sHaveAccent)
        return RGBA{DockWallpaper::sAccent.red / 255.0, DockWallpaper::sAccent.green / 255.0,
            DockWallpaper::sAccent.blue / 255.0, alpha};
    return RGBA{gSettings.accentColor[0] / 255.0, gSettings.accentColor[1] / 255.0, gSettings.accentColor[2] / 255.0,
        alpha};
}
static RGBA AccentLight() {   // toward white
    RGBA c = AccentColor();
    return RGBA{c.r + (1 - c.r) * 0.35, c.g + (1 - c.g) * 0.35, c.b + (1 - c.b) * 0.35, 1};
}
static RGBA AccentDark() {    // toward black
    RGBA c = AccentColor();
    return RGBA{c.r * 0.62, c.g * 0.62, c.b * 0.62, 1};
}
static RGBA AccentOutline() {  // the one pixel outline round the menu selector
    RGBA c = AccentColor();
    return RGBA{c.r * 0.28, c.g * 0.28, c.b * 0.28, 1};
}
static RGBA AccentTextColor() {   // white on dark accents, near-black on light ones
    RGBA c = AccentColor();
    double lum = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
    return lum > 0.62 ? RGBA{20 / 255.0, 22 / 255.0, 28 / 255.0, 1} : RGBA{1, 1, 1, 1};
}
static void SetAccent(cairo_t* cr, double alpha = 1.0) {
    RGBA c = AccentColor(alpha);
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

static PangoLayout* MakeLayout(cairo_t* cr, const std::string& text, double pixelSize, bool bold) {
    PangoLayout* layout = pango_cairo_create_layout(cr);
    PangoFontDescription* desc = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(desc, pixelSize * PANGO_SCALE);
    if (bold) pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);
    pango_layout_set_text(layout, text.c_str(), -1);
    return layout;
}

// Measures text in logical pixels without needing a real target surface.
static void MeasureText(const std::string& text, double pixelSize, bool bold, double* outW, double* outH) {
    static cairo_surface_t* scratch = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t* cr = cairo_create(scratch);
    PangoLayout* layout = MakeLayout(cr, text, pixelSize, bold);
    int w = 0, h = 0;
    pango_layout_get_pixel_size(layout, &w, &h);
    g_object_unref(layout);
    cairo_destroy(cr);
    if (outW) *outW = w;
    if (outH) *outH = h;
}

// Draws text with its top-left at (x, y), optionally ellipsized to maxWidth.
static void DrawText(cairo_t* cr, const std::string& text, double x, double y, double pixelSize, bool bold,
    RGBA color, double maxWidth = -1.0, bool center = false) {
    PangoLayout* layout = MakeLayout(cr, text, pixelSize, bold);
    if (maxWidth > 0) {
        pango_layout_set_width(layout, static_cast<int>(maxWidth * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        if (center) pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    }
    cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}

static void RoundedRectPath(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min(r, std::min(w, h) / 2.0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

// A premultiplied ARGB32 image plus its logical (unscaled) size -- what gets
// uploaded as a GL texture for the dock, or painted directly by cairo panels.
struct Image {
    cairo_surface_t* surface = nullptr; // device pixels
    double logicalW = 0, logicalH = 0;
};

static void FreeImage(Image& img) {
    if (img.surface) cairo_surface_destroy(img.surface);
    img.surface = nullptr;
}

// RenderTextToTexture() equivalent: plain text, transparent background.
static Image RenderTextImage(const std::string& text, double pixelSize, bool bold, RGBA color, double scale,
    double padX = 3.0, double padY = 2.0) {
    double tw = 0, th = 0;
    MeasureText(text, pixelSize, bold, &tw, &th);
    Image img;
    img.logicalW = std::ceil(tw + padX * 2);
    img.logicalH = std::ceil(th + padY * 2);
    int pw = std::max(1, static_cast<int>(std::ceil(img.logicalW * scale)));
    int ph = std::max(1, static_cast<int>(std::ceil(img.logicalH * scale)));
    img.surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    cairo_t* cr = cairo_create(img.surface);
    cairo_scale(cr, scale, scale);
    DrawText(cr, text, padX, padY, pixelSize, bold, color);
    cairo_destroy(cr);
    cairo_surface_flush(img.surface);
    return img;
}

// RenderWhiteTextToTexture() equivalent: bold white text on a dark rounded
// capsule (hover titles, the clock's date tooltip).
static Image RenderCapsuleTextImage(const std::string& text, double pixelSize, double scale) {
    double tw = 0, th = 0;
    MeasureText(text, pixelSize, true, &tw, &th);
    Image img;
    // a pill, with fully rounded ends (as on Haiku), so the text starts half a height in
    img.logicalH = std::ceil(th + 10.0);
    img.logicalW = std::ceil(tw + img.logicalH);
    int pw = std::max(1, static_cast<int>(std::ceil(img.logicalW * scale)));
    int ph = std::max(1, static_cast<int>(std::ceil(img.logicalH * scale)));
    img.surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    cairo_t* cr = cairo_create(img.surface);
    cairo_scale(cr, scale, scale);
    RoundedRectPath(cr, 0, 0, img.logicalW, img.logicalH, img.logicalH / 2.0);
    cairo_set_source_rgba(cr, 15 / 255.0, 15 / 255.0, 15 / 255.0, 190 / 255.0);
    cairo_fill(cr);
    DrawText(cr, text, img.logicalH / 2.0, 5.0, pixelSize, true, RGBA{1, 1, 1, 1});
    cairo_destroy(cr);
    cairo_surface_flush(img.surface);
    return img;
}

// =========================================================================
// FREEDESKTOP ICON THEME LOOKUP
// =========================================================================
// Replaces BNodeInfo::GetTrackerIcon() / BEOS:ICON vector icons. Implements
// the icon theme spec's lookup: the user's theme, its Inherits chain, then
// hicolor, then /usr/share/pixmaps, picking the directory whose size is
// closest to what's requested. SVGs are rasterized with librsvg at exactly the
// requested pixel size, so dock icons stay sharp through the hover zoom.

// Tiny, forgiving INI reader: KDE's kdeglobals uses syntax GKeyFile rejects.
static std::map<std::string, std::map<std::string, std::string>> ReadIni(const std::string& path) {
    std::map<std::string, std::map<std::string, std::string>> result;
    std::string contents = ReadFile(path);
    std::string group;
    size_t pos = 0;
    while (pos < contents.size()) {
        size_t eol = contents.find('\n', pos);
        if (eol == std::string::npos) eol = contents.size();
        std::string line = Trim(contents.substr(pos, eol - pos));
        pos = eol + 1;
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            group = line.substr(1, line.size() - 2);
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(line.substr(0, eq));
        size_t bracket = key.find("[$");
        if (bracket != std::string::npos) key = key.substr(0, bracket);
        result[group][key] = Trim(line.substr(eq + 1));
    }
    return result;
}

static std::vector<std::string> SplitList(const std::string& s, char sep = ',') {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t end = s.find(sep, start);
        if (end == std::string::npos) end = s.size();
        std::string part = Trim(s.substr(start, end - start));
        if (!part.empty()) out.push_back(part);
        start = end + 1;
    }
    return out;
}

// The freedesktop themes hDesktop writes for the icon theme chosen in its settings (see SnakeIcons below).
static const char* const kMadeThemePrefix = "hDesktop-";

static std::string MadeThemeName(const std::string& theme) {
    std::string name = kMadeThemePrefix;
    for (char c : theme) name += (g_ascii_isalnum(c) || c == '.' || c == '-') ? c : '_';
    return name;
}

static std::string MadeThemeFolder(const std::string& theme) {
    return std::string(g_get_user_data_dir()) + "/icons/" + MadeThemeName(theme);
}

// The icon theme the desktop is set to; empty when none says.
static std::string DesktopIconThemeName() {
    std::string configHome = g_get_user_config_dir();
    auto fromKde = [&]() -> std::string {
        auto ini = ReadIni(configHome + "/kdeglobals");
        auto g = ini.find("Icons");
        if (g != ini.end()) {
            auto k = g->second.find("Theme");
            if (k != g->second.end() && !k->second.empty()) return k->second;
        }
        return std::string();
    };
    auto fromGtk = [&]() -> std::string {
        for (const char* file : {"/gtk-4.0/settings.ini", "/gtk-3.0/settings.ini"}) {
            auto ini = ReadIni(configHome + file);
            auto g = ini.find("Settings");
            if (g != ini.end()) {
                auto k = g->second.find("gtk-icon-theme-name");
                if (k != g->second.end() && !k->second.empty()) return k->second;
            }
        }
        GSettingsSchemaSource* src = g_settings_schema_source_get_default();
        GSettingsSchema* schema = src ? g_settings_schema_source_lookup(src, "org.gnome.desktop.interface", TRUE) : nullptr;
        if (schema != nullptr) {
            std::string name;
            if (g_settings_schema_has_key(schema, "icon-theme")) {
                GSettings* gs = g_settings_new("org.gnome.desktop.interface");
                char* v = g_settings_get_string(gs, "icon-theme");
                if (v) { name = v; g_free(v); }
                g_object_unref(gs);
            }
            g_settings_schema_unref(schema);
            return name;
        }
        return std::string();
    };

    // (Plasma writes no name while its own theme is in use)
    if (DesktopIs("KDE")) {
        const std::string name = fromKde();
        return name.empty() ? "breeze" : name;
    }
    const std::string name = fromGtk();
    return name.empty() ? fromKde() : name;
}

class IconTheme {
public:
    IconTheme() {
        std::string dataHome = g_get_user_data_dir();
        fBaseDirs.push_back(dataHome + "/icons");
        fBaseDirs.push_back(HomeDir() + "/.icons");
        for (const char* const* d = g_get_system_data_dirs(); d && *d; ++d) {
            fBaseDirs.push_back(std::string(*d) + "/icons");
        }
        fPixmapDirs.push_back("/usr/share/pixmaps");
        fThemeName = DetectThemeName();
        DebugLog("icon theme: %s\n", fThemeName.c_str());
    }

    const std::string& ThemeName() const { return fThemeName; }

    // Extra directory to search first (StatusNotifierItem's IconThemePath).
    std::string LookupPath(const std::string& name, int size, const std::string& extraDir = std::string()) {
        if (name.empty()) return std::string();
        if (name[0] == '/') return FileExists(name) ? name : std::string();

        std::string key = name + "@" + std::to_string(size) + "@" + extraDir;
        auto cached = fCache.find(key);
        if (cached != fCache.end()) return cached->second;

        std::string found;
        if (!extraDir.empty()) found = FindInFlatDir(extraDir, name, true);
        if (found.empty()) found = FindInThemes(name, size);
        if (found.empty()) {
            for (const auto& dir : fPixmapDirs) {
                found = FindInFlatDir(dir, name, false);
                if (!found.empty()) break;
            }
        }
        fCache[key] = found;
        return found;
    }

    // Loads a themed icon name or an absolute path into a square image of
    // pxSize device pixels. Falls back through the spec's "-" generic names
    // ("user-trash-full" -> "user-trash"). Returns nullptr when nothing matches.
    cairo_surface_t* Load(const std::string& name, int pxSize, const std::string& extraDir = std::string()) {
        std::string candidate = name;
        while (!candidate.empty()) {
            std::string path = LookupPath(candidate, pxSize, extraDir);
            if (!path.empty()) {
                cairo_surface_t* s = LoadFile(path, pxSize);
                if (s) return s;
            }
            size_t dash = candidate.rfind('-');
            if (dash == std::string::npos || candidate[0] == '/') break;
            candidate = candidate.substr(0, dash);
        }
        return nullptr;
    }

    // Rasterizes an image file into a centered, aspect-preserving square.
    static cairo_surface_t* LoadFile(const std::string& path, int pxSize) {
        if (pxSize <= 0) return nullptr;
        std::string lower = ToLower(path);
        cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pxSize, pxSize);
        cairo_t* cr = cairo_create(out);
        bool ok = false;

        if (g_str_has_suffix(lower.c_str(), ".svg") || g_str_has_suffix(lower.c_str(), ".svgz")) {
            GError* err = nullptr;
            RsvgHandle* handle = rsvg_handle_new_from_file(path.c_str(), &err);
            if (handle != nullptr) {
                RsvgRectangle viewport = {0, 0, static_cast<double>(pxSize), static_cast<double>(pxSize)};
                ok = rsvg_handle_render_document(handle, cr, &viewport, nullptr);
                g_object_unref(handle);
            }
            g_clear_error(&err);
        } else if (g_str_has_suffix(lower.c_str(), ".png")) {
            cairo_surface_t* png = cairo_image_surface_create_from_png(path.c_str());
            if (cairo_surface_status(png) == CAIRO_STATUS_SUCCESS) {
                PaintScaled(cr, png, pxSize);
                ok = true;
            }
            cairo_surface_destroy(png);
        } else {
            // Anything else (xpm, jpg, ...) goes through gdk-pixbuf, which
            // librsvg already pulls in.
            ok = LoadWithPixbuf(cr, path, pxSize);
        }

        cairo_destroy(cr);
        if (!ok) {
            cairo_surface_destroy(out);
            return nullptr;
        }
        cairo_surface_flush(out);
        return out;
    }

    static void PaintScaled(cairo_t* cr, cairo_surface_t* src, int pxSize) {
        int w = cairo_image_surface_get_width(src);
        int h = cairo_image_surface_get_height(src);
        if (w <= 0 || h <= 0) return;
        double s = std::min(static_cast<double>(pxSize) / w, static_cast<double>(pxSize) / h);
        cairo_save(cr);
        cairo_translate(cr, (pxSize - w * s) / 2.0, (pxSize - h * s) / 2.0);
        cairo_scale(cr, s, s);
        cairo_set_source_surface(cr, src, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
        cairo_paint(cr);
        cairo_restore(cr);
    }

private:
    struct ThemeDir {
        std::string subdir;
        int size = 48, scale = 1, minSize = 48, maxSize = 48, threshold = 2;
        enum { kFixed, kScalable, kThreshold } type = kThreshold;
    };
    struct Theme {
        bool valid = false;
        std::vector<std::string> roots;     // every base dir that has this theme
        std::vector<std::string> inherits;
        std::vector<ThemeDir> dirs;
    };

    static bool LoadWithPixbuf(cairo_t* cr, const std::string& path, int pxSize);

    std::string DetectThemeName() {
        if (const char* env = g_getenv("HDESKTOP_ICON_THEME")) return env;
        if (!gSettings.snakeTheme.empty() && GetTheme(MadeThemeName(gSettings.snakeTheme)).valid)
            return MadeThemeName(gSettings.snakeTheme);
        if (!gSettings.iconTheme.empty()) return gSettings.iconTheme;
        const std::string name = DesktopIconThemeName();
        if (name.empty() || !GetTheme(name).valid) {
            for (const char* fallback : {"breeze", "Papirus", "Adwaita", "hicolor"}) {
                if (GetTheme(fallback).valid) return fallback;
            }
            return "hicolor";
        }
        return name;
    }

    Theme& GetTheme(const std::string& name) {
        auto it = fThemes.find(name);
        if (it != fThemes.end()) return it->second;
        Theme& theme = fThemes[name];
        std::string indexPath;
        for (const auto& base : fBaseDirs) {
            std::string root = base + "/" + name;
            if (!IsDirectory(root)) continue;
            theme.roots.push_back(root);
            if (indexPath.empty() && FileExists(root + "/index.theme")) indexPath = root + "/index.theme";
        }
        if (indexPath.empty()) return theme;
        auto ini = ReadIni(indexPath);
        auto& main = ini["Icon Theme"];
        theme.inherits = SplitList(main["Inherits"]);
        std::vector<std::string> subdirs = SplitList(main["Directories"]);
        for (const auto& extra : SplitList(main["ScaledDirectories"])) subdirs.push_back(extra);
        for (const auto& sub : subdirs) {
            auto g = ini.find(sub);
            if (g == ini.end()) continue;
            ThemeDir d;
            d.subdir = sub;
            auto get = [&](const char* k, int def) {
                auto kv = g->second.find(k);
                return (kv == g->second.end()) ? def : atoi(kv->second.c_str());
            };
            d.size = get("Size", 48);
            d.scale = get("Scale", 1);
            d.minSize = get("MinSize", d.size);
            d.maxSize = get("MaxSize", d.size);
            d.threshold = get("Threshold", 2);
            auto t = g->second.find("Type");
            std::string type = (t == g->second.end()) ? "Threshold" : t->second;
            if (type == "Fixed") d.type = ThemeDir::kFixed;
            else if (type == "Scalable") d.type = ThemeDir::kScalable;
            else d.type = ThemeDir::kThreshold;
            theme.dirs.push_back(d);
        }
        theme.valid = true;
        return theme;
    }

    static int SizeDistance(const ThemeDir& d, int size) {
        int dirSize = d.size * d.scale;
        switch (d.type) {
            case ThemeDir::kFixed:
                return std::abs(dirSize - size);
            case ThemeDir::kScalable:
                if (size < d.minSize * d.scale) return d.minSize * d.scale - size;
                if (size > d.maxSize * d.scale) return size - d.maxSize * d.scale;
                return 0;
            case ThemeDir::kThreshold:
            default:
                if (size < (d.size - d.threshold) * d.scale) return (d.size - d.threshold) * d.scale - size;
                if (size > (d.size + d.threshold) * d.scale) return size - (d.size + d.threshold) * d.scale;
                return 0;
        }
    }

    std::string FindInTheme(const std::string& themeName, const std::string& icon, int size) {
        Theme& theme = GetTheme(themeName);
        if (!theme.valid) return std::string();
        std::string best;
        int bestDistance = 1 << 30;
        bool bestIsSvg = false;
        for (const auto& d : theme.dirs) {
            int distance = SizeDistance(d, size);
            // Only look at a directory if it could beat what we already have;
            // a bitmap that has to be scaled *up* is penalized so a scalable
            // SVG wins over a blurry small PNG.
            if (distance > bestDistance) continue;
            for (const auto& root : theme.roots) {
                for (const char* ext : {".svg", ".png", ".xpm"}) {
                    std::string path = root + "/" + d.subdir + "/" + icon + ext;
                    if (!FileExists(path)) continue;
                    bool isSvg = (ext[1] == 's');
                    int penalized = distance;
                    if (!isSvg && d.type != ThemeDir::kScalable && d.size * d.scale < size) penalized += 1;
                    if (penalized < bestDistance || (penalized == bestDistance && isSvg && !bestIsSvg)) {
                        best = path;
                        bestDistance = penalized;
                        bestIsSvg = isSvg;
                    }
                    break;
                }
            }
            if (bestDistance == 0 && bestIsSvg) return best;
        }
        return best;
    }

    std::string FindInThemes(const std::string& icon, int size) {
        std::vector<std::string> order;
        std::set<std::string> seen;
        std::function<void(const std::string&)> walk = [&](const std::string& name) {
            if (seen.count(name)) return;
            seen.insert(name);
            order.push_back(name);
            for (const auto& parent : GetTheme(name).inherits) walk(parent);
        };
        walk(fThemeName);
        // Breeze and Adwaita hold most generic names the others inherit from.
        for (const char* extra : {"breeze", "Adwaita", "hicolor"}) walk(extra);
        for (const auto& name : order) {
            std::string found = FindInTheme(name, icon, size);
            if (!found.empty()) return found;
        }
        // Many themes now ship status/panel icons only as "-symbolic".
        if (!g_str_has_suffix(icon.c_str(), "-symbolic")) {
            for (const auto& name : order) {
                std::string found = FindInTheme(name, icon + "-symbolic", size);
                if (!found.empty()) return found;
            }
        }
        // Last resort: any other installed theme that happens to have it
        // (tray apps often assume the icon exists everywhere).
        for (const auto& base : fBaseDirs) {
            DIR* d = opendir(base.c_str());
            if (d == nullptr) continue;
            std::vector<std::string> themes;
            while (struct dirent* e = readdir(d)) {
                if (e->d_name[0] != '.' && !seen.count(e->d_name)
                    && strncmp(e->d_name, kMadeThemePrefix, strlen(kMadeThemePrefix)) != 0) themes.push_back(e->d_name);
            }
            closedir(d);
            for (const auto& name : themes) {
                seen.insert(name);
                std::string found = FindInTheme(name, icon, size);
                if (!found.empty()) return found;
            }
        }
        return std::string();
    }

    static std::string FindInFlatDir(const std::string& dir, const std::string& icon, bool recurseOneLevel) {
        for (const char* ext : {".svg", ".png", ".xpm"}) {
            std::string p = dir + "/" + icon + ext;
            if (FileExists(p)) return p;
        }
        if (recurseOneLevel) {
            // IconThemePath usually points at a whole mini theme (hicolor/NNxNN/apps).
            DIR* d = opendir(dir.c_str());
            if (d == nullptr) return std::string();
            std::string found;
            std::vector<std::string> subdirs;
            while (struct dirent* e = readdir(d)) {
                if (e->d_name[0] == '.') continue;
                subdirs.push_back(dir + "/" + e->d_name);
            }
            closedir(d);
            for (const auto& sub : subdirs) {
                for (const char* mid : {"", "/apps", "/status", "/panel"}) {
                    for (const char* ext : {".svg", ".png"}) {
                        std::string p = sub + mid + "/" + icon + ext;
                        if (FileExists(p)) return p;
                    }
                }
                DIR* d2 = opendir(sub.c_str());
                if (d2 == nullptr) continue;
                std::vector<std::string> subsub;
                while (struct dirent* e = readdir(d2)) {
                    if (e->d_name[0] == '.') continue;
                    subsub.push_back(sub + "/" + e->d_name);
                }
                closedir(d2);
                for (const auto& ss : subsub) {
                    for (const char* mid : {"", "/apps", "/status", "/panel"}) {
                        for (const char* ext : {".svg", ".png"}) {
                            std::string p = ss + mid + "/" + icon + ext;
                            if (FileExists(p)) return p;
                        }
                    }
                }
            }
        }
        return std::string();
    }

    std::vector<std::string> fBaseDirs;
    std::vector<std::string> fPixmapDirs;
    std::string fThemeName;
    std::map<std::string, Theme> fThemes;
    std::unordered_map<std::string, std::string> fCache;
};

bool IconTheme::LoadWithPixbuf(cairo_t* cr, const std::string& path, int pxSize) {
    GError* err = nullptr;
    GdkPixbuf* pb = gdk_pixbuf_new_from_file_at_scale(path.c_str(), pxSize, pxSize, TRUE, &err);
    if (pb == nullptr) {
        g_clear_error(&err);
        return false;
    }
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    int stride = gdk_pixbuf_get_rowstride(pb), n = gdk_pixbuf_get_n_channels(pb);
    bool alpha = gdk_pixbuf_get_has_alpha(pb);
    const guchar* px = gdk_pixbuf_get_pixels(pb);
    cairo_surface_t* img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    unsigned char* dst = cairo_image_surface_get_data(img);
    int dstStride = cairo_image_surface_get_stride(img);
    for (int y = 0; y < h; ++y) {
        const guchar* s = px + y * stride;
        uint32_t* d = reinterpret_cast<uint32_t*>(dst + y * dstStride);
        for (int x = 0; x < w; ++x) {
            uint32_t r = s[0], g = s[1], b = s[2], a = alpha ? s[3] : 255;
            r = r * a / 255; g = g * a / 255; b = b * a / 255;
            d[x] = (a << 24) | (r << 16) | (g << 8) | b;
            s += n;
        }
    }
    cairo_surface_mark_dirty(img);
    PaintScaled(cr, img, pxSize);
    cairo_surface_destroy(img);
    g_object_unref(pb);
    return true;
}

static IconTheme* gIconTheme = nullptr;
static std::string gThemeTrackerPicture;   // the chosen icon theme's picture for Tracker, if it has one

// =========================================================================
// BUILT-IN TRACKER ICON
// =========================================================================
// Haiku's Tracker icon (linux/Tracker.svg, exported from Icon-O-Matic), compiled
// into the binary so the Tracker taskbar icon looks the same whatever the
// icon theme. The Makefile turns the SVG into the kTrackerSvg byte array.
#include "tracker-icon.h"

// Rasterizes in-memory SVG data into a px x px surface (nullptr on failure).
static cairo_surface_t* RenderSvgData(const unsigned char* data, size_t size, int px) {
    if (px <= 0) return nullptr;
    GError* err = nullptr;
    RsvgHandle* handle = rsvg_handle_new_from_data(data, size, &err);
    g_clear_error(&err);
    if (handle == nullptr) return nullptr;
    cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
    cairo_t* cr = cairo_create(out);
    RsvgRectangle viewport = {0, 0, static_cast<double>(px), static_cast<double>(px)};
    bool ok = rsvg_handle_render_document(handle, cr, &viewport, &err);
    g_clear_error(&err);
    cairo_destroy(cr);
    g_object_unref(handle);
    if (!ok) {
        cairo_surface_destroy(out);
        return nullptr;
    }
    cairo_surface_flush(out);
    return out;
}

// Draws a generic "application" placeholder so an app without any icon still
// gets a visible, clickable dock tile.
static cairo_surface_t* MakePlaceholderIcon(int pxSize, const std::string& label) {
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pxSize, pxSize);
    cairo_t* cr = cairo_create(s);
    double m = pxSize * 0.08;
    RoundedRectPath(cr, m, m, pxSize - 2 * m, pxSize - 2 * m, pxSize * 0.18);
    cairo_pattern_t* grad = cairo_pattern_create_linear(0, 0, 0, pxSize);
    cairo_pattern_add_color_stop_rgb(grad, 0, 0.45, 0.50, 0.62);
    cairo_pattern_add_color_stop_rgb(grad, 1, 0.24, 0.27, 0.36);
    cairo_set_source(cr, grad);
    cairo_fill(cr);
    cairo_pattern_destroy(grad);
    std::string letter = label.empty() ? "?" : label.substr(0, 1);
    for (auto& c : letter) c = static_cast<char>(g_ascii_toupper(c));
    double tw = 0, th = 0;
    MeasureText(letter, pxSize * 0.5, true, &tw, &th);
    DrawText(cr, letter, (pxSize - tw) / 2.0, (pxSize - th) / 2.0, pxSize * 0.5, true, RGBA{1, 1, 1, 0.95});
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

// =========================================================================
// DESKTOP APPLICATIONS (.desktop files)
// =========================================================================
// Replaces be_roster / app signatures. Wayland tells us each window's app_id;
// this maps that back to a .desktop file for the icon, name and launch
// command, trying the same heuristics other docks use because app_ids in the
// wild are inconsistent ("firefox" vs "org.mozilla.firefox", "Code" vs
// "code-oss", StartupWMClass, ...).
struct AppEntry {
    std::string id;          // desktop file id ("org.kde.dolphin.desktop")
    std::string name;
    std::string iconName;    // themed name or absolute path
    std::string path;        // .desktop file path
    std::string executable;
    std::string wmClass;
    bool show = true;        // NoDisplay/Hidden/OnlyShowIn aware
    bool isFileManager = false;
    GDesktopAppInfo* info = nullptr;
};

class AppDatabase {
public:
    AppDatabase() { Reload(); }
    ~AppDatabase() { Clear(); }

    void Reload() {
        Clear();
        GList* all = g_app_info_get_all();
        for (GList* l = all; l != nullptr; l = l->next) {
            GAppInfo* ai = G_APP_INFO(l->data);
            if (!G_IS_DESKTOP_APP_INFO(ai)) continue;
            GDesktopAppInfo* dai = G_DESKTOP_APP_INFO(ai);
            auto entry = std::make_unique<AppEntry>();
            entry->info = G_DESKTOP_APP_INFO(g_object_ref(dai));
            const char* id = g_app_info_get_id(ai);
            entry->id = id ? id : "";
            const char* name = g_app_info_get_name(ai);
            entry->name = name ? name : entry->id;
            const char* fn = g_desktop_app_info_get_filename(dai);
            entry->path = fn ? fn : "";
            const char* exe = g_app_info_get_executable(ai);
            entry->executable = exe ? exe : "";
            const char* wm = g_desktop_app_info_get_startup_wm_class(dai);
            entry->wmClass = wm ? wm : "";
            entry->show = g_app_info_should_show(ai);
            const char* cats = g_desktop_app_info_get_categories(dai);
            entry->isFileManager = cats && strstr(cats, "FileManager") != nullptr;
            entry->iconName = IconNameFor(g_app_info_get_icon(ai));
            fById[ToLower(entry->id)] = entry.get();
            fEntries.push_back(std::move(entry));
        }
        g_list_free_full(all, g_object_unref);
        fResolveCache.clear();
    }

    static std::string IconNameFor(GIcon* icon) {
        if (icon == nullptr) return std::string();
        if (G_IS_THEMED_ICON(icon)) {
            const char* const* names = g_themed_icon_get_names(G_THEMED_ICON(icon));
            if (names && names[0]) return names[0];
        } else if (G_IS_FILE_ICON(icon)) {
            GFile* f = g_file_icon_get_file(G_FILE_ICON(icon));
            char* p = g_file_get_path(f);
            std::string r = p ? p : "";
            g_free(p);
            return r;
        }
        return std::string();
    }

    const std::vector<std::unique_ptr<AppEntry>>& Entries() const { return fEntries; }

    AppEntry* ById(const std::string& id) {
        auto it = fById.find(ToLower(id));
        return it == fById.end() ? nullptr : it->second;
    }

    // app_id (Wayland) -> desktop entry, or nullptr.
    AppEntry* Resolve(const std::string& appId) {
        if (appId.empty()) return nullptr;
        auto cached = fResolveCache.find(appId);
        if (cached != fResolveCache.end()) return cached->second;
        AppEntry* found = ResolveUncached(appId);
        fResolveCache[appId] = found;
        return found;
    }

    // A process's executable -> desktop entry (tray/CPU menu icons).
    AppEntry* ResolveExecutable(const std::string& exeBase) {
        std::string lower = ToLower(exeBase);
        for (const auto& e : fEntries) {
            if (!e->executable.empty() && ToLower(Basename(e->executable)) == lower) return e.get();
        }
        return Resolve(exeBase);
    }

    static std::string Basename(const std::string& p) {
        size_t slash = p.rfind('/');
        return slash == std::string::npos ? p : p.substr(slash + 1);
    }

private:
    AppEntry* ResolveUncached(const std::string& appId) {
        std::string lower = ToLower(appId);
        // 1. exact desktop id, as the xdg-shell spec intends
        if (AppEntry* e = ById(lower + ".desktop")) return e;
        // 2. StartupWMClass
        for (const auto& e : fEntries) {
            if (!e->wmClass.empty() && ToLower(e->wmClass) == lower) return e.get();
        }
        // 3. last reverse-DNS component of the desktop id ("org.mozilla.firefox" <-> "firefox")
        std::string lastComponent = lower;
        size_t dot = lastComponent.rfind('.');
        if (dot != std::string::npos) lastComponent = lastComponent.substr(dot + 1);
        for (const auto& e : fEntries) {
            std::string id = ToLower(e->id);
            if (g_str_has_suffix(id.c_str(), ".desktop")) id.resize(id.size() - 8);
            std::string idLast = id;
            size_t d = idLast.rfind('.');
            if (d != std::string::npos) idLast = idLast.substr(d + 1);
            if (id == lower || idLast == lower || idLast == lastComponent) return e.get();
        }
        // 4. executable name
        for (const auto& e : fEntries) {
            if (!e->executable.empty()) {
                std::string exe = ToLower(Basename(e->executable));
                if (exe == lower || exe == lastComponent) return e.get();
            }
        }
        // 5. display name
        for (const auto& e : fEntries) {
            if (ToLower(e->name) == lower) return e.get();
        }
        // 6. GIO's own fuzzy search as a last resort
        gchar*** results = g_desktop_app_info_search(appId.c_str());
        AppEntry* best = nullptr;
        if (results != nullptr) {
            if (results[0] && results[0][0]) best = ById(results[0][0]);
            for (gchar*** r = results; *r; ++r) g_strfreev(*r);
            g_free(results);
        }
        return best;
    }

    void Clear() {
        for (auto& e : fEntries) {
            if (e->info) g_object_unref(e->info);
        }
        fEntries.clear();
        fById.clear();
        fResolveCache.clear();
    }

    std::vector<std::unique_ptr<AppEntry>> fEntries;
    std::unordered_map<std::string, AppEntry*> fById;
    std::unordered_map<std::string, AppEntry*> fResolveCache;
};

static AppDatabase* gApps = nullptr;

// ---- Launchers for programs without one ------------------------------------
// A program run by hand (a Windows program under Wine, an unpacked download) has no .desktop file, and the dock can only
// keep what has one. So docking it writes a launcher from the running process: its command line, its folder and, for a
// Windows program, the Wine prefix and the program's own icon.
static const char* const kOwnLauncherPrefix = "hdesktop-docked-";

struct RunningProgram {
    pid_t pid = 0;
    std::vector<std::string> arguments;
    std::string executable;    // /proc/<pid>/exe
    std::string folder;        // working directory
    std::string winePrefix, appImage;
    bool wine = false;
};

static std::string ProcLink(pid_t pid, const char* what) {
    char path[64], target[4096];
    snprintf(path, sizeof(path), "/proc/%d/%s", static_cast<int>(pid), what);
    const ssize_t length = readlink(path, target, sizeof(target) - 1);
    if (length <= 0) return std::string();
    std::string result(target, length);
    const size_t gone = result.rfind(" (deleted)");     // (the program was updated while it ran)
    if (gone != std::string::npos && gone + 10 == result.size()) result.resize(gone);
    return result;
}

static std::vector<std::string> ProcList(pid_t pid, const char* what) {
    std::vector<std::string> parts;
    gchar* data = nullptr;
    gsize length = 0;
    const std::string path = "/proc/" + std::to_string(pid) + "/" + what;
    if (!g_file_get_contents(path.c_str(), &data, &length, nullptr)) return parts;
    for (gsize at = 0; at < length; ) {
        const gsize size = strnlen(data + at, length - at);
        parts.emplace_back(data + at, size);
        at += size + 1;
    }
    g_free(data);
    while (!parts.empty() && parts.back().empty()) parts.pop_back();   // (some programs pad their command line)
    return parts;
}

static bool IsWindowsPath(const std::string& s) {
    return s.size() > 3 && g_ascii_isalpha(s[0]) && s[1] == ':' && (s[2] == '\\' || s[2] == '/');
}

static bool ReadRunningProgram(pid_t pid, RunningProgram& program) {
    program = RunningProgram();
    program.pid = pid;
    program.arguments = ProcList(pid, "cmdline");
    program.executable = ProcLink(pid, "exe");
    program.folder = ProcLink(pid, "cwd");
    if (pid <= 0 || program.arguments.empty() || program.executable.empty()) return false;
    for (const std::string& entry : ProcList(pid, "environ")) {
        if (entry.compare(0, 11, "WINEPREFIX=") == 0) program.winePrefix = entry.substr(11);
        else if (entry.compare(0, 9, "APPIMAGE=") == 0) program.appImage = entry.substr(9);
    }
    program.wine = IsWindowsPath(program.arguments[0]);
    return true;
}

// The process of a window: the compositor tells (KWin), or it is looked for by the name the window goes by.
static bool ProgramOfWindow(uint32_t pid, const std::string& appId, RunningProgram& program) {
    if (appId.empty()) return false;
    if (pid != 0) return pid != static_cast<uint32_t>(getpid()) && ReadRunningProgram(pid, program);
    const std::string wanted = ToLower(appId);
    DIR* proc = opendir("/proc");
    if (proc == nullptr) return false;
    bool found = false;
    while (dirent* e = readdir(proc)) {
        const pid_t candidate = atoi(e->d_name);
        if (candidate <= 0 || candidate == getpid()) continue;
        const std::vector<std::string> arguments = ProcList(candidate, "cmdline");
        if (arguments.empty()) continue;
        const size_t slash = arguments[0].find_last_of("/\\");
        if (ToLower(arguments[0].substr(slash == std::string::npos ? 0 : slash + 1)) != wanted) continue;
        found = ReadRunningProgram(candidate, program);
        if (found) break;
    }
    closedir(proc);
    return found;
}

// What to call it: the program's file name, without ".exe" or ".AppImage".
static std::string ProgramName(const RunningProgram& program) {
    std::string name = program.wine ? program.arguments[0]
        : (!program.appImage.empty() ? program.appImage : program.executable);
    const size_t slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    const size_t dot = name.rfind('.');
    if (dot != std::string::npos && dot > 0) {
        const std::string ending = ToLower(name.substr(dot));
        if (ending == ".exe" || ending == ".appimage") name.resize(dot);
    }
    return name;
}

// An argument of a desktop entry's Exec line (the key file's own escaping comes on top, by g_key_file_set_string()).
static std::string ExecArgument(const std::string& argument) {
    std::string quoted = "\"";
    for (char c : argument) {
        if (c == '"' || c == '`' || c == '$' || c == '\\') quoted += '\\';
        if (c == '%') quoted += '%';
        quoted += c;
    }
    return quoted + "\"";
}

// The Unix path of a Windows path, as far as it can be told: Z: is the root, other drives are links in the prefix.
static std::string UnixPathOf(const RunningProgram& program, const std::string& windows) {
    const std::string prefix = program.winePrefix.empty() ? HomeDir() + "/.wine" : program.winePrefix;
    std::string rest = windows.substr(2);
    std::replace(rest.begin(), rest.end(), '\\', '/');
    return prefix + "/dosdevices/" + static_cast<char>(g_ascii_tolower(windows[0])) + ":" + rest;
}

// The largest icon in a Windows program's resources, written as a PNG.
static bool SaveWindowsIcon(const std::string& exe, const std::string& png) {
    GMappedFile* file = g_mapped_file_new(exe.c_str(), FALSE, nullptr);
    if (file == nullptr) return false;
    const uint8_t* data = reinterpret_cast<const uint8_t*>(g_mapped_file_get_contents(file));
    const uint64_t size = g_mapped_file_get_length(file);
    auto fits = [size](uint64_t at, uint64_t count) { return at <= size && count <= size - at; };
    auto word = [&](uint64_t at) -> uint32_t { return fits(at, 2) ? data[at] | (data[at + 1] << 8) : 0; };
    auto dword = [&](uint64_t at) -> uint32_t { return word(at) | (word(at + 2) << 16); };
    std::vector<uint8_t> picture;
    do {
        if (word(0) != 0x5a4d) break;
        const uint64_t pe = dword(0x3c);
        if (dword(pe) != 0x4550) break;
        const uint32_t sections = word(pe + 6), optionalSize = word(pe + 20);
        const uint64_t optional = pe + 24;
        const uint32_t resourceRva = dword(optional + (word(optional) == 0x20b ? 112 : 96) + 2 * 8);
        auto offsetOf = [&](uint32_t rva) -> uint64_t {
            for (uint32_t i = 0; i < sections; ++i) {
                const uint64_t s = optional + optionalSize + i * 40;
                const uint32_t address = dword(s + 12), raw = dword(s + 16);
                if (rva >= address && rva - address < raw) return static_cast<uint64_t>(dword(s + 20)) + (rva - address);
            }
            return 0;
        };
        const uint64_t root = resourceRva ? offsetOf(resourceRva) : 0;
        if (root == 0) break;
        // the entry of a resource directory with this id, or the first one when id < 0
        auto entry = [&](uint64_t directory, int id) -> uint32_t {
            const uint32_t count = word(directory + 12) + word(directory + 14);
            for (uint32_t i = 0; i < count; ++i) {
                const uint64_t e = directory + 16 + i * 8;
                if (!fits(e, 8)) break;
                if (id < 0 || dword(e) == static_cast<uint32_t>(id)) return dword(e + 4);
            }
            return 0;
        };
        // type -> name -> language -> the bytes
        auto resource = [&](int type, int name, uint64_t& at, uint32_t& length) -> bool {
            uint32_t next = entry(root, type);
            if (!(next & 0x80000000u)) return false;
            next = entry(root + (next & 0x7fffffffu), name);
            if (!(next & 0x80000000u)) return false;
            next = entry(root + (next & 0x7fffffffu), -1);
            if (next == 0 || (next & 0x80000000u)) return false;
            at = offsetOf(dword(root + next));
            length = dword(root + next + 4);
            return at != 0 && length != 0 && fits(at, length);
        };
        uint64_t group = 0;
        uint32_t groupLength = 0;
        if (!resource(14, -1, group, groupLength)) break;          // RT_GROUP_ICON, the first: the program's icon
        uint32_t best = 0, bestScore = 0;
        uint64_t bestAt = 0;
        for (uint32_t i = 0; i < word(group + 4) && 6 + (i + 1) * 14 <= groupLength; ++i) {
            const uint64_t e = group + 6 + i * 14;
            const uint32_t width = data[e] ? data[e] : 256, score = width * 64 + word(e + 6);
            if (score > bestScore) { bestScore = score; best = word(e + 12); bestAt = e; }
        }
        uint64_t image = 0;
        uint32_t imageLength = 0;
        if (bestScore == 0 || !resource(3, static_cast<int>(best), image, imageLength)) break;     // RT_ICON
        if (imageLength > 8 && memcmp(data + image, "\x89PNG", 4) == 0) {
            picture.assign(data + image, data + image + imageLength);
        } else {                                                    // a bitmap: give it the header of an .ico file
            const uint8_t header[6] = {0, 0, 1, 0, 1, 0};
            picture.assign(header, header + 6);
            picture.insert(picture.end(), data + bestAt, data + bestAt + 8);
            for (int i = 0; i < 4; ++i) picture.push_back((imageLength >> (8 * i)) & 0xff);
            const uint8_t offset[4] = {22, 0, 0, 0};
            picture.insert(picture.end(), offset, offset + 4);
            picture.insert(picture.end(), data + image, data + image + imageLength);
        }
    } while (false);
    g_mapped_file_unref(file);
    if (picture.empty()) return false;
    GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
    bool good = gdk_pixbuf_loader_write(loader, picture.data(), picture.size(), nullptr);
    good = gdk_pixbuf_loader_close(loader, nullptr) && good;
    GdkPixbuf* pixbuf = good ? gdk_pixbuf_loader_get_pixbuf(loader) : nullptr;
    good = pixbuf != nullptr && gdk_pixbuf_save(pixbuf, png.c_str(), "png", nullptr, nullptr);
    g_object_unref(loader);
    return good;
}

// Steam's windows belong to its web helper, which does nothing when started by itself: what is to be started, named and
// pictured is Steam, which the helper's command line points to.
static bool SteamBehindHelper(RunningProgram& program) {
    if (!program.wine) return false;
    const std::string& helper = program.arguments[0];
    const size_t slash = helper.find_last_of("/\\");
    if (ToLower(helper.substr(slash == std::string::npos ? 0 : slash + 1)) != "steamwebhelper.exe") return false;
    for (const std::string& argument : program.arguments) {
        if (argument.compare(0, 11, "-steampath=") != 0) continue;
        const std::string steam = argument.substr(11);
        if (steam.size() < 3 || steam[1] != ':') return false;
        program.arguments = {steam};
        const std::string exe = UnixPathOf(program, steam);
        program.folder = exe.substr(0, exe.rfind('/'));
        return true;
    }
    return false;
}

// Writes the launcher; returns its desktop file id, or nothing when it could not be written.
static std::string WriteLauncher(const RunningProgram& running, const std::string& appId, const std::string& themedIcon) {
    std::string slug;
    for (unsigned char c : ToLower(appId)) slug += g_ascii_isalnum(c) ? static_cast<char>(c) : '-';
    if (slug.empty()) return std::string();

    RunningProgram program = running;
    const bool steam = SteamBehindHelper(program);
    std::vector<std::string> command;
    const std::string name = steam ? std::string("Steam") : ProgramName(program);
    std::string icon;
    if (program.wine) {
        std::string loader = "wine";
        if (program.executable.compare(0, 5, "/usr/") != 0) {       // a Wine of one's own: the one beside what runs it
            const std::string beside = program.executable.substr(0, program.executable.rfind('/') + 1) + "wine";
            if (g_file_test(beside.c_str(), G_FILE_TEST_IS_EXECUTABLE)) loader = beside;
        }
        if (!program.winePrefix.empty()) command = {"env", "WINEPREFIX=" + program.winePrefix};
        command.push_back(loader);
        command.insert(command.end(), program.arguments.begin(), program.arguments.end());
    } else {
        const bool image = !program.appImage.empty();
        command.push_back(image ? program.appImage : program.executable);
        // (a program that rewrote its command line into one string is started without it)
        const bool rewritten = program.arguments.size() == 1 && program.arguments[0].find(' ') != std::string::npos;
        if (!image && !rewritten) command.insert(command.end(), program.arguments.begin() + 1, program.arguments.end());
    }

    if (program.wine) {
        const std::string folder = std::string(g_get_user_data_dir()) + "/hdesktop/launcher-icons";
        const std::string png = folder + "/" + slug + ".png";
        g_mkdir_with_parents(folder.c_str(), 0755);
        if (SaveWindowsIcon(UnixPathOf(program, program.arguments[0]), png)) icon = png;
    }
    if (icon.empty()) icon = !themedIcon.empty() ? themedIcon : (program.wine ? std::string("wine") : ToLower(name));

    std::string exec;
    for (const std::string& argument : command) exec += (exec.empty() ? "" : " ") + ExecArgument(argument);

    GKeyFile* file = g_key_file_new();
    g_key_file_set_string(file, "Desktop Entry", "Type", "Application");
    g_key_file_set_string(file, "Desktop Entry", "Name", name.c_str());
    g_key_file_set_string(file, "Desktop Entry", "Comment", "Added when it was docked to hDesktop");
    g_key_file_set_string(file, "Desktop Entry", "Exec", exec.c_str());
    if (!program.folder.empty()) g_key_file_set_string(file, "Desktop Entry", "Path", program.folder.c_str());
    g_key_file_set_string(file, "Desktop Entry", "Icon", icon.c_str());
    g_key_file_set_string(file, "Desktop Entry", "StartupWMClass", appId.c_str());
    const std::string applications = std::string(g_get_user_data_dir()) + "/applications";
    g_mkdir_with_parents(applications.c_str(), 0755);
    const std::string id = kOwnLauncherPrefix + slug + ".desktop";
    GError* error = nullptr;
    const bool saved = g_key_file_save_to_file(file, (applications + "/" + id).c_str(), &error);
    if (!saved) WarnLog("could not write a launcher: %s\n", error ? error->message : "?");
    g_clear_error(&error);
    g_key_file_free(file);
    return saved ? id : std::string();
}

// =========================================================================
// WAYLAND CORE
// =========================================================================
class Surface;

struct Output {
    wl_output* output = nullptr;
    uint32_t globalName = 0;
    std::string name;
    int scale = 1;
    int width = 0, height = 0;   // current mode, in pixels
    int x = 0, y = 0;            // position in the compositor's logical space
    int32_t transform = WL_OUTPUT_TRANSFORM_NORMAL;
};

struct WaylandState {
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_compositor* compositor = nullptr;
    uint32_t compositorVersion = 0;
    wl_shm* shm = nullptr;
    wl_seat* seat = nullptr;
    wl_pointer* pointer = nullptr;
    wl_keyboard* keyboard = nullptr;
    xdg_wm_base* wmBase = nullptr;
    zwlr_layer_shell_v1* layerShell = nullptr;
    uint32_t layerShellVersion = 0;
    zwlr_foreign_toplevel_manager_v1* wlrToplevels = nullptr;
    org_kde_plasma_window_management* plasmaWindows = nullptr;
    org_kde_plasma_virtual_desktop_management* plasmaDesktops = nullptr;
    ext_workspace_manager_v1* extWorkspaces = nullptr;
    xdg_activation_v1* activation = nullptr;
    wp_fractional_scale_manager_v1* fractionalScale = nullptr;
    wp_viewporter* viewporter = nullptr;
    zkde_screencast_unstable_v1* screencast = nullptr;   // KWin only: per-window PipeWire streams (previews)
    uint32_t screencastVersion = 0;
    std::vector<std::unique_ptr<Output>> outputs;

    wl_cursor_theme* cursorTheme = nullptr;
    int cursorThemeScale = 0;
    wl_surface* cursorSurface = nullptr;

    uint32_t lastInputSerial = 0;     // last button/key press: for popup grabs and activation tokens
    uint32_t pointerEnterSerial = 0;
    Surface* pointerFocus = nullptr;
    Surface* keyboardFocus = nullptr;
    double pointerX = 0, pointerY = 0;

    xkb_context* xkb = nullptr;
    xkb_keymap* keymap = nullptr;
    xkb_state* xkbState = nullptr;
    int32_t repeatRate = 25, repeatDelay = 600;
    guint repeatTimer = 0;
    uint32_t repeatKey = 0;
};

static WaylandState gWl;
static GMainLoop* gMainLoop = nullptr;

static void QuitApplication() {
    if (gMainLoop) g_main_loop_quit(gMainLoop);
}

// ---- Input target interface ----------------------------------------------
// Every surface we create (dock, popups, panels) registers itself as the
// wl_surface's user data so seat events can be routed straight to it.
class Surface {
public:
    virtual ~Surface() { DestroySurface(); }

    wl_surface* surface = nullptr;
    wp_fractional_scale_v1* fractional = nullptr;
    wp_viewport* viewport = nullptr;
    double scale = 1.0;          // effective device-pixel ratio
    int intScale = 1;            // integer fallback when fractional scaling isn't available
    int preferredIntScale = 0;   // from wl_surface.preferred_buffer_scale (v6)
    std::set<Output*> enteredOutputs;

    virtual void PointerEnter(double x, double y) {}
    virtual void PointerMotion(double x, double y) {}
    virtual void PointerLeave() {}
    virtual void PointerButton(int button, bool pressed, uint32_t serial) {}
    virtual void PointerAxis(double dy) {}
    virtual void KeyboardEnter() {}
    virtual void KeyboardLeave() {}
    virtual void Key(xkb_keysym_t sym, const std::string& utf8) {}
    virtual void ScaleChanged() {}

    bool UsesFractional() const { return fractional != nullptr && viewport != nullptr; }

    void CreateSurface() {
        surface = wl_compositor_create_surface(gWl.compositor);
        wl_surface_set_user_data(surface, this);
        wl_surface_add_listener(surface, &kSurfaceListener, this);
        if (gWl.fractionalScale && gWl.viewporter) {
            fractional = wp_fractional_scale_manager_v1_get_fractional_scale(gWl.fractionalScale, surface);
            wp_fractional_scale_v1_add_listener(fractional, &kFractionalListener, this);
            viewport = wp_viewporter_get_viewport(gWl.viewporter, surface);
        }
        // Until the compositor tells us, guess from the largest output.
        int guess = 1;
        for (const auto& o : gWl.outputs) guess = std::max(guess, o->scale);
        intScale = guess;
        scale = guess;
    }

    void DestroySurface() {
        if (gWl.pointerFocus == this) gWl.pointerFocus = nullptr;
        if (gWl.keyboardFocus == this) gWl.keyboardFocus = nullptr;
        if (viewport) { wp_viewport_destroy(viewport); viewport = nullptr; }
        if (fractional) { wp_fractional_scale_v1_destroy(fractional); fractional = nullptr; }
        if (surface) { wl_surface_destroy(surface); surface = nullptr; }
    }

private:
    void RecomputeIntScale() {
        if (UsesFractional()) return;
        int s = preferredIntScale;
        if (s <= 0) {
            s = 1;
            for (Output* o : enteredOutputs) s = std::max(s, o->scale);
        }
        if (s != intScale) {
            intScale = s;
            scale = s;
            ScaleChanged();
        }
    }

    static const wl_surface_listener kSurfaceListener;
    static const wp_fractional_scale_v1_listener kFractionalListener;
};

const wl_surface_listener Surface::kSurfaceListener = {
    .enter = [](void* data, wl_surface*, wl_output* output) {
        auto* self = static_cast<Surface*>(data);
        for (const auto& o : gWl.outputs) {
            if (o->output == output) self->enteredOutputs.insert(o.get());
        }
        self->RecomputeIntScale();
    },
    .leave = [](void* data, wl_surface*, wl_output* output) {
        auto* self = static_cast<Surface*>(data);
        for (const auto& o : gWl.outputs) {
            if (o->output == output) self->enteredOutputs.erase(o.get());
        }
        self->RecomputeIntScale();
    },
    .preferred_buffer_scale = [](void* data, wl_surface*, int32_t factor) {
        auto* self = static_cast<Surface*>(data);
        self->preferredIntScale = factor;
        self->RecomputeIntScale();
    },
    .preferred_buffer_transform = [](void*, wl_surface*, uint32_t) {},
};

const wp_fractional_scale_v1_listener Surface::kFractionalListener = {
    .preferred_scale = [](void* data, wp_fractional_scale_v1*, uint32_t scale120) {
        auto* self = static_cast<Surface*>(data);
        double s = scale120 / 120.0;
        if (std::abs(s - self->scale) > 0.001) {
            self->scale = s;
            self->ScaleChanged();
        }
    },
};

static Surface* SurfaceFromWl(wl_surface* s) {
    if (s == nullptr) return nullptr;
    // Our cursor surface has no user data.
    return static_cast<Surface*>(wl_surface_get_user_data(s));
}

// ---- Cursor ---------------------------------------------------------------
static void SetDefaultCursor(uint32_t serial) {
    if (gWl.pointer == nullptr || gWl.shm == nullptr) return;
    int scale = 1;
    for (const auto& o : gWl.outputs) scale = std::max(scale, o->scale);
    if (gWl.cursorTheme == nullptr || gWl.cursorThemeScale != scale) {
        if (gWl.cursorTheme) wl_cursor_theme_destroy(gWl.cursorTheme);
        const char* themeName = g_getenv("XCURSOR_THEME");
        const char* sizeStr = g_getenv("XCURSOR_SIZE");
        int size = sizeStr ? atoi(sizeStr) : 24;
        if (size <= 0) size = 24;
        gWl.cursorTheme = wl_cursor_theme_load(themeName, size * scale, gWl.shm);
        gWl.cursorThemeScale = scale;
    }
    if (gWl.cursorTheme == nullptr) return;
    wl_cursor* cursor = wl_cursor_theme_get_cursor(gWl.cursorTheme, "left_ptr");
    if (cursor == nullptr) cursor = wl_cursor_theme_get_cursor(gWl.cursorTheme, "default");
    if (cursor == nullptr || cursor->image_count == 0) return;
    wl_cursor_image* image = cursor->images[0];
    wl_buffer* buffer = wl_cursor_image_get_buffer(image);
    if (gWl.cursorSurface == nullptr) gWl.cursorSurface = wl_compositor_create_surface(gWl.compositor);
    wl_surface_set_buffer_scale(gWl.cursorSurface, scale);
    wl_surface_attach(gWl.cursorSurface, buffer, 0, 0);
    wl_surface_damage(gWl.cursorSurface, 0, 0, image->width, image->height);
    wl_surface_commit(gWl.cursorSurface);
    wl_pointer_set_cursor(gWl.pointer, serial, gWl.cursorSurface,
        image->hotspot_x / scale, image->hotspot_y / scale);
}

// ---- Pointer ----------------------------------------------------------------
static double gAxisAccum = 0.0;
static bool gAxisDiscreteSeen = false;

static const wl_pointer_listener kPointerListener = {
    .enter = [](void*, wl_pointer*, uint32_t serial, wl_surface* s, wl_fixed_t x, wl_fixed_t y) {
        gWl.pointerEnterSerial = serial;
        SetDefaultCursor(serial);
        Surface* target = SurfaceFromWl(s);
        gWl.pointerFocus = target;
        gWl.pointerX = wl_fixed_to_double(x);
        gWl.pointerY = wl_fixed_to_double(y);
        if (target) target->PointerEnter(gWl.pointerX, gWl.pointerY);
    },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface* s) {
        Surface* target = SurfaceFromWl(s);
        if (gWl.pointerFocus == target) gWl.pointerFocus = nullptr;
        if (target) target->PointerLeave();
    },
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        gWl.pointerX = wl_fixed_to_double(x);
        gWl.pointerY = wl_fixed_to_double(y);
        if (gWl.pointerFocus) gWl.pointerFocus->PointerMotion(gWl.pointerX, gWl.pointerY);
    },
    .button = [](void*, wl_pointer*, uint32_t serial, uint32_t, uint32_t button, uint32_t state) {
        bool pressed = (state == WL_POINTER_BUTTON_STATE_PRESSED);
        if (pressed) gWl.lastInputSerial = serial;
        int b = kButtonNone;
        if (button == BTN_LEFT) b = kButtonLeft;
        else if (button == BTN_MIDDLE) b = kButtonMiddle;
        else if (button == BTN_RIGHT) b = kButtonRight;
        if (b != kButtonNone && gWl.pointerFocus) gWl.pointerFocus->PointerButton(b, pressed, serial);
    },
    .axis = [](void*, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t value) {
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) gAxisAccum += wl_fixed_to_double(value);
    },
    .frame = [](void*, wl_pointer*) {
        // One "notch" is 10 units of continuous scroll on every compositor we
        // care about; touchpads accumulate until a notch's worth has built up.
        if (gAxisAccum != 0.0 && gWl.pointerFocus) {
            double notches = gAxisAccum / 10.0;
            if (std::abs(notches) >= 1.0 || gAxisDiscreteSeen) {
                // SDL/Haiku convention: positive = wheel up (away from user).
                double dy = -std::round(notches);
                if (dy == 0.0) dy = (notches < 0) ? 1.0 : -1.0;
                gWl.pointerFocus->PointerAxis(dy);
                gAxisAccum = 0.0;
            }
        } else if (gAxisAccum != 0.0) {
            gAxisAccum = 0.0;
        }
        gAxisDiscreteSeen = false;
    },
    .axis_source = [](void*, wl_pointer*, uint32_t) {},
    .axis_stop = [](void*, wl_pointer*, uint32_t, uint32_t) { gAxisAccum = 0.0; },
    .axis_discrete = [](void*, wl_pointer*, uint32_t, int32_t) { gAxisDiscreteSeen = true; },
    .axis_value120 = [](void*, wl_pointer*, uint32_t, int32_t) { gAxisDiscreteSeen = true; },
    .axis_relative_direction = [](void*, wl_pointer*, uint32_t, uint32_t) {},
};

// ---- Keyboard ---------------------------------------------------------------
static void DeliverKey(uint32_t key) {
    if (gWl.xkbState == nullptr || gWl.keyboardFocus == nullptr) return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(gWl.xkbState, key + 8);
    char buf[64] = {0};
    xkb_state_key_get_utf8(gWl.xkbState, key + 8, buf, sizeof(buf));
    gWl.keyboardFocus->Key(sym, buf);
}

static void StopKeyRepeat() {
    if (gWl.repeatTimer) {
        g_source_remove(gWl.repeatTimer);
        gWl.repeatTimer = 0;
    }
}

static const wl_keyboard_listener kKeyboardListener = {
    .keymap = [](void*, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size) {
        if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
        char* map = static_cast<char*>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
        close(fd);
        if (map == MAP_FAILED) return;
        if (gWl.xkb == nullptr) gWl.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        xkb_keymap* keymap = xkb_keymap_new_from_string(gWl.xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1,
            XKB_KEYMAP_COMPILE_NO_FLAGS);
        munmap(map, size);
        if (keymap == nullptr) return;
        if (gWl.xkbState) xkb_state_unref(gWl.xkbState);
        if (gWl.keymap) xkb_keymap_unref(gWl.keymap);
        gWl.keymap = keymap;
        gWl.xkbState = xkb_state_new(keymap);
    },
    .enter = [](void*, wl_keyboard*, uint32_t serial, wl_surface* s, wl_array*) {
        gWl.keyboardFocus = SurfaceFromWl(s);
        if (gWl.keyboardFocus) gWl.keyboardFocus->KeyboardEnter();
    },
    .leave = [](void*, wl_keyboard*, uint32_t, wl_surface* s) {
        StopKeyRepeat();
        Surface* target = SurfaceFromWl(s);
        if (gWl.keyboardFocus == target) gWl.keyboardFocus = nullptr;
        if (target) target->KeyboardLeave();
    },
    .key = [](void*, wl_keyboard*, uint32_t serial, uint32_t, uint32_t key, uint32_t state) {
        if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            gWl.lastInputSerial = serial;
            DeliverKey(key);
            StopKeyRepeat();
            if (gWl.keymap && xkb_keymap_key_repeats(gWl.keymap, key + 8) && gWl.repeatRate > 0) {
                gWl.repeatKey = key;
                gWl.repeatTimer = g_timeout_add(gWl.repeatDelay, [](gpointer) -> gboolean {
                    DeliverKey(gWl.repeatKey);
                    gWl.repeatTimer = g_timeout_add(1000 / std::max(1, gWl.repeatRate), [](gpointer) -> gboolean {
                        DeliverKey(gWl.repeatKey);
                        return G_SOURCE_CONTINUE;
                    }, nullptr);
                    return G_SOURCE_REMOVE;
                }, nullptr);
            }
        } else if (key == gWl.repeatKey) {
            StopKeyRepeat();
        }
    },
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
        if (gWl.xkbState) xkb_state_update_mask(gWl.xkbState, depressed, latched, locked, 0, 0, group);
    },
    .repeat_info = [](void*, wl_keyboard*, int32_t rate, int32_t delay) {
        gWl.repeatRate = rate;
        gWl.repeatDelay = delay;
    },
};

static const wl_seat_listener kSeatListener = {
    .capabilities = [](void*, wl_seat* seat, uint32_t caps) {
        bool hasPointer = caps & WL_SEAT_CAPABILITY_POINTER;
        bool hasKeyboard = caps & WL_SEAT_CAPABILITY_KEYBOARD;
        if (hasPointer && gWl.pointer == nullptr) {
            gWl.pointer = wl_seat_get_pointer(seat);
            wl_pointer_add_listener(gWl.pointer, &kPointerListener, nullptr);
        } else if (!hasPointer && gWl.pointer) {
            wl_pointer_release(gWl.pointer);
            gWl.pointer = nullptr;
        }
        if (hasKeyboard && gWl.keyboard == nullptr) {
            gWl.keyboard = wl_seat_get_keyboard(seat);
            wl_keyboard_add_listener(gWl.keyboard, &kKeyboardListener, nullptr);
        } else if (!hasKeyboard && gWl.keyboard) {
            wl_keyboard_release(gWl.keyboard);
            gWl.keyboard = nullptr;
        }
    },
    .name = [](void*, wl_seat*, const char*) {},
};

// ---- Outputs ----------------------------------------------------------------
static std::function<void()> gOnOutputsChanged;

static const wl_output_listener kOutputListener = {
    .geometry = [](void* data, wl_output*, int32_t x, int32_t y, int32_t, int32_t, int32_t, const char*, const char*,
        int32_t transform) {
        auto* o = static_cast<Output*>(data);
        o->x = x;
        o->y = y;
        o->transform = transform;
    },
    .mode = [](void* data, wl_output*, uint32_t flags, int32_t w, int32_t h, int32_t) {
        auto* o = static_cast<Output*>(data);
        if (flags & WL_OUTPUT_MODE_CURRENT) { o->width = w; o->height = h; }
    },
    .done = [](void*, wl_output*) {
        if (gOnOutputsChanged) gOnOutputsChanged();
    },
    .scale = [](void* data, wl_output*, int32_t factor) {
        static_cast<Output*>(data)->scale = factor;
    },
    .name = [](void* data, wl_output*, const char* name) {
        static_cast<Output*>(data)->name = name ? name : "";
    },
    .description = [](void*, wl_output*, const char*) {},
};

static const xdg_wm_base_listener kWmBaseListener = {
    .ping = [](void*, xdg_wm_base* base, uint32_t serial) { xdg_wm_base_pong(base, serial); },
};

static const wl_registry_listener kRegistryListener = {
    .global = [](void*, wl_registry* reg, uint32_t name, const char* iface, uint32_t version) {
        auto bind = [&](const wl_interface* wi, uint32_t maxVersion) {
            return wl_registry_bind(reg, name, wi, std::min(version, maxVersion));
        };
        if (strcmp(iface, wl_compositor_interface.name) == 0) {
            gWl.compositorVersion = std::min(version, 6u);
            gWl.compositor = static_cast<wl_compositor*>(bind(&wl_compositor_interface, 6));
        } else if (strcmp(iface, wl_shm_interface.name) == 0) {
            gWl.shm = static_cast<wl_shm*>(bind(&wl_shm_interface, 1));
        } else if (strcmp(iface, wl_seat_interface.name) == 0 && gWl.seat == nullptr) {
            gWl.seat = static_cast<wl_seat*>(bind(&wl_seat_interface, 5));
            wl_seat_add_listener(gWl.seat, &kSeatListener, nullptr);
        } else if (strcmp(iface, wl_output_interface.name) == 0) {
            auto o = std::make_unique<Output>();
            o->globalName = name;
            o->output = static_cast<wl_output*>(bind(&wl_output_interface, 4));
            wl_output_add_listener(o->output, &kOutputListener, o.get());
            gWl.outputs.push_back(std::move(o));
        } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
            gWl.wmBase = static_cast<xdg_wm_base*>(bind(&xdg_wm_base_interface, 3));
            xdg_wm_base_add_listener(gWl.wmBase, &kWmBaseListener, nullptr);
        } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
            gWl.layerShellVersion = std::min(version, 4u);
            gWl.layerShell = static_cast<zwlr_layer_shell_v1*>(bind(&zwlr_layer_shell_v1_interface, 4));
        } else if (strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name) == 0) {
            gWl.wlrToplevels = static_cast<zwlr_foreign_toplevel_manager_v1*>(
                bind(&zwlr_foreign_toplevel_manager_v1_interface, 3));
        } else if (strcmp(iface, org_kde_plasma_window_management_interface.name) == 0 && version >= 17) {
            // The protocol requires binding at least version 17.
            gWl.plasmaWindows = static_cast<org_kde_plasma_window_management*>(
                bind(&org_kde_plasma_window_management_interface, 16 + 5));
        } else if (strcmp(iface, org_kde_plasma_virtual_desktop_management_interface.name) == 0) {
            gWl.plasmaDesktops = static_cast<org_kde_plasma_virtual_desktop_management*>(
                bind(&org_kde_plasma_virtual_desktop_management_interface, 4));
        } else if (strcmp(iface, ext_workspace_manager_v1_interface.name) == 0) {
            gWl.extWorkspaces = static_cast<ext_workspace_manager_v1*>(bind(&ext_workspace_manager_v1_interface, 1));
        } else if (strcmp(iface, xdg_activation_v1_interface.name) == 0) {
            gWl.activation = static_cast<xdg_activation_v1*>(bind(&xdg_activation_v1_interface, 1));
        } else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0) {
            gWl.fractionalScale = static_cast<wp_fractional_scale_manager_v1*>(
                bind(&wp_fractional_scale_manager_v1_interface, 1));
        } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
            gWl.viewporter = static_cast<wp_viewporter*>(bind(&wp_viewporter_interface, 1));
        } else if (strcmp(iface, zkde_screencast_unstable_v1_interface.name) == 0) {
            gWl.screencastVersion = std::min(version, 6u);
            gWl.screencast = static_cast<zkde_screencast_unstable_v1*>(bind(&zkde_screencast_unstable_v1_interface, 6));
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t name) {
        for (auto it = gWl.outputs.begin(); it != gWl.outputs.end(); ++it) {
            if ((*it)->globalName == name) {
                wl_output_release((*it)->output);
                gWl.outputs.erase(it);
                if (gOnOutputsChanged) gOnOutputsChanged();
                return;
            }
        }
    },
};

static Output* FindOutput(const std::string& name) {
    if (name.empty()) return nullptr;
    for (const auto& o : gWl.outputs) {
        if (o->name == name) return o.get();
    }
    return nullptr;
}

// ---- GLib main loop integration ----------------------------------------------
// The whole dock runs on one GLib main loop (D-Bus for the tray, PulseAudio,
// timers), with the Wayland socket plugged in as a GSource using the standard
// prepare_read / read_events handshake.
struct WaylandSource {
    GSource base;
    gpointer tag;
    bool reading;
};

static GSourceFuncs kWaylandSourceFuncs = {
    .prepare = [](GSource* s, gint* timeout) -> gboolean {
        auto* ws = reinterpret_cast<WaylandSource*>(s);
        *timeout = -1;
        if (ws->reading) return FALSE;
        while (wl_display_prepare_read(gWl.display) != 0) {
            if (wl_display_dispatch_pending(gWl.display) < 0) return TRUE;
        }
        wl_display_flush(gWl.display);
        ws->reading = true;
        return FALSE;
    },
    .check = [](GSource* s) -> gboolean {
        auto* ws = reinterpret_cast<WaylandSource*>(s);
        GIOCondition cond = g_source_query_unix_fd(s, ws->tag);
        if (ws->reading) {
            if (cond & G_IO_IN) {
                if (wl_display_read_events(gWl.display) < 0) {
                    ws->reading = false;
                    return TRUE;
                }
            } else {
                wl_display_cancel_read(gWl.display);
            }
            ws->reading = false;
        }
        return (cond & (G_IO_IN | G_IO_ERR | G_IO_HUP)) != 0;
    },
    .dispatch = [](GSource* s, GSourceFunc, gpointer) -> gboolean {
        auto* ws = reinterpret_cast<WaylandSource*>(s);
        GIOCondition cond = g_source_query_unix_fd(s, ws->tag);
        if (cond & (G_IO_ERR | G_IO_HUP)) {
            WarnLog("lost the Wayland connection\n");
            QuitApplication();
            return G_SOURCE_REMOVE;
        }
        if (wl_display_dispatch_pending(gWl.display) < 0) {
            WarnLog("Wayland protocol error: %s\n", strerror(wl_display_get_error(gWl.display)));
            QuitApplication();
            return G_SOURCE_REMOVE;
        }
        return G_SOURCE_CONTINUE;
    },
    .finalize = nullptr,
    .closure_callback = nullptr,
    .closure_marshal = nullptr,
};

static void AttachWaylandSource() {
    GSource* s = g_source_new(&kWaylandSourceFuncs, sizeof(WaylandSource));
    auto* ws = reinterpret_cast<WaylandSource*>(s);
    ws->reading = false;
    ws->tag = g_source_add_unix_fd(s, wl_display_get_fd(gWl.display),
        static_cast<GIOCondition>(G_IO_IN | G_IO_ERR | G_IO_HUP));
    g_source_set_priority(s, G_PRIORITY_HIGH);
    g_source_attach(s, nullptr);
    g_source_unref(s);
}

// Defers a callback to the next main loop iteration -- used whenever a click
// handler wants to destroy the very surface that delivered the click.
static void RunLater(std::function<void()> fn) {
    auto* heap = new std::function<void()>(std::move(fn));
    g_idle_add_full(G_PRIORITY_HIGH_IDLE, [](gpointer p) -> gboolean {
        auto* f = static_cast<std::function<void()>*>(p);
        (*f)();
        delete f;
        return G_SOURCE_REMOVE;
    }, heap, nullptr);
}

static guint RunAfter(unsigned ms, std::function<void()> fn) {
    auto* heap = new std::function<void()>(std::move(fn));
    return g_timeout_add_full(G_PRIORITY_DEFAULT, ms, [](gpointer p) -> gboolean {
        (*static_cast<std::function<void()>*>(p))();
        return G_SOURCE_REMOVE;
    }, heap, [](gpointer p) { delete static_cast<std::function<void()>*>(p); });
}

// ---- xdg-activation tokens ---------------------------------------------------
// KWin (and others with focus-stealing prevention) only let a newly launched
// app take focus if the launcher passes on a token tied to the click that
// launched it. Requests one, then calls back with it (or with an empty string
// if the compositor doesn't support the protocol / doesn't answer in time).
struct ActivationRequest {
    xdg_activation_token_v1* token = nullptr;
    std::function<void(const std::string&)> callback;
    guint timeout = 0;
    bool done = false;
};

static void FinishActivationRequest(ActivationRequest* req, const std::string& token) {
    if (req->done) return;
    req->done = true;
    if (req->timeout) g_source_remove(req->timeout);
    req->timeout = 0;
    auto cb = std::move(req->callback);
    if (req->token) xdg_activation_token_v1_destroy(req->token);
    delete req;
    if (cb) cb(token);
}

static const xdg_activation_token_v1_listener kActivationTokenListener = {
    .done = [](void* data, xdg_activation_token_v1*, const char* token) {
        FinishActivationRequest(static_cast<ActivationRequest*>(data), token ? token : "");
    },
};

static void RequestActivationToken(wl_surface* surface, const std::string& appId,
    std::function<void(const std::string&)> callback) {
    if (gWl.activation == nullptr) {
        callback(std::string());
        return;
    }
    auto* req = new ActivationRequest();
    req->callback = std::move(callback);
    req->token = xdg_activation_v1_get_activation_token(gWl.activation);
    xdg_activation_token_v1_add_listener(req->token, &kActivationTokenListener, req);
    if (gWl.seat && gWl.lastInputSerial) xdg_activation_token_v1_set_serial(req->token, gWl.lastInputSerial, gWl.seat);
    if (surface) xdg_activation_token_v1_set_surface(req->token, surface);
    if (!appId.empty()) xdg_activation_token_v1_set_app_id(req->token, appId.c_str());
    xdg_activation_token_v1_commit(req->token);
    req->timeout = g_timeout_add(500, [](gpointer p) -> gboolean {
        auto* r = static_cast<ActivationRequest*>(p);
        r->timeout = 0;
        FinishActivationRequest(r, std::string());
        return G_SOURCE_REMOVE;
    }, req);
}

// Launches a desktop entry (the be_roster->Launch() equivalent).
static wl_surface* gActivationSurface = nullptr; // the dock's surface, set once it exists

static void LaunchApp(AppEntry* app, const std::vector<std::string>& uris = {}) {
    if (app == nullptr || app->info == nullptr) return;
    GDesktopAppInfo* info = G_DESKTOP_APP_INFO(g_object_ref(app->info));
    std::string appId = app->id;
    if (g_str_has_suffix(appId.c_str(), ".desktop")) appId.resize(appId.size() - 8);
    RequestActivationToken(gActivationSurface, appId, [info, uris](const std::string& token) {
        GAppLaunchContext* ctx = g_app_launch_context_new();
        if (!token.empty()) {
            g_app_launch_context_setenv(ctx, "XDG_ACTIVATION_TOKEN", token.c_str());
            g_app_launch_context_setenv(ctx, "DESKTOP_STARTUP_ID", token.c_str());
        }
        GList* uriList = nullptr;
        for (const auto& u : uris) uriList = g_list_append(uriList, g_strdup(u.c_str()));
        // (told the process it started; an app started over D-Bus is not the dock's child, and needs no moving)
        g_signal_connect(ctx, "launched",
            G_CALLBACK(+[](GAppLaunchContext*, GAppInfo* started, GVariant* platform, gpointer) {
                gint32 child = 0;
                if (platform == nullptr || !g_variant_lookup(platform, "pid", "i", &child)) return;
                std::string name = g_app_info_get_id(started) ? g_app_info_get_id(started) : "app";
                if (g_str_has_suffix(name.c_str(), ".desktop")) name.resize(name.size() - 8);
                MoveToOwnScope(child, name, false);
            }), nullptr);
        GError* err = nullptr;
        if (!g_app_info_launch_uris(G_APP_INFO(info), uriList, ctx, &err)) {
            WarnLog("launch failed: %s\n", err ? err->message : "?");
            g_clear_error(&err);
        }
        g_list_free_full(uriList, g_free);
        g_object_unref(ctx);
        g_object_unref(info);
    });
}

static void LaunchCommand(const std::string& command) {
    RequestActivationToken(gActivationSurface, std::string(), [command](const std::string& token) {
        RunDetached(command, token);
    });
}

// Opens a folder / URI in the user's file manager (Tracker's job on Haiku).
static void OpenUri(const std::string& uri) {
    GAppInfo* handler = nullptr;
    char* scheme = g_uri_parse_scheme(uri.c_str());
    if (scheme && strcmp(scheme, "file") != 0) {
        handler = g_app_info_get_default_for_uri_scheme(scheme);
        // trash:/// and friends: file managers handle these even when no app claims the scheme
        if (handler == nullptr) handler = g_app_info_get_default_for_type("inode/directory", FALSE);
    } else {
        // Local path: pick the default app for what it actually is. GIO sniffs
        // the contents, so extension-less files (VERSION, Makefile) resolve too.
        GFile* file = g_file_new_for_uri(uri.c_str());
        GFileInfo* info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE,
            G_FILE_QUERY_INFO_NONE, nullptr, nullptr);
        std::string type = (info && g_file_info_get_content_type(info)) ? g_file_info_get_content_type(info) : "";
        if (type.empty() || type == "application/x-zerosize") {
            // Empty (or unreadable) file: go by its name, as file managers do
            char* path = g_file_get_path(file);
            char* guessed = path ? g_content_type_guess(path, nullptr, 0, nullptr) : nullptr;
            if (guessed) type = guessed;
            g_free(guessed);
            g_free(path);
        }
        // Text and source files: on KDE let kde-open pick the app. GIO only looks at
        // the exact type (text/x-c++src), where an editor like micro registers
        // itself first; KDE (and so Dolphin) falls back through text/plain to the
        // user's real default, Kate.
        const char* desktop = g_getenv("XDG_CURRENT_DESKTOP");
        char* kdeOpen = (desktop && strstr(desktop, "KDE") && type.compare(0, 5, "text/") == 0)
            ? g_find_program_in_path("kde-open") : nullptr;
        if (kdeOpen) {
            g_free(kdeOpen);
            if (info) g_object_unref(info);
            g_object_unref(file);
            g_free(scheme);
            LaunchCommand("kde-open " + ShellQuote(uri));
            return;
        }
        handler = g_app_info_get_default_for_type(type.empty() ? "inode/directory" : type.c_str(), FALSE);
        if (info) g_object_unref(info);
        g_object_unref(file);
    }
    g_free(scheme);
    // No registered handler: xdg-open (KDE shows its "Open With" dialog)
    if (handler && G_IS_DESKTOP_APP_INFO(handler)) {
        const char* id = g_app_info_get_id(handler);
        AppEntry* entry = id ? gApps->ById(id) : nullptr;
        if (entry) {
            LaunchApp(entry, {uri});
            g_object_unref(handler);
            return;
        }
    }
    if (handler) g_object_unref(handler);
    LaunchCommand("xdg-open " + ShellQuote(uri));
}

static void OpenPath(const std::string& path) {
    char* uri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
    if (uri) {
        OpenUri(uri);
        g_free(uri);
    }
}

// =========================================================================
// SHARED-MEMORY CAIRO SURFACES (menus, drawer, settings, alerts)
// =========================================================================
static int CreateShmFile(size_t size) {
    int fd = memfd_create("hdesktop-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) return -1;
    while (ftruncate(fd, size) < 0) {
        if (errno != EINTR) { close(fd); return -1; }
    }
    return fd;
}

class CairoSurface : public Surface {
public:
    int width = 0, height = 0;   // logical size
    bool configured = false;

    virtual ~CairoSurface() {
        if (fFrameCallback) wl_callback_destroy(fFrameCallback);
        if (fRedrawIdle) g_source_remove(fRedrawIdle);
        for (auto& b : fBuffers) FreeBuffer(b);
    }

    virtual void Paint(cairo_t* cr) = 0;

    // Coalesces redraw requests into one paint per frame.
    void Redraw() {
        fDirty = true;
        if (!configured || fFrameCallback != nullptr || fRedrawIdle != 0) return;
        fRedrawIdle = g_idle_add_full(G_PRIORITY_HIGH_IDLE, [](gpointer p) -> gboolean {
            auto* self = static_cast<CairoSurface*>(p);
            self->fRedrawIdle = 0;
            self->Render();
            return G_SOURCE_REMOVE;
        }, this, nullptr);
    }

    void ScaleChanged() override { Redraw(); }

protected:
    void Render() {
        if (!configured || surface == nullptr || width <= 0 || height <= 0) return;
        fDirty = false;
        int pw, ph;
        if (UsesFractional()) {
            pw = static_cast<int>(std::ceil(width * scale));
            ph = static_cast<int>(std::ceil(height * scale));
        } else {
            pw = width * intScale;
            ph = height * intScale;
        }
        Buffer* buf = AcquireBuffer(pw, ph);
        if (buf == nullptr) return;

        cairo_t* cr = cairo_create(buf->cairo);
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        cairo_scale(cr, static_cast<double>(pw) / width, static_cast<double>(ph) / height);
        Paint(cr);
        cairo_destroy(cr);
        cairo_surface_flush(buf->cairo);

        if (UsesFractional()) {
            wp_viewport_set_destination(viewport, width, height);
            wl_surface_set_buffer_scale(surface, 1);
        } else {
            wl_surface_set_buffer_scale(surface, intScale);
        }
        wl_surface_attach(surface, buf->buffer, 0, 0);
        wl_surface_damage_buffer(surface, 0, 0, pw, ph);
        fFrameCallback = wl_surface_frame(surface);
        wl_callback_add_listener(fFrameCallback, &kFrameListener, this);
        buf->busy = true;
        wl_surface_commit(surface);
    }

private:
    struct Buffer {
        wl_buffer* buffer = nullptr;
        void* data = nullptr;
        size_t size = 0;
        int pw = 0, ph = 0;
        bool busy = false;
        cairo_surface_t* cairo = nullptr;
    };

    Buffer* AcquireBuffer(int pw, int ph) {
        Buffer* chosen = nullptr;
        for (auto& b : fBuffers) {
            if (!b.busy) { chosen = &b; break; }
        }
        if (chosen == nullptr) return nullptr; // both in flight; the release will retrigger
        if (chosen->buffer && (chosen->pw != pw || chosen->ph != ph)) FreeBuffer(*chosen);
        if (chosen->buffer == nullptr) {
            int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, pw);
            size_t size = static_cast<size_t>(stride) * ph;
            int fd = CreateShmFile(size);
            if (fd < 0) return nullptr;
            void* data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (data == MAP_FAILED) { close(fd); return nullptr; }
            wl_shm_pool* pool = wl_shm_create_pool(gWl.shm, fd, size);
            chosen->buffer = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
            wl_shm_pool_destroy(pool);
            close(fd);
            chosen->data = data;
            chosen->size = size;
            chosen->pw = pw;
            chosen->ph = ph;
            chosen->cairo = cairo_image_surface_create_for_data(static_cast<unsigned char*>(data),
                CAIRO_FORMAT_ARGB32, pw, ph, stride);
            wl_buffer_add_listener(chosen->buffer, &kBufferListener, chosen);
        }
        return chosen;
    }

    static void FreeBuffer(Buffer& b) {
        if (b.cairo) cairo_surface_destroy(b.cairo);
        if (b.buffer) wl_buffer_destroy(b.buffer);
        if (b.data) munmap(b.data, b.size);
        b = Buffer();
    }

    static const wl_buffer_listener kBufferListener;
    static const wl_callback_listener kFrameListener;

    Buffer fBuffers[2];
    wl_callback* fFrameCallback = nullptr;
    guint fRedrawIdle = 0;
    bool fDirty = false;
};

const wl_buffer_listener CairoSurface::kBufferListener = {
    .release = [](void* data, wl_buffer*) { static_cast<Buffer*>(data)->busy = false; },
};

const wl_callback_listener CairoSurface::kFrameListener = {
    .done = [](void* data, wl_callback* cb, uint32_t) {
        auto* self = static_cast<CairoSurface*>(data);
        wl_callback_destroy(cb);
        self->fFrameCallback = nullptr;
        if (self->fDirty) self->Render();
    },
};

// ---- Layer-shell panel (drawer, settings, alerts) ----------------------------
class LayerPanel : public CairoSurface {
public:
    struct Config {
        uint32_t layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
        uint32_t anchor = 0;
        int width = 0, height = 0;
        int marginTop = 0, marginRight = 0, marginBottom = 0, marginLeft = 0;
        uint32_t keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND;
        std::string nameSpace = "hdesktop";
    };

    zwlr_layer_surface_v1* layerSurface = nullptr;
    std::function<void()> onClosed;

    void CreateLayer(const Config& cfg) {
        CreateSurface();
        Output* out = FindOutput(gSettings.output);
        layerSurface = zwlr_layer_shell_v1_get_layer_surface(gWl.layerShell, surface,
            out ? out->output : nullptr, cfg.layer, cfg.nameSpace.c_str());
        zwlr_layer_surface_v1_add_listener(layerSurface, &kLayerListener, this);
        zwlr_layer_surface_v1_set_anchor(layerSurface, cfg.anchor);
        zwlr_layer_surface_v1_set_size(layerSurface, cfg.width, cfg.height);
        zwlr_layer_surface_v1_set_margin(layerSurface, cfg.marginTop, cfg.marginRight, cfg.marginBottom, cfg.marginLeft);
        uint32_t kb = cfg.keyboard;
        if (kb == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND && gWl.layerShellVersion < 4) {
            kb = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
        }
        zwlr_layer_surface_v1_set_keyboard_interactivity(layerSurface, kb);
        width = cfg.width;
        height = cfg.height;
        wl_surface_commit(surface);
    }

    ~LayerPanel() override {
        if (layerSurface) zwlr_layer_surface_v1_destroy(layerSurface);
        layerSurface = nullptr;
    }

protected:
    virtual void Configured() {}

private:
    static const zwlr_layer_surface_v1_listener kLayerListener;
};

const zwlr_layer_surface_v1_listener LayerPanel::kLayerListener = {
    .configure = [](void* data, zwlr_layer_surface_v1* ls, uint32_t serial, uint32_t w, uint32_t h) {
        auto* self = static_cast<LayerPanel*>(data);
        zwlr_layer_surface_v1_ack_configure(ls, serial);
        if (w > 0) self->width = static_cast<int>(w);
        if (h > 0) self->height = static_cast<int>(h);
        self->configured = true;
        self->Configured();
        self->Redraw();
    },
    .closed = [](void* data, zwlr_layer_surface_v1*) {
        auto* self = static_cast<LayerPanel*>(data);
        if (self->onClosed) {
            auto cb = self->onClosed;
            RunLater(cb);
        }
    },
};

// ---- xdg_popup (menus, hover window lists) ------------------------------------
struct PopupAnchor {
    // Rectangle on the parent surface the popup attaches to, in the parent's
    // logical coordinates.
    int x = 0, y = 0, w = 1, h = 1;
    uint32_t anchor = XDG_POSITIONER_ANCHOR_TOP;
    uint32_t gravity = XDG_POSITIONER_GRAVITY_TOP;
    uint32_t constraints = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X |
                           XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y |
                           XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y;
    int offsetX = 0, offsetY = 0;
};

// A size in KiB the way Haiku's string_for_size() writes it: "923.98 MiB", "1.58 GiB".
static void FormatSizeKb(long long kb, char* out, size_t size) {
    double value = static_cast<double>(kb) * 1024.0;
    static const char* const units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        unit++;
    }
    if (unit == 0) snprintf(out, size, "%d B", static_cast<int>(value));
    else snprintf(out, size, "%.2f %s", value, units[unit]);
}


class PopupSurface : public CairoSurface {
public:
    xdg_surface* xdgSurface = nullptr;
    xdg_popup* popup = nullptr;
    std::function<void()> onDismissed;
    // Where the compositor put this popup, relative to its parent (from xdg_popup.configure).
    int popupX = 0, popupY = 0;
    std::function<void()> onPositioned;

    // parentLayer: attach to a layer surface. parentXdg: attach to another popup.
    bool CreatePopup(zwlr_layer_surface_v1* parentLayer, xdg_surface* parentXdg,
        const PopupAnchor& a, int w, int h, uint32_t grabSerial) {
        if (gWl.wmBase == nullptr) return false;
        CreateSurface();
        width = w;
        height = h;
        xdgSurface = xdg_wm_base_get_xdg_surface(gWl.wmBase, surface);
        xdg_surface_add_listener(xdgSurface, &kXdgSurfaceListener, this);
        fAnchor = a;
        xdg_positioner* pos = MakePositioner(w, h);
        popup = xdg_surface_get_popup(xdgSurface, parentXdg, pos);
        xdg_positioner_destroy(pos);
        xdg_popup_add_listener(popup, &kPopupListener, this);
        if (parentLayer) zwlr_layer_surface_v1_get_popup(parentLayer, popup);
        if (grabSerial != 0 && gWl.seat) xdg_popup_grab(popup, gWl.seat, grabSerial);
        wl_surface_commit(surface);
        return true;
    }

    // Asks the compositor for a new size at the same anchor (xdg_popup.reposition,
    // xdg_wm_base v3). Returns false when the compositor can't do that.
    bool Resize(int w, int h) {
        if (popup == nullptr || xdg_popup_get_version(popup) < XDG_POPUP_REPOSITION_SINCE_VERSION) return false;
        xdg_positioner* pos = MakePositioner(w, h);
        xdg_popup_reposition(popup, pos, ++fRepositionToken);
        xdg_positioner_destroy(pos);
        return true;
    }

    ~PopupSurface() override {
        if (popup) xdg_popup_destroy(popup);
        if (xdgSurface) xdg_surface_destroy(xdgSurface);
        popup = nullptr;
        xdgSurface = nullptr;
    }

private:
    xdg_positioner* MakePositioner(int w, int h) const {
        const PopupAnchor& a = fAnchor;
        xdg_positioner* pos = xdg_wm_base_create_positioner(gWl.wmBase);
        xdg_positioner_set_size(pos, w, h);
        xdg_positioner_set_anchor_rect(pos, a.x, a.y, std::max(1, a.w), std::max(1, a.h));
        xdg_positioner_set_anchor(pos, a.anchor);
        xdg_positioner_set_gravity(pos, a.gravity);
        xdg_positioner_set_constraint_adjustment(pos, a.constraints);
        if (a.offsetX || a.offsetY) xdg_positioner_set_offset(pos, a.offsetX, a.offsetY);
        return pos;
    }

    PopupAnchor fAnchor;
    uint32_t fRepositionToken = 0;

    static const xdg_surface_listener kXdgSurfaceListener;
    static const xdg_popup_listener kPopupListener;
};

const xdg_surface_listener PopupSurface::kXdgSurfaceListener = {
    .configure = [](void* data, xdg_surface* xs, uint32_t serial) {
        auto* self = static_cast<PopupSurface*>(data);
        xdg_surface_ack_configure(xs, serial);
        self->configured = true;
        self->Redraw();
    },
};

const xdg_popup_listener PopupSurface::kPopupListener = {
    .configure = [](void* data, xdg_popup*, int32_t x, int32_t y, int32_t w, int32_t h) {
        auto* self = static_cast<PopupSurface*>(data);
        bool moved = self->popupX != x || self->popupY != y;
        self->popupX = x;
        self->popupY = y;
        if (w > 0) self->width = w;
        if (h > 0) self->height = h;
        if (moved && self->onPositioned) self->onPositioned();
    },
    .popup_done = [](void* data, xdg_popup*) {
        auto* self = static_cast<PopupSurface*>(data);
        if (self->onDismissed) {
            auto cb = self->onDismissed;
            RunLater(cb);
        }
    },
    .repositioned = [](void*, xdg_popup*, uint32_t) {},
};

// =========================================================================
// POPUP MENUS (BPopUpMenu / BMenu / BNavMenu replacement)
// =========================================================================
using IconRef = std::shared_ptr<cairo_surface_t>;

static IconRef MakeIconRef(cairo_surface_t* s) {
    if (s == nullptr) return nullptr;
    return IconRef(s, [](cairo_surface_t* p) { cairo_surface_destroy(p); });
}

// Icon cache keyed by name@px -- menus rebuild often (live CPU menu), icons don't change.
static std::map<std::string, IconRef> sIconCache;

static IconRef CachedIcon(const std::string& name, int px, const std::string& extraDir = std::string()) {
    std::map<std::string, IconRef>& cache = sIconCache;
    if (name.empty() || px <= 0) return nullptr;
    std::string key = name + "@" + std::to_string(px) + "@" + extraDir;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    IconRef ref = MakeIconRef(gIconTheme->Load(name, px, extraDir));
    cache[key] = ref;
    return ref;
}

enum MenuCheck { kCheckNone = 0, kCheckOff, kCheckOn, kRadioOff, kRadioOn };

struct MenuItem {
    std::string label;
    IconRef icon;                 // drawn at 16x16 logical
    std::string iconName;         // resolved lazily if icon is null
    bool separator = false;
    bool enabled = true;
    bool header = false;          // dim, non-clickable section title
    int check = kCheckNone;
    std::function<void()> action;                     // with a submenu too: runs on click, hover opens the submenu
    std::function<std::vector<MenuItem>()> submenu;
    bool noArrow = false;         // a submenu with no arrow on its row (the CPU graph's menus, like ProcessController's)
    unsigned liveMs = 0;          // re-run `submenu` this often while it's open (live CPU/memory menus)
    // BCpuBarMenuItem / BMemoryBarMenuItem style rows.
    double barPercent = -1.0;
    int barPalette = 0;           // 0 = CPU thresholds, 1 = memory used, 2 = memory free, 3 = memory total
    std::string valueText;
    // Memory rows (ProcessController's Memory usage menu): two sizes in KiB, and what share of the bar the first and the first
    // two together fill; the system row's bar is blue and lavender, a process's two blues.
    bool memRow = false;
    bool memSystem = false;
    long long memFirstKb = 0, memSecondKb = 0;
    double memBarFirst = 0.0, memBarSecond = 0.0;
    // Window-preview rows: a thumbnail card above the label (placeholder until `thumb` arrives).
    bool wantThumb = false;
    IconRef thumb;

    static MenuItem Separator() {
        MenuItem m;
        m.separator = true;
        return m;
    }
    static MenuItem Header(const std::string& text) {
        MenuItem m;
        m.label = text;
        m.header = true;
        m.enabled = false;
        return m;
    }
};

class PopupMenu;

class MenuManager {
public:
    // Opens a grabbing menu (click-triggered). Replaces any menu already open.
    void Open(zwlr_layer_surface_v1* parentLayer, const PopupAnchor& anchor, std::vector<MenuItem> items,
        uint32_t serial, std::function<std::vector<MenuItem>()> liveSource = nullptr, unsigned liveIntervalMs = 0);

    // Opens a non-grabbing popup (hover window-title list).
    void OpenHover(zwlr_layer_surface_v1* parentLayer, const PopupAnchor& anchor, std::vector<MenuItem> items,
        bool centered);
    void UpdateHover(std::vector<MenuItem> items);
    void RedrawHover();

    void CloseAll();
    void CloseHover();
    bool IsOpen() const { return fRoot != nullptr; }
    bool HoverOpen() const { return fHover != nullptr; }
    bool PointerInHover() const;
    uint64_t LastClosedAt() const { return fClosedAt; }

    std::function<void()> onStateChanged; // lets the dock stop auto-hiding while a menu is up
    std::function<void()> onHoverClosed;  // the hover popup went away (stops the preview streams)

private:
    friend class PopupMenu;
    std::unique_ptr<PopupMenu> fRoot;
    std::unique_ptr<PopupMenu> fHover;
    uint64_t fClosedAt = 0;
};

static MenuManager gMenus;

// Logical height of the screen the dock is on (0 if not known yet) -- menus
// taller than this get capped and scroll, like BMenu does on Haiku.
static int MenuScreenHeight() {
    Surface* dock = SurfaceFromWl(gActivationSurface);
    Output* out = nullptr;
    if (dock && !dock->enteredOutputs.empty()) out = *dock->enteredOutputs.begin();
    if (out == nullptr) out = FindOutput(gSettings.output);
    if (out == nullptr && !gWl.outputs.empty()) out = gWl.outputs.front().get();
    if (out == nullptr || out->height <= 0) return 0;
    bool rotated = out->transform == WL_OUTPUT_TRANSFORM_90 || out->transform == WL_OUTPUT_TRANSFORM_270 ||
                   out->transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 || out->transform == WL_OUTPUT_TRANSFORM_FLIPPED_270;
    double px = rotated ? out->width : out->height;
    double scale = dock ? dock->scale : out->scale;
    return static_cast<int>(px / std::max(1.0, scale));
}

// ---- The pill look of the menus (as on Haiku): one solid pill per menu level, the lit row and the snake trail in the
// Selector Color on it, shaded like a raised round bar. Drawn per pixel, in device pixels.
namespace PillGfx {

inline float Clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

// Coverage (0..1, anti-aliased) of a rounded rectangle at a pixel centre; each corner has its own radius.
inline float RoundRectCoverage(float px, float py, float x, float y, float w, float h, float tl, float tr, float br,
    float bl) {
    float hx = w / 2, hy = h / 2;
    float lx = px - (x + hx), ly = py - (y + hy);
    float r = (lx > 0) ? ((ly > 0) ? br : tr) : ((ly > 0) ? bl : tl);
    float qx = std::fabs(lx) - hx + r, qy = std::fabs(ly) - hy + r;
    float outside = std::sqrt(std::max(qx, 0.0f) * std::max(qx, 0.0f) + std::max(qy, 0.0f) * std::max(qy, 0.0f));
    float d = std::min(std::max(qx, qy), 0.0f) + outside - r;
    return Clamp01(0.5f - d);
}

// The concave "fillet" where the elbow bar meets a row: a square at the corner point (cx, cy), extending toward (dx, dy),
// minus the circle that rounds it.
inline float FilletCoverage(float px, float py, float cx, float cy, int dx, int dy, float r) {
    float centreX = cx + dx * r, centreY = cy + dy * r;
    float lx = px - (cx + dx * r / 2), ly = py - (cy + dy * r / 2);
    float qx = std::fabs(lx) - r / 2, qy = std::fabs(ly) - r / 2;
    float outside = std::sqrt(std::max(qx, 0.0f) * std::max(qx, 0.0f) + std::max(qy, 0.0f) * std::max(qy, 0.0f));
    float dSquare = std::min(std::max(qx, qy), 0.0f) + outside;
    float dCircle = r - std::sqrt((px - centreX) * (px - centreX) + (py - centreY) * (py - centreY));
    return Clamp01(0.5f - std::max(dSquare, dCircle));
}

// Raises the lit shapes like a round bar (a quarter circle across the width, lit from the top left). `lit` is the coverage of
// the lit shapes (0..1); the result at each pixel is how much lighter (+) or darker (-) than flat it is. `scale` is the number
// of device pixels per logical one.
inline void RaisedShade(const std::vector<float>& lit, int w, int h, float scale, std::vector<float>& out) {
    const size_t n = static_cast<size_t>(w) * h;
    out.assign(n, 0.0f);
    std::vector<float> d(n, 0.0f);
    const float big = 1e4f;
    for (size_t k = 0; k < n; ++k) d[k] = lit[k] > 0.5f ? big : 0.0f;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float& v = d[static_cast<size_t>(y) * w + x];
            if (v == 0.0f) continue;
            if (x > 0) v = std::min(v, d[static_cast<size_t>(y) * w + x - 1] + 1.0f);
            if (y > 0) v = std::min(v, d[static_cast<size_t>(y - 1) * w + x] + 1.0f);
            if (x > 0 && y > 0) v = std::min(v, d[static_cast<size_t>(y - 1) * w + x - 1] + 1.4142f);
            if (x + 1 < w && y > 0) v = std::min(v, d[static_cast<size_t>(y - 1) * w + x + 1] + 1.4142f);
        }
    for (int y = h - 1; y >= 0; --y)
        for (int x = w - 1; x >= 0; --x) {
            float& v = d[static_cast<size_t>(y) * w + x];
            if (v == 0.0f) continue;
            if (x + 1 < w) v = std::min(v, d[static_cast<size_t>(y) * w + x + 1] + 1.0f);
            if (y + 1 < h) v = std::min(v, d[static_cast<size_t>(y + 1) * w + x] + 1.0f);
            if (x + 1 < w && y + 1 < h) v = std::min(v, d[static_cast<size_t>(y + 1) * w + x + 1] + 1.4142f);
            if (x > 0 && y + 1 < h) v = std::min(v, d[static_cast<size_t>(y + 1) * w + x - 1] + 1.4142f);
        }
    const float R = 7.0f * scale;
    std::vector<float> hgt(n, 0.0f);
    for (size_t k = 0; k < n; ++k) {
        if (d[k] <= 0.0f) continue;
        float t = std::max(0.0f, std::min(1.0f, (d[k] - 0.5f) / R));
        hgt[k] = R * std::sqrt(std::max(0.0f, 1.0f - (1.0f - t) * (1.0f - t)));
    }
    std::vector<float> sm(n, 0.0f);   // a light blur takes the angles out of the distance map
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float sum = 0.0f;
            int cnt = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    int xx = x + dx, yy = y + dy;
                    if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                    sum += hgt[static_cast<size_t>(yy) * w + xx];
                    ++cnt;
                }
            sm[static_cast<size_t>(y) * w + x] = sum / cnt;
        }
    // light from the top left
    const float lx = -0.45f, ly = -0.75f, lz = 0.55f;
    const float ln = std::sqrt(lx * lx + ly * ly + lz * lz);
    const float strength = 0.55f;
    auto height = [&](int xx, int yy) {
        xx = std::max(0, std::min(w - 1, xx));
        yy = std::max(0, std::min(h - 1, yy));
        return sm[static_cast<size_t>(yy) * w + xx];
    };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            size_t k = static_cast<size_t>(y) * w + x;
            if (lit[k] <= 0.0f) continue;
            float gx = (height(x + 1, y) - height(x - 1, y)) * 0.5f;
            float gy = (height(x, y + 1) - height(x, y - 1)) * 0.5f;
            float nn = std::sqrt(gx * gx + gy * gy + 1.0f);
            float dot = (-gx * lx - gy * ly + lz) / (nn * ln);
            out[k] = (dot - lz / ln) * strength * lit[k];
        }
}

struct Piece { float x, y, w, h, tl, tr, br, bl; };
struct Fillet { float x, y; int dx, dy; };

inline RGBA Mix(RGBA a, RGBA b, double t) {
    return RGBA{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, 1.0};
}
// The pill (the Selector Color in a light tint), the lit row's colour (the Selector Color), and the text on a colour.
// (the menus are always dark-themed here, so the tints of Haiku's dark theme)
inline RGBA DerivedFill() { return Mix(AccentColor(), RGBA{1, 1, 1, 1}, 0.62); }
inline RGBA Fill() {
    if (gSettings.menuColorAuto) return DerivedFill();
    return RGBA{gSettings.menuColor[0] / 255.0, gSettings.menuColor[1] / 255.0, gSettings.menuColor[2] / 255.0, 1};
}
inline RGBA Hot() { return Mix(AccentColor(), RGBA{1, 1, 1, 1}, 0.18); }
inline RGBA TextOn(RGBA c) {
    double lum = 0.299 * c.r + 0.587 * c.g + 0.114 * c.b;
    return lum > 140.0 / 255.0 ? RGBA{20 / 255.0, 22 / 255.0, 28 / 255.0, 1} : RGBA{1, 1, 1, 1};
}

}  // namespace PillGfx

class PopupMenu : public PopupSurface {
public:
    PopupMenu(std::vector<MenuItem> items, PopupMenu* parent, bool grabbing, bool centered)
        : fItems(std::move(items)), fParent(parent), fGrabbing(grabbing), fCentered(centered) {
        Measure();
    }

    ~PopupMenu() override {
        if (fLiveTimer) g_source_remove(fLiveTimer);
        if (fSubmenuTimer) g_source_remove(fSubmenuTimer);
        if (fScrollTimer) g_source_remove(fScrollTimer);
        fChild.reset();
    }

    int MeasuredWidth() const { return fWidth; }
    int MeasuredHeight() const { return fHeight; }

    void SetLiveSource(std::function<std::vector<MenuItem>()> src, unsigned intervalMs) {
        fLiveSource = std::move(src);
        if (fLiveSource && intervalMs > 0) {
            fLiveTimer = g_timeout_add(intervalMs, [](gpointer p) -> gboolean {
                auto* self = static_cast<PopupMenu*>(p);
                self->ApplyLiveUpdate(self->fLiveSource());
                return G_SOURCE_CONTINUE;
            }, this);
        }
    }

    // Swaps in fresh items (the live CPU/memory menus refresh this way). The
    // popup keeps its width; its height follows the row count up to the screen
    // cap, and anything past that scrolls.
    void ApplyLiveUpdate(std::vector<MenuItem> items) {
        if (fChild) return; // don't reshuffle rows under an open submenu
        ReplaceItems(std::move(items));
    }

    void ReplaceItems(std::vector<MenuItem> items) {
        fItems = std::move(items);
        if (fHovered >= static_cast<int>(fItems.size())) fHovered = -1;
        fContentH = ContentHeight();
        int want = static_cast<int>(std::ceil(std::min(fContentH, MaxHeight())));
        if (configured && want != height) Resize(width, want); // the configure reply brings the new size
        ClampScroll();
        Redraw();
    }

    void Paint(cairo_t* cr) override {
        const double w = BodyW(), h = height;
        ClampScroll(); // the compositor may have resized us
        DrawPill(cr);  // the pill, the lit row and the trail, shaded

        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, w, h);
        cairo_clip(cr);

        if (Scrollable()) DrawScrollArrows(cr);
        cairo_rectangle(cr, 0, ViewTop(), w, ViewBottom() - ViewTop());
        cairo_clip(cr);

        double y = ViewTop() + kPadY - fScroll;
        for (size_t i = 0; i < fItems.size(); ++i) {
            const MenuItem& it = fItems[i];
            double rh = RowHeight(it);
            if (y + rh <= ViewTop() || y >= ViewBottom()) { // off screen: skip the drawing
                y += rh;
                continue;
            }
            if (it.separator) {
                // a thin pill, tinted a little towards the Selector Color
                const RGBA line = PillGfx::Mix(PillGfx::Fill(), AccentColor(), 0.3);
                cairo_set_source_rgba(cr, line.r, line.g, line.b, 1.0);
                const double ly = std::floor(y + rh / 2) - 0.25, lx = 10, lw = w - 20;
                RoundedRectPath(cr, lx, ly, lw, 1.5, 0.75);
                cairo_fill(cr);
                y += rh;
                continue;
            }
            bool hovered = (static_cast<int>(i) == fHovered) && it.enabled && !it.header;
            // The row whose submenu is open stays lit -- unless the pointer has moved to
            // another row, which takes the highlight right away. Waiting for the
            // submenu delay to close the old one left two rows lit at once.
            bool open = fChild && static_cast<int>(i) == fChildIndex && (fHovered < 0 || fHovered == fChildIndex);
            const RGBA pillFill = PillGfx::Fill(), pillText = PillGfx::TextOn(pillFill);
            RGBA textColor = it.header ? PillGfx::Mix(pillText, pillFill, 0.4)
                : !it.enabled ? PillGfx::Mix(pillText, pillFill, 0.5)
                : (hovered || open) ? PillGfx::TextOn(PillGfx::Hot()) : pillText;

            double textH = 0;
            MeasureText("Ag", kFontSize, it.header, nullptr, &textH);
            double textY = y + (rh - textH) / 2.0;
            double left = fHasLeftColumn ? kLeftColumn : kPadX;
            if (it.wantThumb) {
                // The title sits right above the thumbnail it names.
                textY = y + (kRowH - textH) / 2.0;
                DrawThumbCard(cr, it, (w - ThumbW()) / 2, y + kRowH, ThumbW(), ThumbH());   // fixed size, centered
            }

            if (it.check != kCheckNone) {
                double cx = kPadX + 8, cy = y + rh / 2;
                cairo_new_path(cr); // pango leaves a current point behind
                cairo_set_line_width(cr, 1.2);
                cairo_set_source_rgba(cr, textColor.r, textColor.g, textColor.b, 0.9);
                if (it.check == kRadioOff || it.check == kRadioOn) {
                    cairo_arc(cr, cx, cy, 5, 0, 2 * M_PI);
                    cairo_stroke(cr);
                    if (it.check == kRadioOn) {
                        cairo_arc(cr, cx, cy, 2.5, 0, 2 * M_PI);
                        cairo_fill(cr);
                    }
                } else {
                    cairo_rectangle(cr, cx - 5, cy - 5, 10, 10);
                    cairo_stroke(cr);
                    if (it.check == kCheckOn) {
                        cairo_move_to(cr, cx - 3, cy);
                        cairo_line_to(cr, cx - 1, cy + 3);
                        cairo_line_to(cr, cx + 4, cy - 3);
                        cairo_stroke(cr);
                    }
                }
            } else {
                IconRef icon = it.icon;
                if (!icon && !it.iconName.empty()) icon = CachedIcon(it.iconName, static_cast<int>(std::ceil(16 * scale)));
                if (icon) {
                    double s = 16.0 / cairo_image_surface_get_width(icon.get());
                    cairo_save(cr);
                    cairo_translate(cr, kPadX, y + (rh - 16) / 2);
                    cairo_scale(cr, s, s);
                    cairo_set_source_surface(cr, icon.get(), 0, 0);
                    if (!it.enabled) cairo_paint_with_alpha(cr, 0.45);
                    else cairo_paint(cr);
                    cairo_restore(cr);
                }
            }

            if (it.memRow) {
                // Name, the two sizes (the first in the middle of their room, the second against the bar) and a three-piece bar,
                // as ProcessController's memory rows have them.
                DrawText(cr, it.label, left, textY, kFontSize, false, textColor, fNameColumnW - 8);
                const double numbersX = left + fNameColumnW;
                const double barX = numbersX + fNumbersW;
                char first[32], second[32];
                FormatSizeKb(it.memFirstKb, first, sizeof(first));
                FormatSizeKb(it.memSecondKb, second, sizeof(second));
                double w1 = 0, w2 = 0;
                MeasureText(first, kFontSize, false, &w1, nullptr);
                MeasureText(second, kFontSize, false, &w2, nullptr);
                DrawText(cr, first, barX - 8 - fNumbersW / 2 - w1, textY, kFontSize, false, textColor);
                DrawText(cr, second, barX - 8 - w2, textY, kFontSize, false, textColor);
                const double barH = 10, barY = y + (rh - barH) / 2;
                const RGBA frame{90 / 255.0, 90 / 255.0, 90 / 255.0, 1};
                const RGBA blue{20 / 255.0, 20 / 255.0, 231 / 255.0, 1};
                const RGBA second1 = it.memSystem ? RGBA{193 / 255.0, 122 / 255.0, 1.0, 1} : RGBA{165 / 255.0, 165 / 255.0, 246 / 255.0, 1};
                const double inner = kMemBarW - 2;
                const double e1 = std::clamp(it.memBarFirst, 0.0, 1.0) * inner, e2 = std::clamp(it.memBarSecond, 0.0, 1.0) * inner;
                cairo_set_source_rgb(cr, 1, 1, 1);
                cairo_rectangle(cr, barX + 1, barY + 1, inner, barH - 2);
                cairo_fill(cr);
                if (e2 > e1) {
                    cairo_set_source_rgb(cr, second1.r, second1.g, second1.b);
                    cairo_rectangle(cr, barX + 1 + e1, barY + 1, e2 - e1, barH - 2);
                    cairo_fill(cr);
                }
                if (e1 > 0) {
                    cairo_set_source_rgb(cr, blue.r, blue.g, blue.b);
                    cairo_rectangle(cr, barX + 1, barY + 1, e1, barH - 2);
                    cairo_fill(cr);
                }
                cairo_set_source_rgb(cr, frame.r, frame.g, frame.b);
                cairo_set_line_width(cr, 1);
                cairo_rectangle(cr, barX + 0.5, barY + 0.5, kMemBarW - 1, barH - 1);
                cairo_stroke(cr);
            } else if (it.barPercent >= 0.0) {
                // Name / percentage / capsule bar columns, as BCpuBarMenuItem draws them.
                DrawText(cr, it.label, left, textY, kFontSize, false, textColor, fNameColumnW - 8);
                double valueX = left + fNameColumnW;
                DrawText(cr, it.valueText, valueX, textY, kFontSize, false, textColor);
                double barX = valueX + kValueColumnW;
                double barW = kBarW, barH = 10, barY = y + (rh - barH) / 2;
                double pct = std::clamp(it.barPercent, 0.0, 100.0);
                cairo_set_source_rgb(cr, 45 / 255.0, 45 / 255.0, 45 / 255.0);
                cairo_rectangle(cr, barX, barY, barW, barH);
                cairo_fill(cr);
                RGBA fill;
                const RGBA green{50 / 255.0, 205 / 255.0, 50 / 255.0, 1};
                const RGBA orange{1.0, 140 / 255.0, 0, 1};
                const RGBA red{220 / 255.0, 20 / 255.0, 60 / 255.0, 1};
                if (it.barPalette == 3) {
                    fill = green; // total capacity: always full
                } else if (it.barPalette == 1 || it.barPalette == 2) {
                    // Free RAM: red <= 40%, orange 41-80%, green above.
                    // Used memory: the inverse -- green <= 40%, orange, red above 80%.
                    bool isFree = (it.barPalette == 2);
                    if (it.barPercent <= 40.0) fill = isFree ? red : green;
                    else if (it.barPercent <= 80.0) fill = orange;
                    else fill = isFree ? green : red;
                } else {
                    if (it.barPercent > 75.0) fill = {50 / 255.0, 205 / 255.0, 50 / 255.0, 1};
                    else if (it.barPercent > 35.0) fill = {1.0, 140 / 255.0, 0, 1};
                    else fill = {50 / 255.0, 205 / 255.0, 50 / 255.0, 1};
                }
                if (pct > 0) {
                    cairo_set_source_rgba(cr, fill.r, fill.g, fill.b, 1);
                    cairo_rectangle(cr, barX, barY, barW * pct / 100.0, barH);
                    cairo_fill(cr);
                }
                cairo_set_source_rgb(cr, 90 / 255.0, 90 / 255.0, 90 / 255.0);
                cairo_set_line_width(cr, 1);
                cairo_rectangle(cr, barX + 0.5, barY + 0.5, barW - 1, barH - 1);
                cairo_stroke(cr);
            } else if (fCentered) {
                DrawText(cr, it.label, 4, textY, kFontSize, it.header, textColor, w - 8, true);
            } else {
                double maxW = w - left - kPadX - (it.submenu && !it.noArrow ? 14 : 0);
                DrawText(cr, it.label, left, textY, kFontSize, it.header, textColor, maxW);
            }

            // (an arrow that the trail's bar passes through is not drawn)
            const bool underTrail = fTrailBar.valid && fTrailBar.onRight && y + rh / 2 >= fTrailBar.top && y + rh / 2 <= fTrailBar.bottom;
            if (it.submenu && !it.noArrow && !underTrail) {
                double ax = w - kPadX - 4, ay = y + rh / 2;
                cairo_new_path(cr);
                cairo_set_source_rgba(cr, textColor.r, textColor.g, textColor.b, 0.9);
                cairo_move_to(cr, ax - 4, ay - 4);
                cairo_line_to(cr, ax, ay);
                cairo_line_to(cr, ax - 4, ay + 4);
                cairo_set_line_width(cr, 1.5);
                cairo_stroke(cr);
            }
            y += rh;
        }
        cairo_restore(cr);
    }

    void PointerMotion(double x, double y) override {
        fPointerInside = true;
        // Hovering an arrow strip scrolls, like BMenu's scroll arrows
        int dir = 0;
        if (Scrollable()) {
            if (y < ViewTop()) dir = -1;
            else if (y >= ViewBottom()) dir = 1;
        }
        SetAutoScroll(dir);
        int row = RowAt(y);
        if (row != fHovered) {
            fHovered = row;
            Redraw();
            ScheduleSubmenu();
        }
    }
    void PointerEnter(double x, double y) override { PointerMotion(x, y); }
    void PointerLeave() override {
        fPointerInside = false;
        SetAutoScroll(0);
        if (!fChild && fHovered != -1) {
            fHovered = -1;
            Redraw();
        }
        if (onPointerLeave) onPointerLeave();
    }

    void PointerAxis(double dy) override {
        // dy > 0 is wheel up (toward the top of the list)
        ScrollBy(-dy * kRowH * 3);
    }

    void PointerButton(int button, bool pressed, uint32_t serial) override {
        if (pressed) return; // act on release, like BMenu does after Go()
        int row = RowAt(gWl.pointerY);
        if (row < 0) return;
        Activate(row);
    }

    void Key(xkb_keysym_t sym, const std::string&) override {
        if (sym == XKB_KEY_Escape) {
            if (fParent) fParent->CloseChild();
            else gMenus.CloseAll();
        } else if (sym == XKB_KEY_Down || sym == XKB_KEY_Up) {
            int n = static_cast<int>(fItems.size());
            for (int step = 1; step <= n; ++step) {
                int idx = ((fHovered < 0 ? (sym == XKB_KEY_Down ? -1 : 0) : fHovered)
                    + (sym == XKB_KEY_Down ? step : -step) + n * 2) % n;
                if (Selectable(idx)) { fHovered = idx; break; }
            }
            ScrollToRow(fHovered);
            Redraw();
        } else if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && fHovered >= 0) {
            Activate(fHovered);
        } else if (sym == XKB_KEY_Right && Selectable(fHovered) && fItems[fHovered].submenu) {
            OpenSubmenuAt(fHovered);
        } else if (sym == XKB_KEY_Left && fParent) {
            fParent->CloseChild();
        }
    }

    std::function<void()> onPointerLeave;
    bool PointerInside() const {
        if (fPointerInside) return true;
        return fChild && fChild->PointerInside();
    }

    void CloseChild() {
        if (fSubmenuTimer) { g_source_remove(fSubmenuTimer); fSubmenuTimer = 0; }
        if (fChild) {
            // Deferred: we may be inside one of the child's own callbacks.
            PopupMenu* raw = fChild.release();
            fChildIndex = -1;
            RunLater([raw]() { delete raw; });
            Redraw();
        }
    }

private:
    static constexpr double kFontSize = 12.0;
    static constexpr double kRowH = 22.0;
    static constexpr double kSepH = 9.0;
    static constexpr double kPadX = 12.0;
    static constexpr double kPadY = 4.0;
    static constexpr double kPillR = (kRowH - 2.0) / 2.0;   // the pill's round ends, and the radius of the trail's bends
    // a row of a level that is this much off its parent's row (px) is taken as level with it: a step that small can't hold the rounded
    // corner and the fillet of a real one, which then show as a thorn at the join
    static constexpr float kStep = 3.0f;
    static constexpr double kOverlap = 20.0;                // a level opens this far over its parent, covering its arrows
    double BodyW() const { return width; }
    static constexpr double kLeftColumn = 34.0;
    static constexpr double kValueColumnW = 54.0;
    static constexpr double kBarW = 80.0;
    static constexpr double kMemBarW = 100.0;   // the memory rows' bar, as ProcessController's
    double fNumbersW = 0;                       // room for a memory row's two sizes
    static constexpr double kArrowH = 16.0;   // scroll arrow strips at the top and bottom
    static constexpr double kScreenMargin = 24.0;

    static double ThumbW() { return gSettings.previewWidth; }
    static double ThumbH() { return gSettings.previewWidth * 110.0 / 180.0; }
    static double RowHeight(const MenuItem& it) {
        if (it.separator) return kSepH;
        return it.wantThumb ? kRowH + ThumbH() + 8.0 : kRowH;   // title line, then its thumbnail
    }

    static void DrawThumbCard(cairo_t* cr, const MenuItem& it, double x, double y, double w, double h) {
        RoundedRectPath(cr, x + 0.5, y + 0.5, w - 1, h - 1, 4.0);
        cairo_set_source_rgba(cr, 14 / 255.0, 14 / 255.0, 18 / 255.0, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 60 / 255.0, 62 / 255.0, 72 / 255.0, 1.0);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        if (!it.thumb) {
            double tw = 0, th = 0;
            MeasureText("...", 14, false, &tw, &th);
            DrawText(cr, "...", x + (w - tw) / 2, y + (h - th) / 2, 14, false, RGBA{0.5, 0.5, 0.55, 1.0});
            return;
        }
        double iw = cairo_image_surface_get_width(it.thumb.get());
        double ih = cairo_image_surface_get_height(it.thumb.get());
        if (iw <= 0 || ih <= 0) return;
        double s = std::min((w - 4) / iw, (h - 4) / ih);
        cairo_save(cr);
        RoundedRectPath(cr, x + 1, y + 1, w - 2, h - 2, 3.5);
        cairo_clip(cr);
        cairo_translate(cr, x + (w - iw * s) / 2, y + (h - ih * s) / 2);
        cairo_scale(cr, s, s);
        cairo_set_source_surface(cr, it.thumb.get(), 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
        cairo_paint(cr);
        cairo_restore(cr);
    }

    bool Selectable(int i) const {
        return i >= 0 && i < static_cast<int>(fItems.size()) && !fItems[i].separator && !fItems[i].header && fItems[i].enabled;
    }

    void Measure() {
        fHasLeftColumn = false;
        bool hasBars = false;
        bool hasSubmenus = false;
        bool hasThumbs = false;
        bool hasMem = false;
        double maxLabel = 0;
        double h = kPadY * 2;
        for (const auto& it : fItems) {
            h += RowHeight(it);
            if (it.separator) continue;
            if (it.icon || !it.iconName.empty() || it.check != kCheckNone) fHasLeftColumn = true;
            if (it.barPercent >= 0) hasBars = true;
            if (it.memRow) hasMem = true;
            if (it.submenu && !it.noArrow) hasSubmenus = true;
            if (it.wantThumb) hasThumbs = true;
            double tw = 0;
            MeasureText(it.label, kFontSize, it.header, &tw, nullptr);
            maxLabel = std::max(maxLabel, tw);
        }
        double left = fHasLeftColumn ? kLeftColumn : kPadX;
        double w;
        if (hasMem) {
            double sizeW = 0;
            MeasureText("95.37 MiB", kFontSize, false, &sizeW, nullptr);
            fNumbersW = 2 * sizeW + 20;
            fNameColumnW = std::clamp(maxLabel + 16, 120.0, 280.0);
            w = left + fNameColumnW + fNumbersW + kMemBarW + kPadX + 4;
        } else if (hasBars) {
            fNameColumnW = std::clamp(maxLabel + 16, 120.0, 280.0);
            w = left + fNameColumnW + kValueColumnW + kBarW + kPadX + 4 + (hasSubmenus ? 14 : 0);
        } else if (fCentered) {
            w = std::clamp(maxLabel + 16, 100.0, 320.0);
        } else {
            w = std::clamp(left + maxLabel + kPadX + 22, 150.0, 420.0);
        }
        if (hasThumbs) w = std::max(w, ThumbW() + kPadX * 2);
        fWidth = static_cast<int>(std::ceil(w));
        fContentH = h;
        fHeight = static_cast<int>(std::ceil(std::min(h, MaxHeight())));
    }

    double ContentHeight() const {
        double h = kPadY * 2;
        for (const auto& it : fItems) h += RowHeight(it);
        return h;
    }

    static double MaxHeight() {
        int screen = MenuScreenHeight();
        if (screen <= 0) return 1e9; // unknown: the compositor's resize constraint still applies
        return std::max(kRowH * 6, screen - kScreenMargin * 2);
    }

    // ---- Scrolling ------------------------------------------------------
    bool Scrollable() const { return height > 0 && fContentH > height + 0.5; }
    double ViewTop() const { return Scrollable() ? kArrowH : 0.0; }
    double ViewBottom() const { return Scrollable() ? height - kArrowH : static_cast<double>(height); }
    double MaxScroll() const { return std::max(0.0, fContentH - (ViewBottom() - ViewTop())); }

    void ClampScroll() { fScroll = std::clamp(fScroll, 0.0, MaxScroll()); }

    void ScrollBy(double delta) {
        double before = fScroll;
        fScroll += delta;
        ClampScroll();
        if (fScroll == before) return;
        CloseChild(); // its anchor row just moved
        if (fPointerInside) {
            fHovered = RowAt(gWl.pointerY);
            ScheduleSubmenu();
        }
        Redraw();
    }

    void ScrollToRow(int row) {
        if (row < 0 || !Scrollable()) return;
        double top = kPadY;
        for (int i = 0; i < row; ++i) top += RowHeight(fItems[i]);
        double viewH = ViewBottom() - ViewTop();
        if (top < fScroll) fScroll = top - kPadY;
        else if (top + RowHeight(fItems[row]) > fScroll + viewH) fScroll = top + RowHeight(fItems[row]) + kPadY - viewH;
        ClampScroll();
    }

    void SetAutoScroll(int dir) {
        if (dir == fScrollDir) return;
        fScrollDir = dir;
        if (fScrollTimer) { g_source_remove(fScrollTimer); fScrollTimer = 0; }
        if (dir == 0) return;
        fScrollTimer = g_timeout_add(30, [](gpointer p) -> gboolean {
            auto* self = static_cast<PopupMenu*>(p);
            self->ScrollBy(self->fScrollDir * 8.0);
            return G_SOURCE_CONTINUE;
        }, this);
    }

    void DrawScrollArrows(cairo_t* cr) {
        const double w = BodyW(), h = height;
        auto arrow = [&](double cy, bool up, bool active, bool hot) {
            double cx = w / 2, d = up ? -1 : 1;   // (the lit strip itself is DrawHighlight's)
            cairo_new_path(cr);
            cairo_move_to(cr, cx - 5, cy - 2.5 * d);
            cairo_line_to(cr, cx, cy + 2.5 * d);
            cairo_line_to(cr, cx + 5, cy - 2.5 * d);
            cairo_close_path(cr);
            RGBA glyph = (hot && active) ? PillGfx::TextOn(PillGfx::Hot()) : PillGfx::TextOn(PillGfx::Fill());
            cairo_set_source_rgba(cr, glyph.r, glyph.g, glyph.b, active ? 0.9 : 0.25);
            cairo_fill(cr);
        };
        arrow(kArrowH / 2, true, fScroll > 0.5, fScrollDir < 0);
        arrow(h - kArrowH / 2, false, fScroll < MaxScroll() - 0.5, fScrollDir > 0);
        const RGBA line = PillGfx::Mix(PillGfx::Fill(), AccentColor(), 0.3);
        cairo_set_source_rgba(cr, line.r, line.g, line.b, 1.0);
        cairo_rectangle(cr, 10, kArrowH - 1, w - 20, 1);
        cairo_rectangle(cr, 10, h - kArrowH, w - 20, 1);
        cairo_fill(cr);
    }

    int RowAt(double y) const {
        if (y < ViewTop() || y >= ViewBottom()) return -1;
        y = y - ViewTop() + fScroll;
        double top = kPadY;
        for (size_t i = 0; i < fItems.size(); ++i) {
            double rh = RowHeight(fItems[i]);
            if (y >= top && y < top + rh) return fItems[i].separator ? -1 : static_cast<int>(i);
            top += rh;
        }
        return -1;
    }

    // Row's top edge in surface coordinates, scrolling included but not clamped.
    double RowTopRaw(int row) const {
        double top = ViewTop() + kPadY - fScroll;
        for (int i = 0; i < row && i < static_cast<int>(fItems.size()); ++i) top += RowHeight(fItems[i]);
        return top;
    }

    // Rounded rectangle with a separate radius per corner (0 = square).
    static void CornerRectPath(cairo_t* cr, double x, double y, double w, double h,
        double tl, double tr, double br, double bl) {
        cairo_new_sub_path(cr);
        cairo_arc(cr, x + w - tr, y + tr, tr, -M_PI / 2, 0);
        cairo_arc(cr, x + w - br, y + h - br, br, 0, M_PI / 2);
        cairo_arc(cr, x + bl, y + h - bl, bl, M_PI / 2, M_PI);
        cairo_arc(cr, x + tl, y + tl, tl, M_PI, 3 * M_PI / 2);
        cairo_close_path(cr);
    }

    // The menu as one pill, with the lit row and the snake trail on it: the pill is the Selector Color in a light tint, the
    // lit row and the trail are the Selector Color itself, and the trail is shaded like a raised round bar. A submenu opens
    // over its parent, and the trail runs unbroken from the root menu along the path of open submenus: the row that opened
    // a submenu runs flush to the shared edge, the submenu's row meets it flush, and the submenu adds a bar down that edge to
    // wherever its own highlighted row sits. Everything is worked out per pixel, in device pixels.
    void DrawPill(cairo_t* cr) {
        using namespace PillGfx;
        cairo_matrix_t m;
        cairo_get_matrix(cr, &m);
        const float S = static_cast<float>(m.xx);
        const int W = std::max(1, static_cast<int>(std::lround(width * S))), H = std::max(1, static_cast<int>(std::lround(height * S)));
        const double w = BodyW();
        const float h = static_cast<float>(height);
        const float kR = static_cast<float>(kPillR);
        const float kBarW = kR;

        std::vector<Piece> pieces;
        std::vector<Fillet> fillets;
        const bool trail = gSettings.snakeTrail;   // off: each menu keeps its own, unjoined selector
        const bool parentLink = trail && fParent && fParent->fChild.get() == this && fParent->fChildIndex >= 0 &&
            fParent->fChildIndex < static_cast<int>(fParent->fItems.size()) &&
            (fParent->fHovered < 0 || fParent->fHovered == fParent->fChildIndex);
        const bool parentOnLeft = popupX >= 0;
        const int own = fChild ? fChildIndex : fHovered;   // my row on the trail

        // The parent's row, in my coordinates.
        float pTop = 0, pBottom = 0;
        if (parentLink) {
            pTop = static_cast<float>(fParent->RowTopRaw(fParent->fChildIndex) - popupY + 1);
            pBottom = pTop - 1 + static_cast<float>(RowHeight(fParent->fItems[fParent->fChildIndex])) - 1;
        }
        auto cornerR = [&](bool flush, bool exposed) { return (!flush || exposed) ? kR : 0.0f; };

        // While the pointer sits on a scroll arrow (the menu scrolls), that strip is the lit element.
        int arrowDir = 0;
        if (Scrollable()) {
            if (fScrollDir < 0 && fScroll > 0.5) arrowDir = -1;
            else if (fScrollDir > 0 && fScroll < MaxScroll() - 0.5) arrowDir = 1;
        }

        // One lit piece spanning [top, bottom]. `onTrail`: it is my link to the parent. Clipped to the scrolling view, which is
        // why it is done by hand: the arrow strips lie outside it and must still be able to light up.
        auto addPiece = [&](float top, float bottom, bool childEdge, bool childOnRight, bool onTrail, bool arrow) {
            float vt = arrow ? 0.0f : static_cast<float>(ViewTop()), vb = arrow ? h : static_cast<float>(ViewBottom());
            bool cutTop = top < vt, cutBottom = bottom > vb;
            float t = std::max(top, vt), b = std::min(bottom, vb);
            if (b <= t) return;
            bool leftFlush = (childEdge && !childOnRight) || (onTrail && parentOnLeft);
            bool rightFlush = (childEdge && childOnRight) || (onTrail && !parentOnLeft);
            float x0 = leftFlush ? 0.0f : 3.0f, x1 = rightFlush ? static_cast<float>(w) : static_cast<float>(w) - 3.0f;
            bool expTop = onTrail && top < pTop - kStep, expBottom = onTrail && bottom > pBottom + kStep;
            float tl = cutTop ? 0.0f : cornerR(leftFlush, onTrail && parentOnLeft && expTop);
            float tr = cutTop ? 0.0f : cornerR(rightFlush, onTrail && !parentOnLeft && expTop);
            float br = cutBottom ? 0.0f : cornerR(rightFlush, onTrail && !parentOnLeft && expBottom);
            float bl = cutBottom ? 0.0f : cornerR(leftFlush, onTrail && parentOnLeft && expBottom);
            pieces.push_back({x0, t, x1 - x0, b - t, tl, tr, br, bl});
        };

        double y = ViewTop() + kPadY - fScroll;
        float ownTop = 0, ownBottom = 0;
        bool hasOwn = false;
        for (size_t i = 0; i < fItems.size(); ++i) {
            const MenuItem& it = fItems[i];
            const double rh = RowHeight(it);
            if (!it.separator) {
                bool hovered = (static_cast<int>(i) == fHovered) && it.enabled && !it.header;
                bool open = fChild && static_cast<int>(i) == fChildIndex && (fHovered < 0 || fHovered == fChildIndex);
                bool parentRow = parentLink && static_cast<int>(i) == own && !arrowDir;
                if (parentRow) { ownTop = static_cast<float>(y + 1); ownBottom = static_cast<float>(y + rh - 1); hasOwn = true; }
                if ((hovered || open || parentRow) && y + rh > ViewTop() && y < ViewBottom()) {
                    bool childOnRight = open && fChild->popupX >= 0;
                    addPiece(static_cast<float>(y + 1), static_cast<float>(y + rh - 1), open && trail, childOnRight, parentRow, false);
                }
            }
            y += rh;
        }
        if (arrowDir) {
            ownTop = arrowDir < 0 ? 2.0f : h - static_cast<float>(kArrowH) + 1;
            ownBottom = arrowDir < 0 ? static_cast<float>(kArrowH) - 1 : h - 2.0f;
            hasOwn = true;
            addPiece(ownTop, ownBottom, false, false, parentLink, true);
        }
        fTrailBar = TrailBar();
        if (parentLink) {
            // Bridge my parent's row to mine.
            float top = pTop, bottom = pBottom;
            if (hasOwn && ownBottom > ownTop) { top = std::min(top, ownTop); bottom = std::max(bottom, ownBottom); }
            top = std::max(top, 0.0f);
            bottom = std::min(bottom, h);
            if (bottom > top) {
                // Where the bar runs past the parent's row its free end (the corner on the parent's side) is round like a
                // pill's end; otherwise the corner beside the lit row is.
                const bool extTop = top < pTop - kStep, extBottom = bottom > pBottom + kStep;
                const float outerT = extTop ? kR : 0.0f, innerT = extTop ? 0.0f : kR;
                const float outerB = extBottom ? kR : 0.0f, innerB = extBottom ? 0.0f : kR;
                if (parentOnLeft) pieces.push_back({0, top, kBarW, bottom - top, outerT, innerT, innerB, outerB});
                else pieces.push_back({static_cast<float>(w) - kBarW, top, kBarW, bottom - top, innerT, outerT, outerB, innerB});
                fTrailBar.valid = true;
                fTrailBar.onRight = !parentOnLeft;
                fTrailBar.top = top;
                fTrailBar.bottom = bottom;
                if (hasOwn && ownBottom > ownTop) {
                    float ex = parentOnLeft ? kBarW : static_cast<float>(w) - kBarW;
                    int dx = parentOnLeft ? 1 : -1;
                    if (top < ownTop - kStep) fillets.push_back({ex, ownTop, dx, -1});
                    if (bottom > ownBottom + kStep) fillets.push_back({ex, ownBottom, dx, 1});
                }
            }
        }

        // The pill (its corner next to the parent is square, and so is the one at the bottom when this level ends within its
        // parent's height) is a path; only the lit shapes and the shading round them are worked out per pixel, in a box
        // round them (a long folder menu is a lot of pixels, and the lit row a small part of them).
        const bool overParent = fParent && fParent->fChild.get() == this;
        const bool squareBottom = overParent && popupY + height <= fParent->height;
        const double tlR = (overParent && parentOnLeft) ? 0.0 : kR;
        const double trR = (overParent && !parentOnLeft) ? 0.0 : kR;
        const double blR = (squareBottom && parentOnLeft) ? 0.0 : kR;
        const double brR = (squareBottom && !parentOnLeft) ? 0.0 : kR;
        const RGBA fill = Fill(), hot = Hot();
        cairo_save(cr);
        CornerRectPath(cr, 0, 0, w, height, tlR, trR, brR, blR);
        cairo_set_source_rgba(cr, fill.r, fill.g, fill.b, 1.0);
        cairo_fill(cr);
        cairo_restore(cr);

        float fx0 = static_cast<float>(w), fy0 = h, fx1 = 0, fy1 = 0;
        for (const Piece& p : pieces) {
            fx0 = std::min(fx0, p.x); fy0 = std::min(fy0, p.y);
            fx1 = std::max(fx1, p.x + p.w); fy1 = std::max(fy1, p.y + p.h);
        }
        for (const Fillet& f : fillets) {
            fx0 = std::min(fx0, std::min(f.x, f.x + f.dx * kR)); fy0 = std::min(fy0, std::min(f.y, f.y + f.dy * kR));
            fx1 = std::max(fx1, std::max(f.x, f.x + f.dx * kR)); fy1 = std::max(fy1, std::max(f.y, f.y + f.dy * kR));
        }
        const int margin = 10;   // (what the shading reaches)
        const int bx0 = std::max(0, static_cast<int>(std::floor(fx0 * S)) - margin);
        const int by0 = std::max(0, static_cast<int>(std::floor(fy0 * S)) - margin);
        const int bx1 = std::min(W - 1, static_cast<int>(std::ceil(fx1 * S)) + margin);
        const int by1 = std::min(H - 1, static_cast<int>(std::ceil(fy1 * S)) + margin);
        if (bx1 < bx0 || by1 < by0) return;
        const int BW = bx1 - bx0 + 1, BH = by1 - by0 + 1;

        std::vector<float> lit(static_cast<size_t>(BW) * BH, 0.0f), shade;
        for (const Piece& p : pieces) {
            int x0 = std::max(bx0, static_cast<int>(std::floor(p.x * S)) - 1), x1 = std::min(bx1, static_cast<int>(std::ceil((p.x + p.w) * S)) + 1);
            int y0 = std::max(by0, static_cast<int>(std::floor(p.y * S)) - 1), y1 = std::min(by1, static_cast<int>(std::ceil((p.y + p.h) * S)) + 1);
            for (int yy = y0; yy <= y1; ++yy)
                for (int xx = x0; xx <= x1; ++xx) {
                    float c = RoundRectCoverage(xx + 0.5f, yy + 0.5f, p.x * S, p.y * S, p.w * S, p.h * S, p.tl * S, p.tr * S,
                        p.br * S, p.bl * S);
                    float& dst = lit[static_cast<size_t>(yy - by0) * BW + (xx - bx0)];
                    dst = std::max(dst, c);
                }
        }
        for (const Fillet& f : fillets) {
            const float fr = kR * S;
            int x0 = std::max(bx0, static_cast<int>(std::floor(std::min(f.x * S, f.x * S + f.dx * fr))) - 1);
            int x1 = std::min(bx1, static_cast<int>(std::ceil(std::max(f.x * S, f.x * S + f.dx * fr))) + 1);
            int y0 = std::max(by0, static_cast<int>(std::floor(std::min(f.y * S, f.y * S + f.dy * fr))) - 1);
            int y1 = std::min(by1, static_cast<int>(std::ceil(std::max(f.y * S, f.y * S + f.dy * fr))) + 1);
            for (int yy = y0; yy <= y1; ++yy)
                for (int xx = x0; xx <= x1; ++xx) {
                    float c = FilletCoverage(xx + 0.5f, yy + 0.5f, f.x * S, f.y * S, f.dx, f.dy, fr);
                    float& dst = lit[static_cast<size_t>(yy - by0) * BW + (xx - bx0)];
                    dst = std::max(dst, c);
                }
        }
        // (the lit shapes stay inside the pill's corners: its coverage is worked out only where a corner is)
        const float panelR = std::min(kR, std::min(static_cast<float>(w), h) / 2.0f) * S;
        const int cornerSize = static_cast<int>(std::ceil(panelR)) + 1;
        for (int y = 0; y < BH; ++y) {
            const int py = by0 + y;
            const bool cornerRow = py < cornerSize || py >= H - cornerSize;
            if (!cornerRow) continue;
            for (int x = 0; x < BW; ++x) {
                const int px = bx0 + x;
                if (px >= cornerSize && px < W - cornerSize) continue;
                lit[static_cast<size_t>(y) * BW + x] *= RoundRectCoverage(px + 0.5f, py + 0.5f, 0.0f, 0.0f, static_cast<float>(W),
                    static_cast<float>(H), static_cast<float>(tlR * S), static_cast<float>(trR * S), static_cast<float>(brR * S),
                    static_cast<float>(blR * S));
            }
        }
        RaisedShade(lit, BW, BH, S, shade);

        cairo_surface_t* img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, BW, BH);
        if (cairo_surface_status(img) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(img); return; }
        uint8_t* bits = cairo_image_surface_get_data(img);
        const int stride = cairo_image_surface_get_stride(img);
        for (int yy = 0; yy < BH; ++yy) {
            uint32_t* row = reinterpret_cast<uint32_t*>(bits + yy * stride);
            for (int xx = 0; xx < BW; ++xx) {
                size_t k = static_cast<size_t>(yy) * BW + xx;
                float a = lit[k];
                if (a <= 0.0f) { row[xx] = 0; continue; }
                float cr_ = static_cast<float>(hot.r * 255), cg = static_cast<float>(hot.g * 255), cb = static_cast<float>(hot.b * 255);
                float rs = shade[k];
                if (rs > 0.0f) { cr_ += (255.0f - cr_) * rs; cg += (255.0f - cg) * rs; cb += (255.0f - cb) * rs; }
                else if (rs < 0.0f) { cr_ *= 1.0f + rs; cg *= 1.0f + rs; cb *= 1.0f + rs; }
                auto ch = [&](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 255.0f) * a)); };
                row[xx] = (static_cast<uint32_t>(std::lround(a * 255.0f)) << 24) | (ch(cr_) << 16) | (ch(cg) << 8) | ch(cb);
            }
        }
        cairo_surface_mark_dirty(img);
        cairo_save(cr);
        cairo_identity_matrix(cr);
        cairo_set_source_surface(cr, img, bx0, by0);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_destroy(img);
    }


    // Row's top edge in surface coordinates (after scrolling).
    double RowTop(int row) const {
        double top = ViewTop() + kPadY - fScroll;
        for (int i = 0; i < row && i < static_cast<int>(fItems.size()); ++i) top += RowHeight(fItems[i]);
        return std::clamp(top, 0.0, std::max(0.0, height - kRowH));
    }

    void ScheduleSubmenu() {
        if (fSubmenuTimer) { g_source_remove(fSubmenuTimer); fSubmenuTimer = 0; }
        if (fChild && fChildIndex == fHovered) return;
        fSubmenuTimer = g_timeout_add(180, [](gpointer p) -> gboolean {
            auto* self = static_cast<PopupMenu*>(p);
            self->fSubmenuTimer = 0;
            if (self->fChild && self->fChildIndex != self->fHovered) self->CloseChild();
            if (self->Selectable(self->fHovered) && self->fItems[self->fHovered].submenu && !self->fChild) {
                self->OpenSubmenu(self->fHovered);
            }
            return G_SOURCE_REMOVE;
        }, this);
    }

    void OpenSubmenu(int row) {
        std::vector<MenuItem> sub = fItems[row].submenu();
        if (sub.empty()) {
            MenuItem empty;
            empty.label = "(empty)";
            empty.enabled = false;
            sub.push_back(empty);
        }
        auto child = std::make_unique<PopupMenu>(std::move(sub), this, fGrabbing, false);
        PopupAnchor a;
        // The anchor spans the menu minus the overlap at both ends, so the submenu opens that far over us
        // whichever side it opens on: opening to the right it starts at the anchor's right end, flipped
        // to the left it ends at the anchor's left end.
        a.x = static_cast<int>(kOverlap);
        a.y = static_cast<int>(RowTop(row));
        a.w = width - static_cast<int>(2 * kOverlap);
        a.h = static_cast<int>(kRowH);
        a.anchor = XDG_POSITIONER_ANCHOR_TOP_RIGHT;
        a.gravity = XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT;
        a.constraints = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y |
                        XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y;
        a.offsetY = -static_cast<int>(kPadY);
        PopupMenu* raw = child.get();
        uint32_t serial = fGrabbing ? gWl.lastInputSerial : 0;
        if (!raw->CreatePopup(nullptr, xdgSurface, a, raw->MeasuredWidth(), raw->MeasuredHeight(), serial)) return;
        raw->onDismissed = [this]() { CloseChild(); };
        raw->onPositioned = [this]() { Redraw(); };   // the trail between us depends on where it landed
        if (fItems[row].liveMs > 0) raw->SetLiveSource(fItems[row].submenu, fItems[row].liveMs);
        fChild = std::move(child);
        fChildIndex = row;
        Redraw();
    }

    void Activate(int row) {
        if (!Selectable(row)) return;
        MenuItem& it = fItems[row];
        if (it.submenu && !it.action) {
            OpenSubmenuAt(row);
            return;
        }
        if (!it.action) return;
        auto action = it.action;
        // Close first, then run -- an action often opens another surface.
        if (fGrabbing) gMenus.CloseAll();
        RunLater(action);
    }

    void OpenSubmenuAt(int row) {
        if (fChild && fChildIndex == row) return;
        CloseChild();
        OpenSubmenu(row);
    }

    std::vector<MenuItem> fItems;
    PopupMenu* fParent = nullptr;
    std::unique_ptr<PopupMenu> fChild;
    int fChildIndex = -1;
    bool fGrabbing = true;
    bool fCentered = false;
    bool fHasLeftColumn = false;
    bool fPointerInside = false;
    double fNameColumnW = 200;
    int fWidth = 150, fHeight = 30;
    int fHovered = -1;
    guint fSubmenuTimer = 0;
    guint fLiveTimer = 0;
    std::function<std::vector<MenuItem>()> fLiveSource;
    double fContentH = 0;     // full height of all rows; more than `height` means we scroll
    double fScroll = 0;
    int fScrollDir = 0;       // auto-scroll while hovering an arrow strip
    guint fScrollTimer = 0;
    // The part of my edge that the trail's vertical bar covers (so the arrows of the rows on it are not drawn: the snake
    // passes through them).
    struct TrailBar { bool valid = false; bool onRight = false; float top = 0, bottom = 0; };
    TrailBar fTrailBar;
};

void MenuManager::Open(zwlr_layer_surface_v1* parentLayer, const PopupAnchor& anchor, std::vector<MenuItem> items,
    uint32_t serial, std::function<std::vector<MenuItem>()> liveSource, unsigned liveIntervalMs) {
    CloseAll();
    CloseHover();
    if (items.empty()) return;
    auto menu = std::make_unique<PopupMenu>(std::move(items), nullptr, true, false);
    PopupAnchor a = anchor;
    a.constraints |= XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y;
    if (!menu->CreatePopup(parentLayer, nullptr, a, menu->MeasuredWidth(), menu->MeasuredHeight(), serial)) return;
    menu->onDismissed = [this]() { CloseAll(); };
    if (liveSource) menu->SetLiveSource(std::move(liveSource), liveIntervalMs);
    fRoot = std::move(menu);
    if (onStateChanged) onStateChanged();
}

void MenuManager::OpenHover(zwlr_layer_surface_v1* parentLayer, const PopupAnchor& anchor, std::vector<MenuItem> items,
    bool centered) {
    CloseHover();
    if (items.empty() || fRoot) return;
    auto menu = std::make_unique<PopupMenu>(std::move(items), nullptr, false, centered);
    PopupAnchor a = anchor;
    a.constraints |= XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y;
    if (!menu->CreatePopup(parentLayer, nullptr, a, menu->MeasuredWidth(), menu->MeasuredHeight(), 0)) return;
    menu->onDismissed = [this]() { CloseHover(); };
    fHover = std::move(menu);
    if (onStateChanged) onStateChanged();
}

void MenuManager::UpdateHover(std::vector<MenuItem> items) {
    if (fHover) fHover->ReplaceItems(std::move(items));
}

void MenuManager::RedrawHover() {
    if (fHover) fHover->Redraw();
}

bool MenuManager::PointerInHover() const {
    return fHover && fHover->PointerInside();
}

void MenuManager::CloseAll() {
    if (fRoot) {
        PopupMenu* raw = fRoot.release();
        RunLater([raw]() { delete raw; });
        fClosedAt = NowMs();
        if (onStateChanged) onStateChanged();
    }
}

void MenuManager::CloseHover() {
    if (fHover) {
        PopupMenu* raw = fHover.release();
        RunLater([raw]() { delete raw; });
        if (onHoverClosed) onHoverClosed();
        if (onStateChanged) onStateChanged();
    }
}

static std::string XdgUserDir(GUserDirectory which, const char* fallback) {
    const char* d = g_get_user_special_dir(which);
    if (d && *d) return d;
    return HomeDir() + "/" + fallback;
}

// Folder icons for the XDG special directories, like Tracker's special
// folder icons (home, Desktop, ...). Plain "folder" otherwise.
static std::string FolderIconFor(const std::string& path) {
    static const std::vector<std::pair<GUserDirectory, const char*>> kSpecial = {
        {G_USER_DIRECTORY_DESKTOP, "user-desktop"},
        {G_USER_DIRECTORY_DOCUMENTS, "folder-documents"},
        {G_USER_DIRECTORY_DOWNLOAD, "folder-download"},
        {G_USER_DIRECTORY_MUSIC, "folder-music"},
        {G_USER_DIRECTORY_PICTURES, "folder-pictures"},
        {G_USER_DIRECTORY_PUBLIC_SHARE, "folder-publicshare"},
        {G_USER_DIRECTORY_TEMPLATES, "folder-templates"},
        {G_USER_DIRECTORY_VIDEOS, "folder-videos"},
    };
    if (path == HomeDir()) return "user-home";
    for (const auto& sp : kSpecial) {
        const char* d = g_get_user_special_dir(sp.first);
        if (d && path == d && path != HomeDir()) return sp.second;
    }
    return "folder";
}

// Tracker's BNavMenu, rebuilt on plain directories: hovering a folder opens
// its contents as a submenu, clicking a folder opens it in the file manager,
// clicking a file opens it in its preferred application. Folders are listed
// first, hidden files are left out, and long folders scroll.
static std::vector<MenuItem> BuildNavMenu(const std::string& dir) {
    std::vector<MenuItem> items;
    DIR* d = opendir(dir.c_str());
    if (d == nullptr) {
        items.push_back(MenuItem::Header("Can't read this folder"));
        return items;
    }
    struct Entry { std::string name; bool isDir; std::string sortKey; };
    std::vector<Entry> entries;
    while (struct dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue; // hidden files, like Tracker's default
        std::string full = (dir == "/" ? "" : dir) + "/" + e->d_name;
        bool isDir = (e->d_type == DT_DIR) ||
                     ((e->d_type == DT_LNK || e->d_type == DT_UNKNOWN) && IsDirectory(full));
        // Case-insensitive, locale-aware order, as Tracker sorts names
        char* folded = g_utf8_casefold(e->d_name, -1);
        char* key = g_utf8_collate_key_for_filename(folded, -1);
        entries.push_back({e->d_name, isDir, key});
        g_free(key);
        g_free(folded);
    }
    closedir(d);
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.isDir != b.isDir) return a.isDir;
        return a.sortKey < b.sortKey;
    });
    // Folders like /usr/bin hold thousands of entries; past this many the
    // last row opens the folder itself instead.
    const size_t kMaxEntries = 1000;
    for (size_t i = 0; i < entries.size() && i < kMaxEntries; ++i) {
        const Entry& e = entries[i];
        std::string full = (dir == "/" ? "" : dir) + "/" + e.name;
        MenuItem item;
        item.label = e.name;
        item.action = [full]() { OpenPath(full); };
        if (e.isDir) {
            item.iconName = FolderIconFor(full);
            item.submenu = [full]() { return BuildNavMenu(full); };
        } else {
            char* type = g_content_type_guess(e.name.c_str(), nullptr, 0, nullptr);
            GIcon* gicon = type ? g_content_type_get_icon(type) : nullptr;
            item.iconName = AppDatabase::IconNameFor(gicon);
            if (gicon) g_object_unref(gicon);
            g_free(type);
        }
        items.push_back(item);
    }
    if (entries.size() > kMaxEntries) {
        items.push_back(MenuItem::Separator());
        MenuItem more;
        more.label = "Open folder to see " + std::to_string(entries.size() - kMaxEntries) + " more\u2026";
        more.iconName = "folder-open";
        more.action = [dir]() { OpenPath(dir); };
        items.push_back(more);
    }
    return items;
}

static std::vector<MenuItem> BuildPlacesMenu() {
    std::vector<MenuItem> items;
    auto addPlace = [&](const std::string& label, const std::string& icon, const std::string& path) {
        if (!IsDirectory(path)) return;
        MenuItem m;
        m.label = label;
        m.iconName = icon;
        m.submenu = [path]() { return BuildNavMenu(path); };
        m.action = [path]() { OpenPath(path); };
        items.push_back(m);
    };
    addPlace("Home", "user-home", HomeDir());
    addPlace("Desktop", "user-desktop", XdgUserDir(G_USER_DIRECTORY_DESKTOP, "Desktop"));
    addPlace("Documents", "folder-documents", XdgUserDir(G_USER_DIRECTORY_DOCUMENTS, "Documents"));
    addPlace("Downloads", "folder-download", XdgUserDir(G_USER_DIRECTORY_DOWNLOAD, "Downloads"));
    addPlace("Music", "folder-music", XdgUserDir(G_USER_DIRECTORY_MUSIC, "Music"));
    addPlace("Pictures", "folder-pictures", XdgUserDir(G_USER_DIRECTORY_PICTURES, "Pictures"));
    addPlace("Videos", "folder-videos", XdgUserDir(G_USER_DIRECTORY_VIDEOS, "Videos"));
    items.push_back(MenuItem::Separator());
    addPlace("File System", "drive-harddisk", "/");
    return items;
}

// =========================================================================
// EGL / OPENGL HELPERS FOR THE DOCK
// =========================================================================
// The dock keeps the Haiku build's fixed-function GL 2.1 rendering. Every
// texture and color is kept *premultiplied* (cairo's native format, and what
// Wayland compositors expect in the buffer), so one blend mode covers
// everything: glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA).
struct GLTexture {
    GLuint id = 0;
    int width = 0, height = 0;         // device pixels
    double logicalW = 0, logicalH = 0; // logical size it should be drawn at
};

static void DeleteTexture(GLTexture& t) {
    if (t.id) glDeleteTextures(1, &t.id);
    t = GLTexture();
}

static GLTexture UploadTexture(cairo_surface_t* s, double logicalW = -1, double logicalH = -1) {
    GLTexture t;
    if (s == nullptr) return t;
    cairo_surface_flush(s);
    t.width = cairo_image_surface_get_width(s);
    t.height = cairo_image_surface_get_height(s);
    int stride = cairo_image_surface_get_stride(s);
    t.logicalW = logicalW > 0 ? logicalW : t.width;
    t.logicalH = logicalH > 0 ? logicalH : t.height;
    glGenTextures(1, &t.id);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
    // cairo ARGB32 is native-endian 0xAARRGGBB == BGRA bytes on little-endian.
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.width, t.height, 0, GL_BGRA,
        GL_UNSIGNED_INT_8_8_8_8_REV, cairo_image_surface_get_data(s));
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    return t;
}

static GLTexture UploadImage(Image& img) {
    return UploadTexture(img.surface, img.logicalW, img.logicalH);
}

struct HRect {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool Contains(float x, float y) const { return x >= left && x <= right && y >= top && y <= bottom; }
    float Width() const { return right - left; }
    float Height() const { return bottom - top; }
};

// Straight (non-premultiplied) color in, premultiplied out.
static void SetColor(float r, float g, float b, float a) {
    glColor4f(r * a, g * a, b * a, a);
}

static void DrawFilledRect(const HRect& rc, float r, float g, float b, float a) {
    SetColor(r, g, b, a);
    glBegin(GL_QUADS);
    glVertex2f(rc.left, rc.top);
    glVertex2f(rc.right, rc.top);
    glVertex2f(rc.right, rc.bottom);
    glVertex2f(rc.left, rc.bottom);
    glEnd();
}

static void CornerArc(float cx, float cy, float radius, float startDeg, float endDeg) {
    const float degToRad = 3.14159265f / 180.0f;
    for (float a = startDeg; a <= endDeg + 0.01f; a += 10.0f) {
        glVertex2f(cx + radius * std::cos(a * degToRad), cy + radius * std::sin(a * degToRad));
    }
}

// ---- Smooth edges ----------------------------------------------------------
// There is no multisampling, and GL's smooth lines do nothing with premultiplied colours, so a rounded or slanted edge
// is smoothed by hand: it fades out over one pixel of the screen. A straight edge that lies on pixels stays as sharp.
static float gDevicePixel = 1.0f;                    // one pixel of the screen, in the units drawn in

typedef std::vector<std::pair<float, float>> Outline;      // convex, in either direction round
typedef std::function<void(float x, float y, float coverage)> OutlineVertex;      // sets colour (and so on), gives the point

static Outline RoundedOutline(const HRect& rc, float radius) {
    const float corners[4][3] = { { rc.right - radius, rc.top + radius, 270.0f }, { rc.right - radius, rc.bottom - radius, 0.0f },
        { rc.left + radius, rc.bottom - radius, 90.0f }, { rc.left + radius, rc.top + radius, 180.0f } };
    Outline outline;
    for (const auto& corner : corners) {
        for (float angle = corner[2]; angle <= corner[2] + 90.01f; angle += 7.5f) {
            const float rad = angle * 3.14159265f / 180.0f;
            outline.push_back({ corner[0] + radius * std::cos(rad), corner[1] + radius * std::sin(rad) });
        }
    }
    return outline;
}

// For each point of the outline, the step that moves its two edges outwards by 1.
static Outline OutlineNormals(Outline& points) {
    Outline kept;
    for (const auto& p : points)
        if (kept.empty() || std::hypot(p.first - kept.back().first, p.second - kept.back().second) > 0.05f) kept.push_back(p);
    while (kept.size() > 1 && std::hypot(kept.front().first - kept.back().first, kept.front().second - kept.back().second) <= 0.05f)
        kept.pop_back();
    points.swap(kept);
    const size_t n = points.size();
    float area = 0.0f;
    for (size_t i = 0; i < n; ++i)
        area += points[i].first * points[(i + 1) % n].second - points[(i + 1) % n].first * points[i].second;
    const float turn = area >= 0.0f ? 1.0f : -1.0f;
    auto edge = [&](size_t from) {
        const float dx = points[(from + 1) % n].first - points[from].first, dy = points[(from + 1) % n].second - points[from].second;
        const float length = std::max(0.0001f, std::hypot(dx, dy));
        return std::make_pair(turn * dy / length, -turn * dx / length);
    };
    Outline normals;
    for (size_t i = 0; i < n; ++i) {
        const auto a = edge((i + n - 1) % n), b = edge(i);
        float x = a.first + b.first, y = a.second + b.second;
        const float length = std::max(0.0001f, std::hypot(x, y));
        x /= length;
        y /= length;
        const float along = std::max(0.5f, x * a.first + y * a.second);
        normals.push_back({ x / along, y / along });
    }
    return normals;
}

// A band between the outline moved by `inner` and by `outer`, its coverage going from one to the other.
static void OutlineBand(const Outline& points, const Outline& normals, float inner, float innerCover, float outer,
        float outerCover, const OutlineVertex& vertex) {
    glBegin(GL_QUAD_STRIP);
    for (size_t k = 0; k <= points.size(); ++k) {
        const size_t i = k % points.size();
        vertex(points[i].first + normals[i].first * inner, points[i].second + normals[i].second * inner, innerCover);
        vertex(points[i].first + normals[i].first * outer, points[i].second + normals[i].second * outer, outerCover);
    }
    glEnd();
}

static void FillOutline(Outline points, const OutlineVertex& vertex) {
    const Outline normals = OutlineNormals(points);
    if (points.size() < 3) return;
    const float half = gDevicePixel * 0.5f;
    glBegin(GL_POLYGON);
    for (size_t i = 0; i < points.size(); ++i)
        vertex(points[i].first - normals[i].first * half, points[i].second - normals[i].second * half, 1.0f);
    glEnd();
    OutlineBand(points, normals, -half, 1.0f, half, 0.0f, vertex);
}

// A line one pixel wide along the outline.
static void StrokeOutline(Outline points, const OutlineVertex& vertex) {
    const Outline normals = OutlineNormals(points);
    if (points.size() < 3) return;
    OutlineBand(points, normals, -gDevicePixel, 0.0f, 0.0f, 1.0f, vertex);
    OutlineBand(points, normals, 0.0f, 1.0f, gDevicePixel, 0.0f, vertex);
}

// The one pixel outline of a rounded rectangle (see DrawFilledRoundedRect).
static void DrawRoundedRectOutline(const HRect& rc, float radius, float r, float g, float b, float a) {
    radius = std::min(radius, std::min(rc.Width(), rc.Height()) / 2.0f);
    const HRect inside{rc.left + 0.5f, rc.top + 0.5f, rc.right - 0.5f, rc.bottom - 0.5f};
    StrokeOutline(RoundedOutline(inside, radius), [=](float x, float y, float cover) {
        SetColor(r, g, b, a * cover);
        glVertex2f(x, y);
    });
}

static void DrawFilledRoundedRect(const HRect& rc, float radius, float r, float g, float b, float a) {
    radius = std::min(radius, std::min(rc.Width(), rc.Height()) / 2.0f);
    FillOutline(RoundedOutline(rc, radius), [=](float x, float y, float cover) {
        SetColor(r, g, b, a * cover);
        glVertex2f(x, y);
    });
}

// Draws a texture into a logical rect at the given opacity.
static void DrawTexture(const GLTexture& t, float left, float top, float w, float h, float alpha = 1.0f) {
    if (t.id == 0) return;
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glColor4f(alpha, alpha, alpha, alpha);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(left, top);
    glTexCoord2f(1, 0); glVertex2f(left + w, top);
    glTexCoord2f(1, 1); glVertex2f(left + w, top + h);
    glTexCoord2f(0, 1); glVertex2f(left, top + h);
    glEnd();
    glBindTexture(GL_TEXTURE_2D, 0);
    glDisable(GL_TEXTURE_2D);
}

struct EglState {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
};
static EglState gEgl;

static bool InitEgl() {
    gEgl.display = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(gWl.display));
    if (gEgl.display == EGL_NO_DISPLAY) return false;
    EGLint major = 0, minor = 0;
    if (!eglInitialize(gEgl.display, &major, &minor)) return false;
    if (!eglBindAPI(EGL_OPENGL_API)) {
        WarnLog("EGL has no desktop OpenGL support\n");
        return false;
    }
    const EGLint configAttribs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_NONE
    };
    EGLint count = 0;
    if (!eglChooseConfig(gEgl.display, configAttribs, &gEgl.config, 1, &count) || count == 0) return false;
    const EGLint contextAttribs[] = {
        EGL_CONTEXT_MAJOR_VERSION, 2,
        EGL_CONTEXT_MINOR_VERSION, 1,
        EGL_NONE
    };
    gEgl.context = eglCreateContext(gEgl.display, gEgl.config, EGL_NO_CONTEXT, contextAttribs);
    if (gEgl.context == EGL_NO_CONTEXT) return false;
    DebugLog("EGL %d.%d ready\n", major, minor);
    return true;
}

// =========================================================================
// TOPLEVEL (TASKBAR) BACKENDS
// =========================================================================
// One Toplevel per window, from whichever protocol the compositor offers:
//   * zwlr_foreign_toplevel_manager_v1 -- Hyprland, Sway, niri, labwc, Wayfire...
//   * org_kde_plasma_window_management -- KWin
// The dock groups them by app_id into one icon per application, the way the
// Haiku build groups windows by team.
struct Toplevel {
    uint64_t uid = 0;
    std::string title;
    std::string appId;
    std::string themedIcon;     // KWin tells us the icon name directly
    std::string uuid;           // KWin window uuid (screencast target)
    bool activated = false;
    bool minimized = false;
    bool maximized = false;
    bool fullscreen = false;
    bool skipTaskbar = false;
    bool hasParent = false;     // transient dialogs are folded into their parent
    bool ready = false;
    bool onAllDesktops = false;
    uint32_t pid = 0;
    std::set<std::string> desktops;  // KWin virtual desktop ids
    int gx = 0, gy = 0, gw = 0, gh = 0;  // KWin: window geometry in compositor space
    bool hasGeometry = false;
    uint64_t lastActivated = 0;
    zwlr_foreign_toplevel_handle_v1* wlr = nullptr;
    org_kde_plasma_window* plasma = nullptr;
};

class ToplevelManager {
public:
    std::function<void()> onChanged;
    std::function<void(const Toplevel*)> onRemoving;   // told at once, before the window is freed

    bool Available() const { return fBackend != kNone; }
    const char* BackendName() const {
        return fBackend == kPlasma ? "KDE plasma-window-management"
            : fBackend == kWlr ? "wlr-foreign-toplevel-management" : "none";
    }

    void Init() {
        if (gWl.plasmaWindows) {
            fBackend = kPlasma;
            org_kde_plasma_window_management_add_listener(gWl.plasmaWindows, &kPlasmaMgmtListener, this);
        } else if (gWl.wlrToplevels) {
            fBackend = kWlr;
            zwlr_foreign_toplevel_manager_v1_add_listener(gWl.wlrToplevels, &kWlrMgrListener, this);
        }
        DebugLog("taskbar backend: %s\n", BackendName());
    }

    // Windows eligible for the dock, in the order they first appeared.
    std::vector<Toplevel*> Windows() const {
        std::vector<Toplevel*> out;
        for (const auto& t : fWindows) {
            if (t->ready && !t->skipTaskbar && !t->hasParent) out.push_back(t.get());
        }
        return out;
    }

    void Activate(Toplevel* t) {
        if (t == nullptr) return;
        DebugLog("activate window '%s' (%s)\n", t->title.c_str(), t->appId.c_str());
        if (t->wlr && gWl.seat) {
            if (t->minimized) zwlr_foreign_toplevel_handle_v1_unset_minimized(t->wlr);
            zwlr_foreign_toplevel_handle_v1_activate(t->wlr, gWl.seat);
        } else if (t->plasma) {
            org_kde_plasma_window_set_state(t->plasma,
                ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
                ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
        }
    }

    // KWin only: put a window on one virtual desktop (and take it off the others).
    bool CanMoveToWorkspace(const Toplevel* t) const { return t && t->plasma; }
    void MoveToWorkspace(Toplevel* t, const std::string& desktopId) {
        if (t == nullptr || t->plasma == nullptr || desktopId.empty()) return;
        if (t->onAllDesktops) {
            org_kde_plasma_window_set_state(t->plasma, ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ON_ALL_DESKTOPS, 0);
        }
        org_kde_plasma_window_request_enter_virtual_desktop(t->plasma, desktopId.c_str());
        std::vector<std::string> leave;
        for (const auto& id : t->desktops) if (id != desktopId) leave.push_back(id);
        for (const auto& id : leave) org_kde_plasma_window_request_leave_virtual_desktop(t->plasma, id.c_str());
    }

    void Unminimize(Toplevel* t) {
        if (t == nullptr) return;
        if (t->wlr) zwlr_foreign_toplevel_handle_v1_unset_minimized(t->wlr);
        else if (t->plasma) org_kde_plasma_window_set_state(t->plasma, ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED, 0);
    }

    void Minimize(Toplevel* t) {
        if (t == nullptr) return;
        if (t->wlr) zwlr_foreign_toplevel_handle_v1_set_minimized(t->wlr);
        else if (t->plasma) {
            org_kde_plasma_window_set_state(t->plasma, ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
                ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED);
        }
    }

    void Close(Toplevel* t) {
        if (t == nullptr) return;
        if (t->wlr) zwlr_foreign_toplevel_handle_v1_close(t->wlr);
        else if (t->plasma) org_kde_plasma_window_close(t->plasma);
    }

    // Tells the compositor where the window's dock icon is, so minimize
    // animations fly into it.
    void SetIconRect(Toplevel* t, wl_surface* dockSurface, int x, int y, int w, int h) {
        if (t == nullptr || dockSurface == nullptr || w <= 0 || h <= 0) return;
        if (t->wlr) zwlr_foreign_toplevel_handle_v1_set_rectangle(t->wlr, dockSurface, x, y, w, h);
        else if (t->plasma) {
            org_kde_plasma_window_set_minimized_geometry(t->plasma, dockSurface,
                std::max(0, x), std::max(0, y), w, h);
        }
    }

    bool IsOnDesktop(const Toplevel* t, const std::string& desktopId) const {
        if (fBackend != kPlasma || desktopId.empty()) return true;
        return t->onAllDesktops || t->desktops.empty() || t->desktops.count(desktopId) > 0;
    }

private:
    enum Backend { kNone, kWlr, kPlasma };

    Toplevel* NewWindow() {
        auto t = std::make_unique<Toplevel>();
        t->uid = ++fNextUid;
        Toplevel* raw = t.get();
        fWindows.push_back(std::move(t));
        return raw;
    }

    void Remove(Toplevel* t) {
        for (auto it = fWindows.begin(); it != fWindows.end(); ++it) {
            if (it->get() == t) {
                if (t->wlr) zwlr_foreign_toplevel_handle_v1_destroy(t->wlr);
                if (t->plasma) org_kde_plasma_window_destroy(t->plasma);
                if (onRemoving) onRemoving(t);
                fWindows.erase(it);
                break;
            }
        }
        Changed();
    }

    void Changed() {
        if (fChangePending) return;
        fChangePending = true;
        RunLater([this]() {
            fChangePending = false;
            if (onChanged) onChanged();
        });
    }

    Toplevel* FindWlr(zwlr_foreign_toplevel_handle_v1* h) {
        for (const auto& t : fWindows) if (t->wlr == h) return t.get();
        return nullptr;
    }

    static void SetActivated(Toplevel* t, bool active) {
        if (active && !t->activated) t->lastActivated = NowMs();
        t->activated = active;
    }

    static const zwlr_foreign_toplevel_manager_v1_listener kWlrMgrListener;
    static const zwlr_foreign_toplevel_handle_v1_listener kWlrHandleListener;
    static const org_kde_plasma_window_management_listener kPlasmaMgmtListener;
    static const org_kde_plasma_window_listener kPlasmaWindowListener;

    Backend fBackend = kNone;
    std::vector<std::unique_ptr<Toplevel>> fWindows;
    uint64_t fNextUid = 0;
    bool fChangePending = false;
};

static ToplevelManager gToplevels;

struct WlrHandleCtx { ToplevelManager* mgr; Toplevel* t; };

const zwlr_foreign_toplevel_manager_v1_listener ToplevelManager::kWlrMgrListener = {
    .toplevel = [](void* data, zwlr_foreign_toplevel_manager_v1*, zwlr_foreign_toplevel_handle_v1* h) {
        auto* self = static_cast<ToplevelManager*>(data);
        Toplevel* t = self->NewWindow();
        t->wlr = h;
        zwlr_foreign_toplevel_handle_v1_add_listener(h, &kWlrHandleListener, self);
    },
    .finished = [](void*, zwlr_foreign_toplevel_manager_v1*) {},
};

const zwlr_foreign_toplevel_handle_v1_listener ToplevelManager::kWlrHandleListener = {
    .title = [](void* data, zwlr_foreign_toplevel_handle_v1* h, const char* title) {
        if (Toplevel* t = static_cast<ToplevelManager*>(data)->FindWlr(h)) t->title = title ? title : "";
    },
    .app_id = [](void* data, zwlr_foreign_toplevel_handle_v1* h, const char* appId) {
        if (Toplevel* t = static_cast<ToplevelManager*>(data)->FindWlr(h)) t->appId = appId ? appId : "";
    },
    .output_enter = [](void*, zwlr_foreign_toplevel_handle_v1*, wl_output*) {},
    .output_leave = [](void*, zwlr_foreign_toplevel_handle_v1*, wl_output*) {},
    .state = [](void* data, zwlr_foreign_toplevel_handle_v1* h, wl_array* state) {
        Toplevel* t = static_cast<ToplevelManager*>(data)->FindWlr(h);
        if (t == nullptr) return;
        bool active = false;
        t->minimized = t->maximized = t->fullscreen = false;
        const uint32_t* states = static_cast<const uint32_t*>(state->data);
        for (size_t i = 0; i < state->size / sizeof(uint32_t); ++i) {
            const uint32_t* s = &states[i];
            if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) active = true;
            else if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) t->minimized = true;
            else if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED) t->maximized = true;
            else if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN) t->fullscreen = true;
        }
        SetActivated(t, active);
    },
    .done = [](void* data, zwlr_foreign_toplevel_handle_v1* h) {
        auto* self = static_cast<ToplevelManager*>(data);
        if (Toplevel* t = self->FindWlr(h)) {
            t->ready = true;
            self->Changed();
        }
    },
    .closed = [](void* data, zwlr_foreign_toplevel_handle_v1* h) {
        auto* self = static_cast<ToplevelManager*>(data);
        if (Toplevel* t = self->FindWlr(h)) self->Remove(t);
    },
    .parent = [](void* data, zwlr_foreign_toplevel_handle_v1* h, zwlr_foreign_toplevel_handle_v1* parent) {
        if (Toplevel* t = static_cast<ToplevelManager*>(data)->FindWlr(h)) t->hasParent = (parent != nullptr);
    },
};

const org_kde_plasma_window_management_listener ToplevelManager::kPlasmaMgmtListener = {
    .show_desktop_changed = [](void*, org_kde_plasma_window_management*, uint32_t) {},
    .window = [](void*, org_kde_plasma_window_management*, uint32_t) {},  // deprecated; window_with_uuid follows
    .stacking_order_changed = [](void*, org_kde_plasma_window_management*, wl_array*) {},
    .stacking_order_uuid_changed = [](void*, org_kde_plasma_window_management*, const char*) {},
    .window_with_uuid = [](void* data, org_kde_plasma_window_management* mgmt, uint32_t, const char* uuid) {
        auto* self = static_cast<ToplevelManager*>(data);
        Toplevel* t = self->NewWindow();
        t->uuid = uuid ? uuid : "";
        t->plasma = org_kde_plasma_window_management_get_window_by_uuid(mgmt, uuid);
        org_kde_plasma_window_add_listener(t->plasma, &kPlasmaWindowListener, new WlrHandleCtx{self, t});
    },
    .stacking_order_changed_2 = [](void*, org_kde_plasma_window_management*) {},
};

#define PLASMA_CTX(data) auto* ctx = static_cast<WlrHandleCtx*>(data); Toplevel* t = ctx->t; (void)t

const org_kde_plasma_window_listener ToplevelManager::kPlasmaWindowListener = {
    .title_changed = [](void* data, org_kde_plasma_window*, const char* title) {
        PLASMA_CTX(data);
        t->title = title ? title : "";
        if (t->ready) ctx->mgr->Changed();
    },
    .app_id_changed = [](void* data, org_kde_plasma_window*, const char* appId) {
        PLASMA_CTX(data);
        t->appId = appId ? appId : "";
        if (t->ready) ctx->mgr->Changed();
    },
    .state_changed = [](void* data, org_kde_plasma_window*, uint32_t flags) {
        PLASMA_CTX(data);
        SetActivated(t, flags & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
        t->minimized = flags & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED;
        t->maximized = flags & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MAXIMIZED;
        t->fullscreen = flags & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_FULLSCREEN;
        t->skipTaskbar = flags & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_SKIPTASKBAR;
        t->onAllDesktops = flags & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ON_ALL_DESKTOPS;
        if (t->ready) ctx->mgr->Changed();
    },
    .virtual_desktop_changed = [](void*, org_kde_plasma_window*, int32_t) {},
    .themed_icon_name_changed = [](void* data, org_kde_plasma_window*, const char* name) {
        PLASMA_CTX(data);
        t->themedIcon = name ? name : "";
        if (t->ready) ctx->mgr->Changed();
    },
    .unmapped = [](void* data, org_kde_plasma_window*) {
        auto* ctx = static_cast<WlrHandleCtx*>(data);
        ToplevelManager* mgr = ctx->mgr;
        Toplevel* t = ctx->t;
        delete ctx;
        mgr->Remove(t);
    },
    .initial_state = [](void* data, org_kde_plasma_window*) {
        PLASMA_CTX(data);
        t->ready = true;
        ctx->mgr->Changed();
    },
    .parent_window = [](void* data, org_kde_plasma_window*, org_kde_plasma_window* parent) {
        PLASMA_CTX(data);
        t->hasParent = (parent != nullptr);
    },
    .geometry = [](void* data, org_kde_plasma_window*, int32_t x, int32_t y, uint32_t w, uint32_t h) {
        PLASMA_CTX(data);
        t->gx = x; t->gy = y; t->gw = static_cast<int>(w); t->gh = static_cast<int>(h);
        t->hasGeometry = true;   // no Changed(): this fires constantly while a window is dragged
    },
    .icon_changed = [](void*, org_kde_plasma_window*) {},
    .pid_changed = [](void* data, org_kde_plasma_window*, uint32_t pid) {
        PLASMA_CTX(data);
        t->pid = pid;
    },
    .virtual_desktop_entered = [](void* data, org_kde_plasma_window*, const char* id) {
        PLASMA_CTX(data);
        if (id) t->desktops.insert(id);
        if (t->ready) ctx->mgr->Changed();
    },
    .virtual_desktop_left = [](void* data, org_kde_plasma_window*, const char* id) {
        PLASMA_CTX(data);
        if (id) t->desktops.erase(id);
        if (t->ready) ctx->mgr->Changed();
    },
    .application_menu = [](void*, org_kde_plasma_window*, const char*, const char*) {},
    .activity_entered = [](void*, org_kde_plasma_window*, const char*) {},
    .activity_left = [](void*, org_kde_plasma_window*, const char*) {},
    .resource_name_changed = [](void*, org_kde_plasma_window*, const char*) {},
    .client_geometry = [](void*, org_kde_plasma_window*, int32_t, int32_t, uint32_t, uint32_t) {},
    .mapped = [](void*, org_kde_plasma_window*) {},
};

// =========================================================================
// WINDOW PREVIEWS (KWin zkde_screencast + PipeWire)
// =========================================================================
// KWin has no screencopy protocol, but it will stream any single window by
// uuid over PipeWire -- including windows on other virtual desktops. Hovering
// a dock icon opens a stream per window; every frame (capped at 30 fps) is
// scaled into a cairo surface the hover popup draws. The streams close with
// the popup, and the last frame stays cached so the next hover has something
// to show at once.
class WindowPreviews {
public:
    // Called (at most ~30x/s) while streams are live. rebuild == true when a
    // thumbnail surface was created or resized, so the popup rows must be
    // rebuilt; otherwise the surfaces were repainted in place and a redraw is enough.
    std::function<void(bool rebuild)> onUpdated;

    bool Available() const { return gWl.screencast != nullptr; }

    IconRef Get(const std::string& uuid) const {
        auto it = fThumbs.find(uuid);
        return it == fThumbs.end() ? IconRef() : it->second;
    }

    void Request(const std::string& uuid) {
        if (!Available() || uuid.empty()) return;
        fWanted.insert(uuid);
        fRetries[uuid] = 0;
        Start(uuid);
    }

private:
    // A brand-new window (Dolphin just launched from the Tracker icon, say)
    // may not be streamable for a moment: KWin refuses or closes the stream.
    // Keep trying while the popup that wants it is still up.
    void Retry(const std::string& uuid) {
        if (!fWanted.count(uuid) || fRetries[uuid]++ >= 10) return;
        RunAfter(300, [this, uuid]() { if (fWanted.count(uuid)) Start(uuid); });
    }

    void Start(const std::string& uuid) {
        if (fJobs.count(uuid) || !InitPipeWire()) return;
        auto job = std::make_unique<Job>();
        job->owner = this;
        job->uuid = uuid;
        job->wl = zkde_screencast_unstable_v1_stream_window(gWl.screencast, uuid.c_str(), 1 /* pointer: hidden */);
        zkde_screencast_stream_unstable_v1_add_listener(job->wl, &kStreamListener, job.get());
        job->timeout = RunAfter(2500, [this, uuid]() {   // no first frame in time: give up
            auto it = fJobs.find(uuid);
            if (it == fJobs.end()) return;
            it->second->timeout = 0;
            DebugLog("preview: timed out for %s\n", uuid.c_str());
            Finish(uuid);
            Retry(uuid);
        });
        fJobs[uuid] = std::move(job);
        wl_display_flush(gWl.display);
    }

private:
    struct Job {
        WindowPreviews* owner = nullptr;
        std::string uuid;
        zkde_screencast_stream_unstable_v1* wl = nullptr;
        pw_stream* stream = nullptr;
        spa_hook hook{};
        spa_video_info_raw fmt{};
        guint timeout = 0;
        guint resume = 0;       // timer that wakes a throttled stream
        uint64_t lastFrame = 0;
    };

public:
    // Closes every stream (the hover popup went away). Cached frames stay.
    void StopAll() {
        fWanted.clear();
        std::vector<std::string> uuids;
        for (auto& kv : fJobs) uuids.push_back(kv.first);
        for (auto& u : uuids) Finish(u);
    }

private:
    std::set<std::string> fWanted;
    std::map<std::string, int> fRetries;
    guint fFlushTimer = 0;
    bool fFlushRebuild = false;

    pw_loop* fLoop = nullptr;
    pw_context* fContext = nullptr;
    pw_core* fCore = nullptr;
    bool fInitFailed = false;
    std::map<std::string, std::unique_ptr<Job>> fJobs;
    std::map<std::string, IconRef> fThumbs;

    bool InitPipeWire() {
        if (fCore) return true;
        if (fInitFailed) return false;
        pw_init(nullptr, nullptr);
        fLoop = pw_loop_new(nullptr);
        fContext = fLoop ? pw_context_new(fLoop, nullptr, 0) : nullptr;
        fCore = fContext ? pw_context_connect(fContext, nullptr, 0) : nullptr;
        if (!fCore) {
            DebugLog("preview: cannot connect to PipeWire\n");
            fInitFailed = true;
            return false;
        }
        pw_loop_enter(fLoop);
        g_unix_fd_add(pw_loop_get_fd(fLoop), G_IO_IN, [](gint, GIOCondition, gpointer p) -> gboolean {
            pw_loop_iterate(static_cast<pw_loop*>(p), 0);
            return G_SOURCE_CONTINUE;
        }, fLoop);
        return true;
    }

    void StartStream(Job* j, uint32_t node, uint64_t serial) {
        if (j->stream) return;
        pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
            PW_KEY_MEDIA_ROLE, "Screen", nullptr);
        uint32_t target = PW_ID_ANY;
        if (serial != 0) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(serial));
            pw_properties_set(props, PW_KEY_TARGET_OBJECT, buf);
        } else {
            target = node;
        }
        j->stream = pw_stream_new(fCore, "hdesktop-preview", props);
        if (!j->stream) { Finish(j->uuid); return; }
        static const pw_stream_events events = MakeEvents();
        pw_stream_add_listener(j->stream, &j->hook, &events, j);

        uint8_t buffer[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        spa_rectangle defSize{320, 200}, minSize{1, 1}, maxSize{8192, 8192};
        spa_fraction defRate{30, 1}, minRate{0, 1}, maxRate{30, 1};
        const spa_pod* params[1];
        params[0] = static_cast<const spa_pod*>(spa_pod_builder_add_object(&b,
            SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRA,
                SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_RGBA, SPA_VIDEO_FORMAT_RGBx),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&defSize, &minSize, &maxSize),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&defRate, &minRate, &maxRate)));
        int r = pw_stream_connect(j->stream, PW_DIRECTION_INPUT, target,
            static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1);
        if (r < 0) {
            DebugLog("preview: pw_stream_connect failed: %d\n", r);
            Finish(j->uuid);
        }
    }

    static pw_stream_events MakeEvents() {
        pw_stream_events e{};
        e.version = PW_VERSION_STREAM_EVENTS;
        e.state_changed = [](void* data, pw_stream_state, pw_stream_state state, const char* error) {
            auto* j = static_cast<Job*>(data);
            if (state == PW_STREAM_STATE_ERROR) {
                DebugLog("preview: stream error: %s\n", error ? error : "?");
                RunLater([o = j->owner, uuid = j->uuid]() { o->Finish(uuid); o->Retry(uuid); });
            }
        };
        e.param_changed = [](void* data, uint32_t id, const spa_pod* param) {
            auto* j = static_cast<Job*>(data);
            if (id != SPA_PARAM_Format || param == nullptr) return;
            spa_format_video_raw_parse(param, &j->fmt);
            int stride = SPA_ROUND_UP_N(static_cast<int>(j->fmt.size.width) * 4, 4);
            uint8_t buf[512];
            spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
            const spa_pod* params[1];
            params[0] = static_cast<const spa_pod*>(spa_pod_builder_add_object(&b,
                SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
                SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
                SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
                SPA_PARAM_BUFFERS_size, SPA_POD_Int(stride * static_cast<int>(j->fmt.size.height)),
                SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride),
                SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))));
            pw_stream_update_params(j->stream, params, 1);
        };
        e.process = [](void* data) {
            auto* j = static_cast<Job*>(data);
            pw_buffer* pb = pw_stream_dequeue_buffer(j->stream);
            if (!pb) return;
            spa_buffer* sb = pb->buffer;
            uint64_t now = NowMs();
            // KWin already honors the 30 fps cap; this just drops any extras.
            if (sb->n_datas > 0 && sb->datas[0].data && sb->datas[0].chunk->size > 0 &&
                !(sb->datas[0].chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) && now - j->lastFrame >= 30) {
                j->lastFrame = now;
                j->owner->OnFrame(j, sb->datas[0]);
                j->owner->Throttle(j);
            }
            pw_stream_queue_buffer(j->stream, pb);
        };
        return e;
    }

    // KWin renders and copies every frame of a streamed window, even a
    // minimized one, so two full-size (say 4K) windows at 30 fps cost it
    // gigabytes per second and bog the whole desktop down. Keep the total
    // pixel rate under a budget: when it would be exceeded, pause the stream
    // between frames (KWin stops rendering a paused stream) and wake it again
    // after the interval. Ordinary windows stay at the full 30 fps.
    void Throttle(Job* j) {
        constexpr double kPixelBudget = 150e6;   // pixels per second, across all open previews
        double pixels = static_cast<double>(j->fmt.size.width) * j->fmt.size.height;
        if (pixels <= 0 || j->resume) return;
        double fps = std::clamp(kPixelBudget / (std::max<size_t>(1, fJobs.size()) * pixels), 5.0, 30.0);
        unsigned interval = static_cast<unsigned>(1000.0 / fps);
        if (interval <= 34) return;
        pw_stream_set_active(j->stream, false);
        std::string uuid = j->uuid;
        j->resume = RunAfter(interval, [this, uuid]() {
            auto it = fJobs.find(uuid);
            if (it == fJobs.end()) return;
            it->second->resume = 0;
            if (it->second->stream) pw_stream_set_active(it->second->stream, true);
        });
    }

    void OnFrame(Job* j, const spa_data& d) {
        if (j->timeout) { g_source_remove(j->timeout); j->timeout = 0; }
        fRetries[j->uuid] = 0;
        IconRef& slot = fThumbs[j->uuid];
        bool rebuilt = false;
        if (!ScaleFrame(j->fmt, d, slot, &rebuilt)) return;
        fFlushRebuild = fFlushRebuild || rebuilt;
        if (!fFlushTimer) {
            fFlushTimer = RunAfter(33, [this]() {
                fFlushTimer = 0;
                bool rebuild = fFlushRebuild;
                fFlushRebuild = false;
                if (onUpdated) onUpdated(rebuild);
            });
        }
    }

    // Scales the frame into `slot`. The surface is repainted in place when the
    // size is unchanged, because the popup rows hold a pointer to it.
    //
    // Hand-rolled box sampling, not cairo's scaler: cairo's GOOD filter costs
    // ~17 ms per 1080p frame (~50 ms at 4K), which on the dock's single main
    // thread froze everything once two video windows were previewed. Taking a
    // few evenly spread samples per output pixel is ~1.5 ms at any source size
    // and looks fine at thumbnail scale.
    static bool ScaleFrame(const spa_video_info_raw& fmt, const spa_data& d, IconRef& slot, bool* rebuilt) {
        int w = static_cast<int>(fmt.size.width), h = static_cast<int>(fmt.size.height);
        if (w <= 0 || h <= 0) return false;
        int stride = d.chunk->stride > 0 ? d.chunk->stride : w * 4;
        if (static_cast<size_t>(d.chunk->offset) + static_cast<size_t>(stride) * h > d.maxsize) return false;
        const uint8_t* src = static_cast<const uint8_t*>(d.data) + d.chunk->offset;
        // BGRx/BGRA (what KWin hands out) keep blue first; RGBx/RGBA have red first.
        const bool redFirst = fmt.format == SPA_VIDEO_FORMAT_RGBA || fmt.format == SPA_VIDEO_FORMAT_RGBx;
        const int rOff = redFirst ? 0 : 2, bOff = redFirst ? 2 : 0;

        // Up to 2x the card, so HiDPI stays sharp.
        double maxW = gSettings.previewWidth * 2.0, maxH = maxW * 110.0 / 180.0;
        double scale = std::min(1.0, std::min(maxW / w, maxH / h));
        int tw = std::max(1, static_cast<int>(std::lround(w * scale)));
        int th = std::max(1, static_cast<int>(std::lround(h * scale)));
        if (!slot || cairo_image_surface_get_width(slot.get()) != tw || cairo_image_surface_get_height(slot.get()) != th) {
            slot = IconRef(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, tw, th), cairo_surface_destroy);
            *rebuilt = true;
        }
        if (cairo_surface_status(slot.get()) != CAIRO_STATUS_SUCCESS) return false;

        const int kx = std::clamp(w / tw, 1, 3), ky = std::clamp(h / th, 1, 3);
        std::vector<int> xs(static_cast<size_t>(tw) * kx);   // source columns to sample, per output column
        for (int x = 0; x < tw; ++x) {
            int x0 = static_cast<int>(static_cast<int64_t>(x) * w / tw);
            int x1 = static_cast<int>(static_cast<int64_t>(x + 1) * w / tw);
            int cw = std::max(1, x1 - x0);
            for (int i = 0; i < kx; ++i) xs[static_cast<size_t>(x) * kx + i] = std::min(w - 1, x0 + cw * (2 * i + 1) / (2 * kx));
        }
        cairo_surface_flush(slot.get());
        uint8_t* dst = cairo_image_surface_get_data(slot.get());
        const int dstride = cairo_image_surface_get_stride(slot.get());
        const int samples = kx * ky;
        for (int y = 0; y < th; ++y) {
            int y0 = static_cast<int>(static_cast<int64_t>(y) * h / th);
            int y1 = static_cast<int>(static_cast<int64_t>(y + 1) * h / th);
            int ch = std::max(1, y1 - y0);
            const uint8_t* rows[3];
            for (int j = 0; j < ky; ++j) rows[j] = src + static_cast<size_t>(std::min(h - 1, y0 + ch * (2 * j + 1) / (2 * ky))) * stride;
            uint32_t* o = reinterpret_cast<uint32_t*>(dst + static_cast<size_t>(y) * dstride);
            for (int x = 0; x < tw; ++x) {
                uint32_t r = 0, g = 0, b = 0;
                const int* cx = &xs[static_cast<size_t>(x) * kx];
                for (int j = 0; j < ky; ++j) {
                    for (int i = 0; i < kx; ++i) {
                        const uint8_t* px = rows[j] + static_cast<size_t>(cx[i]) * 4;
                        r += px[rOff]; g += px[1]; b += px[bOff];
                    }
                }
                o[x] = 0xff000000u | ((r / samples) << 16) | ((g / samples) << 8) | (b / samples);
            }
        }
        cairo_surface_mark_dirty(slot.get());
        return true;
    }

    void Finish(const std::string& uuid) {
        auto it = fJobs.find(uuid);
        if (it == fJobs.end()) return;
        std::unique_ptr<Job> job = std::move(it->second);
        fJobs.erase(it);
        if (job->timeout) g_source_remove(job->timeout);
        if (job->resume) g_source_remove(job->resume);
        if (job->stream) pw_stream_destroy(job->stream);
        if (job->wl) zkde_screencast_stream_unstable_v1_close(job->wl);
        wl_display_flush(gWl.display);
        if (fThumbs.size() > 64) fThumbs.clear();
    }

    static const zkde_screencast_stream_unstable_v1_listener kStreamListener;
};

static WindowPreviews gPreviews;

static void InstallPreviewHooks() {
    gMenus.onHoverClosed = []() { gPreviews.StopAll(); };
}

const zkde_screencast_stream_unstable_v1_listener WindowPreviews::kStreamListener = {
    .closed = [](void* data, zkde_screencast_stream_unstable_v1*) {
        auto* j = static_cast<Job*>(data);
        RunLater([o = j->owner, uuid = j->uuid]() { o->Finish(uuid); o->Retry(uuid); });
    },
    .created = [](void* data, zkde_screencast_stream_unstable_v1*, uint32_t node) {
        auto* j = static_cast<Job*>(data);
        j->owner->StartStream(j, node, 0);
    },
    .failed = [](void* data, zkde_screencast_stream_unstable_v1*, const char* error) {
        auto* j = static_cast<Job*>(data);
        DebugLog("preview: compositor refused stream: %s\n", error ? error : "?");
        RunLater([o = j->owner, uuid = j->uuid]() { o->Finish(uuid); o->Retry(uuid); });
    },
    .serial = [](void* data, zkde_screencast_stream_unstable_v1*, uint32_t hi, uint32_t lo) {
        auto* j = static_cast<Job*>(data);
        j->owner->StartStream(j, 0, (static_cast<uint64_t>(hi) << 32) | lo);
    },
};

// =========================================================================
// MINIMAL JSON READER (Hyprland / Sway IPC replies)
// =========================================================================
struct Json {
    enum Type { kNull, kBool, kNumber, kString, kArray, kObject } type = kNull;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;

    const Json* Get(const char* key) const {
        for (const auto& kv : obj) if (kv.first == key) return &kv.second;
        return nullptr;
    }
    double Num(const char* key, double def = 0) const {
        const Json* j = Get(key);
        return (j && j->type == kNumber) ? j->num : def;
    }
    std::string Str(const char* key) const {
        const Json* j = Get(key);
        return (j && j->type == kString) ? j->str : std::string();
    }
    bool Bool(const char* key) const {
        const Json* j = Get(key);
        return j && j->type == kBool && j->b;
    }

    static Json Parse(const std::string& text) {
        size_t pos = 0;
        return ParseValue(text, pos);
    }

private:
    static void Skip(const std::string& s, size_t& p) {
        while (p < s.size() && isspace(static_cast<unsigned char>(s[p]))) ++p;
    }
    static Json ParseValue(const std::string& s, size_t& p) {
        Skip(s, p);
        Json j;
        if (p >= s.size()) return j;
        char c = s[p];
        if (c == '{') {
            j.type = kObject;
            ++p;
            while (true) {
                Skip(s, p);
                if (p >= s.size()) break;
                if (s[p] == '}') { ++p; break; }
                if (s[p] == ',') { ++p; continue; }
                Json key = ParseValue(s, p);
                Skip(s, p);
                if (p < s.size() && s[p] == ':') ++p;
                Json value = ParseValue(s, p);
                j.obj.emplace_back(key.str, std::move(value));
            }
        } else if (c == '[') {
            j.type = kArray;
            ++p;
            while (true) {
                Skip(s, p);
                if (p >= s.size()) break;
                if (s[p] == ']') { ++p; break; }
                if (s[p] == ',') { ++p; continue; }
                j.arr.push_back(ParseValue(s, p));
            }
        } else if (c == '"') {
            j.type = kString;
            ++p;
            while (p < s.size() && s[p] != '"') {
                if (s[p] == '\\' && p + 1 < s.size()) {
                    char e = s[p + 1];
                    p += 2;
                    switch (e) {
                        case 'n': j.str += '\n'; break;
                        case 't': j.str += '\t'; break;
                        case 'u':
                            if (p + 4 <= s.size()) {
                                gunichar ch = static_cast<gunichar>(strtoul(s.substr(p, 4).c_str(), nullptr, 16));
                                char buf[8];
                                int n = g_unichar_to_utf8(ch, buf);
                                j.str.append(buf, n);
                                p += 4;
                            }
                            break;
                        default: j.str += e; break;
                    }
                } else {
                    j.str += s[p++];
                }
            }
            ++p;
        } else if (c == 't' || c == 'f') {
            j.type = kBool;
            j.b = (c == 't');
            p += j.b ? 4 : 5;
        } else if (c == 'n') {
            p += 4;
        } else {
            j.type = kNumber;
            char* end = nullptr;
            j.num = strtod(s.c_str() + p, &end);
            p = end ? static_cast<size_t>(end - s.c_str()) : p + 1;
        }
        return j;
    }
};

// =========================================================================
// WORKSPACE SWITCHER BACKENDS
// =========================================================================
struct WorkspaceInfo {
    std::string id;
    std::string name;
    bool active = false;
    int sortKey = 0;
    void* handle = nullptr;
};

class WorkspaceManager {
public:
    std::function<void()> onChanged;

    void Init() {
        if (gWl.plasmaDesktops) {
            fBackend = kPlasma;
            org_kde_plasma_virtual_desktop_management_add_listener(gWl.plasmaDesktops, &kPlasmaVdMgmtListener, this);
        } else if (gWl.extWorkspaces) {
            fBackend = kExt;
            ext_workspace_manager_v1_add_listener(gWl.extWorkspaces, &kExtMgrListener, this);
        } else if (g_getenv("HYPRLAND_INSTANCE_SIGNATURE")) {
            fBackend = kHyprland;
            InitHyprland();
        } else if (g_getenv("SWAYSOCK")) {
            fBackend = kSway;
            InitSway();
        } else if (g_getenv("WAYFIRE_SOCKET")) {
            // Wayfire has no workspace protocol, only its IPC (the ipc and ipc-rules
            // plugins); if those aren't loaded the socket is absent and we stay "none".
            InitWayfire();
        }
        DebugLog("workspace backend: %s\n", BackendName());
    }

    const char* BackendName() const {
        switch (fBackend) {
            case kPlasma: return "KDE virtual desktops";
            case kExt: return "ext-workspace-v1";
            case kHyprland: return "Hyprland IPC";
            case kSway: return "Sway IPC";
            case kWayfire: return "Wayfire IPC";
            default: return "none";
        }
    }

    bool Available() const { return fBackend != kNone; }

    std::vector<WorkspaceInfo> List() const {
        std::vector<WorkspaceInfo> out;
        for (const auto& w : fWorkspaces) out.push_back(*w);
        std::stable_sort(out.begin(), out.end(), [](const WorkspaceInfo& a, const WorkspaceInfo& b) {
            return a.sortKey < b.sortKey;
        });
        return out;
    }

    int Count() const { return std::max<int>(1, fWorkspaces.size()); }

    int ActiveIndex() const {
        auto list = List();
        for (size_t i = 0; i < list.size(); ++i) if (list[i].active) return static_cast<int>(i);
        return 0;
    }

    std::string ActiveId() const {
        for (const auto& w : fWorkspaces) if (w->active) return w->id;
        return std::string();
    }

    void Activate(int index) {
        auto list = List();
        if (index < 0 || index >= static_cast<int>(list.size())) return;
        const WorkspaceInfo& w = list[index];
        switch (fBackend) {
            case kPlasma:
                org_kde_plasma_virtual_desktop_request_activate(static_cast<org_kde_plasma_virtual_desktop*>(w.handle));
                break;
            case kExt:
                ext_workspace_handle_v1_activate(static_cast<ext_workspace_handle_v1*>(w.handle));
                ext_workspace_manager_v1_commit(gWl.extWorkspaces);
                break;
            case kHyprland:
                HyprRequest("dispatch workspace " + w.id);
                RefreshHyprland();
                break;
            case kSway:
                SwayRequest(0, "workspace " + SwayQuote(w.name));
                RefreshSway();
                break;
            case kWayfire: {
                int gx = 0, gy = 0;
                if (sscanf(w.id.c_str(), "%d,%d", &gx, &gy) == 2) {
                    WayfireRequest("vswitch/set-workspace", "{\"x\":" + std::to_string(gx) + ",\"y\":" +
                        std::to_string(gy) + ",\"output-id\":" + std::to_string(fWf.outputId) + "}");
                    RefreshWayfire();
                }
                break;
            }
            default:
                break;
        }
    }

    // ---- Windows as the compositor's own command interface reports them ----
    // Sway and Hyprland don't tell a Wayland client which workspace a window is on
    // or where it sits, but their IPC does -- and can move a window to another
    // workspace. The workspace preview popup uses this where it is available.
    struct WsWindow {
        std::string key;         // Sway container id / Hyprland address
        std::string title, appId;
        std::string workspace;   // as the compositor names it
        int x = 0, y = 0, w = 0, h = 0;
        bool focused = false;
        bool allWorkspaces = false;   // sticky: shown on every workspace
    };

    bool HasWindowSource() const {
        return g_getenv("SWAYSOCK") || g_getenv("HYPRLAND_INSTANCE_SIGNATURE") || fBackend == kWayfire;
    }

    std::vector<WsWindow> QueryWindows() {
        std::vector<WsWindow> out;
        if (fBackend == kWayfire) {
            QueryWayfireWindows(out);
        } else if (g_getenv("SWAYSOCK")) {
            Json tree = Json::Parse(SwayRequest(4, ""));
            CollectSwayWindows(tree, std::string(), out);
        } else if (g_getenv("HYPRLAND_INSTANCE_SIGNATURE")) {
            Json all = Json::Parse(HyprRequest("j/clients"));
            for (const auto& c : all.arr) {
                const Json* ws = c.Get("workspace");
                if (!c.Bool("mapped") || c.Bool("hidden") || !ws || ws->Num("id", 0) <= 0) continue;
                WsWindow w;
                w.key = c.Str("address");
                w.title = c.Str("title");
                w.appId = c.Str("class");
                w.workspace = ws->Str("name");
                const Json* at = c.Get("at");
                const Json* size = c.Get("size");
                if (at && at->arr.size() >= 2) { w.x = static_cast<int>(at->arr[0].num); w.y = static_cast<int>(at->arr[1].num); }
                if (size && size->arr.size() >= 2) { w.w = static_cast<int>(size->arr[0].num); w.h = static_cast<int>(size->arr[1].num); }
                w.focused = c.Num("focusHistoryID", -1) == 0;
                out.push_back(std::move(w));
            }
        }
        return out;
    }

    void MoveWindow(const WsWindow& win, const std::string& workspace) {
        if (fBackend == kWayfire) {
            MoveWayfireWindow(win, workspace);
        } else if (g_getenv("SWAYSOCK")) {
            SwayRequest(0, "[con_id=" + win.key + "] move container to workspace " + SwayQuote(workspace));
        } else if (g_getenv("HYPRLAND_INSTANCE_SIGNATURE")) {
            bool numeric = !workspace.empty() && workspace.find_first_not_of("0123456789") == std::string::npos;
            HyprRequest("dispatch movetoworkspacesilent " + (numeric ? workspace : "name:" + workspace) +
                ",address:" + win.key);
        }
    }

    void FocusWindow(const WsWindow& win) {
        if (fBackend == kWayfire) WayfireRequest("window-rules/focus-view", "{\"id\":" + win.key + "}");
        else if (g_getenv("SWAYSOCK")) SwayRequest(0, "[con_id=" + win.key + "] focus");
        else if (g_getenv("HYPRLAND_INSTANCE_SIGNATURE")) HyprRequest("dispatch focuswindow address:" + win.key);
    }

private:
    static void CollectSwayWindows(const Json& node, const std::string& workspace, std::vector<WsWindow>& out) {
        std::string type = node.Str("type");
        std::string ws = type == "workspace" ? node.Str("name") : workspace;
        const Json* nodes = node.Get("nodes");
        const Json* floating = node.Get("floating_nodes");
        bool leaf = (!nodes || nodes->arr.empty()) && (!floating || floating->arr.empty());
        if ((type == "con" || type == "floating_con") && leaf && !ws.empty() && ws.compare(0, 2, "__") != 0) {
            WsWindow w;
            w.key = std::to_string(static_cast<long long>(node.Num("id")));
            w.title = node.Str("name");
            w.appId = node.Str("app_id");
            if (w.appId.empty()) {
                if (const Json* props = node.Get("window_properties")) w.appId = props->Str("class");
            }
            w.workspace = ws;
            if (const Json* r = node.Get("rect")) {
                w.x = static_cast<int>(r->Num("x")); w.y = static_cast<int>(r->Num("y"));
                w.w = static_cast<int>(r->Num("width")); w.h = static_cast<int>(r->Num("height"));
            }
            w.focused = node.Bool("focused");
            out.push_back(std::move(w));
        }
        if (nodes) for (const auto& c : nodes->arr) CollectSwayWindows(c, ws, out);
        if (floating) for (const auto& c : floating->arr) CollectSwayWindows(c, ws, out);
    }

    enum Backend { kNone, kPlasma, kExt, kHyprland, kSway, kWayfire };

    // ---- Wayfire IPC ----
    // Messages are a 4-byte little-endian length followed by JSON. Workspaces are the
    // cells of a grid; a window's coordinates are relative to the workspace you are
    // on, so which cell it belongs to follows from where it sits, and moving it
    // means shifting its position by whole screens.
    struct WayfireState {
        int outputId = 1;
        double x = 0, y = 0, w = 1280, h = 720;   // the output
        int gridW = 1, gridH = 1, curX = 0, curY = 0;
    } fWf;

    static bool ReadFully(int fd, char* buf, size_t n) {
        size_t got = 0;
        while (got < n) {
            ssize_t r = read(fd, buf + got, n - got);
            if (r <= 0) return false;
            got += r;
        }
        return true;
    }

    Json WayfireRequest(const std::string& method, const std::string& data = "{}") {
        const char* path = g_getenv("WAYFIRE_SOCKET");
        int fd = path ? ConnectUnix(path) : -1;
        if (fd < 0) return Json();
        timeval tv{0, 500000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        std::string body = "{\"method\":\"" + method + "\",\"data\":" + data + "}";
        uint32_t len = static_cast<uint32_t>(body.size());
        std::string msg(reinterpret_cast<const char*>(&len), 4);
        msg += body;
        Json reply;
        uint32_t replyLen = 0;
        if (write(fd, msg.data(), msg.size()) == static_cast<ssize_t>(msg.size()) &&
            ReadFully(fd, reinterpret_cast<char*>(&replyLen), 4) && replyLen > 0 && replyLen < (16u << 20)) {
            std::string text(replyLen, '\0');
            if (ReadFully(fd, text.data(), replyLen)) reply = Json::Parse(text);
        }
        close(fd);
        return reply;
    }

    // Reads the focused output and its workspace grid; rebuilds the list when it changed.
    void RefreshWayfire() {
        Json out = WayfireRequest("window-rules/get-focused-output");
        const Json* info = out.Get("info");
        const Json* ws = info ? info->Get("workspace") : nullptr;
        const Json* geo = info ? info->Get("geometry") : nullptr;
        if (!ws || !geo) return;
        WayfireState st;
        st.outputId = static_cast<int>(info->Num("id", 1));
        st.x = geo->Num("x"); st.y = geo->Num("y");
        st.w = std::max(1.0, geo->Num("width", 1280)); st.h = std::max(1.0, geo->Num("height", 720));
        st.gridW = std::max(1, static_cast<int>(ws->Num("grid_width", 1)));
        st.gridH = std::max(1, static_cast<int>(ws->Num("grid_height", 1)));
        st.curX = static_cast<int>(ws->Num("x")); st.curY = static_cast<int>(ws->Num("y"));
        bool changed = fWorkspaces.size() != static_cast<size_t>(st.gridW * st.gridH) ||
            st.curX != fWf.curX || st.curY != fWf.curY;
        fWf = st;
        if (!changed) return;
        fWorkspaces.clear();
        for (int gy = 0; gy < st.gridH; ++gy) {
            for (int gx = 0; gx < st.gridW; ++gx) {
                auto w = std::make_unique<WorkspaceInfo>();
                w->id = std::to_string(gx) + "," + std::to_string(gy);
                w->name = std::to_string(gy * st.gridW + gx + 1);
                w->active = gx == st.curX && gy == st.curY;
                w->sortKey = gy * st.gridW + gx;
                fWorkspaces.push_back(std::move(w));
            }
        }
        Changed();
    }

    void InitWayfire() {
        const char* path = g_getenv("WAYFIRE_SOCKET");
        if (!path || !FileExists(path)) return;
        fBackend = kWayfire;
        RefreshWayfire();
        if (fWorkspaces.empty()) { fBackend = kNone; return; }
        g_timeout_add(500, [](gpointer p) -> gboolean {   // no change events to subscribe to cheaply: poll
            static_cast<WorkspaceManager*>(p)->RefreshWayfire();
            return G_SOURCE_CONTINUE;
        }, this);
    }

    void QueryWayfireWindows(std::vector<WsWindow>& out) {
        RefreshWayfire();
        Json views = WayfireRequest("window-rules/list-views");
        for (const auto& v : views.arr) {
            if (v.Str("role") != "toplevel" || !v.Bool("mapped") || v.Bool("minimized")) continue;
            const Json* g = v.Get("geometry");
            if (!g) continue;
            double gx = g->Num("x"), gy = g->Num("y"), gw = g->Num("width"), gh = g->Num("height");
            // Which screen-sized cell the window's centre falls in, relative to the current workspace.
            int dx = static_cast<int>(std::floor((gx + gw / 2 - fWf.x) / fWf.w));
            int dy = static_cast<int>(std::floor((gy + gh / 2 - fWf.y) / fWf.h));
            WsWindow w;
            w.key = std::to_string(static_cast<long long>(v.Num("id")));
            w.title = v.Str("title");
            w.appId = v.Str("app-id");
            w.workspace = std::to_string(fWf.curX + dx) + "," + std::to_string(fWf.curY + dy);
            w.x = static_cast<int>(gx - dx * fWf.w);   // position within its own workspace
            w.y = static_cast<int>(gy - dy * fWf.h);
            w.w = static_cast<int>(gw);
            w.h = static_cast<int>(gh);
            w.focused = v.Bool("activated");
            w.allWorkspaces = v.Bool("sticky");
            out.push_back(std::move(w));
        }
    }

    // Shifts the window by whole screens so it lands on the target workspace (named by
    // its number), without switching to it.
    void MoveWayfireWindow(const WsWindow& win, const std::string& workspace) {
        RefreshWayfire();
        int index = atoi(workspace.c_str()) - 1;
        if (index < 0 || index >= fWf.gridW * fWf.gridH) return;
        int tx = index % fWf.gridW, ty = index / fWf.gridW;
        int x = static_cast<int>((tx - fWf.curX) * fWf.w) + win.x;
        int y = static_cast<int>((ty - fWf.curY) * fWf.h) + win.y;
        WayfireRequest("window-rules/configure-view", "{\"id\":" + win.key + ",\"geometry\":{\"x\":" +
            std::to_string(x) + ",\"y\":" + std::to_string(y) + ",\"width\":" + std::to_string(win.w) +
            ",\"height\":" + std::to_string(win.h) + "}}");
    }

    void Changed() {
        if (fChangePending) return;
        fChangePending = true;
        RunLater([this]() {
            fChangePending = false;
            if (onChanged) onChanged();
        });
    }

    WorkspaceInfo* FindByHandle(void* h) {
        for (auto& w : fWorkspaces) if (w->handle == h) return w.get();
        return nullptr;
    }

    void RemoveByHandle(void* h) {
        fWorkspaces.erase(std::remove_if(fWorkspaces.begin(), fWorkspaces.end(),
            [h](const std::unique_ptr<WorkspaceInfo>& w) { return w->handle == h; }), fWorkspaces.end());
        Changed();
    }

    // ---- KDE virtual desktops ----
    static const org_kde_plasma_virtual_desktop_management_listener kPlasmaVdMgmtListener;
    static const org_kde_plasma_virtual_desktop_listener kPlasmaVdListener;

    // ---- ext-workspace-v1 ----
    static const ext_workspace_manager_v1_listener kExtMgrListener;
    static const ext_workspace_handle_v1_listener kExtWsListener;
    static const ext_workspace_group_handle_v1_listener kExtGroupListener;

    // ---- Hyprland IPC ----
    std::string HyprSocketPath(const char* name) const {
        const char* sig = g_getenv("HYPRLAND_INSTANCE_SIGNATURE");
        const char* runtime = g_getenv("XDG_RUNTIME_DIR");
        std::string modern = std::string(runtime ? runtime : "/tmp") + "/hypr/" + sig + "/" + name;
        if (FileExists(modern)) return modern;
        return std::string("/tmp/hypr/") + sig + "/" + name;
    }

    static int ConnectUnix(const std::string& path) {
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        sockaddr_un addr = {};
        addr.sun_family = AF_UNIX;
        g_strlcpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path));
        if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            close(fd);
            return -1;
        }
        return fd;
    }

    std::string HyprRequest(const std::string& req) {
        int fd = ConnectUnix(HyprSocketPath(".socket.sock"));
        if (fd < 0) return std::string();
        if (write(fd, req.data(), req.size()) < 0) { close(fd); return std::string(); }
        std::string reply;
        char buf[4096];
        ssize_t n;
        while ((n = read(fd, buf, sizeof(buf))) > 0) reply.append(buf, n);
        close(fd);
        return reply;
    }

    void RefreshHyprland() {
        Json all = Json::Parse(HyprRequest("j/workspaces"));
        Json active = Json::Parse(HyprRequest("j/activeworkspace"));
        int activeId = static_cast<int>(active.Num("id", 1));
        // Hyprland creates workspaces on demand; show at least 1..4 (and
        // anything numbered beyond that which exists) as a fixed grid,
        // like Haiku's fixed workspace count.
        int maxId = 4;
        std::map<int, std::string> names;
        for (const auto& w : all.arr) {
            int id = static_cast<int>(w.Num("id", 0));
            if (id <= 0) continue; // special / scratchpad workspaces
            names[id] = w.Str("name");
            maxId = std::max(maxId, std::min(id, 10));
        }
        fWorkspaces.clear();
        for (int id = 1; id <= maxId; ++id) {
            auto w = std::make_unique<WorkspaceInfo>();
            w->id = std::to_string(id);
            w->name = names.count(id) ? names[id] : w->id;
            w->active = (id == activeId);
            w->sortKey = id;
            fWorkspaces.push_back(std::move(w));
        }
        Changed();
    }

    void InitHyprland() {
        RefreshHyprland();
        fEventFd = ConnectUnix(HyprSocketPath(".socket2.sock"));
        if (fEventFd < 0) return;
        g_unix_fd_add(fEventFd, G_IO_IN, [](int fd, GIOCondition, gpointer p) -> gboolean {
            auto* self = static_cast<WorkspaceManager*>(p);
            char buf[4096];
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n <= 0) { close(fd); self->fEventFd = -1; return G_SOURCE_REMOVE; }
            std::string chunk(buf, n);
            if (chunk.find("workspace") != std::string::npos || chunk.find("focusedmon") != std::string::npos) {
                self->RefreshHyprland();
            }
            return G_SOURCE_CONTINUE;
        }, this);
    }

    // ---- Sway (i3) IPC ----
    static std::string SwayQuote(const std::string& s) {
        std::string q = "\"";
        for (char c : s) {
            if (c == '"' || c == '\\') q += '\\';
            q += c;
        }
        return q + "\"";
    }

    static bool SwayWrite(int fd, uint32_t type, const std::string& payload) {
        std::string msg = "i3-ipc";
        uint32_t len = payload.size();
        msg.append(reinterpret_cast<const char*>(&len), 4);
        msg.append(reinterpret_cast<const char*>(&type), 4);
        msg += payload;
        return write(fd, msg.data(), msg.size()) == static_cast<ssize_t>(msg.size());
    }

    static bool ReadExact(int fd, char* buf, size_t n) {
        size_t got = 0;
        while (got < n) {
            ssize_t r = read(fd, buf + got, n - got);
            if (r <= 0) return false;
            got += r;
        }
        return true;
    }

    static bool SwayRead(int fd, uint32_t* type, std::string* payload) {
        char header[14];
        if (!ReadExact(fd, header, 14)) return false;
        uint32_t len;
        memcpy(&len, header + 6, 4);
        memcpy(type, header + 10, 4);
        payload->resize(len);
        return len == 0 || ReadExact(fd, payload->data(), len);
    }

    std::string SwayRequest(uint32_t type, const std::string& payload) {
        const char* path = g_getenv("SWAYSOCK");
        int fd = path ? ConnectUnix(path) : -1;
        if (fd < 0) return std::string();
        std::string reply;
        uint32_t replyType = 0;
        if (SwayWrite(fd, type, payload)) SwayRead(fd, &replyType, &reply);
        close(fd);
        return reply;
    }

    void RefreshSway() {
        Json all = Json::Parse(SwayRequest(1, ""));
        fWorkspaces.clear();
        for (const auto& w : all.arr) {
            auto info = std::make_unique<WorkspaceInfo>();
            info->name = w.Str("name");
            info->id = info->name;
            info->active = w.Bool("focused") || w.Bool("visible");
            int num = static_cast<int>(w.Num("num", -1));
            info->sortKey = num >= 0 ? num : 1000 + static_cast<int>(fWorkspaces.size());
            fWorkspaces.push_back(std::move(info));
        }
        Changed();
    }

    void InitSway() {
        RefreshSway();
        const char* path = g_getenv("SWAYSOCK");
        fEventFd = path ? ConnectUnix(path) : -1;
        if (fEventFd < 0) return;
        SwayWrite(fEventFd, 2, "[\"workspace\"]");
        g_unix_fd_add(fEventFd, G_IO_IN, [](int fd, GIOCondition, gpointer p) -> gboolean {
            auto* self = static_cast<WorkspaceManager*>(p);
            uint32_t type = 0;
            std::string payload;
            if (!SwayRead(fd, &type, &payload)) { close(fd); self->fEventFd = -1; return G_SOURCE_REMOVE; }
            if (type & 0x80000000u) self->RefreshSway();
            return G_SOURCE_CONTINUE;
        }, this);
    }

    Backend fBackend = kNone;
    std::vector<std::unique_ptr<WorkspaceInfo>> fWorkspaces;
    int fEventFd = -1;
    bool fChangePending = false;
    int fCreationCounter = 0;
};

static WorkspaceManager gWorkspaces;

const org_kde_plasma_virtual_desktop_management_listener WorkspaceManager::kPlasmaVdMgmtListener = {
    .desktop_created = [](void* data, org_kde_plasma_virtual_desktop_management* mgmt, const char* id, uint32_t position) {
        auto* self = static_cast<WorkspaceManager*>(data);
        auto w = std::make_unique<WorkspaceInfo>();
        w->id = id ? id : "";
        w->name = w->id;
        w->sortKey = static_cast<int>(position);
        auto* desk = org_kde_plasma_virtual_desktop_management_get_virtual_desktop(mgmt, id);
        w->handle = desk;
        org_kde_plasma_virtual_desktop_add_listener(desk, &kPlasmaVdListener, self);
        // Later desktops shift existing positions up.
        for (auto& other : self->fWorkspaces) {
            if (other->sortKey >= w->sortKey) other->sortKey++;
        }
        self->fWorkspaces.push_back(std::move(w));
        self->Changed();
    },
    .desktop_removed = [](void* data, org_kde_plasma_virtual_desktop_management*, const char* id) {
        auto* self = static_cast<WorkspaceManager*>(data);
        for (auto& w : self->fWorkspaces) {
            if (w->id == (id ? id : "")) {
                void* h = w->handle;
                org_kde_plasma_virtual_desktop_destroy(static_cast<org_kde_plasma_virtual_desktop*>(h));
                self->RemoveByHandle(h);
                return;
            }
        }
    },
    .done = [](void* data, org_kde_plasma_virtual_desktop_management*) {
        static_cast<WorkspaceManager*>(data)->Changed();
    },
    .rows = [](void*, org_kde_plasma_virtual_desktop_management*, uint32_t) {},
};

const org_kde_plasma_virtual_desktop_listener WorkspaceManager::kPlasmaVdListener = {
    .desktop_id = [](void*, org_kde_plasma_virtual_desktop*, const char*) {},
    .name = [](void* data, org_kde_plasma_virtual_desktop* d, const char* name) {
        auto* self = static_cast<WorkspaceManager*>(data);
        if (WorkspaceInfo* w = self->FindByHandle(d)) w->name = name ? name : "";
    },
    .activated = [](void* data, org_kde_plasma_virtual_desktop* d) {
        auto* self = static_cast<WorkspaceManager*>(data);
        for (auto& w : self->fWorkspaces) w->active = (w->handle == d);
        self->Changed();
    },
    .deactivated = [](void* data, org_kde_plasma_virtual_desktop* d) {
        auto* self = static_cast<WorkspaceManager*>(data);
        if (WorkspaceInfo* w = self->FindByHandle(d)) w->active = false;
        self->Changed();
    },
    .done = [](void* data, org_kde_plasma_virtual_desktop*) {
        static_cast<WorkspaceManager*>(data)->Changed();
    },
    .removed = [](void* data, org_kde_plasma_virtual_desktop* d) {
        auto* self = static_cast<WorkspaceManager*>(data);
        if (self->FindByHandle(d)) {
            org_kde_plasma_virtual_desktop_destroy(d);
            self->RemoveByHandle(d);
        }
    },
    .position = [](void* data, org_kde_plasma_virtual_desktop* d, uint32_t index) {
        auto* self = static_cast<WorkspaceManager*>(data);
        if (WorkspaceInfo* w = self->FindByHandle(d)) w->sortKey = static_cast<int>(index);
    },
    .output_entered = [](void*, org_kde_plasma_virtual_desktop*, const char*) {},
};

const ext_workspace_manager_v1_listener WorkspaceManager::kExtMgrListener = {
    .workspace_group = [](void* data, ext_workspace_manager_v1*, ext_workspace_group_handle_v1* g) {
        ext_workspace_group_handle_v1_add_listener(g, &kExtGroupListener, data);
    },
    .workspace = [](void* data, ext_workspace_manager_v1*, ext_workspace_handle_v1* h) {
        auto* self = static_cast<WorkspaceManager*>(data);
        auto w = std::make_unique<WorkspaceInfo>();
        w->handle = h;
        w->sortKey = 100000 + self->fCreationCounter++;
        ext_workspace_handle_v1_add_listener(h, &kExtWsListener, self);
        self->fWorkspaces.push_back(std::move(w));
    },
    .done = [](void* data, ext_workspace_manager_v1*) {
        static_cast<WorkspaceManager*>(data)->Changed();
    },
    .finished = [](void*, ext_workspace_manager_v1*) {},
};

const ext_workspace_handle_v1_listener WorkspaceManager::kExtWsListener = {
    .id = [](void* data, ext_workspace_handle_v1* h, const char* id) {
        if (WorkspaceInfo* w = static_cast<WorkspaceManager*>(data)->FindByHandle(h)) w->id = id ? id : "";
    },
    .name = [](void* data, ext_workspace_handle_v1* h, const char* name) {
        if (WorkspaceInfo* w = static_cast<WorkspaceManager*>(data)->FindByHandle(h)) {
            w->name = name ? name : "";
            // Numeric names ("1", "2", ...) sort numerically.
            char* end = nullptr;
            long n = strtol(w->name.c_str(), &end, 10);
            if (end && *end == '\0' && !w->name.empty() && w->sortKey >= 100000) w->sortKey = static_cast<int>(n);
        }
    },
    .coordinates = [](void* data, ext_workspace_handle_v1* h, wl_array* coords) {
        WorkspaceInfo* w = static_cast<WorkspaceManager*>(data)->FindByHandle(h);
        if (w == nullptr || coords->size < sizeof(uint32_t)) return;
        uint32_t* c = static_cast<uint32_t*>(coords->data);
        uint32_t x = c[0], y = coords->size >= 2 * sizeof(uint32_t) ? c[1] : 0;
        w->sortKey = static_cast<int>(y * 1000 + x);
    },
    .state = [](void* data, ext_workspace_handle_v1* h, uint32_t state) {
        if (WorkspaceInfo* w = static_cast<WorkspaceManager*>(data)->FindByHandle(h)) {
            w->active = state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE;
        }
    },
    .capabilities = [](void*, ext_workspace_handle_v1*, uint32_t) {},
    .removed = [](void* data, ext_workspace_handle_v1* h) {
        auto* self = static_cast<WorkspaceManager*>(data);
        ext_workspace_handle_v1_destroy(h);
        self->RemoveByHandle(h);
    },
};

const ext_workspace_group_handle_v1_listener WorkspaceManager::kExtGroupListener = {
    .capabilities = [](void*, ext_workspace_group_handle_v1*, uint32_t) {},
    .output_enter = [](void*, ext_workspace_group_handle_v1*, wl_output*) {},
    .output_leave = [](void*, ext_workspace_group_handle_v1*, wl_output*) {},
    .workspace_enter = [](void*, ext_workspace_group_handle_v1*, ext_workspace_handle_v1*) {},
    .workspace_leave = [](void*, ext_workspace_group_handle_v1*, ext_workspace_handle_v1*) {},
    .removed = [](void*, ext_workspace_group_handle_v1* g) { ext_workspace_group_handle_v1_destroy(g); },
};

// =========================================================================
// VOLUME (PulseAudio API -- served by pipewire-pulse on CachyOS)
// =========================================================================
// Replaces the BMediaRoster master-gain parameter. Change notifications come
// from a PulseAudio subscription, so the dock never polls.
class VolumeControl {
public:
    std::function<void()> onChanged;
    float level = 0.5f;   // 0..1 of PA_VOLUME_NORM (overdrive clamps to 1 for display)
    bool muted = false;
    bool ready = false;

    void Init() {
        fMainloop = pa_glib_mainloop_new(nullptr);
        Connect();
    }

    void SetLevel(float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        level = v;
        if (!ready || fSink.empty() || fChannels == 0) return;
        pa_cvolume cv;
        pa_cvolume_set(&cv, fChannels, static_cast<pa_volume_t>(std::lround(v * PA_VOLUME_NORM)));
        pa_operation* op = pa_context_set_sink_volume_by_name(fContext, fSink.c_str(), &cv, nullptr, nullptr);
        if (op) pa_operation_unref(op);
        if (muted && v > 0.0f) SetMuted(false);
        if (onChanged) onChanged();
    }

    void SetMuted(bool m) {
        muted = m;
        if (!ready || fSink.empty()) return;
        pa_operation* op = pa_context_set_sink_mute_by_name(fContext, fSink.c_str(), m ? 1 : 0, nullptr, nullptr);
        if (op) pa_operation_unref(op);
        if (onChanged) onChanged();
    }

private:
    void Connect() {
        if (fContext) {
            pa_context_disconnect(fContext);
            pa_context_unref(fContext);
        }
        ready = false;
        fContext = pa_context_new(pa_glib_mainloop_get_api(fMainloop), "hDesktop");
        pa_context_set_state_callback(fContext, &StateCallback, this);
        pa_context_set_subscribe_callback(fContext, &SubscribeCallback, this);
        if (pa_context_connect(fContext, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0) ScheduleReconnect();
    }

    void ScheduleReconnect() {
        if (fReconnectTimer) return;
        fReconnectTimer = g_timeout_add_seconds(3, [](gpointer p) -> gboolean {
            auto* self = static_cast<VolumeControl*>(p);
            self->fReconnectTimer = 0;
            self->Connect();
            return G_SOURCE_REMOVE;
        }, this);
    }

    void RefreshServer() {
        pa_operation* op = pa_context_get_server_info(fContext, [](pa_context* c, const pa_server_info* info, void* p) {
            auto* self = static_cast<VolumeControl*>(p);
            if (info == nullptr || info->default_sink_name == nullptr) return;
            self->fSink = info->default_sink_name;
            self->RefreshSink();
        }, this);
        if (op) pa_operation_unref(op);
    }

    void RefreshSink() {
        if (fSink.empty()) return;
        pa_operation* op = pa_context_get_sink_info_by_name(fContext, fSink.c_str(),
            [](pa_context*, const pa_sink_info* info, int eol, void* p) {
                auto* self = static_cast<VolumeControl*>(p);
                if (eol || info == nullptr) return;
                self->fSinkIndex = info->index;
                self->fChannels = info->volume.channels;
                self->level = std::clamp(static_cast<float>(pa_cvolume_avg(&info->volume)) / PA_VOLUME_NORM, 0.0f, 1.0f);
                self->muted = info->mute;
                if (self->onChanged) self->onChanged();
            }, this);
        if (op) pa_operation_unref(op);
    }

    static void StateCallback(pa_context* c, void* p) {
        auto* self = static_cast<VolumeControl*>(p);
        switch (pa_context_get_state(c)) {
            case PA_CONTEXT_READY: {
                self->ready = true;
                pa_operation* op = pa_context_subscribe(c,
                    static_cast<pa_subscription_mask_t>(PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SERVER),
                    nullptr, nullptr);
                if (op) pa_operation_unref(op);
                self->RefreshServer();
                DebugLog("PulseAudio connected\n");
                break;
            }
            case PA_CONTEXT_FAILED:
            case PA_CONTEXT_TERMINATED:
                self->ready = false;
                self->ScheduleReconnect();
                break;
            default:
                break;
        }
    }

    static void SubscribeCallback(pa_context*, pa_subscription_event_type_t type, uint32_t index, void* p) {
        auto* self = static_cast<VolumeControl*>(p);
        unsigned facility = type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
        if (facility == PA_SUBSCRIPTION_EVENT_SERVER) self->RefreshServer();
        else if (facility == PA_SUBSCRIPTION_EVENT_SINK && index == self->fSinkIndex) self->RefreshSink();
    }

    pa_glib_mainloop* fMainloop = nullptr;
    pa_context* fContext = nullptr;
    std::string fSink;
    uint32_t fSinkIndex = PA_INVALID_INDEX;
    uint8_t fChannels = 0;
    guint fReconnectTimer = 0;
};

static VolumeControl gVolume;

// ---- Sharp pictures for tray items -----------------------------------------
// The large artwork a small tray picture may be drawn from: the icons of the Windows programs that run (their own and the
// .ico files beside them) and the theme's icon of the item's name. See linux/trayicons.h.
static const std::vector<trayicons::Artwork>& ArtworkOfProgram(const std::string& exe) {
    struct Kept { time_t changed = 0; std::vector<trayicons::Artwork> artwork; };
    static std::map<std::string, Kept> cache;
    struct stat info;
    const time_t changed = stat(exe.c_str(), &info) == 0 ? info.st_mtime : 0;
    Kept& kept = cache[exe];
    if (kept.changed == changed) return kept.artwork;
    kept.changed = changed;
    kept.artwork.clear();
    auto add = [&kept](const std::string& path) {
        for (const trayicons::IconSet& set : trayicons::ReadIconFile(path)) {
            trayicons::Artwork art = trayicons::MakeArtwork(set);
            if (art.large && kept.artwork.size() < 96) kept.artwork.push_back(std::move(art));
        }
    };
    add(exe);
    const std::string folder = exe.substr(0, exe.rfind('/'));
    for (const std::string& where : {folder, folder + "/public"}) {
        GDir* dir = g_dir_open(where.c_str(), 0, nullptr);
        if (dir == nullptr) continue;
        while (const char* name = g_dir_read_name(dir)) {
            if (g_str_has_suffix(name, ".ico")) add(where + "/" + name);
        }
        g_dir_close(dir);
    }
    return kept.artwork;
}

static std::vector<std::string> RunningWindowsPrograms() {
    std::vector<std::string> programs;
    DIR* proc = opendir("/proc");
    if (proc == nullptr) return programs;
    while (dirent* e = readdir(proc)) {
        const pid_t pid = atoi(e->d_name);
        if (pid <= 0) continue;
        const std::vector<std::string> arguments = ProcList(pid, "cmdline");
        if (arguments.empty()) continue;
        // (a Windows program goes by its Windows path, or by its Unix one when "wine" was given that)
        const bool unixPath = arguments[0][0] == '/' && g_str_has_suffix(ToLower(arguments[0]).c_str(), ".exe");
        if (!unixPath && !IsWindowsPath(arguments[0])) continue;
        if (!unixPath && ToLower(arguments[0]).compare(2, 9, "\\windows\\") == 0) continue;     // (Wine's own services)
        RunningProgram program;
        if (!ReadRunningProgram(pid, program)) continue;
        auto add = [&programs](const std::string& exe) {
            if (std::find(programs.begin(), programs.end(), exe) == programs.end()) programs.push_back(exe);
        };
        add(unixPath ? arguments[0] : UnixPathOf(program, program.arguments[0]));
        if (SteamBehindHelper(program)) add(UnixPathOf(program, program.arguments[0]));
    }
    closedir(proc);
    return programs;
}

// A tray item's picture, drawn px large: from artwork that looks like it, or else smoothly enlarged. Nothing when the
// picture is large enough as it is.
static cairo_surface_t* SharpTrayPicture(cairo_surface_t* picture, const std::string& id, const std::string& title, int px) {
    const int size = std::max(cairo_image_surface_get_width(picture), cairo_image_surface_get_height(picture));
    if (size >= 48 || px * 4 <= size * 5) return nullptr;
    std::vector<const trayicons::Artwork*> candidates;
    for (const std::string& exe : RunningWindowsPrograms())
        for (const trayicons::Artwork& art : ArtworkOfProgram(exe)) candidates.push_back(&art);
    std::vector<trayicons::Artwork> named;
    for (const std::string& name : {ToLower(id), ToLower(title)}) {
        if (name.empty() || name.find_first_of("/ ") != std::string::npos
            || name.find_first_not_of("0123456789") == std::string::npos) continue;
        trayicons::Artwork art = trayicons::MakeArtwork(trayicons::Wrap(gIconTheme->Load(name, 256)));
        if (art.large) named.push_back(std::move(art));
    }
    for (const trayicons::Artwork& art : named) candidates.push_back(&art);
    const trayicons::Match match = trayicons::Find(picture, candidates);
    trayicons::Surface drawn = match.art ? trayicons::Compose(picture, match, px) : trayicons::Enlarge(picture, px);
    DebugLog("tray: picture of %s (%d px): %s, %.3f\n", id.c_str(), size,
        match.art ? (match.badge ? "artwork and badge" : "artwork") : "enlarged", match.distance);
    return cairo_surface_reference(drawn.get());
}

// =========================================================================
// SYSTEM TRAY (StatusNotifierItem + dbusmenu)
// =========================================================================
// Replaces probing Deskbar's replicant shelf. hDesktop acts as a
// StatusNotifierHost; if nobody else owns org.kde.StatusNotifierWatcher (e.g.
// a bare Hyprland session without waybar) it also becomes the watcher, and it
// stays queued for the name so it takes over if the other watcher exits.
struct TrayItem {
    std::string service, path;
    std::string id, title, status;
    std::string iconName, attentionIconName, iconThemePath, menuPath;
    bool itemIsMenu = false;
    IconRef pixmap, attentionPixmap;
    guint signalSub = 0;
    guint nameWatch = 0;
    guint refreshTimer = 0;
    bool loaded = false;
    // Drawing state owned by the dock.
    GLTexture texture;
    int textureKey = 0;
    uint64_t revision = 1;
    HRect rect;
};

static const char* kWatcherXml =
    "<node>"
    " <interface name='org.kde.StatusNotifierWatcher'>"
    "  <method name='RegisterStatusNotifierItem'><arg type='s' direction='in'/></method>"
    "  <method name='RegisterStatusNotifierHost'><arg type='s' direction='in'/></method>"
    "  <property name='RegisteredStatusNotifierItems' type='as' access='read'/>"
    "  <property name='IsStatusNotifierHostRegistered' type='b' access='read'/>"
    "  <property name='ProtocolVersion' type='i' access='read'/>"
    "  <signal name='StatusNotifierItemRegistered'><arg type='s'/></signal>"
    "  <signal name='StatusNotifierItemUnregistered'><arg type='s'/></signal>"
    "  <signal name='StatusNotifierHostRegistered'/>"
    "  <signal name='StatusNotifierHostUnregistered'/>"
    " </interface>"
    "</node>";

class SystemTray {
public:
    std::function<void()> onChanged;

    void Init() {
        GError* err = nullptr;
        fBus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
        if (fBus == nullptr) {
            WarnLog("no D-Bus session bus, system tray disabled: %s\n", err ? err->message : "?");
            g_clear_error(&err);
            return;
        }
        fHostName = "org.kde.StatusNotifierHost-" + std::to_string(getpid());
        g_bus_own_name_on_connection(fBus, fHostName.c_str(), G_BUS_NAME_OWNER_FLAGS_NONE, nullptr, nullptr, nullptr, nullptr);

        GDBusNodeInfo* node = g_dbus_node_info_new_for_xml(kWatcherXml, nullptr);
        static const GDBusInterfaceVTable vtable = {
            .method_call = &WatcherMethod,
            .get_property = &WatcherProperty,
            .set_property = nullptr,
            .padding = {nullptr},
        };
        fWatcherRegistration = g_dbus_connection_register_object(fBus, "/StatusNotifierWatcher",
            node->interfaces[0], &vtable, this, nullptr, nullptr);
        g_dbus_node_info_unref(node);

        g_bus_own_name_on_connection(fBus, "org.kde.StatusNotifierWatcher", G_BUS_NAME_OWNER_FLAGS_NONE,
            [](GDBusConnection*, const char*, gpointer p) {
                auto* self = static_cast<SystemTray*>(p);
                DebugLog("tray: we are the StatusNotifierWatcher\n");
                self->fIsWatcher = true;
                self->DropExternalWatcher();
                g_dbus_connection_emit_signal(self->fBus, nullptr, "/StatusNotifierWatcher",
                    "org.kde.StatusNotifierWatcher", "StatusNotifierHostRegistered", nullptr, nullptr);
            },
            [](GDBusConnection*, const char*, gpointer p) {
                auto* self = static_cast<SystemTray*>(p);
                DebugLog("tray: using an existing StatusNotifierWatcher\n");
                self->fIsWatcher = false;
                self->UseExternalWatcher();
            },
            this, nullptr);
    }

    const std::vector<std::unique_ptr<TrayItem>>& Items() const { return fItems; }

    std::vector<TrayItem*> VisibleItems() const {
        std::vector<TrayItem*> out;
        for (const auto& it : fItems) {
            if (it->loaded && it->status != "Passive") out.push_back(it.get());
        }
        return out;
    }

    void Activate(TrayItem* it, int x, int y) { CallItem(it, "Activate", g_variant_new("(ii)", x, y)); }
    void SecondaryActivate(TrayItem* it, int x, int y) { CallItem(it, "SecondaryActivate", g_variant_new("(ii)", x, y)); }
    void ContextMenu(TrayItem* it, int x, int y) { CallItem(it, "ContextMenu", g_variant_new("(ii)", x, y)); }
    void Scroll(TrayItem* it, int delta) { CallItem(it, "Scroll", g_variant_new("(is)", delta, "vertical")); }

    bool HasMenu(const TrayItem* it) const { return !it->menuPath.empty() && it->menuPath != "/"; }

    // Fetches the item's dbusmenu layout and hands it back as MenuItems.
    void FetchMenu(TrayItem* it, std::function<void(std::vector<MenuItem>)> done) {
        if (!HasMenu(it)) { done({}); return; }
        struct Ctx {
            SystemTray* tray;
            std::string service, path;
            std::function<void(std::vector<MenuItem>)> done;
        };
        auto* ctx = new Ctx{this, it->service, it->menuPath, std::move(done)};
        // AboutToShow lets lazy menus (Electron, Qt) populate themselves first.
        g_dbus_connection_call(fBus, ctx->service.c_str(), ctx->path.c_str(), "com.canonical.dbusmenu",
            "AboutToShow", g_variant_new("(i)", 0), nullptr, G_DBUS_CALL_FLAGS_NONE, 500, nullptr,
            [](GObject*, GAsyncResult* res, gpointer p) {
                auto* ctx = static_cast<Ctx*>(p);
                GVariant* r = g_dbus_connection_call_finish(ctx->tray->fBus, res, nullptr);
                if (r) g_variant_unref(r);
                const char* props[] = {nullptr};
                g_dbus_connection_call(ctx->tray->fBus, ctx->service.c_str(), ctx->path.c_str(),
                    "com.canonical.dbusmenu", "GetLayout",
                    g_variant_new("(ii^as)", 0, -1, props), G_VARIANT_TYPE("(u(ia{sv}av))"),
                    G_DBUS_CALL_FLAGS_NONE, 2000, nullptr,
                    [](GObject*, GAsyncResult* res2, gpointer p2) {
                        auto* ctx = static_cast<Ctx*>(p2);
                        GError* err = nullptr;
                        GVariant* reply = g_dbus_connection_call_finish(ctx->tray->fBus, res2, &err);
                        std::vector<MenuItem> items;
                        if (reply) {
                            GVariant* layout = g_variant_get_child_value(reply, 1);
                            items = ctx->tray->ParseMenuChildren(layout, ctx->service, ctx->path);
                            g_variant_unref(layout);
                            g_variant_unref(reply);
                        } else {
                            DebugLog("tray: GetLayout failed: %s\n", err ? err->message : "?");
                            g_clear_error(&err);
                        }
                        ctx->done(std::move(items));
                        delete ctx;
                    }, ctx);
            }, ctx);
    }

private:
    // ---- watcher role ----
    static void WatcherMethod(GDBusConnection* conn, const char* sender, const char*, const char*,
        const char* method, GVariant* params, GDBusMethodInvocation* inv, gpointer p) {
        auto* self = static_cast<SystemTray*>(p);
        const char* arg = nullptr;
        g_variant_get(params, "(&s)", &arg);
        if (strcmp(method, "RegisterStatusNotifierItem") == 0) {
            std::string service, path;
            if (arg && arg[0] == '/') {
                service = sender;
                path = arg;
            } else {
                service = arg ? arg : sender;
                path = "/StatusNotifierItem";
            }
            std::string full = service + path;
            if (std::find(self->fRegistered.begin(), self->fRegistered.end(), full) == self->fRegistered.end()) {
                self->fRegistered.push_back(full);
                g_dbus_connection_emit_signal(conn, nullptr, "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
                    "StatusNotifierItemRegistered", g_variant_new("(s)", full.c_str()), nullptr);
            }
            self->AddItem(service, path);
        } else if (strcmp(method, "RegisterStatusNotifierHost") == 0) {
            g_dbus_connection_emit_signal(conn, nullptr, "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
                "StatusNotifierHostRegistered", nullptr, nullptr);
        }
        g_dbus_method_invocation_return_value(inv, nullptr);
    }

    static GVariant* WatcherProperty(GDBusConnection*, const char*, const char*, const char*,
        const char* prop, GError**, gpointer p) {
        auto* self = static_cast<SystemTray*>(p);
        if (strcmp(prop, "RegisteredStatusNotifierItems") == 0) {
            GVariantBuilder b;
            g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
            for (const auto& s : self->fRegistered) g_variant_builder_add(&b, "s", s.c_str());
            return g_variant_builder_end(&b);
        }
        if (strcmp(prop, "IsStatusNotifierHostRegistered") == 0) return g_variant_new_boolean(TRUE);
        if (strcmp(prop, "ProtocolVersion") == 0) return g_variant_new_int32(0);
        return nullptr;
    }

    // ---- host role against somebody else's watcher ----
    void UseExternalWatcher() {
        DropExternalWatcher();
        g_dbus_connection_call(fBus, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
            "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierHost", g_variant_new("(s)", fHostName.c_str()),
            nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr, nullptr);
        auto onSignal = [](GDBusConnection*, const char*, const char*, const char*, const char* signal,
            GVariant* params, gpointer p) {
            auto* self = static_cast<SystemTray*>(p);
            const char* s = nullptr;
            g_variant_get(params, "(&s)", &s);
            if (s == nullptr) return;
            if (strcmp(signal, "StatusNotifierItemRegistered") == 0) self->AddFromWatcherString(s);
        };
        fExternalSub = g_dbus_connection_signal_subscribe(fBus, "org.kde.StatusNotifierWatcher",
            "org.kde.StatusNotifierWatcher", nullptr, "/StatusNotifierWatcher", nullptr,
            G_DBUS_SIGNAL_FLAGS_NONE, onSignal, this, nullptr);
        g_dbus_connection_call(fBus, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
            "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.kde.StatusNotifierWatcher", "RegisteredStatusNotifierItems"),
            G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 2000, nullptr,
            [](GObject*, GAsyncResult* res, gpointer p) {
                auto* self = static_cast<SystemTray*>(p);
                GVariant* reply = g_dbus_connection_call_finish(self->fBus, res, nullptr);
                if (reply == nullptr) return;
                GVariant* v = nullptr;
                g_variant_get(reply, "(v)", &v);
                if (v && g_variant_is_of_type(v, G_VARIANT_TYPE("as"))) {
                    GVariantIter iter;
                    const char* s;
                    g_variant_iter_init(&iter, v);
                    while (g_variant_iter_next(&iter, "&s", &s)) self->AddFromWatcherString(s);
                }
                if (v) g_variant_unref(v);
                g_variant_unref(reply);
            }, this);
    }

    void DropExternalWatcher() {
        if (fExternalSub) g_dbus_connection_signal_unsubscribe(fBus, fExternalSub);
        fExternalSub = 0;
    }

    void AddFromWatcherString(const std::string& s) {
        size_t slash = s.find('/');
        if (slash == std::string::npos) AddItem(s, "/StatusNotifierItem");
        else AddItem(s.substr(0, slash), s.substr(slash));
    }

    // ---- items ----
    TrayItem* Find(const std::string& service, const std::string& path) {
        for (auto& it : fItems) if (it->service == service && it->path == path) return it.get();
        return nullptr;
    }

    void AddItem(const std::string& service, const std::string& path) {
        if (Find(service, path)) return;
        auto item = std::make_unique<TrayItem>();
        item->service = service;
        item->path = path;
        TrayItem* raw = item.get();
        fItems.push_back(std::move(item));
        DebugLog("tray: item %s%s\n", service.c_str(), path.c_str());

        raw->signalSub = g_dbus_connection_signal_subscribe(fBus, service.c_str(), "org.kde.StatusNotifierItem",
            nullptr, path.c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
            [](GDBusConnection*, const char*, const char* objPath, const char*, const char*, GVariant*, gpointer p) {
                auto* self = static_cast<SystemTray*>(p);
                for (auto& it : self->fItems) {
                    if (it->path == objPath) self->ScheduleRefresh(it.get());
                }
            }, this, nullptr);
        struct WatchCtx { SystemTray* tray; std::string service, path; };
        raw->nameWatch = g_bus_watch_name_on_connection(fBus, service.c_str(), G_BUS_NAME_WATCHER_FLAGS_NONE,
            nullptr,
            [](GDBusConnection*, const char*, gpointer p) {
                auto* ctx = static_cast<WatchCtx*>(p);
                ctx->tray->RemoveItem(ctx->service, ctx->path);
            },
            new WatchCtx{this, service, path}, [](gpointer p) { delete static_cast<WatchCtx*>(p); });
        Refresh(raw);
    }

    void RemoveItem(const std::string& service, const std::string& path) {
        std::string full = service + path;
        auto reg = std::find(fRegistered.begin(), fRegistered.end(), full);
        if (reg != fRegistered.end()) {
            fRegistered.erase(reg);
            if (fIsWatcher) {
                g_dbus_connection_emit_signal(fBus, nullptr, "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
                    "StatusNotifierItemUnregistered", g_variant_new("(s)", full.c_str()), nullptr);
            }
        }
        for (auto it = fItems.begin(); it != fItems.end(); ++it) {
            if ((*it)->service == service && (*it)->path == path) {
                TrayItem* raw = it->get();
                if (raw->signalSub) g_dbus_connection_signal_unsubscribe(fBus, raw->signalSub);
                if (raw->refreshTimer) g_source_remove(raw->refreshTimer);
                guint watch = raw->nameWatch;
                DeleteTexture(raw->texture);
                fItems.erase(it);
                // Unwatching from inside the vanished callback is fine but
                // must happen after we're done touching the item.
                if (watch) RunLater([watch]() { g_bus_unwatch_name(watch); });
                Changed();
                return;
            }
        }
    }

    void ScheduleRefresh(TrayItem* it) {
        if (it->refreshTimer) return;
        struct Ctx { SystemTray* tray; std::string service, path; };
        it->refreshTimer = g_timeout_add_full(G_PRIORITY_DEFAULT, 100, [](gpointer p) -> gboolean {
            auto* ctx = static_cast<Ctx*>(p);
            if (TrayItem* item = ctx->tray->Find(ctx->service, ctx->path)) {
                item->refreshTimer = 0;
                ctx->tray->Refresh(item);
            }
            return G_SOURCE_REMOVE;
        }, new Ctx{this, it->service, it->path}, [](gpointer p) { delete static_cast<Ctx*>(p); });
    }

    void Refresh(TrayItem* it) {
        struct Ctx { SystemTray* tray; std::string service, path; };
        g_dbus_connection_call(fBus, it->service.c_str(), it->path.c_str(), "org.freedesktop.DBus.Properties",
            "GetAll", g_variant_new("(s)", "org.kde.StatusNotifierItem"), G_VARIANT_TYPE("(a{sv})"),
            G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
            [](GObject*, GAsyncResult* res, gpointer p) {
                auto* ctx = static_cast<Ctx*>(p);
                GError* err = nullptr;
                GVariant* reply = g_dbus_connection_call_finish(ctx->tray->fBus, res, &err);
                TrayItem* item = ctx->tray->Find(ctx->service, ctx->path);
                if (reply && item) {
                    GVariant* dict = g_variant_get_child_value(reply, 0);
                    ctx->tray->ApplyProperties(item, dict);
                    g_variant_unref(dict);
                } else if (err) {
                    DebugLog("tray: GetAll failed for %s: %s\n", ctx->service.c_str(), err->message);
                }
                g_clear_error(&err);
                if (reply) g_variant_unref(reply);
                delete ctx;
            }, new Ctx{this, it->service, it->path});
    }

    static IconRef DecodePixmap(GVariant* v) {
        // a(iiay), ARGB32 in network byte order; take the largest.
        if (v == nullptr || !g_variant_is_of_type(v, G_VARIANT_TYPE("a(iiay)"))) return nullptr;
        GVariantIter iter;
        g_variant_iter_init(&iter, v);
        int bestW = 0, bestH = 0;
        GVariant* bestData = nullptr;
        int w, h;
        GVariant* data;
        while (g_variant_iter_next(&iter, "(ii@ay)", &w, &h, &data)) {
            if (w * h > bestW * bestH && static_cast<int>(g_variant_get_size(data)) >= w * h * 4) {
                if (bestData) g_variant_unref(bestData);
                bestData = data;
                bestW = w;
                bestH = h;
            } else {
                g_variant_unref(data);
            }
        }
        if (bestData == nullptr) return nullptr;
        const uint8_t* src = static_cast<const uint8_t*>(g_variant_get_data(bestData));
        cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, bestW, bestH);
        unsigned char* dst = cairo_image_surface_get_data(s);
        int stride = cairo_image_surface_get_stride(s);
        for (int y = 0; y < bestH; ++y) {
            uint32_t* row = reinterpret_cast<uint32_t*>(dst + y * stride);
            for (int x = 0; x < bestW; ++x) {
                const uint8_t* px = src + (y * bestW + x) * 4;
                uint32_t a = px[0], r = px[1], g = px[2], b = px[3];
                r = r * a / 255; g = g * a / 255; b = b * a / 255;
                row[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
        cairo_surface_mark_dirty(s);
        g_variant_unref(bestData);
        return MakeIconRef(s);
    }

    void ApplyProperties(TrayItem* it, GVariant* dict) {
        auto str = [&](const char* key) -> std::string {
            GVariant* v = g_variant_lookup_value(dict, key, nullptr);
            std::string r;
            if (v && (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) || g_variant_is_of_type(v, G_VARIANT_TYPE_OBJECT_PATH))) {
                r = g_variant_get_string(v, nullptr);
            }
            if (v) g_variant_unref(v);
            return r;
        };
        it->id = str("Id");
        it->title = str("Title");
        it->status = str("Status");
        it->iconName = str("IconName");
        it->attentionIconName = str("AttentionIconName");
        it->iconThemePath = str("IconThemePath");
        it->menuPath = str("Menu");
        GVariant* isMenu = g_variant_lookup_value(dict, "ItemIsMenu", G_VARIANT_TYPE_BOOLEAN);
        it->itemIsMenu = isMenu && g_variant_get_boolean(isMenu);
        if (isMenu) g_variant_unref(isMenu);
        GVariant* pix = g_variant_lookup_value(dict, "IconPixmap", nullptr);
        it->pixmap = DecodePixmap(pix);
        if (pix) g_variant_unref(pix);
        GVariant* apix = g_variant_lookup_value(dict, "AttentionIconPixmap", nullptr);
        it->attentionPixmap = DecodePixmap(apix);
        if (apix) g_variant_unref(apix);
        if (it->title.empty()) {
            // Tooltip title: (sa(iiay)ss) -- title is the third field.
            GVariant* tip = g_variant_lookup_value(dict, "ToolTip", nullptr);
            if (tip && g_variant_n_children(tip) >= 3) {
                GVariant* t = g_variant_get_child_value(tip, 2);
                if (g_variant_is_of_type(t, G_VARIANT_TYPE_STRING)) it->title = g_variant_get_string(t, nullptr);
                g_variant_unref(t);
            }
            if (tip) g_variant_unref(tip);
        }
        // (an old kind of tray icon, a Windows program's under Wine for one, comes with no name and its window's number
        // for an id: better no tooltip than the number)
        if (it->title.empty() && it->id.find_first_not_of("0123456789") != std::string::npos) it->title = it->id;
        it->loaded = true;
        it->revision++;
        Changed();
    }

    void CallItem(TrayItem* it, const char* method, GVariant* params) {
        if (fBus == nullptr || it == nullptr) {
            if (params) g_variant_unref(g_variant_ref_sink(params));
            return;
        }
        g_dbus_connection_call(fBus, it->service.c_str(), it->path.c_str(), "org.kde.StatusNotifierItem", method,
            params, nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr, nullptr);
    }

    static std::string StripMnemonic(const std::string& s) {
        std::string out;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '_') {
                if (i + 1 < s.size() && s[i + 1] == '_') { out += '_'; ++i; }
                continue;
            }
            out += s[i];
        }
        return out;
    }

    std::vector<MenuItem> ParseMenuChildren(GVariant* layout, const std::string& service, const std::string& path) {
        std::vector<MenuItem> items;
        GVariant* children = g_variant_get_child_value(layout, 2);
        GVariantIter iter;
        g_variant_iter_init(&iter, children);
        GVariant* childBox;
        while ((childBox = g_variant_iter_next_value(&iter))) {
            GVariant* child = g_variant_get_variant(childBox);
            g_variant_unref(childBox);
            int id = 0;
            GVariant* props = nullptr;
            g_variant_get_child(child, 0, "i", &id);
            props = g_variant_get_child_value(child, 1);

            auto propStr = [&](const char* k) -> std::string {
                GVariant* v = g_variant_lookup_value(props, k, G_VARIANT_TYPE_STRING);
                std::string r = v ? g_variant_get_string(v, nullptr) : "";
                if (v) g_variant_unref(v);
                return r;
            };
            auto propBool = [&](const char* k, bool def) -> bool {
                GVariant* v = g_variant_lookup_value(props, k, G_VARIANT_TYPE_BOOLEAN);
                bool r = v ? g_variant_get_boolean(v) : def;
                if (v) g_variant_unref(v);
                return r;
            };
            auto propInt = [&](const char* k, int def) -> int {
                GVariant* v = g_variant_lookup_value(props, k, G_VARIANT_TYPE_INT32);
                int r = v ? g_variant_get_int32(v) : def;
                if (v) g_variant_unref(v);
                return r;
            };

            if (propBool("visible", true)) {
                MenuItem m;
                if (propStr("type") == "separator") {
                    m.separator = true;
                } else {
                    m.label = StripMnemonic(propStr("label"));
                    m.enabled = propBool("enabled", true);
                    std::string toggle = propStr("toggle-type");
                    int state = propInt("toggle-state", -1);
                    if (toggle == "checkmark") m.check = (state == 1) ? kCheckOn : kCheckOff;
                    else if (toggle == "radio") m.check = (state == 1) ? kRadioOn : kRadioOff;
                    m.iconName = propStr("icon-name");
                    GVariant* iconData = g_variant_lookup_value(props, "icon-data", G_VARIANT_TYPE("ay"));
                    if (iconData) {
                        m.icon = PngFromBytes(static_cast<const uint8_t*>(g_variant_get_data(iconData)),
                            g_variant_get_size(iconData));
                        g_variant_unref(iconData);
                    }
                    GVariant* grandChildren = g_variant_get_child_value(child, 2);
                    bool hasChildren = g_variant_n_children(grandChildren) > 0
                        || propStr("children-display") == "submenu";
                    g_variant_unref(grandChildren);
                    if (hasChildren) {
                        GVariant* keep = g_variant_ref(child);
                        auto sub = std::make_shared<std::vector<MenuItem>>(ParseMenuChildren(keep, service, path));
                        g_variant_unref(keep);
                        m.submenu = [sub]() { return *sub; };
                    } else {
                        GDBusConnection* bus = fBus;
                        m.action = [bus, service, path, id]() {
                            g_dbus_connection_call(bus, service.c_str(), path.c_str(), "com.canonical.dbusmenu", "Event",
                                g_variant_new("(isvu)", id, "clicked", g_variant_new_int32(0),
                                    static_cast<uint32_t>(time(nullptr))),
                                nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr, nullptr);
                        };
                    }
                }
                // Drop leading / doubled separators, which some apps emit.
                if (!(m.separator && (items.empty() || items.back().separator))) items.push_back(std::move(m));
            }
            g_variant_unref(props);
            g_variant_unref(child);
        }
        g_variant_unref(children);
        while (!items.empty() && items.back().separator) items.pop_back();
        return items;
    }

    static IconRef PngFromBytes(const uint8_t* data, size_t size) {
        struct Reader { const uint8_t* p; size_t left; };
        Reader r{data, size};
        cairo_surface_t* s = cairo_image_surface_create_from_png_stream(
            [](void* closure, unsigned char* out, unsigned int len) -> cairo_status_t {
                auto* rd = static_cast<Reader*>(closure);
                if (len > rd->left) return CAIRO_STATUS_READ_ERROR;
                memcpy(out, rd->p, len);
                rd->p += len;
                rd->left -= len;
                return CAIRO_STATUS_SUCCESS;
            }, &r);
        if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(s);
            return nullptr;
        }
        return MakeIconRef(s);
    }

    void Changed() {
        if (fChangePending) return;
        fChangePending = true;
        RunLater([this]() {
            fChangePending = false;
            if (onChanged) onChanged();
        });
    }

    GDBusConnection* fBus = nullptr;
    std::string fHostName;
    guint fWatcherRegistration = 0;
    guint fExternalSub = 0;
    bool fIsWatcher = false;
    std::vector<std::string> fRegistered;
    std::vector<std::unique_ptr<TrayItem>> fItems;
    bool fChangePending = false;
};

static SystemTray gTray;

// =========================================================================
// SYSTEM STATISTICS (/proc)
// =========================================================================
// get_system_info() / get_cpu_info() / team & thread info equivalents.
class CpuSampler {
public:
    std::vector<float> coreLoads;

    void Sample() {
        std::string stat = ReadFile("/proc/stat");
        std::vector<std::pair<uint64_t, uint64_t>> now; // (active, total)
        size_t pos = 0;
        while (pos < stat.size()) {
            size_t eol = stat.find('\n', pos);
            if (eol == std::string::npos) eol = stat.size();
            std::string line = stat.substr(pos, eol - pos);
            pos = eol + 1;
            if (line.compare(0, 3, "cpu") != 0 || line.size() < 4 || !isdigit(static_cast<unsigned char>(line[3]))) continue;
            uint64_t v[10] = {0};
            sscanf(line.c_str(), "%*s %lu %lu %lu %lu %lu %lu %lu %lu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
            uint64_t idle = v[3] + v[4];
            uint64_t total = 0;
            for (int i = 0; i < 8; ++i) total += v[i];
            now.push_back({total - idle, total});
        }
        if (fPrev.size() == now.size()) {
            coreLoads.resize(now.size());
            for (size_t i = 0; i < now.size(); ++i) {
                uint64_t dt = now[i].second - fPrev[i].second;
                uint64_t da = now[i].first - fPrev[i].first;
                coreLoads[i] = dt > 0 ? std::clamp(static_cast<float>(da) / dt, 0.0f, 1.0f) : 0.0f;
            }
        }
        fPrev = now;
    }

    float Average() const {
        if (coreLoads.empty()) return 0.0f;
        float sum = 0;
        for (float f : coreLoads) sum += f;
        return sum / coreLoads.size();
    }

private:
    std::vector<std::pair<uint64_t, uint64_t>> fPrev;
};

struct MemInfo {
    uint64_t totalKb = 0, availableKb = 0, freeKb = 0, cachedKb = 0;
    static MemInfo Read() {
        MemInfo m;
        std::string s = ReadFile("/proc/meminfo");
        auto field = [&](const char* name) -> uint64_t {
            size_t p = s.find(name);
            if (p == std::string::npos) return 0;
            return strtoull(s.c_str() + p + strlen(name), nullptr, 10);
        };
        m.totalKb = field("MemTotal:");
        m.availableKb = field("MemAvailable:");
        m.freeKb = field("MemFree:");
        m.cachedKb = field("Cached:") + field("Buffers:");
        return m;
    }
};

struct ProcessInfo {
    pid_t pid = 0;
    std::string name;
    std::string exe;
    uid_t uid = 0;
    uint64_t cpuTicks = 0;
    double cpuPercent = 0;
};

// A process's memory in KiB from /proc/<pid>/status: all the RAM it has (VmRSS), and what it has written to (private and
// shared anonymous pages: RssAnon + RssShmem), the pair ProcessController shows as "all" and "written". false for a process
// that is gone or has no memory (a kernel thread).
static bool ReadProcessMemory(pid_t pid, long long* allKb, long long* writtenKb) {
    std::string s = ReadFile("/proc/" + std::to_string(pid) + "/status");
    auto field = [&](const char* name) -> long long {
        size_t p = s.find(name);
        return p == std::string::npos ? -1 : strtoll(s.c_str() + p + strlen(name), nullptr, 10);
    };
    long long all = field("VmRSS:");
    if (all < 0) return false;
    long long anon = field("RssAnon:"), shmem = field("RssShmem:");
    *allKb = all;
    *writtenKb = std::max(0LL, anon) + std::max(0LL, shmem);
    return true;
}

struct ThreadInfo {
    pid_t tid = 0;
    std::string name;
    char state = '?';
    double cpuPercent = 0;
};

// One process's threads, from /proc/<pid>/task/<tid>/{comm,stat} -- the same
// source `top -H` uses. CPU% is measured since the previous call, on the same
// scale as ProcessSampler (share of all CPUs).
class ThreadSampler {
public:
    explicit ThreadSampler(pid_t pid) : fPid(pid) {}

    std::vector<ThreadInfo> Sample() {
        std::vector<ThreadInfo> out;
        uint64_t nowMs = NowMs();
        double elapsedTicks = (fLastMs == 0) ? 0 : (nowMs - fLastMs) / 1000.0 * sysconf(_SC_CLK_TCK);
        long cpus = std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
        std::map<pid_t, uint64_t> current;
        std::string taskDir = "/proc/" + std::to_string(fPid) + "/task";
        DIR* d = opendir(taskDir.c_str());
        if (d == nullptr) return out;
        while (struct dirent* e = readdir(d)) {
            if (!isdigit(static_cast<unsigned char>(e->d_name[0]))) continue;
            ThreadInfo t;
            t.tid = atoi(e->d_name);
            std::string base = taskDir + "/" + e->d_name;
            std::string stat = ReadFile(base + "/stat");
            size_t lp = stat.find('('), rp = stat.rfind(')');
            if (lp == std::string::npos || rp == std::string::npos || rp + 2 >= stat.size()) continue;
            t.name = Trim(ReadFile(base + "/comm"));
            if (t.name.empty()) t.name = stat.substr(lp + 1, rp - lp - 1);
            // After ")": state(3) ... utime(14) stime(15)
            std::vector<std::string> fields;
            size_t pos = rp + 2;
            while (pos < stat.size() && fields.size() < 14) {
                size_t sp = stat.find(' ', pos);
                if (sp == std::string::npos) sp = stat.size();
                fields.push_back(stat.substr(pos, sp - pos));
                pos = sp + 1;
            }
            if (fields.size() < 13) continue;
            t.state = fields[0].empty() ? '?' : fields[0][0];
            uint64_t ticks = strtoull(fields[11].c_str(), nullptr, 10) + strtoull(fields[12].c_str(), nullptr, 10);
            auto prev = fPrev.find(t.tid);
            if (prev != fPrev.end() && elapsedTicks > 0 && ticks >= prev->second) {
                t.cpuPercent = (ticks - prev->second) / (elapsedTicks * cpus) * 100.0;
            }
            current[t.tid] = ticks;
            out.push_back(t);
        }
        closedir(d);
        fPrev = std::move(current);
        fLastMs = nowMs;
        return out;
    }

private:
    pid_t fPid;
    std::map<pid_t, uint64_t> fPrev;
    uint64_t fLastMs = 0;
};

class ProcessSampler {
public:
    // All processes, with CPU% measured since the previous call (the
    // BRealtimeCpuMenu pulse equivalent).
    std::vector<ProcessInfo> Sample() {
        std::vector<ProcessInfo> out;
        uint64_t nowMs = NowMs();
        double elapsedTicks = (fLastMs == 0) ? 0 : (nowMs - fLastMs) / 1000.0 * sysconf(_SC_CLK_TCK);
        long cpus = std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
        std::map<pid_t, uint64_t> current;
        DIR* d = opendir("/proc");
        if (d == nullptr) return out;
        while (struct dirent* e = readdir(d)) {
            if (!isdigit(static_cast<unsigned char>(e->d_name[0]))) continue;
            ProcessInfo p;
            p.pid = atoi(e->d_name);
            std::string base = std::string("/proc/") + e->d_name;
            std::string stat = ReadFile(base + "/stat");
            size_t lp = stat.find('('), rp = stat.rfind(')');
            if (lp == std::string::npos || rp == std::string::npos) continue;
            p.name = stat.substr(lp + 1, rp - lp - 1);
            // Fields after ")": state(3) ... utime(14) stime(15)
            std::vector<std::string> fields;
            size_t pos = rp + 2;
            while (pos < stat.size() && fields.size() < 14) {
                size_t sp = stat.find(' ', pos);
                if (sp == std::string::npos) sp = stat.size();
                fields.push_back(stat.substr(pos, sp - pos));
                pos = sp + 1;
            }
            if (fields.size() < 13) continue;
            // Kernel threads have no memory map; skip them like Haiku skips "kernel".
            if (!FileExists(base + "/exe") && ReadFile(base + "/cmdline").empty()) continue;
            p.cpuTicks = strtoull(fields[11].c_str(), nullptr, 10) + strtoull(fields[12].c_str(), nullptr, 10);
            struct stat st;
            if (::stat(base.c_str(), &st) == 0) p.uid = st.st_uid;
            char exe[PATH_MAX];
            ssize_t n = readlink((base + "/exe").c_str(), exe, sizeof(exe) - 1);
            if (n > 0) { exe[n] = '\0'; p.exe = exe; }
            auto prev = fPrev.find(p.pid);
            if (prev != fPrev.end() && elapsedTicks > 0 && p.cpuTicks >= prev->second) {
                p.cpuPercent = (p.cpuTicks - prev->second) / (elapsedTicks * cpus) * 100.0;
            }
            current[p.pid] = p.cpuTicks;
            out.push_back(p);
        }
        closedir(d);
        fPrev = std::move(current);
        fLastMs = nowMs;
        return out;
    }

private:
    std::map<pid_t, uint64_t> fPrev;
    uint64_t fLastMs = 0;
};

// =========================================================================
// PANELS DEFINED LATER
// =========================================================================
static void ToggleAppDrawer();
static bool AppDrawerOpen();
static void CloseAppDrawer();
static void ShowConfigPanel();
static int gInitialSettingsTab = 0;   // the settings panel opens on this tab
static void ShowAlert(const std::string& title, const std::string& text, std::vector<std::string> buttons,
    std::function<void(int)> onChoice, int defaultButton = -1);
static void ShowAboutAlert();

// =========================================================================
// CLICK TARGETS FOR WIDGETS WITH NO SINGLE LINUX EQUIVALENT
// =========================================================================
static std::string FirstAvailable(std::initializer_list<std::pair<const char*, const char*>> candidates) {
    for (const auto& c : candidates) {
        if (HaveProgram(c.first)) return c.second;
    }
    return std::string();
}

// Haiku: /boot/system/preferences/Time
static std::string ClockCommand() {
    if (!gSettings.clockCommand.empty()) return gSettings.clockCommand;
    if (DesktopIs("KDE")) {
        std::string kde = FirstAvailable({{"systemsettings", "systemsettings kcm_clock"},
            {"kcmshell6", "kcmshell6 kcm_clock"}});
        if (!kde.empty()) return kde;
    }
    return FirstAvailable({{"gnome-calendar", "gnome-calendar"}, {"merkuro-calendar", "merkuro-calendar"},
        {"kalendar", "kalendar"}, {"gnome-clocks", "gnome-clocks"}, {"systemsettings", "systemsettings kcm_clock"},
        {"gnome-control-center", "gnome-control-center datetime"}});
}

// Haiku: /boot/system/preferences/Media
static std::string MixerCommand() {
    if (!gSettings.mixerCommand.empty()) return gSettings.mixerCommand;
    if (DesktopIs("KDE")) {
        std::string kde = FirstAvailable({{"systemsettings", "systemsettings kcm_pulseaudio"},
            {"kcmshell6", "kcmshell6 kcm_pulseaudio"}});
        if (!kde.empty()) return kde;
    }
    return FirstAvailable({{"pavucontrol", "pavucontrol"}, {"pwvucontrol", "pwvucontrol"},
        {"pavucontrol-qt", "pavucontrol-qt"}, {"systemsettings", "systemsettings kcm_pulseaudio"},
        {"gnome-control-center", "gnome-control-center sound"}});
}

// ---- Trash (freedesktop spec) -----------------------------------------------
static std::string TrashFilesDir() {
    return std::string(g_get_user_data_dir()) + "/Trash/files";
}

static bool TrashHasItems() {
    DIR* d = opendir(TrashFilesDir().c_str());
    if (d == nullptr) return false;
    bool any = false;
    while (struct dirent* e = readdir(d)) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) { any = true; break; }
    }
    closedir(d);
    return any;
}

static void OpenTrash() {
    OpenUri("trash:///");
}

// Removes everything inside `dir` (not `dir` itself), without following
// symlinks out of it.
static void RemoveDirectoryContents(const std::string& dir) {
    DIR* d = opendir(dir.c_str());
    if (d == nullptr) return;
    std::vector<std::string> names;
    while (struct dirent* e = readdir(d)) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) names.push_back(e->d_name);
    }
    closedir(d);
    for (const auto& name : names) {
        std::string path = dir + "/" + name;
        struct stat st;
        if (lstat(path.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            chmod(path.c_str(), st.st_mode | S_IRWXU); // trashed read-only folders
            RemoveDirectoryContents(path);
            rmdir(path.c_str());
        } else {
            unlink(path.c_str());
        }
    }
}

// Haiku: `trash --empty`. On Linux the trash is shared with the file
// manager, so prefer the desktop's own tool -- it keeps Dolphin's /
// Plasma's view of the trash in sync. `gio trash --empty` needs gvfs and
// silently does nothing without it (the usual case on KDE), so it's only
// used when gvfs is actually installed. Last resort: empty the
// freedesktop trash directory ourselves.
static void EmptyTrash() {
    for (const char* tool : {"ktrash6", "ktrash5"}) {
        if (HaveProgram(tool)) {
            RunDetached(std::string(tool) + " --empty");
            return;
        }
    }
    bool haveGvfs = FileExists("/usr/lib/gvfsd-trash") || FileExists("/usr/libexec/gvfsd-trash") ||
        FileExists("/usr/lib/gvfs/gvfsd-trash");
    if (haveGvfs && HaveProgram("gio")) {
        RunDetached("gio trash --empty");
        return;
    }
    std::string trash = std::string(g_get_user_data_dir()) + "/Trash";
    if (trash.size() <= strlen("/Trash")) return; // no data dir: never touch "/Trash"
    RemoveDirectoryContents(trash + "/files");
    RemoveDirectoryContents(trash + "/info");
    unlink((trash + "/directorysizes").c_str());
}

// ---- Power profile (Haiku: PowerStatus --toggle) ---------------------------
static std::string CurrentPowerProfile() {
    if (!HaveProgram("powerprofilesctl")) return std::string();
    char* out = nullptr;
    if (!g_spawn_command_line_sync("powerprofilesctl get", &out, nullptr, nullptr, nullptr)) return std::string();
    std::string r = Trim(out ? out : "");
    g_free(out);
    return r;
}

// =========================================================================
// DOCK ENGINE (HaikuGlDesktopEngine)
// =========================================================================
struct DockApp {
    std::string key;              // grouping key (lowercased app_id)
    std::string appId;
    AppEntry* entry = nullptr;
    std::string displayName;
    std::vector<Toplevel*> windows;
    GLTexture icon;
    int iconKey = 0;
    bool minimized = false;       // dimmed: nothing of it visible on this workspace
    bool foreground = false;
    bool closing = false;         // gone, kept only for the close effect
    bool tracker = false;         // the permanent Tracker icon (the default file manager)
    std::string dockId;           // docked to hDesktop: its desktop file id
    bool waiting = false;         // docked and not running: only its dimmed icon is there
    HRect bounds;
    HRect lastIconRectSent;
};

// =========================================================================
// WORKSPACE PREVIEW POPUP (the WorkspacePreviewWindow equivalent)
// =========================================================================
// Opened by right-clicking the workspace widget: every workspace as a small copy
// of the desktop with a box per window. Click a mini desktop to switch to it,
// click a box to raise that window, and drag a box onto another mini desktop to
// move the window there. A window can't be positioned from outside on Wayland,
// so unlike Haiku's popup a drag only changes its workspace.
//
// Where the windows come from depends on the compositor: KWin reports each
// window's position and desktops over plasma-window-management; on Sway and
// Hyprland the compositor's own IPC supplies them and does the moving. Anywhere
// else (labwc, ...) there is nothing to draw in the mini desktops, so the popup is
// just a way to pick a workspace.
namespace XpTheme { class Taskbar; }
namespace QnxTheme { class Shelf; }

class WorkspacePopup : public PopupSurface {
    friend class XpTheme::Taskbar;
    friend class QnxTheme::Shelf;

public:
    WorkspacePopup(zwlr_layer_surface_v1* parent, const PopupAnchor& anchor, uint32_t serial) {
        fList = gWorkspaces.List();
        if (fList.empty()) {
            WorkspaceInfo w;
            w.name = "Workspace 1";
            w.active = true;
            fList.push_back(w);
        }
        int count = static_cast<int>(fList.size());
        fCols = std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(count)))));
        fRows = (count + fCols - 1) / fCols;
        ScreenRect(&fScreenX, &fScreenY, &fScreenW, &fScreenH);
        fCellW = 200;
        fCellH = std::clamp(static_cast<int>(std::lround(fCellW * static_cast<double>(fScreenH) / fScreenW)), 90, 220);
        int w = fCols * fCellW + kGap * (fCols + 1) + 2;
        int h = fRows * fCellH + kGap * (fRows + 1) + 2;
        Gather();
        CreatePopup(parent, nullptr, anchor, w, h, serial);
        fRefreshTimer = g_timeout_add(250, [](gpointer p) -> gboolean {
            auto* self = static_cast<WorkspacePopup*>(p);
            if (!self->fDragging) { self->Gather(); self->Redraw(); }   // windows move on their own
            return G_SOURCE_CONTINUE;
        }, this);
    }

    ~WorkspacePopup() override {
        if (fRefreshTimer) g_source_remove(fRefreshTimer);
    }

    void Refresh() { if (!fDragging) { Gather(); Redraw(); } }

    void Paint(cairo_t* cr) override {
        const double w = width, h = height;
        RoundedRectPath(cr, 0.5, 0.5, w - 1, h - 1, 6.0);
        cairo_set_source_rgba(cr, 24 / 255.0, 24 / 255.0, 28 / 255.0, 0.98);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 48 / 255.0, 50 / 255.0, 58 / 255.0, 1.0);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        const int dropCell = fDragging ? CellAt(fPointerX, fPointerY) : -1;
        const bool overBox = !fDragging && BoxAt(fPointerX, fPointerY) != nullptr;
        for (int ws = 0; ws < static_cast<int>(fList.size()); ++ws) {
            HRect c = CellRect(ws);
            bool active = fList[ws].active;
            bool hot = (ws == dropCell && ws != fDragFrom) || (!fDragging && !overBox && ws == CellAt(fPointerX, fPointerY));
            RoundedRectPath(cr, c.left + 0.5, c.top + 0.5, c.Width() - 1, c.Height() - 1, 4.0);
            cairo_set_source_rgba(cr, 14 / 255.0, 14 / 255.0, 18 / 255.0, 1.0);
            cairo_fill_preserve(cr);
            if (hot) { SetAccent(cr, 0.22); cairo_fill_preserve(cr); }
            if (active || hot) SetAccent(cr, hot ? 1.0 : 0.8);
            else cairo_set_source_rgba(cr, 60 / 255.0, 62 / 255.0, 72 / 255.0, 1.0);
            cairo_set_line_width(cr, active || hot ? 2.0 : 1.0);
            cairo_stroke(cr);
            cairo_set_line_width(cr, 1.0);

            cairo_save(cr);
            RoundedRectPath(cr, c.left + 1, c.top + 1, c.Width() - 2, c.Height() - 2, 3.5);
            cairo_clip(cr);
            for (const Win& win : fWins) {
                if (!OnWorkspace(win, ws)) continue;
                if (fDragging && win.key == fDragKey && ws == fDragFrom) continue;   // drawn as the ghost
                HRect b;
                if (!BoxRect(win, c, &b)) continue;
                DrawBox(cr, win, b, win.key == fHoverKey && !fDragging, false);
            }
            cairo_restore(cr);

            // Workspace name, small, in the cell's corner
            std::string label = fList[ws].name.empty() ? std::to_string(ws + 1) : fList[ws].name;
            DrawText(cr, label, c.left + 5, c.bottom - 15, 9, false, RGBA{150 / 255.0, 155 / 255.0, 168 / 255.0, 0.9},
                c.Width() - 10);
        }

        if (fDragging) {
            for (const Win& win : fWins) {
                if (win.key != fDragKey) continue;
                HRect b{static_cast<float>(fPointerX - fDragGrabX), static_cast<float>(fPointerY - fDragGrabY), 0, 0};
                b.right = b.left + fDragW;
                b.bottom = b.top + fDragH;
                DrawBox(cr, win, b, true, true);
                break;
            }
        }
    }

    void PointerEnter(double x, double y) override { PointerMotion(x, y); }

    void PointerLeave() override {
        fPointerX = fPointerY = -1000;
        fHoverKey.clear();
        if (!fDragging) Redraw();
    }

    void PointerMotion(double x, double y) override {
        fPointerX = x;
        fPointerY = y;
        if (!fPressKey.empty() && !fDragging && std::hypot(x - fPressX, y - fPressY) > 5) {
            const Win* win = FindWin(fPressKey);
            if (win && CanDrag(*win)) {
                fDragging = true;
                fDragKey = fPressKey;
            }
        }
        if (!fDragging) {
            const Win* win = BoxAt(x, y);
            fHoverKey = win ? win->key : std::string();
        }
        Redraw();
    }

    void PointerButton(int button, bool pressed, uint32_t) override {
        if (button != kButtonLeft) return;
        double x = gWl.pointerX, y = gWl.pointerY;
        if (pressed) {
            const Win* win = BoxAt(x, y);
            if (!win) return;
            fPressKey = win->key;
            fPressX = x;
            fPressY = y;
            fDragFrom = CellAt(x, y);
            HRect b;
            if (fDragFrom >= 0 && BoxRect(*win, CellRect(fDragFrom), &b)) {
                fDragGrabX = x - b.left;
                fDragGrabY = y - b.top;
                fDragW = b.Width();
                fDragH = b.Height();
            }
            return;
        }
        // Release
        if (fDragging) {
            int target = CellAt(x, y);
            const Win* win = FindWin(fDragKey);
            if (win && target >= 0 && target != fDragFrom) MoveTo(*win, target);
            fDragging = false;
            fPressKey.clear();
            fDragKey.clear();
            Redraw();
            return;
        }
        if (!fPressKey.empty()) {
            const Win* win = FindWin(fPressKey);
            fPressKey.clear();
            if (win) {
                int ws = fDragFrom;
                if (ws >= 0 && !fList[ws].active) gWorkspaces.Activate(ws);
                Raise(*win);
                Close();
            }
            return;
        }
        int cell = CellAt(x, y);
        if (cell >= 0) {
            gWorkspaces.Activate(cell);
            Close();
        }
    }

    void Key(xkb_keysym_t sym, const std::string&) override {
        if (sym == XKB_KEY_Escape) Close();
    }

    std::function<void()> onClose;   // asks the owner to drop this popup

private:
    static constexpr int kGap = 8;

    // One window as the popup draws it, whichever compositor supplied it.
    struct Win {
        std::string key;
        std::string title, appId;
        std::vector<int> wss;            // workspace indexes it is on
        int gx = 0, gy = 0, gw = 0, gh = 0;
        bool minimized = false, activated = false;
        Toplevel* t = nullptr;           // KWin windows
        WorkspaceManager::WsWindow ipc;  // Sway / Hyprland windows
        bool viaIpc = false;
    };

    void Close() { if (onClose) onClose(); }

    void Gather() { fWins = GatherWindows(fList); }

    // The windows on the workspaces of `list`.
    static std::vector<Win> GatherWindows(const std::vector<WorkspaceInfo>& list) {
        std::vector<Win> wins;
        if (gWorkspaces.HasWindowSource()) {
            for (auto& w : gWorkspaces.QueryWindows()) {
                Win win;
                win.key = w.key;
                win.title = w.title;
                win.appId = w.appId;
                win.gx = w.x; win.gy = w.y; win.gw = w.w; win.gh = w.h;
                win.activated = w.focused;
                for (int i = 0; i < static_cast<int>(list.size()); ++i) {
                    if (w.allWorkspaces || list[i].name == w.workspace || list[i].id == w.workspace) win.wss.push_back(i);
                }
                win.ipc = w;
                win.viaIpc = true;
                wins.push_back(std::move(win));
            }
        } else {
            for (Toplevel* t : gToplevels.Windows()) {
                if (!t->hasGeometry) continue;
                Win win;
                win.key = "t" + std::to_string(t->uid);
                win.title = t->title;
                win.appId = t->appId;
                win.gx = t->gx; win.gy = t->gy; win.gw = t->gw; win.gh = t->gh;
                win.minimized = t->minimized;
                win.activated = t->activated;
                win.t = t;
                for (int i = 0; i < static_cast<int>(list.size()); ++i) {
                    if (t->onAllDesktops || (t->desktops.empty() && list[i].active) ||
                        (!list[i].id.empty() && t->desktops.count(list[i].id))) win.wss.push_back(i);
                }
                wins.push_back(std::move(win));
            }
        }
        return wins;
    }

    const Win* FindWin(const std::string& key) const {
        for (const Win& w : fWins) if (w.key == key) return &w;
        return nullptr;
    }

    static bool CanDrag(const Win& w) { return w.viaIpc || (w.t && gToplevels.CanMoveToWorkspace(w.t)); }

    void MoveTo(const Win& w, int target) { MoveWindow(w, fList[target]); }

    static void MoveWindow(const Win& w, const WorkspaceInfo& to) {
        if (w.viaIpc) {
            gWorkspaces.MoveWindow(w.ipc, to.name.empty() ? to.id : to.name);
        } else if (w.t) {
            gToplevels.MoveToWorkspace(w.t, to.id);
        }
    }

    void Raise(const Win& w) {
        if (w.viaIpc) gWorkspaces.FocusWindow(w.ipc);
        else if (w.t) gToplevels.Activate(w.t);
    }

    // The dock's output in the compositor's logical space (windows report their
    // geometry in that space).
    static void ScreenRect(int* x, int* y, int* w, int* h) {
        Surface* dock = SurfaceFromWl(gActivationSurface);
        Output* out = nullptr;
        if (dock && !dock->enteredOutputs.empty()) out = *dock->enteredOutputs.begin();
        if (out == nullptr) out = FindOutput(gSettings.output);
        if (out == nullptr && !gWl.outputs.empty()) out = gWl.outputs.front().get();
        *x = *y = 0;
        *w = 1920;
        *h = 1080;
        if (out == nullptr || out->width <= 0 || out->height <= 0) return;
        bool rotated = out->transform == WL_OUTPUT_TRANSFORM_90 || out->transform == WL_OUTPUT_TRANSFORM_270 ||
                       out->transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 || out->transform == WL_OUTPUT_TRANSFORM_FLIPPED_270;
        double scale = std::max(1.0, dock ? dock->scale : static_cast<double>(out->scale));
        *x = out->x;
        *y = out->y;
        *w = std::max(1, static_cast<int>(std::lround((rotated ? out->height : out->width) / scale)));
        *h = std::max(1, static_cast<int>(std::lround((rotated ? out->width : out->height) / scale)));
    }

    HRect CellRect(int ws) const {
        int col = ws % fCols, row = ws / fCols;
        float x = 1.0f + kGap + col * (fCellW + kGap), y = 1.0f + kGap + row * (fCellH + kGap);
        return HRect{x, y, x + fCellW, y + fCellH};
    }

    int CellAt(double x, double y) const {
        for (int ws = 0; ws < static_cast<int>(fList.size()); ++ws) if (CellRect(ws).Contains(x, y)) return ws;
        return -1;
    }

    static bool OnWorkspace(const Win& w, int ws) {
        return std::find(w.wss.begin(), w.wss.end(), ws) != w.wss.end();
    }

    // The window's box in a cell (the cell is a scaled copy of the screen); false if off this screen.
    bool BoxRect(const Win& w, const HRect& cell, HRect* out) const {
        if (w.gw <= 0 || w.gh <= 0) return false;
        double sx = cell.Width() / fScreenW, sy = cell.Height() / fScreenH;
        double l = cell.left + (w.gx - fScreenX) * sx, tp = cell.top + (w.gy - fScreenY) * sy;
        double r = l + std::max(6.0, w.gw * sx), b = tp + std::max(6.0, w.gh * sy);
        l = std::max<double>(l, cell.left + 1);
        tp = std::max<double>(tp, cell.top + 1);
        r = std::min<double>(r, cell.right - 1);
        b = std::min<double>(b, cell.bottom - 1);
        if (r - l < 4 || b - tp < 4) return false;
        *out = HRect{static_cast<float>(l), static_cast<float>(tp), static_cast<float>(r), static_cast<float>(b)};
        return true;
    }

    // Topmost box under the point, within the cell it is in.
    const Win* BoxAt(double x, double y) const {
        int ws = CellAt(x, y);
        if (ws < 0) return nullptr;
        HRect cell = CellRect(ws);
        const Win* hit = nullptr;
        for (const Win& w : fWins) {
            HRect b;
            if (OnWorkspace(w, ws) && BoxRect(w, cell, &b) && b.Contains(x, y)) hit = &w;   // later = on top
        }
        return hit;
    }

    void DrawBox(cairo_t* cr, const Win& win, const HRect& b, bool hot, bool ghost) {
        RoundedRectPath(cr, b.left + 0.5, b.top + 0.5, b.Width() - 1, b.Height() - 1, 2.0);
        double a = win.minimized ? 0.55 : 0.95;
        cairo_set_source_rgba(cr, (hot ? 62 : 46) / 255.0, (hot ? 66 : 49) / 255.0, (hot ? 80 : 60) / 255.0,
            ghost ? 0.85 : a);
        cairo_fill_preserve(cr);
        if (win.activated || hot) SetAccent(cr, 1.0);
        else cairo_set_source_rgba(cr, 120 / 255.0, 125 / 255.0, 140 / 255.0, win.minimized ? 0.6 : 1.0);
        cairo_set_line_width(cr, win.activated || hot ? 1.5 : 1.0);
        cairo_stroke(cr);
        cairo_set_line_width(cr, 1.0);
        if (b.Width() > 34 && b.Height() > 14) {
            std::string title = win.title.empty() ? win.appId : win.title;
            DrawText(cr, title, b.left + 4, b.top + 2, 9, false, RGBA{215 / 255.0, 218 / 255.0, 228 / 255.0, 1.0},
                b.Width() - 8);
        }
    }

    std::vector<WorkspaceInfo> fList;
    std::vector<Win> fWins;
    int fCols = 1, fRows = 1, fCellW = 200, fCellH = 112;
    int fScreenX = 0, fScreenY = 0, fScreenW = 1920, fScreenH = 1080;
    double fPointerX = -1000, fPointerY = -1000;
    std::string fHoverKey;
    // A press on a box becomes a drag once the pointer has moved a few pixels.
    std::string fPressKey;
    double fPressX = 0, fPressY = 0;
    bool fDragging = false;
    std::string fDragKey;
    int fDragFrom = -1;
    double fDragGrabX = 0, fDragGrabY = 0, fDragW = 20, fDragH = 14;
    guint fRefreshTimer = 0;
};

static std::unique_ptr<WorkspacePopup> gWsPopup;
static uint64_t gWsPopupClosedAt = 0;   // a click that just dismissed it shouldn't reopen it

static void CloseWorkspacePopup() {
    if (!gWsPopup) return;
    gWsPopupClosedAt = NowMs();
    WorkspacePopup* raw = gWsPopup.release();
    RunLater([raw]() { delete raw; });
}

static bool WorkspacePopupOpen() { return gWsPopup != nullptr; }

static void OpenWorkspacePopup(zwlr_layer_surface_v1* parent, const PopupAnchor& anchor, uint32_t serial) {
    CloseWorkspacePopup();
    gWsPopup = std::make_unique<WorkspacePopup>(parent, anchor, serial);
    gWsPopup->onClose = []() { CloseWorkspacePopup(); };
    gWsPopup->onDismissed = []() { CloseWorkspacePopup(); };
}

enum SlotKind { kSlotLeaf, kSlotApp, kSlotTrash, kSlotTray, kSlotClock, kSlotVolume, kSlotCpu, kSlotWorkspaces };

struct DockSlot {
    SlotKind kind;
    int appIndex = -1;
    float width = 0;     // horizontal footprint
    float scale = 1.0f;  // hover magnification
    HRect bounds;        // drawn rect (icons: square; widgets: their own box)
};

struct DockLayout {
    HRect plate;
    float maxDockHeight = 48;
    float totalWidth = 0;
    float appSeparatorX = -1;   // divider between launchers and running apps
    float widgetDividerX = -1;  // divider before the trash (Haiku: "left clock divider")
    struct Gap { std::string key; float left, right; };   // the space between two parts, and its separator's name
    std::vector<Gap> gaps;
    std::vector<float> userDividers;                      // the separators put in by the user
    std::vector<DockSlot> slots;
    const DockSlot* Find(SlotKind k) const {
        for (const auto& s : slots) if (s.kind == k) return &s;
        return nullptr;
    }
};

enum AutoHideState { STATE_VISIBLE, STATE_HIDING, STATE_HIDDEN, STATE_SHOWING };

// a theme in place of the dock (linux/xp_theme.h, after the dock engine)
static bool ThemedShell() { return gSettings.theme != kShellDock; }
static void RedrawTheme();
static void ApplyTheme();
static bool ElevenStyle(int theme);
static bool QnxStyle(int theme);
static bool ThemeFramesAvailable(int theme);

class DockEngine : public Surface {
    friend class XpTheme::Taskbar;

public:
    zwlr_layer_surface_v1* layerSurface = nullptr;

    bool Create() {
        CreateSurface();
        gActivationSurface = surface;
        Output* out = FindOutput(gSettings.output);
        layerSurface = zwlr_layer_shell_v1_get_layer_surface(gWl.layerShell, surface,
            out ? out->output : nullptr, LayerForSettings(), "hdesktop-dock");
        zwlr_layer_surface_v1_add_listener(layerSurface, &kLayerListener, this);
        zwlr_layer_surface_v1_set_keyboard_interactivity(layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        ApplyGeometrySettings();
        wl_surface_commit(surface);

        // (the dock's list is only brought up to date a little later, and may be drawn before that: a window that closes is
        // taken out of it at once)
        gToplevels.onRemoving = [this](const Toplevel* gone) {
            for (auto& app : fApps) app.windows.erase(std::remove(app.windows.begin(), app.windows.end(), gone), app.windows.end());
        };
        gToplevels.onChanged = [this]() { SyncApps(); RequestRender(); if (gWsPopup) gWsPopup->Refresh(); };
        gWorkspaces.onChanged = [this]() { SyncApps(); RequestRender(); if (gWsPopup) gWsPopup->Refresh(); Wallpaper::WorkspaceChanged(); };
        // The Tracker icon and the app list are built by SyncApps(), which normally runs
        // when the first window or workspace event arrives. On a desktop with no windows
        // and no workspace information (Wayfire without its IPC plugins, say) nothing
        // would ever trigger it, so the dock sat without its Tracker icon until the first
        // window opened. Run it once shortly after startup if no event has.
        RunAfter(500, [this]() {
            if (!fInitialSyncDone) { SyncApps(); RequestRender(); }
        });
        gVolume.onChanged = [this]() { RequestRender(); };
        FollowWallpaper();
        g_timeout_add(1000, [](gpointer p) -> gboolean {
            static_cast<DockEngine*>(p)->FollowWallpaper();
            return G_SOURCE_CONTINUE;
        }, this);
        gTray.onChanged = [this]() { RequestRender(); };
        gMenus.onStateChanged = [this]() { RequestRender(); };

        // Metrics pulse: CPU graph, clock, trash state (Haiku: 1s metrics +
        // 100ms CPU sampling inside RenderFrame).
        g_timeout_add(250, [](gpointer p) -> gboolean {
            auto* self = static_cast<DockEngine*>(p);
            self->fCpu.Sample();
            if (self->fCpuHistory.size() != self->fCpu.coreLoads.size()) {
                self->fCpuHistory.assign(self->fCpu.coreLoads.size(), 0.0f);
            }
            uint64_t now = NowMs();
            if (now - self->fLastTrashCheck >= 1000) {
                self->fLastTrashCheck = now;
                bool full = TrashHasItems();
                if (full != self->fTrashFull) {
                    self->fTrashFull = full;
                    DeleteTexture(self->fTrashIcon);
                }
            }
            self->RequestRender();
            return G_SOURCE_CONTINUE;
        }, this);
        return true;
    }

    void FollowWallpaper() {
        Output* out = nullptr;
        if (!enteredOutputs.empty()) out = *enteredOutputs.begin();
        if (out == nullptr) out = FindOutput(gSettings.output);
        if (out == nullptr && !gWl.outputs.empty()) out = gWl.outputs.front().get();
        if (out != nullptr && out->width > 0 && out->height > 0 && fWidth > 0) {
            // (the dock is as wide as the screen: its height follows from the screen's shape, whatever the scale)
            const bool turned = (out->transform & 1) != 0;
            const double pixelsW = turned ? out->height : out->width, pixelsH = turned ? out->width : out->height;
            fScreenW = static_cast<int>(fWidth);
            fScreenH = static_cast<int>(std::lround(fWidth * pixelsH / pixelsW));
        }
        if (DockWallpaper::Follow(fScreenW, fScreenH)) {
            DebugLog("wallpaper: %s, selector colour %s#%02x%02x%02x\n", DockWallpaper::sSeen.c_str(),
                DockWallpaper::sHaveAccent ? "" : "(none) ", DockWallpaper::sAccent.red, DockWallpaper::sAccent.green,
                DockWallpaper::sAccent.blue);
            RedrawConfigPanel();
            RequestRender();
        }
    }

    // Re-applies everything the settings panel can change.
    void SettingsChanged() {
        if (layerSurface == nullptr) return;
        if (gWl.layerShellVersion >= 2) zwlr_layer_surface_v1_set_layer(layerSurface, LayerForSettings());
        ApplyGeometrySettings();
        wl_surface_commit(surface);
        if (!gSettings.autoHide) {
            fDockState = STATE_VISIBLE;
            fTargetY = 0;
        }
        InvalidateTextures();
        gMenus.CloseHover();
        fHoverKey.clear();
        fClosingKey.clear();
        fThemeCleared = false;
        ApplyTheme();
        RequestRender();
    }

    void RequestRender() {
        if (ThemedShell()) {      // the theme's bar is what shows; the dock only has to empty itself once
            RedrawTheme();
            if (fThemeCleared) return;
        }
        fDirty = true;
        if (!fConfigured || fFrameCallback || fRenderIdle) return;
        fRenderIdle = g_idle_add_full(G_PRIORITY_HIGH_IDLE, [](gpointer p) -> gboolean {
            auto* self = static_cast<DockEngine*>(p);
            self->fRenderIdle = 0;
            self->RenderNow();
            return G_SOURCE_REMOVE;
        }, this, nullptr);
    }

    // ---- Surface input ----------------------------------------------------
    void PointerEnter(double x, double y) override {
        fPointerInside = true;
        PointerMotion(x, y);
    }

    void PointerMotion(double x, double y) override {
        fMouseX = static_cast<float>(x);
        fMouseY = static_cast<float>(y);
        fPointerInside = true;
        if (fVolumePressed) {
            if (std::abs(fMouseX - fVolumePressX) >= 4.0f) fVolumeDragging = true;
            if (fVolumeDragging && fVolumeRect.Width() > 0) {
                gVolume.SetLevel((fMouseX - fVolumeRect.left) / fVolumeRect.Width());
            }
        }
        RequestRender();
    }

    void PointerLeave() override {
        fPointerInside = false;
        fVolumePressed = false;
        fVolumeDragging = false;
        RequestRender();
    }

    void PointerButton(int button, bool pressed, uint32_t serial) override {
        if (!pressed) {
            if (button == kButtonLeft && fVolumePressed) {
                if (!fVolumeDragging) LaunchCommand(MixerCommand());
                fVolumePressed = false;
                fVolumeDragging = false;
            }
            return;
        }
        DebugLog("dock: button %d at %.0f,%.0f\n", button, fMouseX, fMouseY);
        HandleMouseClick(fMouseX, fMouseY, button, serial);
        RequestRender();
    }

    void PointerAxis(double dy) override { HandleMouseWheel(static_cast<int>(dy)); }

    void ScaleChanged() override {
        ResizeEglWindow();
        InvalidateTextures();
        RequestRender();
    }

    // ---- Launch / close effects (fEffectAppTeam / fClosingAppTeam) ---------
    // The .desktop database was reloaded: every AppEntry pointer is stale.
    void AppsReloaded() {
        for (auto& app : fApps) {
            app.entry = app.closing ? nullptr : gApps->Resolve(app.appId);
            if (!app.closing) DeleteTexture(app.icon);     // (its launcher, and with it its icon, may be new)
        }
        SyncApps();
        RequestRender();
    }

    bool PointerInsideDock() const { return fPointerInside; }

    void TriggerEffect(const std::string& key) {
        fEffectKey = key;
        fEffectStart = NowMs();
        RequestRender();
    }

private:
    // =====================================================================
    // SURFACE / EGL PLUMBING
    // =====================================================================
    static uint32_t LayerForSettings() {
        return gSettings.keepAboveWindows && !ThemedShell() ? ZWLR_LAYER_SHELL_V1_LAYER_TOP : ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
    }

    // Haiku: targetWindowHeight = ceil(iconSize * 2 + 50), full screen width,
    // pinned to the chosen screen edge. Grows only when the zoom slider goes
    // past its old fixed 1.8, so the biggest zoomed icon never gets clipped.
    // Screen-edge strip kept free of windows ("Reserve Screen Space"): the
    // resting plate height + its 15px margin from the edge. 0 = none.
    static int ReservedZone() {
        return (gSettings.reserveSpace && !gSettings.autoHide && !ThemedShell())
            ? static_cast<int>(std::ceil(gSettings.baseIconSize + 20.0f + 15.0f)) : 0;
    }

    int PanelHeight() const {
        if (ThemedShell()) return 1;
        return static_cast<int>(std::ceil(gSettings.baseIconSize * (std::max(gSettings.iconZoom, 1.8f) + 0.2f) + 50.0f));
    }

    void ApplyGeometrySettings() {
        bool top = gSettings.dockLocation == kDockLocationTop;
        uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
            (top ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
        zwlr_layer_surface_v1_set_anchor(layerSurface, anchor);
        zwlr_layer_surface_v1_set_size(layerSurface, 0, PanelHeight());
        zwlr_layer_surface_v1_set_exclusive_zone(layerSurface, ReservedZone());
    }

    void ResizeEglWindow() {
        if (!fConfigured || fWidth <= 0 || fHeight <= 0) return;
        int pw, ph;
        if (UsesFractional()) {
            pw = static_cast<int>(std::ceil(fWidth * scale));
            ph = static_cast<int>(std::ceil(fHeight * scale));
            wp_viewport_set_destination(viewport, fWidth, fHeight);
            wl_surface_set_buffer_scale(surface, 1);
        } else {
            pw = fWidth * intScale;
            ph = fHeight * intScale;
            wl_surface_set_buffer_scale(surface, intScale);
        }
        fPixelW = pw;
        fPixelH = ph;
        if (fEglWindow == nullptr) {
            fEglWindow = wl_egl_window_create(surface, pw, ph);
            fEglSurface = eglCreateWindowSurface(gEgl.display, gEgl.config,
                reinterpret_cast<EGLNativeWindowType>(fEglWindow), nullptr);
            eglMakeCurrent(gEgl.display, fEglSurface, fEglSurface, gEgl.context);
            // Frame pacing comes from wl_surface.frame callbacks; a blocking
            // swap interval would stall the whole main loop while hidden.
            eglSwapInterval(gEgl.display, 0);
        } else {
            wl_egl_window_resize(fEglWindow, pw, ph, 0, 0);
        }
    }

    static const zwlr_layer_surface_v1_listener kLayerListener;
    static const wl_callback_listener kFrameListener;

    void Configure(uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(layerSurface, serial);
        bool sizeChanged = (static_cast<int>(w) != fWidth || static_cast<int>(h) != fHeight);
        fThemeCleared = false;
        if (w > 0) fWidth = static_cast<int>(w);
        if (h > 0) fHeight = static_cast<int>(h);
        fConfigured = true;
        if (sizeChanged || fEglWindow == nullptr) ResizeEglWindow();
        RequestRender();
    }

    // =====================================================================
    // TASKBAR SYNC (SyncDockWithRunningDeskbarApps)
    // =====================================================================
    static constexpr const char* kTrackerKey = "hdesktop:tracker";

    // The app that opens folders (Dolphin, Nautilus, Thunar, ...). Its windows
    // group under the Tracker icon, as Tracker's own windows do on Haiku. Apps
    // that merely register for folders (code editors) don't count: then the
    // first installed file manager is used.
    static AppEntry* FileManagerEntry() {
        AppEntry* entry = nullptr;
        if (GAppInfo* info = g_app_info_get_default_for_type("inode/directory", FALSE)) {
            if (const char* id = g_app_info_get_id(info)) entry = gApps->ById(id);
            g_object_unref(info);
        }
        if (entry && entry->isFileManager) return entry;
        for (const auto& e : gApps->Entries()) {
            if (e->isFileManager) return e.get();
        }
        return entry;
    }

    std::string GroupKeyFor(const Toplevel* t) const {
        if (fFileManager && !t->appId.empty() && gApps->Resolve(t->appId) == fFileManager) return kTrackerKey;
        if (!t->appId.empty()) return ToLower(t->appId);
        if (t->pid) return "pid:" + std::to_string(t->pid);
        return "title:" + t->title;
    }

    void SyncApps() {
        std::vector<Toplevel*> windows = gToplevels.Windows();
        std::string desk = gWorkspaces.ActiveId();
        std::vector<DockApp> next;
        auto findIn = [](std::vector<DockApp>& list, const std::string& key) -> DockApp* {
            for (auto& a : list) if (a.key == key) return &a;
            return nullptr;
        };

        fFileManager = FileManagerEntry();

        // The Tracker icon is permanent and always first, with or without windows.
        {
            DockApp tracker;
            for (const auto& old : fApps) if (old.tracker) tracker = old;
            tracker.windows.clear();
            tracker.key = kTrackerKey;
            tracker.tracker = true;
            next.push_back(tracker);
        }
        // Keep the existing order; append newcomers in first-seen order.
        for (auto& old : fApps) {
            if (old.closing || old.tracker || old.waiting) continue;
            DockApp copy = old;
            copy.windows.clear();
            next.push_back(copy);
        }
        for (Toplevel* t : windows) {
            std::string key = GroupKeyFor(t);
            DockApp* app = findIn(next, key);
            if (app == nullptr) {
                DockApp fresh;
                fresh.key = key;
                fresh.appId = t->appId;
                next.push_back(fresh);
                app = &next.back();
                if (fInitialSyncDone && gSettings.openEffect != kEffectNone && !JustStartedFromDock(t->appId))
                    TriggerEffect("app:" + key);
            }
            app->windows.push_back(t);
        }

        // Drop apps that lost every window -- optionally keeping them for the
        // close effect, like the Haiku build re-appends the closing team.
        std::vector<DockApp> result;
        uint64_t now = NowMs();
        for (auto& app : next) {
            if (!app.windows.empty() || app.tracker) {
                result.push_back(app);
                continue;
            }
            if (!app.dockId.empty() && IsDocked(app.dockId)) {       // (a docked app's icon stays: see PlaceDockedApps())
                DeleteTexture(app.icon);
                continue;
            }
            if (gSettings.closeEffect != kEffectNone && fInitialSyncDone && fClosingKey.empty() && !ThemedShell()) {
                app.closing = true;
                fClosingKey = app.key;
                fCloseStart = now;
                result.push_back(app);
            } else {
                DeleteTexture(app.icon);
            }
        }
        // A closing app still animating stays until its effect ends.
        for (auto& old : fApps) {
            if (old.closing && old.key == fClosingKey && now - fCloseStart < EffectDurationMs(gSettings.closeEffect)) {
                if (findIn(result, old.key) == nullptr) result.push_back(old);
            } else if (old.closing && findIn(result, old.key) == nullptr) {
                DeleteTexture(old.icon);
            }
        }

        for (auto& app : result) {
            if (app.closing) continue;
            if (app.tracker) {
                app.entry = fFileManager;
                app.appId = fFileManager ? fFileManager->id : std::string();
                app.displayName = "Tracker";
            } else if (!app.windows.empty()) {
                if (app.appId.empty()) app.appId = app.windows.front()->appId;
                app.entry = gApps->Resolve(app.appId);
                app.displayName = app.entry ? app.entry->name
                    : (!app.appId.empty() ? app.appId : app.windows.front()->title);
            }
            bool anyVisible = false;
            bool anyActive = false;
            for (Toplevel* t : app.windows) {
                if (t->activated) anyActive = true;
                if (!t->minimized && gToplevels.IsOnDesktop(t, desk)) anyVisible = true;
            }
            app.foreground = anyActive;
            // Haiku: minimized == no normal visible windows on this workspace,
            // unless the app is the foreground one. A Tracker with no windows
            // at all isn't dimmed (on Haiku it always has the Desktop).
            app.minimized = !anyActive && !anyVisible && !(app.tracker && app.windows.empty());
        }
        PlaceDockedApps(result);
        fApps = std::move(result);
        fInitialSyncDone = true;
        RefreshHoverPopup();
    }

    // ---- Docked apps ------------------------------------------------------
    static bool IsDocked(const std::string& id) {
        return std::find(gSettings.docked.begin(), gSettings.docked.end(), id) != gSettings.docked.end();
    }

    // Docked apps come first, after Tracker, in the order they were docked; one that is not running has its dimmed icon
    // there. (fApps still holds the list of before.)
    void PlaceDockedApps(std::vector<DockApp>& apps) {
        std::vector<DockApp> ordered, others;
        for (auto& app : apps) {
            app.dockId = (!app.closing && !app.tracker && app.entry && IsDocked(app.entry->id)) ? app.entry->id : std::string();
            if (app.tracker) ordered.push_back(app);
            else if (app.dockId.empty()) others.push_back(app);
        }
        std::set<std::string> waiting;
        for (const std::string& id : gSettings.docked) {
            bool running = false;
            for (const auto& app : apps) {
                if (app.dockId != id) continue;
                ordered.push_back(app);
                running = true;
            }
            if (running) continue;
            AppEntry* entry = gApps->ById(id);
            if (entry == nullptr || entry == fFileManager) continue;   // (not installed now: it stays in the settings)
            DockApp icon;
            for (const auto& old : fApps) if (old.waiting && old.dockId == id) icon = old;
            icon.waiting = true;
            icon.dockId = id;
            icon.key = "dock:" + id;
            icon.appId = id;
            icon.entry = entry;
            icon.displayName = entry->name;
            icon.minimized = true;
            waiting.insert(id);
            ordered.push_back(icon);
        }
        for (auto& old : fApps)
            if (old.waiting && waiting.count(old.dockId) == 0) DeleteTexture(old.icon);
        ordered.insert(ordered.end(), others.begin(), others.end());
        apps = std::move(ordered);
    }

    // (an app started from its docked icon has had its effect already)
    bool JustStartedFromDock(const std::string& appId) {
        AppEntry* entry = appId.empty() ? nullptr : gApps->Resolve(appId);
        if (entry == nullptr) return false;
        auto it = fDockStarted.find(entry->id);
        return it != fDockStarted.end() && NowMs() - it->second < 8000;
    }

    void StartDockedApp(const DockApp& app) {
        // (one click starts it once, however long it takes to show up)
        auto it = fDockStarted.find(app.dockId);
        if (it != fDockStarted.end() && NowMs() - it->second < 3000) return;
        fDockStarted[app.dockId] = NowMs();
        if (gSettings.openEffect != kEffectNone) TriggerEffect("app:" + app.key);
        LaunchApp(gApps->ById(app.dockId));
    }

    // Makes a change to what is docked, or to the separators, once the menu that asked for it is gone.
    void ChangeDock(std::function<void()> change) {
        RunLater([this, change]() {
            change();
            SaveConfiguration();
            SyncApps();
            RequestRender();
        });
    }

    MenuItem DockMenuItem(const DockApp& app) {
        MenuItem item;
        const std::string id = !app.dockId.empty() ? app.dockId : (app.entry ? app.entry->id : std::string());
        RunningProgram program;
        if (id.empty() && !app.windows.empty()
                && ProgramOfWindow(app.windows.front()->pid, app.appId, program)) {
            // no launcher yet: docking it makes one
            const std::string appId = app.appId, themed = app.windows.front()->themedIcon;
            const std::string shown = ProgramName(program);
            item.label = "Dock " + shown + " to hDesktop";
            item.iconName = "list-add";
            item.action = [this, program, appId, themed]() {
                ChangeDock([program, appId, themed]() {
                    const std::string made = WriteLauncher(program, appId, themed);
                    if (made.empty()) return;
                    if (!IsDocked(made)) gSettings.docked.push_back(made);
                    // (GIO sees the new file by itself, and the dock and the drawer take it in from there)
                });
            };
        } else if (id.empty()) {
            item.label = "This app cannot be docked";
            item.enabled = false;
        } else if (IsDocked(id)) {
            item.label = "Remove " + app.displayName + " from hDesktop";
            item.iconName = "list-remove";
            item.action = [this, id]() {
                ChangeDock([id]() {
                    auto& docked = gSettings.docked;
                    docked.erase(std::remove(docked.begin(), docked.end(), id), docked.end());
                });
            };
        } else {
            item.label = "Dock " + app.displayName + " to hDesktop";
            item.iconName = "list-add";
            item.action = [this, id]() { ChangeDock([id]() { if (!IsDocked(id)) gSettings.docked.push_back(id); }); };
        }
        return item;
    }

    // ---- Chosen icons -----------------------------------------------------
    // What a chosen icon is remembered under. A program without a launcher goes by its app_id until docking gives it one.
    static std::string IconOwner(const DockApp& app) {
        if (app.tracker) return kTrackerKey;
        return app.entry ? app.entry->id : app.appId;
    }

    static std::string ChosenIcon(const DockApp& app) {
        for (const std::string& name : {IconOwner(app), app.tracker ? std::string() : app.appId}) {
            auto it = gSettings.customIcons.find(name);
            if (it != gSettings.customIcons.end()) return it->second;
        }
        return std::string();
    }

    // "Choose Icon...": the desktop's own file chooser, for a picture.
    static void ChooseIconFile(std::function<void(std::string)> done) {
        std::thread([done]() {
            const char* start = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
            const std::string where = start != nullptr ? start : g_get_home_dir();
            const char* kdialog[] = {"kdialog", "--title", "Choose Icon", "--getopenfilename", where.c_str(),
                "Pictures (*.png *.svg *.svgz *.xpm *.ico *.jpg *.jpeg *.webp)", nullptr};
            const char* zenity[] = {"zenity", "--title=Choose Icon", "--file-selection",
                "--file-filter=Pictures | *.png *.svg *.svgz *.xpm *.ico *.jpg *.jpeg *.webp", nullptr};
            std::string path;
            for (const char** command : {kdialog, zenity}) {
                gchar* out = nullptr;
                gint status = 0;
                const bool ran = g_spawn_sync(nullptr, const_cast<char**>(command), nullptr,
                    static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL), nullptr, nullptr, &out, nullptr,
                    &status, nullptr);
                if (ran && out != nullptr && status == 0) {
                    path = out;
                    while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) path.pop_back();
                }
                g_free(out);
                if (ran) break;                       // (cancelled: no second chooser)
            }
            RunLater([done, path]() { if (!path.empty()) done(path); });
        }).detach();
    }

    void ReloadAppIcons() {
        for (auto& app : fApps) if (!app.closing) DeleteTexture(app.icon);
    }

    void AddIconItems(std::vector<MenuItem>& items, const DockApp& app) {
        const std::string owner = IconOwner(app), appId = app.tracker ? std::string() : app.appId;
        if (owner.empty()) return;
        MenuItem choose;
        choose.label = "Choose Icon...";
        choose.iconName = "preferences-desktop-icons";
        choose.action = [this, owner]() {
            ChooseIconFile([this, owner](std::string path) {
                if (cairo_surface_t* s = gIconTheme->Load(path, 64)) cairo_surface_destroy(s);
                else { WarnLog("not a picture hDesktop can show: %s\n", path.c_str()); return; }
                ChangeDock([this, owner, path]() { gSettings.customIcons[owner] = path; ReloadAppIcons(); });
            });
        };
        items.push_back(choose);
        if (ChosenIcon(app).empty()) return;
        MenuItem restore;
        restore.label = "Restore Original Icon";
        restore.iconName = "edit-undo";
        restore.action = [this, owner, appId]() {
            ChangeDock([this, owner, appId]() {
                gSettings.customIcons.erase(owner);
                if (!appId.empty()) gSettings.customIcons.erase(appId);
                ReloadAppIcons();
            });
        };
        items.push_back(restore);
    }

    // ---- Separators -------------------------------------------------------
    // The name of a part of the dock, for the separator after it.
    std::string PartName(const DockSlot& s) const {
        switch (s.kind) {
            case kSlotLeaf: return "leaf";
            case kSlotApp: {
                const DockApp& app = fApps[s.appIndex];
                return "app:" + (app.entry && !app.tracker ? app.entry->id : app.key);
            }
            case kSlotTrash: return "trash";
            case kSlotTray: return "tray";
            case kSlotClock: return "clock";
            case kSlotVolume: return "volume";
            case kSlotCpu: return "cpu";
            case kSlotWorkspaces: return "workspaces";
        }
        return std::string();
    }

    std::string GapName(const DockSlot& before, const DockSlot& after) const {
        if (after.kind == kSlotTrash) return "trash";
        if (after.kind == kSlotApp && before.kind != kSlotApp) return "launchers";
        return "after:" + PartName(before);
    }

    static bool SeparatorShown(const std::string& name) {
        if (name == "launchers" || name == "trash") return gSettings.separatorsOff.count(name) == 0;
        return gSettings.separatorsOn.count(name) != 0;
    }

    static constexpr float kSeparatorRoom = 16.0f;

    // The extra room for a separator the user put between two parts (the dock's own two are seen to where they are).
    float UserSeparatorRoom(const DockSlot& before, const DockSlot& after) const {
        const std::string name = GapName(before, after);
        return name.compare(0, 6, "after:") == 0 && SeparatorShown(name) ? kSeparatorRoom : 0.0f;
    }

    // A right click in the space between two parts: its separator.
    bool SeparatorClick(float x, float y, uint32_t serial) {
        if (y < fLayout.plate.top || y > fLayout.plate.bottom) return false;
        for (const auto& gap : fLayout.gaps) {
            if (x <= gap.left || x >= gap.right) continue;
            if (MenuJustClosed()) return true;
            MenuItem item;
            item.label = SeparatorShown(gap.key) ? "Remove separator" : "Add separator here";
            const std::string name = gap.key;
            item.action = [this, name]() {
                ChangeDock([name]() {
                    auto& set = (name == "launchers" || name == "trash") ? gSettings.separatorsOff : gSettings.separatorsOn;
                    if (set.erase(name) == 0) set.insert(name);
                });
            };
            gMenus.CloseHover();
            OpenMenu(HRect{gap.left, fLayout.plate.top, gap.right, fLayout.plate.bottom}, {item}, serial);
            return true;
        }
        return false;
    }

    // =====================================================================
    // TEXTURES
    // =====================================================================
    int IconPixels(float logical) const {
        // Rasterized at the full hover-zoom size so zooming stays crisp.
        return std::max(8, static_cast<int>(std::ceil(logical * gSettings.iconZoom * scale)));
    }

    void InvalidateTextures() {
        for (auto& a : fApps) DeleteTexture(a.icon);
        DeleteTexture(fLeafIcon);
        DeleteTexture(fTrashIcon);
        DeleteTexture(fClockTexture);
        fLastClockString.clear();
        for (const auto& t : gTray.Items()) DeleteTexture(t->texture);
        for (auto& kv : fLabelCache) DeleteTexture(kv.second);
        fLabelCache.clear();
    }

    GLTexture LoadIconTexture(const std::vector<std::string>& names, float logicalSize, const std::string& label) {
        int px = IconPixels(logicalSize);
        cairo_surface_t* s = nullptr;
        for (const auto& n : names) {
            if (n.empty()) continue;
            s = gIconTheme->Load(n, px);
            if (s) break;
        }
        if (s == nullptr) s = MakePlaceholderIcon(px, label);
        GLTexture t = UploadTexture(s, logicalSize, logicalSize);
        cairo_surface_destroy(s);
        return t;
    }

    void EnsureAppIcon(DockApp& app) {
        int key = IconPixels(gSettings.baseIconSize);
        if (app.icon.id != 0 && app.iconKey == key) return;
        DeleteTexture(app.icon);
        cairo_surface_t* s = AppSurface(app, key);
        app.icon = UploadTexture(s, gSettings.baseIconSize, gSettings.baseIconSize);
        cairo_surface_destroy(s);
        app.iconKey = key;
    }

    // A program's picture, `px` pixels across.
    static cairo_surface_t* AppSurface(const DockApp& app, int px) {
        const std::string chosen = ChosenIcon(app);
        if (!chosen.empty()) {
            if (cairo_surface_t* s = gIconTheme->Load(chosen, px)) return s;     // (a picture that is gone: the usual icon)
        }
        if (app.tracker) {
            // Haiku's own Tracker icon, whatever the desktop's theme; a theme chosen in the settings may bring one
            cairo_surface_t* s = gThemeTrackerPicture.empty() ? nullptr : IconTheme::LoadFile(gThemeTrackerPicture, px);
            if (s == nullptr) s = RenderSvgData(kTrackerSvg, sizeof(kTrackerSvg), px);
            if (s) return s;
        }
        std::vector<std::string> names;
        // (a launcher made when docking has the program's own icon, better than what KWin names for such windows)
        const bool own = app.entry && app.entry->id.compare(0, strlen(kOwnLauncherPrefix), kOwnLauncherPrefix) == 0;
        if (own) names.push_back(app.entry->iconName);
        for (Toplevel* t : app.windows) if (!t->themedIcon.empty()) { names.push_back(t->themedIcon); break; }
        if (app.entry) names.push_back(app.entry->iconName);
        names.push_back(app.appId);
        names.push_back(ToLower(app.appId));
        size_t dot = app.appId.rfind('.');
        if (dot != std::string::npos) names.push_back(ToLower(app.appId.substr(dot + 1)));
        for (const auto& n : names) {
            if (n.empty()) continue;
            if (cairo_surface_t* s = gIconTheme->Load(n, px)) return s;
        }
        return MakePlaceholderIcon(px, app.displayName);
    }

    // The Haiku leaf (AboutSystem's icon) becomes the distribution's logo.
    void EnsureLeafIcon() {
        if (fLeafIcon.id != 0) return;
        std::vector<std::string> names;
        std::string osRelease = ReadFile("/etc/os-release");
        std::string distroId;
        size_t p = osRelease.find("\nID=");
        if (osRelease.compare(0, 3, "ID=") == 0) p = 0; else if (p != std::string::npos) p += 1;
        if (p != std::string::npos) {
            size_t eol = osRelease.find('\n', p);
            distroId = Trim(osRelease.substr(p + 3, eol == std::string::npos ? std::string::npos : eol - p - 3));
            distroId.erase(std::remove(distroId.begin(), distroId.end(), '"'), distroId.end());
        }
        size_t logoPos = osRelease.find("LOGO=");
        if (logoPos != std::string::npos) {
            size_t eol = osRelease.find('\n', logoPos);
            std::string logo = Trim(osRelease.substr(logoPos + 5, eol == std::string::npos ? std::string::npos : eol - logoPos - 5));
            logo.erase(std::remove(logo.begin(), logo.end(), '"'), logo.end());
            names.push_back(logo);
        }
        if (!distroId.empty()) {
            names.push_back("distributor-logo-" + distroId);
            names.push_back(distroId + "-logo");
            names.push_back(distroId);
        }
        for (const char* n : {"start-here", "distributor-logo", "start-here-kde", "view-app-grid", "applications-all"}) {
            names.push_back(n);
        }
        fLeafIcon = LoadIconTexture(names, gSettings.baseIconSize, "H");
    }

    void EnsureTrashIcon() {
        if (fTrashIcon.id != 0) return;
        std::vector<std::string> names = fTrashFull
            ? std::vector<std::string>{"user-trash-full", "trashcan_full", "user-trash"}
            : std::vector<std::string>{"user-trash", "trashcan_empty"};
        fTrashIcon = LoadIconTexture(names, gSettings.baseIconSize, "T");
    }

    void EnsureTrayTexture(TrayItem* it, float logicalSize) {
        int px = std::max(8, static_cast<int>(std::ceil(logicalSize * gSettings.iconZoom * scale)));
        int key = px * 1000003 + static_cast<int>(it->revision % 1000003);
        if (it->texture.id != 0 && it->textureKey == key) return;
        DeleteTexture(it->texture);
        cairo_surface_t* s = TraySurface(it, px);
        it->texture = UploadTexture(s, logicalSize, logicalSize);
        it->textureKey = key;
        cairo_surface_destroy(s);
    }

    // A tray item's picture, `px` pixels across.
    static cairo_surface_t* TraySurface(TrayItem* it, int px) {
        bool attention = (it->status == "NeedsAttention");
        cairo_surface_t* s = nullptr;
        std::string name = attention && !it->attentionIconName.empty() ? it->attentionIconName : it->iconName;
        if (!name.empty()) s = gIconTheme->Load(name, px, it->iconThemePath);
        IconRef pix = attention && it->attentionPixmap ? it->attentionPixmap : it->pixmap;
        if (s == nullptr && pix) s = SharpTrayPicture(pix.get(), it->id, it->title, px);
        if (s == nullptr && pix) {
            s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
            cairo_t* cr = cairo_create(s);
            IconTheme::PaintScaled(cr, pix.get(), px);
            cairo_destroy(cr);
        }
        if (s == nullptr) s = MakePlaceholderIcon(px, it->title);
        return s;
    }

    // Hover titles / date tooltip capsules, cached by string.
    const GLTexture& CapsuleLabel(const std::string& text) {
        auto it = fLabelCache.find(text);
        if (it != fLabelCache.end()) return it->second;
        if (fLabelCache.size() > 64) {
            for (auto& kv : fLabelCache) DeleteTexture(kv.second);
            fLabelCache.clear();
        }
        Image img = RenderCapsuleTextImage(text, 11.0, scale);
        GLTexture t = UploadImage(img);
        FreeImage(img);
        return fLabelCache[text] = t;
    }

    // UpdateLiveClockTexture(): rasterized big (32px) and drawn at 0.42x,
    // exactly like the Haiku build, re-rendered once a minute.
    void UpdateClockTexture() {
        time_t raw = time(nullptr);
        struct tm* ti = localtime(&raw);
        if (ti == nullptr) return;
        char buf[32];
        strftime(buf, sizeof(buf), gSettings.clock24h ? "%H:%M" : "%I:%M %p", ti);
        std::string str(buf);
        if (!gSettings.clock24h && !str.empty() && str[0] == '0') str.erase(0, 1);
        bool lightText = DockWantsLightText();
        std::string key = str + (lightText ? "#w" : "#b");
        if (key == fLastClockString && fClockTexture.id != 0) return;
        DeleteTexture(fClockTexture);
        fLastClockString = key;
        RGBA color = lightText ? RGBA{1, 1, 1, 1} : RGBA{0, 0, 0, 1};
        Image img = RenderTextImage(str, 32.0, false, color, scale * 0.42 * 1.8 * (gSettings.baseIconSize / 48.0f));
        fClockTexture = UploadImage(img);
        FreeImage(img);
    }

    // =====================================================================
    // LAYOUT (PASS 1 + PASS 2 of RenderFrame / HandleMouseClick)
    // =====================================================================
    // The Haiku build computes this twice, once for drawing and once for hit
    // testing; here both use the same function so they can't drift apart.
    // Haiku's magnification: a Gaussian over the 2D distance to the pointer,
    // 180px wide, that fades to nothing (DockZoomFalloff()). Scaled by fZoomBlend, which eases in and out (see
    // UpdateZoomBlend()) -- Wayland only reports the pointer while it's over
    // the dock's input region, so without easing the zoom would snap on at the
    // region's edge and snap off when leaving it.
    // How much of the peak a part gets whose resting center is `distance` pixels from the pointer: the bell curve as it is
    // within 110 pixels, then fading to nothing at kDockZoomReach. It must reach nothing without a step: it was cut off at
    // 180 pixels, where it still gave over a third of the zoom, so a part (the wide tray most of all) jumped as the pointer
    // moved.
    static constexpr float kDockZoomReach = 270.0f;
    static float DockZoomFalloff(float distance) {
        if (distance >= kDockZoomReach) return 0.0f;
        const float ratio = distance / 180.0f;
        float bell = std::exp(-ratio * ratio);
        if (distance > 110.0f) {
            const float t = (distance - 110.0f) / (kDockZoomReach - 110.0f);
            bell *= 1.0f - t * t * (3.0f - 2.0f * t);
        }
        return bell;
    }

    float MagnifyScale(float centerX, float centerY) const {
        if (fZoomBlend <= 0.0f) return 1.0f;
        float dx = fZoomPointX - centerX;
        float dy = fZoomPointY - centerY;
        float d = std::sqrt(dx * dx + dy * dy);
        return 1.0f + (gSettings.iconZoom - 1.0f) * DockZoomFalloff(d) * fZoomBlend;
    }

    // How far in the pointer has come from above the resting dock (below it, for a dock at the top): 0 where the dock's
    // area begins, 1 from the middle of the resting icons on. Beside the dock the zoom grows by itself as the pointer comes
    // near; from this side the pointer is already close to the icons where the area begins, so the zoom follows it in.
    float ZoomDepth() const {
        const float fromEdge = (gSettings.dockLocation == kDockLocationTop) ? fLayoutMouseY : fHeight - fLayoutMouseY;
        const float start = fIconSize + 45.0f;            // just inside the area of the resting dock
        const float full = 25.0f + fIconSize / 2.0f;      // the middle of a resting icon
        const float t = std::min(1.0f, std::max(0.0f, (start - fromEdge) / (start - full)));
        return t * t * (3.0f - 2.0f * t);
    }

    // Moves fZoomBlend toward what the hovering pointer asks for and toward 0 after it leaves
    // (then keeping the last pointer position, so the icons shrink back from
    // where it left). Returns true while still settling.
    bool UpdateZoomBlend() {
        static constexpr float kEaseMs = 70.0f; // time constant: ~95% after 210ms
        uint64_t nowMs = NowMs();
        float dt = fZoomBlendMs ? std::min<float>(static_cast<float>(nowMs - fZoomBlendMs), 33.0f) : 16.0f;
        fZoomBlendMs = nowMs;
        // (it only grows while the pointer stays: going back up over a zoomed icon, which reaches past the resting dock,
        // leaves it as it is)
        fZoomApproach = fHoverActive ? std::max(fZoomApproach, ZoomDepth()) : 0.0f;
        const float target = fZoomApproach;
        if (fHoverActive) {
            fZoomPointX = fLayoutMouseX;
            fZoomPointY = fLayoutMouseY;
        }
        fZoomBlend += (target - fZoomBlend) * (1.0f - std::exp(-dt / kEaseMs));
        if (std::abs(target - fZoomBlend) < 0.002f) fZoomBlend = target;
        return fZoomBlend != target;
    }

    float DockEdgeY(float insetFromEdge) const {
        return (gSettings.dockLocation == kDockLocationTop) ? insetFromEdge : (fHeight - insetFromEdge);
    }

    // Shrink to fit. fIconSize is the size in use: the chosen one, or smaller while the dock would not fit the screen with
    // the plate around it and the room the magnification takes when the pointer is on an end icon. Not all of the width
    // shrinks with the icons (gaps, separators), so the size is worked out again until it stays.
    static constexpr float kDockFitMinIconSize = 24.0f;
    float fIconSize = 48.0f;
    float fRestWidth = 0.0f;

    DockLayout ComputeLayout() {
        fIconSize = gSettings.baseIconSize;
        DockLayout L = ComputeLayoutAtSize();
        for (int step = 0; step < 8 && fIconSize > kDockFitMinIconSize; ++step) {
            const float need = fRestWidth + 56.0f + 2.5f * std::max(0.0f, gSettings.iconZoom - 1.0f) * fIconSize;
            if (need <= fWidth) break;
            const float fitted = std::max(kDockFitMinIconSize, fIconSize * fWidth / need);
            if (fIconSize - fitted <= 0.25f) break;
            fIconSize = fitted;
            L = ComputeLayoutAtSize();
        }
        return L;
    }

    float TrayIconBase() const { return 18.0f * (fIconSize / 48.0f); }
    float ClockBaseWidth() const {
        return fClockTexture.id ? static_cast<float>(fClockTexture.logicalW) * 0.42f * (fIconSize / 48.0f) : 0.0f;
    }
    bool ShowWorkspaces() const { return gSettings.workspaceSwitcher && gWorkspaces.Available(); }

    DockLayout ComputeLayoutAtSize() {
        DockLayout L;
        const float baseSize = fIconSize;
        const float padding = 12.0f;
        const float clockSectionPadding = 24.0f;
        const float separatorGapPadding = 16.0f;
        const float ratio = baseSize / 48.0f;
        const float iconCenterY = DockEdgeY(10.0f + baseSize / 2.0f);
        const size_t appCount = fApps.size();
        const auto trayItems = gSettings.showSystemTray ? gTray.VisibleItems() : std::vector<TrayItem*>();
        const float trayIcon = TrayIconBase();
        const float baselineTrayWidth = trayItems.empty() ? 0.0f
            : trayItems.size() * trayIcon + (trayItems.size() - 1) * 6.0f * ratio;

        // Zoom is measured against each slot's *resting* (unzoomed) center,
        // not its zoomed one. Measuring against the zoomed layout fed back on
        // itself -- a slot growing shifts its neighbours, which changes their
        // distance to the pointer, which changes their zoom -- and never
        // settled, which showed up as jitter, worst on the widgets farthest
        // from the dock's center. Pass 0 lays everything out at rest and
        // records those centers; pass 1 applies the zoom they imply.
        float total = 0.0f;
        std::vector<DockSlot> slots;
        std::vector<float> restCenters;
        size_t zoomSlot = 0;
        for (int pass = 0; pass < 2; ++pass) {
            slots.clear();
            L.maxDockHeight = baseSize;
            float x = fWidth / 2.0f - total / 2.0f;
            const float left = x;
            zoomSlot = 0;

            auto zoomFor = [&](float restLayoutCenterX) -> float {
                if (pass == 0) {
                    restCenters.push_back(restLayoutCenterX);
                    return 1.0f;
                }
                return MagnifyScale(restCenters[zoomSlot++], iconCenterY);
            };

            auto roomFor = [&](SlotKind kind, int appIndex) {
                if (slots.empty()) return;
                DockSlot next;
                next.kind = kind;
                next.appIndex = appIndex;
                x += UserSeparatorRoom(slots.back(), next);
            };
            auto addSquare = [&](SlotKind kind, int appIndex) {
                roomFor(kind, appIndex);
                float scale = zoomFor(x + baseSize / 2.0f);
                DockSlot s;
                s.kind = kind;
                s.appIndex = appIndex;
                s.scale = scale;
                s.width = baseSize * scale;
                L.maxDockHeight = std::max(L.maxDockHeight, s.width);
                slots.push_back(s);
                x += s.width;
            };
            auto addWidget = [&](SlotKind kind, float baseWidth) {
                roomFor(kind, -1);
                float scale = zoomFor(x + baseWidth / 2.0f);
                DockSlot s;
                s.kind = kind;
                s.scale = scale;
                s.width = baseWidth * scale;
                slots.push_back(s);
                x += s.width;
            };

            // 1. Leaf launcher + running applications
            addSquare(kSlotLeaf, -1);
            if (appCount > 0) x += padding + (SeparatorShown("launchers") ? separatorGapPadding : 0.0f);
            for (size_t i = 0; i < appCount; ++i) {
                addSquare(kSlotApp, static_cast<int>(i));
                if (i + 1 < appCount) x += padding;
            }
            // 2. Trash
            x += SeparatorShown("trash") ? clockSectionPadding : padding;
            addSquare(kSlotTrash, -1);
            // 3. System tray
            if (baselineTrayWidth > 0) {
                x += clockSectionPadding;
                addWidget(kSlotTray, baselineTrayWidth);
            }
            // 4. Clock
            if (gSettings.showClock && fClockTexture.id != 0) {
                x += clockSectionPadding;
                addWidget(kSlotClock, ClockBaseWidth());
            }
            // 5. Volume
            if (gSettings.showVolume) {
                x += clockSectionPadding * ratio;
                addWidget(kSlotVolume, 44.0f * ratio);
            }
            // 6. CPU graph
            if (gSettings.showCpuGraph) {
                x += clockSectionPadding * ratio;
                addWidget(kSlotCpu, 60.0f * ratio);
            }
            // 7. Workspace switcher
            if (ShowWorkspaces()) {
                x += clockSectionPadding * ratio;
                addWidget(kSlotWorkspaces, 60.0f * ratio);
            }
            total = x - left;
            // Pass 0 started at the screen center before the width was known;
            // shift its recorded centers onto the properly centered rest layout.
            if (pass == 0) {
                fRestWidth = total;
                for (float& c : restCenters) c -= total / 2.0f;
            }
        }

        // PASS 2: settle bounds
        const float dockMargin = 15.0f;
        const float sidePadding = 20.0f;
        L.totalWidth = total;
        L.plate.left = fWidth / 2.0f - total / 2.0f - sidePadding;
        L.plate.right = fWidth / 2.0f + total / 2.0f + sidePadding;
        if (gSettings.dockLocation == kDockLocationTop) {
            L.plate.top = dockMargin;
            L.plate.bottom = L.plate.top + L.maxDockHeight + 20.0f;
        } else {
            L.plate.bottom = fHeight - dockMargin;
            L.plate.top = L.plate.bottom - L.maxDockHeight - 20.0f;
        }

        const bool top = gSettings.dockLocation == kDockLocationTop;
        const float widgetCenterY = top ? (L.plate.top + 10.0f + L.maxDockHeight / 2.0f)
                                        : (L.plate.bottom - 10.0f - L.maxDockHeight / 2.0f);
        float x = L.plate.left + sidePadding;
        for (size_t i = 0; i < slots.size(); ++i) {
            DockSlot& s = slots[i];
            // Re-apply the same gaps pass 1 used.
            if (i > 0) {
                const float room = UserSeparatorRoom(slots[i - 1], s);
                if (room > 0.0f) {
                    const float before = (s.kind == kSlotApp) ? padding : (s.kind == kSlotTray || s.kind == kSlotClock)
                        ? clockSectionPadding : clockSectionPadding * ratio;
                    L.userDividers.push_back(x + (room + before) / 2.0f);
                    x += room;
                }
            }
            if (s.kind == kSlotApp) {
                if (s.appIndex == 0) {
                    const bool shown = SeparatorShown("launchers");
                    if (shown) L.appSeparatorX = x + (padding + separatorGapPadding) / 2.0f;
                    x += padding + (shown ? separatorGapPadding : 0.0f);
                } else {
                    x += padding;
                }
            } else if (s.kind == kSlotTrash) {
                const bool shown = SeparatorShown("trash");
                if (shown) L.widgetDividerX = x + clockSectionPadding / 2.0f;
                x += shown ? clockSectionPadding : padding;
            } else if (s.kind == kSlotTray || s.kind == kSlotClock) {
                x += clockSectionPadding;
            } else if (s.kind == kSlotVolume || s.kind == kSlotCpu || s.kind == kSlotWorkspaces) {
                x += clockSectionPadding * ratio;
            }

            if (s.kind == kSlotLeaf || s.kind == kSlotApp || s.kind == kSlotTrash) {
                s.bounds.left = x;
                s.bounds.right = x + s.width;
                if (top) {
                    s.bounds.top = L.plate.top + 10.0f;
                    s.bounds.bottom = s.bounds.top + s.width;
                } else {
                    s.bounds.bottom = L.plate.bottom - 10.0f;
                    s.bounds.top = s.bounds.bottom - s.width;
                }
            } else {
                float h;
                switch (s.kind) {
                    case kSlotTray: h = trayIcon * s.scale; break;
                    case kSlotClock: h = static_cast<float>(fClockTexture.logicalH) * 0.42f * ratio * s.scale; break;
                    case kSlotVolume: h = 12.0f * ratio * s.scale; break;
                    default: h = 28.0f * ratio * s.scale; break;
                }
                s.bounds.left = x;
                s.bounds.right = x + s.width;
                s.bounds.top = widgetCenterY - h / 2.0f;
                s.bounds.bottom = widgetCenterY + h / 2.0f;
            }
            x += s.width;
        }
        for (size_t i = 1; i < slots.size(); ++i)
            if (slots[i].bounds.left - slots[i - 1].bounds.right >= 2.0f)
                L.gaps.push_back({GapName(slots[i - 1], slots[i]), slots[i - 1].bounds.right, slots[i].bounds.left});
        L.slots = std::move(slots);
        return L;
    }

    // Autohide slides the whole dock toward its screen edge.
    float DirectionalOffset() const {
        return gSettings.dockLocation == kDockLocationTop ? -fCurrentY : fCurrentY;
    }

    // =====================================================================
    // RENDERING (RenderFrame)
    // =====================================================================
    struct Effect {
        float bounce = 0, rotation = 0, scaleX = 1, scaleY = 1, progress = 0;
        bool explode = false;
        bool active = false;
        bool closing = false;
        int own = kEffectNone;   // Melt, Tornado, Bubbles: they draw the icon themselves
        uint32_t seed = 0;       // lets each icon melt in its own way
    };

    static Effect ComputeEffect(int kind, uint64_t start, bool closing = false) {
        Effect e;
        if (start == 0 || kind == kEffectNone) return e;
        uint64_t elapsed = NowMs() - start;
        e.closing = closing;
        if (elapsed >= EffectDurationMs(kind)) {
            // A closing program's effect is over before its icon leaves the dock: do not show it whole again.
            if (closing) e.scaleX = e.scaleY = 0.0f;
            return e;
        }
        float p = static_cast<float>(elapsed) / EffectDurationMs(kind);
        e.active = true;
        e.progress = p;
        const float pi = 3.14159f;
        switch (kind) {
            case kEffectBounce:
                e.bounce = std::sin(p * pi * 3.0f) * (1.0f - p) * 30.0f;
                e.scaleX = e.scaleY = 1.0f + std::sin(p * pi) * 0.4f;
                break;
            case kEffectSpin:
                e.rotation = p * 360.0f;
                e.scaleX = e.scaleY = 1.0f + std::sin(p * pi) * 0.2f;
                break;
            case kEffectIllusion:
                e.scaleX = 1.0f + std::sin(p * pi * 4.0f) * 0.4f * (1.0f - p);
                e.scaleY = 1.0f + std::cos(p * pi * 4.0f) * 0.4f * (1.0f - p);
                e.rotation = std::sin(p * pi * 2.0f) * 15.0f;
                break;
            case kEffectWobble:
                e.rotation = std::sin(p * pi * 8.0f) * 22.0f * (1.0f - p);
                e.scaleX = e.scaleY = 1.0f + std::sin(p * pi * 2.0f) * 0.2f * (1.0f - p);
                break;
            case kEffectExplode:
                e.explode = true;
                if (!closing) e.progress = 1.0f - p;     // opening: the pieces fly together
                break;
            case kEffectMelt:
            case kEffectTornado:
            case kEffectBubbles:
                e.own = kind;
                break;
        }
        return e;
    }

    bool HorizontalShelf() const { return gSettings.dockShelf == 1 && gSettings.dockLocation != kDockLocationTop; }
    // the shelf's far and near edges: the icons stand a little behind the near one
    float ShelfBack(const HRect& plate) const { return plate.bottom - 10.0f - fIconSize * 0.26f; }
    float ShelfFront(const HRect& plate) const { return plate.bottom + 2.0f; }

    // Where a point of the dock is on the screen, as a place in the wallpaper's picture.
    void BackdropCoord(float x, float y) const {
        const float offX = (fScreenW - fWidth) / 2.0f;
        const float offY = gSettings.dockLocation == kDockLocationTop ? 0.0f : static_cast<float>(fScreenH - fHeight);
        glTexCoord2f((x + offX) / std::max(1, fScreenW), (y + offY + DirectionalOffset()) / std::max(1, fScreenH));
    }

    // The picture made by DockWallpaper, as a texture.
    void TakeBackdrop() {
        if (!DockWallpaper::Panel() || fBackdropSerial == DockWallpaper::sSerial) return;
        fBackdropSerial = DockWallpaper::sSerial;
        if (fBackdropTexture == 0) glGenTextures(1, &fBackdropTexture);
        glBindTexture(GL_TEXTURE_2D, fBackdropTexture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, DockWallpaper::sWidth, DockWallpaper::sHeight, 0, GL_BGRA, GL_UNSIGNED_BYTE,
            DockWallpaper::sPixels.data());
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    // The upright panel filled with the part of the wallpaper's picture that is behind it.
    void DrawBackdropRoundedRect(const HRect& rect, float radius, float a) {
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, fBackdropTexture);
        FillOutline(RoundedOutline(rect, radius), [this, a](float x, float y, float cover) {
            glColor4f(a * cover, a * cover, a * cover, a * cover);
            BackdropCoord(x, y);
            glVertex2f(x, y);
        });
        glBindTexture(GL_TEXTURE_2D, 0);
        glDisable(GL_TEXTURE_2D);
    }

    // The horizontal shelf: a paper-thin sheet seen from a little above, narrower at its far edge, with rounded corners
    // and a fine light line round it, brightest at the near edge. It is drawn behind what the buffer already holds.
    void DrawShelf(const HRect& plate) {
        auto paint = [](float r, float g, float b, float a) { glColor4f(r * a, g * a, b * a, a); };
        glBlendFunc(GL_ONE_MINUS_DST_ALPHA, GL_ONE);
        // (its straight edges run through the middle of a row or column of pixels: on a boundary between two, the fine line
        // round it came out a pixel higher in the corners than along the edge)
        auto onPixel = [](float v) { return std::floor(v) + 0.5f; };
        const float back = onPixel(ShelfBack(plate)), front = onPixel(ShelfFront(plate));
        const float slant = fIconSize * 0.45f;
        const float frontLeft = onPixel(plate.left - slant * 0.35f), frontRight = onPixel(plate.right + slant * 0.35f);
        const float alpha = std::max(gSettings.dockAlpha, 0.30f);
        const bool pictured = DockWallpaper::Panel() && fBackdropTexture != 0;

        // the outline, each corner a curve that starts and ends a little way along its two edges
        const float corners[4][2] = { { frontLeft + slant, back }, { frontRight - slant, back }, { frontRight, front },
            { frontLeft, front } };
        const float radius = std::min((front - back) * 0.5f, 12.0f);
        std::vector<std::pair<float, float>> outline;
        for (int i = 0; i < 4; ++i) {
            const float* corner = corners[i];
            auto towards = [&](const float* other) {
                const float dx = other[0] - corner[0], dy = other[1] - corner[1];
                const float part = std::min(0.5f, radius / std::max(1.0f, std::sqrt(dx * dx + dy * dy)));
                return std::make_pair(corner[0] + dx * part, corner[1] + dy * part);
            };
            const auto from = towards(corners[(i + 3) % 4]), to = towards(corners[(i + 1) % 4]);
            for (int step = 0; step <= 8; ++step) {
                const float t = step / 8.0f, u = 1.0f - t;
                outline.push_back({ u * u * from.first + 2.0f * u * t * corner[0] + t * t * to.first,
                    u * u * from.second + 2.0f * u * t * corner[1] + t * t * to.second });
            }
        }
        auto nearness = [back, front](float y) { return std::max(0.0f, std::min(1.0f, (y - back) / (front - back))); };
        auto sheet = [this, &outline](const std::function<void(float, float, float)>& colour, bool textured) {
            FillOutline(outline, [&](float x, float y, float cover) {
                colour(x, y, cover);
                if (textured) BackdropCoord(x, y);
                glVertex2f(x, y);
            });
        };
        StrokeOutline(outline, [&](float x, float y, float cover) {
            paint(1.0f, 1.0f, 1.0f, (0.14f + 0.46f * nearness(y)) * cover);
            glVertex2f(x, y);
        });
        if (pictured) {
            // (behind, the sheen goes first: it is the nearer of the two)
            auto sheen = [&]() { sheet([&](float, float y, float cover) { paint(1.0f, 1.0f, 1.0f, (0.02f + 0.14f * nearness(y)) * cover); }, false); };
            sheen();
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, fBackdropTexture);
            sheet([&](float, float y, float cover) { paint(1.0f, 1.0f, 1.0f, alpha * (0.6f + 0.4f * nearness(y)) * cover); }, true);
            glBindTexture(GL_TEXTURE_2D, 0);
            glDisable(GL_TEXTURE_2D);
        } else {
            sheet([&](float, float y, float cover) {
                const float t = nearness(y), light = 0.30f * t;
                paint((gSettings.dockColor[0] / 255.0f) + (1.0f - (gSettings.dockColor[0] / 255.0f)) * light, (gSettings.dockColor[1] / 255.0f) + (1.0f - (gSettings.dockColor[1] / 255.0f)) * light,
                    (gSettings.dockColor[2] / 255.0f) + (1.0f - (gSettings.dockColor[2] / 255.0f)) * light, alpha * (0.55f + 0.45f * t) * cover);
            }, false);
        }
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    }

    // What stands on the shelf (icons, tray items, widgets) is mirrored below the foot of each, fading away. The buffer
    // holds only what stands there when this is called: the shelf is drawn behind it afterwards.
    void DrawMirrorImages(const HRect& plate) {
        const float line = plate.bottom - 10.0f;
        const float s = fHeight > 0 ? static_cast<float>(fPixelH) / fHeight : 1.0f;
        const float slide = DirectionalOffset();
        const float left = std::floor(std::max(0.0f, plate.left - 20.0f) * s) / s;
        const int x = static_cast<int>(left * s + 0.5f);
        const int topRow = static_cast<int>(std::floor((line - 46.0f + slide) * s));      // rows from the top
        const float top = topRow / s - slide;
        const int width = std::min(static_cast<int>((plate.right - plate.left + 40.0f) * s), fPixelW - x);
        const int rows = std::min(static_cast<int>((line - top + 4.0f) * s), fPixelH - topRow);
        if (width <= 4 || rows <= 4 || x < 0 || topRow < 0) return;
        std::vector<uint8_t> read(static_cast<size_t>(width) * rows * 4), above(read.size());
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(x, fPixelH - topRow - rows, width, rows, GL_RGBA, GL_UNSIGNED_BYTE, read.data());
        for (int y = 0; y < rows; ++y)
            memcpy(&above[static_cast<size_t>(y) * width * 4], &read[static_cast<size_t>(rows - 1 - y) * width * 4],
                static_cast<size_t>(width) * 4);
        const int mirrorHigh = static_cast<int>(22 * s), gap = std::max(3, static_cast<int>(3 * s));
        // each item (a run of columns with something to be seen, apart from the next by a few empty ones)
        const int outRows = rows + mirrorHigh;
        std::vector<uint8_t> mirror(static_cast<size_t>(width) * outRows * 4, 0);
        std::vector<int> foot(width, -1);
        for (int column = 0; column < width; ++column)
            for (int row = rows - 1; row >= 0; --row)
                if (above[(static_cast<size_t>(row) * width + column) * 4 + 3] > 60) {
                    foot[column] = row;
                    break;
                }
        for (int column = 0; column < width;) {
            if (foot[column] < 0) { ++column; continue; }
            int end = column, empty = 0, lowest = foot[column];
            for (int next = column + 1; next < width && empty < gap; ++next) {
                if (foot[next] < 0) { ++empty; continue; }
                empty = 0;
                end = next;
                lowest = std::max(lowest, foot[next]);
            }
            // (what stands higher than the icons, a widget in the middle of the dock, has its mirror image on the shelf
            // like theirs, not in the air under it)
            const int start = std::max(lowest, static_cast<int>((line - top) * s) - static_cast<int>(5 * s));
            for (int k = 0; k < mirrorHigh && lowest - k >= 0 && start + 1 + k < outRows; ++k) {
                const float strength = 0.45f * (1.0f - static_cast<float>(k) / mirrorHigh);
                for (int at = column; at <= end; ++at) {
                    const uint8_t* from = &above[(static_cast<size_t>(lowest - k) * width + at) * 4];
                    uint8_t* to = &mirror[(static_cast<size_t>(start + 1 + k) * width + at) * 4];
                    for (int c = 0; c < 4; ++c) to[c] = static_cast<uint8_t>(from[c] * strength);
                }
            }
            column = end + 1;
        }
        // The mirror images lie on the shelf only: they fade out towards its front edge, and stop at its slanted ends (a
        // zoomed icon, the Trash most of all, stands wider and lower there than the shelf reaches).
        const float back = ShelfBack(plate), front = ShelfFront(plate), slant = fIconSize * 0.45f;
        const float frontLeft = plate.left - slant * 0.35f, frontRight = plate.right + slant * 0.35f;
        auto part = [](float v) { return std::max(0.0f, std::min(1.0f, v)); };
        for (int row = 0; row < outRows; ++row) {
            const float y = top + (row + 0.5f) / s;
            const float down = part((front - 1.0f - y) / 7.0f);
            const float inset = slant * part((front - y) / std::max(1.0f, front - back));
            const float from = frontLeft + inset + 2.0f, to = frontRight - inset - 2.0f;
            for (int at = 0; at < width; ++at) {
                uint8_t* pixel = &mirror[(static_cast<size_t>(row) * width + at) * 4];
                if (pixel[3] == 0) continue;
                const float x = left + (at + 0.5f) / s;
                const float held = down * part((x - from) / 4.0f) * part((to - x) / 4.0f);
                if (held >= 1.0f) continue;
                for (int c = 0; c < 4; ++c) pixel[c] = static_cast<uint8_t>(pixel[c] * held);
            }
        }
        if (fMirrorTexture == 0) glGenTextures(1, &fMirrorTexture);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, fMirrorTexture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, outRows, 0, GL_RGBA, GL_UNSIGNED_BYTE, mirror.data());
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        const float right = left + width / s, bottom = top + outRows / s;
        glBegin(GL_QUADS);
            glTexCoord2f(0.0f, 0.0f); glVertex2f(left, top);
            glTexCoord2f(1.0f, 0.0f); glVertex2f(right, top);
            glTexCoord2f(1.0f, 1.0f); glVertex2f(right, bottom);
            glTexCoord2f(0.0f, 1.0f); glVertex2f(left, bottom);
        glEnd();
        glBindTexture(GL_TEXTURE_2D, 0);
        glDisable(GL_TEXTURE_2D);
    }

    // "Melt": the icon, its texture bound, drawn around the origin as a lump of wax over a flame. It slumps unevenly, spreads in a
    // pool along its foot, and drips fall from it across the shelf and over the shelf's front edge; at the end the wax fades.
    // For a program that opens it runs backwards, the pool gathering itself into the icon. 'progress' runs from 0 to 1;
    // 'seed' makes each icon melt in its own way.
    void DrawMeltedIcon(float size, float progress, uint32_t seed, bool closing) {
        if (!closing) progress = 1.0f - progress;     // opening: from a pool into shape
        auto smooth = [](float t) { t = std::max(0.0f, std::min(1.0f, t)); return t * t * (3.0f - 2.0f * t); };
        auto chance = [seed](int n) {
            const uint32_t h = (seed ^ (static_cast<uint32_t>(n) * 2654435761u)) * 2246822519u;
            return static_cast<float>((h >> 8) & 0xffff) / 65535.0f;
        };
        const float melt = smooth(progress / 0.8f), ending = smooth((progress - 0.8f) / 0.2f);
        const float floorY = size / 2.0f;
        float colour[4];
        glGetFloatv(GL_CURRENT_COLOR, colour);
        // (warm from the flame)
        auto wax = [&colour, melt](float alpha) {
            glColor4f(colour[0] * alpha, colour[1] * (1.0f - 0.06f * melt) * alpha, colour[2] * (1.0f - 0.16f * melt) * alpha,
            colour[3] * alpha);
        };
        const float phase = chance(1) * 6.2832f, phase2 = chance(2) * 6.2832f;
        const int cols = 24, rows = 18;
        auto point = [&](int column, int row) {
            const float u = static_cast<float>(column) / cols, v = static_cast<float>(row) / rows;
            const float uneven = 0.5f + 0.5f * std::sin(u * 11.0f + phase) * std::cos(u * 5.0f + phase2);
            const float lost = melt * (0.50f + 0.38f * uneven);      // of the column's height
            const float foot = v * v * v;
            const float x = (u - 0.5f) * size * (1.0f + 0.55f * melt * foot)
                + std::sin(v * 9.0f + u * 7.0f + phase + progress * 5.0f) * size * 0.025f * melt;
            const float y = floorY - size * (1.0f - v) * (1.0f - lost) + size * 0.07f * melt * foot * (0.4f + uneven);
            glTexCoord2f(u, v);
            glVertex2f(x, y);
        };
        wax(1.0f - ending);
        for (int row = 0; row < rows; ++row) {
            glBegin(GL_QUAD_STRIP);
            for (int column = 0; column <= cols; ++column) {
                point(column, row);
                point(column, row + 1);
            }
            glEnd();
        }
        // the drips: each a thread of the icon's own colours with a round drop at its end, which at last lets go
        static const float kAcross[6] = { 0.30f, 0.41f, 0.50f, 0.59f, 0.70f, 0.46f };
        for (int d = 0; d < 6; ++d) {
            const float u = kAcross[d] + (chance(10 + d) - 0.5f) * 0.08f;
            const float delay = 0.10f + chance(20 + d) * 0.35f;
            const float run = std::max(0.0f, std::min(1.0f, (progress - delay) / (0.85f - delay)));
            if (run <= 0.0f) continue;
            const float x = (u - 0.5f) * size * (1.0f + 0.40f * melt);
            const float top = floorY - size * 0.05f;
            const float end = floorY + size * (0.22f + 0.30f * chance(30 + d)) * run * run;
            const float halfTop = size * 0.045f, halfEnd = size * 0.022f;
            glBegin(GL_QUAD_STRIP);
            for (int step = 0; step <= 6; ++step) {
                const float t = step / 6.0f;
                const float y = top + (end - top) * t, half = halfTop + (halfEnd - halfTop) * t;
                const float v = 0.56f + 0.14f * t;
                glTexCoord2f(u - 0.02f, v); glVertex2f(x - half, y);
                glTexCoord2f(u + 0.02f, v); glVertex2f(x + half, y);
            }
            glEnd();
            auto drop = [&](float y, float radius, float stretch) {
                glBegin(GL_TRIANGLE_FAN);
                glTexCoord2f(u, 0.64f); glVertex2f(x, y);
                for (int k = 0; k <= 16; ++k) {
                    const float angle = k * 6.2832f / 16.0f;
                    // (drawn out to a point at the top, as a falling drop is)
                    const float up = std::sin(angle) < 0.0f ? stretch : 1.0f;
                    glTexCoord2f(u + std::cos(angle) * 0.03f, 0.64f + std::sin(angle) * 0.03f);
                    glVertex2f(x + std::cos(angle) * radius, y + std::sin(angle) * radius * up);
                }
                glEnd();
            };
            drop(end, size * 0.058f * std::min(1.0f, run * 2.0f), 1.5f);
            const float falling = std::max(0.0f, std::min(1.0f, (progress - 0.55f - 0.04f * d) / 0.30f));
            if (falling > 0.0f && falling < 1.0f)
                drop(end + falling * falling * size * 0.8f, size * 0.040f, 2.2f);
        }
        glColor4f(colour[0], colour[1], colour[2], colour[3]);
    }

    // "Tornado": the icon is drawn into a whirl, wide above and narrow below, swaying from side to side and getting smaller
    // until it is gone. For a program that opens it is the other way round: it comes out of the whirl and grows.
    void DrawTornadoIcon(float size, float progress, bool closing) {
        auto smooth = [](float t) { t = std::max(0.0f, std::min(1.0f, t)); return t * t * (3.0f - 2.0f * t); };
        const float gone = closing ? progress : 1.0f - progress;      // how far the whirl has taken it
        const float twist = smooth(std::min(1.0f, gone * 1.6f));
        const float scale = std::max(0.0f, 1.0f - smooth(gone));
        const float alpha = 1.0f - smooth((gone - 0.82f) / 0.18f);
        const float sway = std::sin(progress * 6.2832f * 3.5f) * size * 0.16f * std::sin(gone * 3.14159f);
        const float lift = -size * 0.12f * std::sin(gone * 3.14159f);
        // round its upright axis, faster and faster; one that opens comes out turning the same way, as the air does
        const float spin = std::pow(gone, 1.5f) * (closing ? 34.0f : -34.0f);
        glPushAttrib(GL_ENABLE_BIT | GL_CURRENT_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT);
        float colour[4];
        glGetFloatv(GL_CURRENT_COLOR, colour);
        const int cells = 24;
        auto point = [&](int column, int row) {
            const float u = static_cast<float>(column) / cells, v = static_cast<float>(row) / cells;
            const float across = u - 0.5f;
            // (the lower rows are a turn behind the upper ones: the corkscrew of a whirl)
            const float angle = spin + twist * 3.2f * v;
            const float width = std::cos(angle), depth = std::sin(angle);
            const float funnel = 1.0f - twist * 0.68f * v;
            const float bend = std::sin(v * 5.0f + progress * 19.0f) * size * 0.07f * twist * scale;
            // darker as it turns edge on; the nearer side sits a little lower, as seen from above
            const float light = 1.0f - 0.35f * twist * std::fabs(depth);
            glColor4f(colour[0] * light * alpha, colour[1] * light * alpha, colour[2] * light * alpha, colour[3] * alpha);
            glTexCoord2f(u, v);
            glVertex2f(across * width * size * scale * funnel + bend + sway,
                (v - 0.5f) * size * scale + across * depth * size * scale * 0.20f * twist + lift);
        };
        for (int row = 0; row < cells; ++row) {
            glBegin(GL_QUAD_STRIP);
            for (int column = 0; column <= cells; ++column) {
                point(column, row);
                point(column, row + 1);
            }
            glEnd();
        }
        // streaks of air going round the funnel
        const float air = std::sin(std::max(0.0f, std::min(1.0f, gone)) * 3.14159f);
        glDisable(GL_TEXTURE_2D);
        glEnable(GL_BLEND);
        glEnable(GL_LINE_SMOOTH);
        glLineWidth(1.5f);
        for (int ring = 0; ring < 6; ++ring) {
            const float height = ring / 5.0f;                          // 0 at the top
            const float wide = size * (0.62f - 0.45f * height) * (0.35f + 0.65f * scale);
            const float y = (height - 0.5f) * size * (0.35f + 0.65f * scale) + lift;
            const float x = sway + std::sin(height * 5.0f + progress * 19.0f) * size * 0.09f * twist;
            const float start = progress * 31.0f + ring * 1.9f;
            glBegin(GL_LINE_STRIP);
            for (int step = 0; step <= 20; ++step) {
                const float t = step / 20.0f, angle = start + t * 3.9f;
                SetColor(0.92f, 0.95f, 1.0f, 0.55f * air * t * colour[3]);
                glVertex2f(x + std::cos(angle) * wide, y + std::sin(angle) * wide * 0.26f);
            }
            glEnd();
        }
        glPopAttrib();
    }

    // "Bubbles": a program that closes breaks up into see-through bubbles of many sizes that rise away from it as it fades;
    // for one that opens, the bubbles sink down onto its place and the icon forms from them. (At the top of the screen the
    // dock's "up" is downwards.)
    void DrawBubbledIcon(float size, float progress, uint32_t seed, bool closing) {
        auto smooth = [](float t) { t = std::max(0.0f, std::min(1.0f, t)); return t * t * (3.0f - 2.0f * t); };
        auto chance = [seed](int n) {
            const uint32_t h = (seed ^ (static_cast<uint32_t>(n) * 2654435761u)) * 2246822519u;
            return static_cast<float>((h >> 8) & 0xffff) / 65535.0f;
        };
        const float away = closing ? progress : 1.0f - progress;      // how far the icon has gone into bubbles
        const float direction = gSettings.dockLocation == kDockLocationTop ? 1.0f : -1.0f;
        glPushAttrib(GL_ENABLE_BIT | GL_CURRENT_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT);
        float colour[4];
        glGetFloatv(GL_CURRENT_COLOR, colour);
        const float shown = 1.0f - smooth((away - 0.12f) / 0.60f);
        const float half = size * 0.5f * (1.0f - 0.12f * (1.0f - shown));
        glColor4f(colour[0] * shown, colour[1] * shown, colour[2] * shown, colour[3] * shown);
        glBegin(GL_QUADS);
            glTexCoord2f(0.0f, 0.0f); glVertex2f(-half, -half);
            glTexCoord2f(1.0f, 0.0f); glVertex2f(half, -half);
            glTexCoord2f(1.0f, 1.0f); glVertex2f(half, half);
            glTexCoord2f(0.0f, 1.0f); glVertex2f(-half, half);
        glEnd();
        glDisable(GL_TEXTURE_2D);
        glEnable(GL_BLEND);
        glEnable(GL_LINE_SMOOTH);
        glLineWidth(1.2f);
        for (int b = 0; b < 26; ++b) {
            const float delay = chance(100 + b) * 0.50f;
            const float life = (away - delay) / (0.46f + 0.04f * chance(200 + b));
            if (life <= 0.0f || life >= 1.0f) continue;
            const float strength = smooth(life / 0.18f) * (1.0f - smooth((life - 0.62f) / 0.38f)) * colour[3];
            const float radius = size * (0.045f + 0.15f * chance(300 + b) * chance(300 + b)) * (0.6f + 0.6f * life);
            const float x = (chance(400 + b) - 0.5f) * size * (0.85f + 0.5f * life)
                + std::sin(life * 9.0f + chance(500 + b) * 6.28f) * size * 0.07f;
            const float y = (chance(600 + b) - 0.45f) * size * 0.75f
                + direction * std::pow(life, 1.35f) * size * (0.7f + 0.8f * chance(700 + b));
            // clear in the middle, tinted towards the rim
            glBegin(GL_TRIANGLE_FAN);
            SetColor(0.80f, 0.91f, 1.0f, 0.05f * strength);
            glVertex2f(x, y);
            SetColor(0.72f, 0.87f, 1.0f, 0.36f * strength);
            for (int k = 0; k <= 24; ++k)
                glVertex2f(x + std::cos(k * 6.2832f / 24.0f) * radius, y + std::sin(k * 6.2832f / 24.0f) * radius);
            glEnd();
            SetColor(0.93f, 0.97f, 1.0f, 0.75f * strength);
            glBegin(GL_LINE_LOOP);
            for (int k = 0; k < 24; ++k)
                glVertex2f(x + std::cos(k * 6.2832f / 24.0f) * radius, y + std::sin(k * 6.2832f / 24.0f) * radius);
            glEnd();
            // the light on it
            SetColor(1.0f, 1.0f, 1.0f, 0.85f * strength);
            glBegin(GL_TRIANGLE_FAN);
            for (int k = 0; k < 12; ++k)
                glVertex2f(x - radius * 0.38f + std::cos(k * 6.2832f / 12.0f) * radius * 0.22f,
                    y - radius * 0.40f + std::sin(k * 6.2832f / 12.0f) * radius * 0.16f);
            glEnd();
        }
        glPopAttrib();
    }

    // One icon quad with the bounce/spin/illusion/wobble/explode transform --
    // the block the Haiku build repeats for the leaf, apps and trash.
    void DrawIconWithEffect(const GLTexture& tex, const HRect& b, float alpha, const Effect& e) {
        if (tex.id == 0) return;
        const bool top = gSettings.dockLocation == kDockLocationTop;
        float size = b.Width();
        float cx = b.left + size / 2.0f;
        float cy = b.top + size / 2.0f;
        float bounce = top ? -e.bounce : e.bounce;

        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, tex.id);
        glColor4f(alpha, alpha, alpha, alpha);
        glPushMatrix();
        glTranslatef(cx, cy - bounce, 0.0f);
        if (e.rotation != 0.0f) glRotatef(e.rotation, 0, 0, 1);
        glScalef(e.scaleX, e.scaleY, 1.0f);

        if (e.own == kEffectMelt) {
            DrawMeltedIcon(size, e.progress, e.seed, e.closing);
        } else if (e.own == kEffectTornado) {
            DrawTornadoIcon(size, e.progress, e.closing);
        } else if (e.own == kEffectBubbles) {
            DrawBubbledIcon(size, e.progress, e.seed, e.closing);
        } else if (e.explode && e.progress > 0.0f) {
            // Shatter into a 5x5 grid of flying pieces with a gravity drop,
            // kept inside the dock surface's visible bounds.
            const int cols = 5, rows = 5;
            float sub = size / cols;
            float minY = 8.0f, maxY = fHeight - 8.0f;
            glBegin(GL_QUADS);
            for (int y = 0; y < rows; ++y) {
                for (int x = 0; x < cols; ++x) {
                    float relX = (x + 0.5f) / cols - 0.5f;
                    float relY = (y + 0.5f) / rows - 0.5f;
                    float scatter = e.progress * 140.0f;
                    float angle = static_cast<float>(x * 37 + y * 59);
                    float dirX = relX + std::cos(angle) * 0.3f;
                    float dirY = relY + std::sin(angle) * 0.3f;
                    float len = std::sqrt(dirX * dirX + dirY * dirY);
                    if (len > 0.001f) { dirX /= len; dirY /= len; }
                    float offX = dirX * scatter * (0.8f + (x % 2) * 0.4f);
                    float offY = dirY * scatter * (0.8f + (y % 2) * 0.4f) + e.progress * e.progress * 50.0f;
                    float pl = -size / 2 + x * sub + offX, pr = pl + sub;
                    float pt = -size / 2 + y * sub + offY, pb = pt + sub;
                    float absTop = (cy - bounce) + pt;
                    float absBottom = (cy - bounce) + pb;
                    if (absTop < minY) { pt += minY - absTop; pb += minY - absTop; }
                    if (absBottom > maxY) { pt -= absBottom - maxY; pb -= absBottom - maxY; }
                    float u1 = static_cast<float>(x) / cols, u2 = static_cast<float>(x + 1) / cols;
                    float v1 = static_cast<float>(y) / rows, v2 = static_cast<float>(y + 1) / rows;
                    glTexCoord2f(u1, v1); glVertex2f(pl, pt);
                    glTexCoord2f(u2, v1); glVertex2f(pr, pt);
                    glTexCoord2f(u2, v2); glVertex2f(pr, pb);
                    glTexCoord2f(u1, v2); glVertex2f(pl, pb);
                }
            }
            glEnd();
        } else {
            glBegin(GL_QUADS);
            glTexCoord2f(0, 0); glVertex2f(-size / 2, -size / 2);
            glTexCoord2f(1, 0); glVertex2f(size / 2, -size / 2);
            glTexCoord2f(1, 1); glVertex2f(size / 2, size / 2);
            glTexCoord2f(0, 1); glVertex2f(-size / 2, size / 2);
            glEnd();
        }
        glPopMatrix();
        glBindTexture(GL_TEXTURE_2D, 0);
        glDisable(GL_TEXTURE_2D);
    }

    // DrawNativeSystemText(): capsule label centered on centerX, hanging
    // above baselineY (bottom dock) or below it (top dock).
    void DrawCapsule(const std::string& text, float centerX, float baselineY, bool anchorAbove) {
        if (text.empty()) return;
        const GLTexture& t = CapsuleLabel(text);
        float w = static_cast<float>(t.logicalW), h = static_cast<float>(t.logicalH);
        float left = std::clamp(centerX - w / 2.0f, 2.0f, std::max(2.0f, fWidth - w - 2.0f));
        float top = anchorAbove ? baselineY - h : baselineY;
        top = std::clamp(top, 0.0f, std::max(0.0f, fHeight - h));
        DrawTexture(t, left, top, w, h);
    }

    void RenderNow() {
        if (!fConfigured || fEglSurface == EGL_NO_SURFACE) return;
        fDirty = false;
        eglMakeCurrent(gEgl.display, fEglSurface, fEglSurface, gEgl.context);

        if (ThemedShell()) {      // empty, and out of the pointer's way
            glViewport(0, 0, fPixelW, fPixelH);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            wl_region* nowhere = wl_compositor_create_region(gWl.compositor);
            wl_surface_set_input_region(surface, nowhere);
            wl_region_destroy(nowhere);
            fRegionX = fRegionY = fRegionW = fRegionH = fRegionBand = -1;
            fPointerInside = false;
            fThemeCleared = true;
            eglSwapBuffers(gEgl.display, fEglSurface);
            return;
        }

        UpdateAutoHide();
        UpdateClockTexture();

        glViewport(0, 0, fPixelW, fPixelH);
        gDevicePixel = fPixelW > 0 ? static_cast<float>(fWidth) / fPixelW : 1.0f;
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0, fWidth, fHeight, 0, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_LINE_SMOOTH);

        // Hit testing / magnification happen in un-slid layout coordinates.
        fLayoutMouseX = fMouseX;
        fLayoutMouseY = fMouseY - DirectionalOffset();
        fHoverActive = fPointerInside && fDockState != STATE_HIDDEN;
        const bool zoomSettling = UpdateZoomBlend();
        fLayout = ComputeLayout();
        const DockLayout& L = fLayout;
        const bool top = gSettings.dockLocation == kDockLocationTop;
        const float ratio = fIconSize / 48.0f;

        glPushMatrix();
        glTranslatef(0.0f, DirectionalOffset(), 0.0f);

        // ---- Backplate ----------------------------------------------------
        // Haiku reads the panel color from app_server's appearance settings;
        // here it's the Config window's "Adjust Dock Color" (Haiku grey by default).
        const float ink = DockInk();
        TakeBackdrop();
        // (the horizontal shelf goes under everything when all of it is drawn: see DrawShelf())
        if (!HorizontalShelf()) {
            if (DockWallpaper::Panel() && fBackdropTexture != 0)
                DrawBackdropRoundedRect(L.plate, 15.0f, gSettings.dockAlpha);
            else
                DrawFilledRoundedRect(L.plate, 15.0f, gSettings.dockColor[0] / 255.0f, gSettings.dockColor[1] / 255.0f,
                    gSettings.dockColor[2] / 255.0f, gSettings.dockAlpha);
        }
        // No outline around the plate, same as the Haiku build.

        auto drawDivider = [&](float x) {
            if (x < 0) return;
            float sx = std::floor(x + 0.5f);
            glLineWidth(2.0f);
            SetColor(ink, ink, ink, gSettings.dockAlpha * 0.5f);
            glBegin(GL_LINES);
            glVertex2f(sx, HorizontalShelf() ? ShelfBack(L.plate) + 2.0f : L.plate.top + 8.0f);
            glVertex2f(sx, HorizontalShelf() ? ShelfFront(L.plate) - 2.0f : L.plate.bottom - 8.0f);
            glEnd();
        };
        auto drawDividers = [&]() {
            drawDivider(L.appSeparatorX);
            drawDivider(L.widgetDividerX);
            for (float at : L.userDividers) drawDivider(at);
        };
        if (!HorizontalShelf()) drawDividers();
        std::vector<HRect> shelfDots;      // (on the shelf: drawn over it, and not mirrored)

        uint64_t now = NowMs();
        bool anyEffect = false;
        std::string hoveredLabel;
        HRect hoveredLabelIcon;
        const DockApp* labelApp = nullptr;

        for (const DockSlot& s : L.slots) {
            switch (s.kind) {
                case kSlotLeaf: {
                    EnsureLeafIcon();
                    Effect e = (fEffectKey == "leaf") ? ComputeEffect(gSettings.openEffect, fEffectStart) : Effect();
                    e.seed = static_cast<uint32_t>(std::hash<std::string>()("leaf"));
                    anyEffect |= e.active;
                    DrawIconWithEffect(fLeafIcon, s.bounds, 1.0f, e);
                    break;
                }
                case kSlotApp: {
                    DockApp& app = fApps[s.appIndex];
                    app.bounds = s.bounds;
                    EnsureAppIcon(app);
                    Effect e;
                    if (app.closing && app.key == fClosingKey) {
                        e = ComputeEffect(gSettings.closeEffect, fCloseStart, true);
                    } else if (fEffectKey == "app:" + app.key) {
                        e = ComputeEffect(gSettings.openEffect, fEffectStart);
                    }
                    e.seed = static_cast<uint32_t>(std::hash<std::string>()(app.key));
                    anyEffect |= e.active;
                    DrawIconWithEffect(app.icon, s.bounds, (app.minimized && !app.closing) ? 0.45f : 1.0f, e);

                    // Running indicator: a small dot on the plate's edge side
                    // (Haiku marks this with dimming alone; with many apps
                    // minimized on Linux the dot helps tell focus apart).
                    if (app.foreground && !app.closing) {
                        float dotY = top ? L.plate.top + 4.0f : L.plate.bottom - 5.0f;
                        float cx = (s.bounds.left + s.bounds.right) / 2.0f;
                        HRect dot{cx - 2.5f, dotY - 1.5f, cx + 2.5f, dotY + 1.5f};
                        if (HorizontalShelf()) shelfDots.push_back(dot);
                        else DrawFilledRoundedRect(dot, 1.5f, ink, ink, ink, std::max(0.6f, gSettings.dockAlpha));
                    }
                    // "Close enough to be the hovered icon": halfway up the zoom
                    // curve, or simply under the pointer when zoom is (nearly) off.
                    bool zoomedEnough = gSettings.iconZoom < 1.2f || s.scale > 1.0f + (gSettings.iconZoom - 1.0f) * 0.5f;
                    if (fHoverActive && zoomedEnough && s.bounds.left <= fLayoutMouseX && fLayoutMouseX <= s.bounds.right) {
                        if (app.windows.empty()) {
                            hoveredLabel = app.displayName; // the Tracker with no windows open
                        } else {
                            labelApp = &app;
                        }
                        hoveredLabelIcon = s.bounds;
                    }
                    break;
                }
                case kSlotTrash: {
                    EnsureTrashIcon();
                    Effect e = (fEffectKey == "trash") ? ComputeEffect(gSettings.openEffect, fEffectStart) : Effect();
                    e.seed = static_cast<uint32_t>(std::hash<std::string>()("trash"));
                    anyEffect |= e.active;
                    DrawIconWithEffect(fTrashIcon, s.bounds, 1.0f, e);
                    if (fHoverActive && s.bounds.Contains(fLayoutMouseX, fLayoutMouseY)) {
                        hoveredLabel = fTrashFull ? "Trash" : "Trash (empty)";
                        hoveredLabelIcon = s.bounds;
                    }
                    break;
                }
                case kSlotTray:
                    DrawTray(s, &hoveredLabel, &hoveredLabelIcon);
                    break;
                case kSlotClock:
                    DrawClock(s);
                    break;
                case kSlotVolume:
                    DrawVolume(s, ratio);
                    break;
                case kSlotCpu:
                    DrawCpu(s, ratio);
                    break;
                case kSlotWorkspaces:
                    DrawWorkspaces(s, ratio);
                    break;
            }
        }

        // ---- Title overlays --------------------------------------------------
        UpdateHoverTitles(labelApp, hoveredLabelIcon);
        if (HorizontalShelf()) {
            glEnable(GL_BLEND);
            DrawMirrorImages(L.plate);
            DrawShelf(L.plate);
            drawDividers();
            for (const HRect& dot : shelfDots)
                DrawFilledRoundedRect(dot, 1.5f, ink, ink, ink, std::max(0.6f, gSettings.dockAlpha));
        }

        if (gSettings.titleLabel && labelApp && !labelApp->windows.empty() && !gMenus.IsOpen()) {
            // SDL mode: single line above the icon + auto-focus after 750ms.
            float cx = (hoveredLabelIcon.left + hoveredLabelIcon.right) / 2.0f;
            float baseY = top ? hoveredLabelIcon.bottom + 12.0f : hoveredLabelIcon.top - 12.0f;
            std::string title = labelApp->windows.front()->title;
            if (title.empty()) title = labelApp->displayName;
            DrawCapsule(title, cx, baseY, !top);
            UpdateLabelAutoFocus(labelApp, cx, baseY);
        } else if (!labelApp) {
            fLabelHoverStart = 0;
            if (!hoveredLabel.empty() && !gMenus.IsOpen()) {
                float cx = (hoveredLabelIcon.left + hoveredLabelIcon.right) / 2.0f;
                float baseY = top ? hoveredLabelIcon.bottom + 8.0f : hoveredLabelIcon.top - 8.0f;
                DrawCapsule(hoveredLabel, cx, baseY, !top);
            }
        }

        glPopMatrix();

        // Close effect finished -> drop the retained app.
        if (!fClosingKey.empty() && now - fCloseStart >= EffectDurationMs(gSettings.closeEffect)) {
            fClosingKey.clear();
            fCloseStart = 0;
            SyncApps();
        }
        if (!anyEffect && fEffectStart && now - fEffectStart >= EffectDurationMs(gSettings.openEffect)) {
            fEffectKey.clear();
            fEffectStart = 0;
        }

        UpdateInputRegion();
        SendIconRectangles();

        fFrameCallback = wl_surface_frame(surface);
        wl_callback_add_listener(fFrameCallback, &kFrameListener, this);
        eglSwapBuffers(gEgl.display, fEglSurface);

        bool animating = anyEffect || !fClosingKey.empty() || std::abs(fCurrentY - fTargetY) > 0.1f
            || (fLabelHoverStart != 0) || zoomSettling;
        if (animating) fDirty = true;
    }

    void DrawTray(const DockSlot& s, std::string* label, HRect* labelIcon) {
        auto items = gTray.VisibleItems();
        float ratio = fIconSize / 48.0f;
        float icon = TrayIconBase() * s.scale;
        float spacing = 6.0f * ratio * s.scale;
        float x = s.bounds.left;
        for (TrayItem* it : items) {
            EnsureTrayTexture(it, TrayIconBase());
            it->rect = HRect{x, s.bounds.top, x + icon, s.bounds.top + icon};
            float alpha = 1.0f;
            if (it->status == "NeedsAttention") alpha = 0.6f + 0.4f * std::abs(std::sin(NowMs() / 300.0f));
            DrawTexture(it->texture, x, s.bounds.top, icon, icon, alpha);
            if (fHoverActive && it->rect.Contains(fLayoutMouseX, fLayoutMouseY)) {
                *label = it->title;
                *labelIcon = it->rect;
            }
            x += icon + spacing;
        }
    }

    void DrawClock(const DockSlot& s) {
        const bool top = gSettings.dockLocation == kDockLocationTop;
        HRect b{std::floor(s.bounds.left + 0.5f), std::floor(s.bounds.top + 0.5f),
            std::floor(s.bounds.right + 0.5f), std::floor(s.bounds.bottom + 0.5f)};
        if (fHoverActive && b.Contains(fLayoutMouseX, fLayoutMouseY)) {
            time_t raw = time(nullptr);
            struct tm* ti = localtime(&raw);
            int day = ti->tm_mday;
            const char* suffix = "th";
            if (day == 1 || day == 21 || day == 31) suffix = "st";
            else if (day == 2 || day == 22) suffix = "nd";
            else if (day == 3 || day == 23) suffix = "rd";
            char month[16];
            strftime(month, sizeof(month), "%b", ti);
            char date[64];
            snprintf(date, sizeof(date), "%s %d%s %d", month, day, suffix, ti->tm_year + 1900);
            float ratio = fIconSize / 48.0f;
            float cx = (b.left + b.right) / 2.0f;
            if (top) DrawCapsule(date, cx, b.bottom + 16.0f * ratio, false);
            else DrawCapsule(date, cx, b.top - 16.0f * ratio, true);
        }
        DrawTexture(fClockTexture, b.left, b.top, b.Width(), b.Height());
    }

    void DrawVolume(const DockSlot& s, float ratio) {
        fVolumeRect = s.bounds;
        // A pill with rounded ends, as the Haiku dock draws it: the dark trough, and the level up to its share of the width,
        // cut to the pill's shape.
        const HRect& b = s.bounds;
        const float radius = std::min(b.Height(), b.Width()) / 2.0f;
        DrawFilledRoundedRect(b, radius, 0.03f, 0.05f, 0.03f, 0.95f);
        const float right = std::min(b.right, b.left + b.Width() * gVolume.level);
        if (right > b.left + 0.5f) {
            // the shape's height at x: full, but near an end it follows the circle of the end
            auto inset = [&](float x) {
                const float fromEnd = std::min(x - b.left, b.right - x);
                if (fromEnd >= radius) return 0.0f;
                const float across = radius - fromEnd;
                return radius - std::sqrt(std::max(0.0f, radius * radius - across * across));
            };
            Outline part;
            for (float x = b.left; ; x += 0.5f) {
                const float at = std::min(x, right);
                part.push_back({ at, b.top + inset(at) });
                if (at >= right) break;
            }
            for (float x = right; ; x -= 0.5f) {
                const float at = std::max(x, b.left);
                part.push_back({ at, b.bottom - inset(at) });
                if (at <= b.left) break;
            }
            const bool muted = gVolume.muted;
            FillOutline(part, [=](float x, float y, float cover) {
                if (muted) SetColor(0.55f, 0.55f, 0.55f, 0.6f * cover);
                else SetColor(0.2f, 1.0f, 0.2f, 0.85f * cover);
                glVertex2f(x, y);
            });
        }
        // No outline: on a dark dock color it read as a white frame.
        if (fHoverActive && s.bounds.Contains(fLayoutMouseX, fLayoutMouseY)) {
            char buf[32];
            snprintf(buf, sizeof(buf), gVolume.muted ? "Muted" : "Volume: %d%%", static_cast<int>(std::lround(gVolume.level * 100)));
            const bool top = gSettings.dockLocation == kDockLocationTop;
            float cx = (s.bounds.left + s.bounds.right) / 2.0f;
            if (top) DrawCapsule(buf, cx, s.bounds.bottom + 14.0f * ratio, false);
            else DrawCapsule(buf, cx, s.bounds.top - 14.0f * ratio, true);
        }
    }

    void DrawCpu(const DockSlot& s, float ratio) {
        const HRect& g = s.bounds;
        DrawFilledRoundedRect(g, 4.0f, 0.03f, 0.03f, 0.05f, 0.95f);
        int numBars = fCpuHistory.empty() ? 16 : std::min<int>(40, fCpuHistory.size());
        float barSpacing = 1.5f * ratio;
        float barWidth = (g.Width() - barSpacing * (numBars + 1)) / numBars;
        bool light = DockWantsLightText();
        glBegin(GL_QUADS);
        for (int i = 0; i < numBars; ++i) {
            float target = (i < static_cast<int>(fCpu.coreLoads.size())) ? fCpu.coreLoads[i] : 0.0f;
            if (i < static_cast<int>(fCpuHistory.size())) {
                fCpuHistory[i] = fCpuHistory[i] * 0.82f + target * 0.18f;
                target = fCpuHistory[i];
            }
            float left = g.left + barSpacing + i * (barWidth + barSpacing);
            float topY = g.bottom - target * (g.Height() - 2.0f) - 1.0f;
            if (light) SetColor(0.68f, 0.25f, 1.00f, 0.95f);
            else SetColor(0.57f, 0.12f, 0.99f, 0.90f);
            glVertex2f(left, topY);
            glVertex2f(left + barWidth, topY);
            glVertex2f(left + barWidth, g.bottom - 1.0f);
            glVertex2f(left, g.bottom - 1.0f);
        }
        glEnd();

        if (fHoverActive && g.Contains(fLayoutMouseX, fLayoutMouseY)) {
            char buf[32];
            snprintf(buf, sizeof(buf), "CPU: %d%%", static_cast<int>(fCpu.Average() * 100.0f));
            if (fCpuTooltipText != buf || fCpuTooltip.id == 0) {
                DeleteTexture(fCpuTooltip);
                Image img = RenderTextImage(buf, 12.0, false, RGBA{0.2, 1.0, 0.2, 1.0}, scale);
                fCpuTooltip = UploadImage(img);
                FreeImage(img);
                fCpuTooltipText = buf;
            }
            float h = fCpuTooltip.logicalH + 8.0f;
            float w = fCpuTooltip.logicalW + h;   // a pill: room for the round ends
            float left = g.left + g.Width() / 2.0f - w / 2.0f;
            HRect box;
            if (gSettings.dockLocation == kDockLocationTop) box = HRect{left, g.bottom + 1.0f, left + w, g.bottom + 1.0f + h};
            else box = HRect{left, g.top - 1.0f - h, left + w, g.top - 1.0f};
            DrawFilledRoundedRect(box, h / 2.0f, 0.15f, 0.15f, 0.15f, 0.75f);
            DrawRoundedRectOutline(box, h / 2.0f, 0.10f, 0.10f, 0.10f, 0.5f);
            DrawTexture(fCpuTooltip, box.left + (w - fCpuTooltip.logicalW) / 2.0f, box.top + 4.0f, fCpuTooltip.logicalW,
                fCpuTooltip.logicalH);
        }
    }

    // Shared by drawing and clicking, like GetWorkspaceGridLayout().
    void WorkspaceGrid(int& cols, int& rows, int& count) const {
        count = gWorkspaces.Count();
        cols = std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<float>(count)))));
        rows = std::max(1, static_cast<int>(std::ceil(static_cast<float>(count) / cols)));
    }

    HRect WorkspaceTile(const HRect& b, int index, float ratio) const {
        int cols, rows, count;
        WorkspaceGrid(cols, rows, count);
        float gap = 3.0f * ratio;
        float tileW = (b.Width() - gap * (cols + 1)) / cols;
        float tileH = (b.Height() - gap * (rows + 1)) / rows;
        int col = index % cols, row = index / cols;
        float l = b.left + gap + col * (tileW + gap);
        float t = b.top + gap + row * (tileH + gap);
        return HRect{l, t, l + tileW, t + tileH};
    }

    void DrawWorkspaces(const DockSlot& s, float ratio) {
        DrawFilledRoundedRect(s.bounds, 4.0f, 0.03f, 0.03f, 0.05f, 0.95f);
        int cols, rows, count;
        WorkspaceGrid(cols, rows, count);
        int active = gWorkspaces.ActiveIndex();
        for (int ws = 0; ws < count; ++ws) {
            HRect tile = WorkspaceTile(s.bounds, ws, ratio);
            if (ws == active) DrawFilledRect(tile, 0.57f, 0.12f, 0.99f, 0.95f);
            else if (fHoverActive && tile.Contains(fLayoutMouseX, fLayoutMouseY)) DrawFilledRect(tile, 0.45f, 0.45f, 0.50f, 0.90f);
            else DrawFilledRect(tile, 0.22f, 0.22f, 0.26f, 0.90f);
        }
    }

    // =====================================================================
    // HOVER TITLES
    // =====================================================================
    // Haiku mode (TitleListPreviewWindow): a clickable list of the hovered
    // app's windows in a popup above its icon. The popup is its own surface,
    // so opening it never resizes the dock.
    void UpdateHoverTitles(const DockApp* app, const HRect& iconRect) {
        // Two independent switches feed this popup: title overlays list every
        // window; previews add a thumbnail card to each minimized one (and
        // can show just those when the title overlays are off).
        if ((!gSettings.titlePopup && !PreviewsOn()) || gMenus.IsOpen()) {
            if (gMenus.HoverOpen() && !gSettings.titlePopup && !PreviewsOn()) gMenus.CloseHover();
            return;
        }
        // A wider proximity zone than the icon itself (Haiku: icon +/- 40px
        // toward the popup) so moving up onto the popup doesn't close it.
        const DockApp* hovered = nullptr;
        HRect hoveredRect;
        const bool top = gSettings.dockLocation == kDockLocationTop;
        if (fHoverActive) {
            for (const DockSlot& s : fLayout.slots) {
                if (s.kind != kSlotApp) continue;
                const HRect& b = s.bounds;
                bool nearY = top ? (fLayoutMouseY >= b.top && fLayoutMouseY <= b.bottom + 40.0f)
                                 : (fLayoutMouseY >= b.top - 40.0f && fLayoutMouseY <= b.bottom);
                if (fLayoutMouseX >= b.left && fLayoutMouseX <= b.right && nearY) {
                    hovered = &fApps[s.appIndex];
                    hoveredRect = b;
                    break;
                }
            }
        }
        (void)app;
        (void)iconRect;
        if (hovered && !hovered->closing && ShownWindows(*hovered) > 0) {
            CancelHoverClose();
            if (fHoverKey != hovered->key || !gMenus.HoverOpen()) {
                fHoverKey = hovered->key;
                fHoverRect = hoveredRect;
                fHoverWindowCount = ShownWindows(*hovered);
                fHoverLayout = HoverLayout(*hovered);
                PopupAnchor a;
                a.x = static_cast<int>(hoveredRect.left);
                a.w = static_cast<int>(hoveredRect.Width());
                if (top) {
                    a.y = static_cast<int>(hoveredRect.bottom + DirectionalOffset());
                    a.h = 1;
                    a.anchor = XDG_POSITIONER_ANCHOR_BOTTOM;
                    a.gravity = XDG_POSITIONER_GRAVITY_BOTTOM;
                    a.offsetY = 12;
                } else {
                    a.y = static_cast<int>(hoveredRect.top + DirectionalOffset());
                    a.h = 1;
                    a.anchor = XDG_POSITIONER_ANCHOR_TOP;
                    a.gravity = XDG_POSITIONER_GRAVITY_TOP;
                    a.offsetY = -12;
                }
                const bool previews = PreviewsOn();
                gMenus.OpenHover(layerSurface, a, WindowListItems(*hovered, previews), true);
                if (previews && gMenus.HoverOpen()) {
                    // After OpenHover: opening closes the previous popup, which stops its streams.
                    gPreviews.onUpdated = [this](bool rebuild) {
                        if (rebuild) RefreshHoverPopup();
                        else gMenus.RedrawHover();
                    };
                    RequestPreviews(*hovered);
                }
            }
        } else if (gMenus.HoverOpen()) {
            ScheduleHoverClose();
        }
    }

    // Only minimized windows get a thumbnail: a window you can already see doesn't need one.
    static void RequestPreviews(const DockApp& app) {
        for (Toplevel* t : app.windows) if (t->minimized) gPreviews.Request(t->uuid);
    }

    static bool PreviewsOn() { return gSettings.windowPreviews && gPreviews.Available(); }

    // Windows the hover popup lists: all of them with title overlays on,
    // otherwise only the minimized ones that get a preview card.
    // Which rows carry a preview card ('1') and which are plain titles ('0').
    static std::string HoverLayout(const DockApp& app) {
        std::string sig;
        for (Toplevel* t : app.windows) {
            if (!gSettings.titlePopup && !t->minimized) continue;
            sig += (PreviewsOn() && t->minimized) ? '1' : '0';
        }
        return sig;
    }

    static size_t ShownWindows(const DockApp& app) {
        if (gSettings.titlePopup) return app.windows.size();
        if (!PreviewsOn()) return 0;
        size_t n = 0;
        for (Toplevel* t : app.windows) if (t->minimized) ++n;
        return n;
    }

    std::vector<MenuItem> WindowListItems(const DockApp& app, bool thumbs) {
        std::vector<MenuItem> items;
        for (Toplevel* t : app.windows) {
            if (!gSettings.titlePopup && !t->minimized) continue;
            MenuItem m;
            m.label = t->title.empty() ? app.displayName : t->title;
            if (thumbs && t->minimized) {   // visible windows speak for themselves
                m.wantThumb = true;
                m.thumb = gPreviews.Get(t->uuid);
            }
            uint64_t uid = t->uid;
            m.action = [this, uid]() {
                for (Toplevel* w : gToplevels.Windows()) {
                    if (w->uid == uid) gToplevels.Activate(w);
                }
                gMenus.CloseHover();
            };
            items.push_back(m);
        }
        return items;
    }

    // The window list changed while its popup is up: refresh in place, or
    // rebuild if the row count changed (an xdg_popup can't just grow).
    void RefreshHoverPopup() {
        if (!gMenus.HoverOpen() || fHoverKey.empty()) return;
        for (auto& app : fApps) {
            if (app.key != fHoverKey || app.closing) continue;
            // A popup is sized once, when it opens. If a window was minimized or
            // restored since, its card appeared or went away and the width no
            // longer fits (a squeezed card, or a wide bar over a short title),
            // so reopen it instead of patching rows in.
            if (ShownWindows(app) == fHoverWindowCount && HoverLayout(app) == fHoverLayout) {
                const bool previews = PreviewsOn();
                gMenus.UpdateHover(WindowListItems(app, previews));
                if (previews) RequestPreviews(app);   // a window may have just been minimized
            } else {
                gMenus.CloseHover();
                fHoverKey.clear();
            }
            return;
        }
        gMenus.CloseHover();
        fHoverKey.clear();
    }

    void ScheduleHoverClose() {
        if (fHoverCloseTimer) return;
        fHoverCloseTimer = RunAfter(250, [this]() {
            fHoverCloseTimer = 0;
            if (gMenus.PointerInHover()) {
                // Still over the popup: keep checking until the pointer leaves it.
                ScheduleHoverClose();
                return;
            }
            bool overIcon = fPointerInside && fHoverRect.Contains(fLayoutMouseX, fLayoutMouseY);
            if (!overIcon) {
                gMenus.CloseHover();
                fHoverKey.clear();
            }
        });
    }

    void CancelHoverClose() {
        if (fHoverCloseTimer) g_source_remove(fHoverCloseTimer);
        fHoverCloseTimer = 0;
    }

    // SDL mode: hovering the label for 750ms focuses every window of the app.
    void UpdateLabelAutoFocus(const DockApp* app, float cx, float baseY) {
        const bool top = gSettings.dockLocation == kDockLocationTop;
        HRect box{cx - 120.0f, top ? baseY - 4.0f : baseY - 14.0f, cx + 120.0f, top ? baseY + 14.0f : baseY + 4.0f};
        if (box.Contains(fLayoutMouseX, fLayoutMouseY)) {
            uint64_t now = NowMs();
            if (fLabelHoverStart == 0 || fLabelHoverKey != app->key) {
                fLabelHoverStart = now;
                fLabelHoverKey = app->key;
            } else if (now - fLabelHoverStart >= 750) {
                ActivateApp(*app);
                fLabelHoverStart = now;
            }
        } else {
            fLabelHoverStart = 0;
        }
    }

    // =====================================================================
    // INPUT REGION / AUTOHIDE / ICON RECTS
    // =====================================================================
    void UpdateInputRegion() {
        HRect r;
        const bool top = gSettings.dockLocation == kDockLocationTop;
        const float sensorHeight = 4.0f;
        if (fDockState == STATE_HIDDEN) {
            // The sensor row along the screen edge that brings the dock back.
            r.left = fLayout.plate.left - 100.0f;
            r.right = fLayout.plate.right + 100.0f;
            r.top = top ? 0.0f : fHeight - sensorHeight;
            r.bottom = top ? sensorHeight : static_cast<float>(fHeight);
        } else {
            float highest = fLayout.plate.top;
            float lowest = fLayout.plate.bottom;
            for (const auto& s : fLayout.slots) {
                highest = std::min(highest, s.bounds.top);
                lowest = std::max(lowest, s.bounds.bottom);
            }
            r.left = fLayout.plate.left - 30.0f;
            r.right = fLayout.plate.right + 30.0f;
            // Extend to the screen edge so the pointer can't slip into the
            // margin between the plate and the edge and lose the dock.
            if (top) {
                r.top = 0.0f;
                r.bottom = lowest + 12.0f + DirectionalOffset();
            } else {
                r.top = highest - 12.0f + DirectionalOffset();
                r.bottom = static_cast<float>(fHeight);
            }
        }
        int x = static_cast<int>(std::floor(r.left)), y = static_cast<int>(std::floor(r.top));
        int w = static_cast<int>(std::ceil(r.right)) - x, h = static_cast<int>(std::ceil(r.bottom)) - y;
        // Haiku tracks the pointer 250px past each end of the dock so the zoom
        // builds up as it slides in from the side. Here that can only reach as
        // far as the reserved edge strip: anywhere else the region would take
        // clicks away from the windows underneath.
        int band = (fDockState == STATE_HIDDEN) ? 0 : ReservedZone();
        int bandX = static_cast<int>(std::floor(fLayout.plate.left - 250.0f));
        int bandW = static_cast<int>(std::ceil(fLayout.plate.right + 250.0f)) - bandX;
        int bandY = top ? 0 : fHeight - band;
        if (x == fRegionX && y == fRegionY && w == fRegionW && h == fRegionH && band == fRegionBand &&
            bandX == fRegionBandX) return;
        fRegionX = x; fRegionY = y; fRegionW = w; fRegionH = h;
        fRegionBand = band;
        fRegionBandX = bandX;
        wl_region* region = wl_compositor_create_region(gWl.compositor);
        wl_region_add(region, x, y, std::max(1, w), std::max(1, h));
        if (band > 0) wl_region_add(region, bandX, bandY, std::max(1, bandW), band);
        wl_surface_set_input_region(surface, region);
        wl_region_destroy(region);
    }

    void UpdateAutoHide() {
        const float sensorHeight = 4.0f;
        uint64_t now = NowMs();
        float dt = fLastAnimTime ? std::min(0.1f, (now - fLastAnimTime) / 1000.0f) : 0.016f;
        fLastAnimTime = now;

        bool keepOpen = fPointerInside || gMenus.IsOpen() || gMenus.HoverOpen() || AppDrawerOpen() || WorkspacePopupOpen();
        if (gSettings.autoHide) {
            if (keepOpen) {
                fTargetY = 0.0f;
                if (fDockState == STATE_HIDDEN || fDockState == STATE_HIDING) fDockState = STATE_SHOWING;
            } else if (fHideDelayStart == 0) {
                fHideDelayStart = now;
            }
            if (!keepOpen && now - fHideDelayStart >= 300) {
                fTargetY = static_cast<float>(fHeight) - sensorHeight;
                if (fDockState == STATE_VISIBLE || fDockState == STATE_SHOWING) fDockState = STATE_HIDING;
            }
            if (keepOpen) fHideDelayStart = 0;
            if (!keepOpen && fHideDelayStart != 0 && now - fHideDelayStart < 300) fDirty = true;
        } else {
            fTargetY = 0.0f;
            fDockState = STATE_VISIBLE;
        }

        float smoothing = 1.0f - std::exp(-12.0f * dt);
        if (std::abs(fCurrentY - fTargetY) > 0.1f) {
            fCurrentY += (fTargetY - fCurrentY) * smoothing;
        } else {
            fCurrentY = fTargetY;
            if (fDockState == STATE_SHOWING) fDockState = STATE_VISIBLE;
            if (fDockState == STATE_HIDING) fDockState = STATE_HIDDEN;
        }
    }

    // Minimize animations (KWin's "magic lamp", Hyprland's) target the icon.
    void SendIconRectangles() {
        for (auto& app : fApps) {
            if (app.closing) continue;
            HRect b = app.bounds;
            b.top += DirectionalOffset();
            b.bottom += DirectionalOffset();
            if (std::abs(b.left - app.lastIconRectSent.left) < 1 && std::abs(b.top - app.lastIconRectSent.top) < 1 &&
                std::abs(b.Width() - app.lastIconRectSent.Width()) < 1) continue;
            // Only resend once the zoom has settled; every frame of a hover
            // would otherwise spam the compositor.
            if (fHoverActive) continue;
            app.lastIconRectSent = b;
            for (Toplevel* t : app.windows) {
                gToplevels.SetIconRect(t, surface, static_cast<int>(b.left), static_cast<int>(b.top),
                    static_cast<int>(b.Width()), static_cast<int>(b.Height()));
            }
        }
    }

    // =====================================================================
    // CLICKS (HandleMouseClick)
    // =====================================================================
    PopupAnchor AnchorAbove(const HRect& b) const {
        PopupAnchor a;
        const bool top = gSettings.dockLocation == kDockLocationTop;
        a.x = static_cast<int>(b.left);
        a.w = static_cast<int>(std::max(1.0f, b.Width()));
        if (top) {
            a.y = static_cast<int>(b.bottom + DirectionalOffset());
            a.h = 1;
            a.anchor = XDG_POSITIONER_ANCHOR_BOTTOM;
            a.gravity = XDG_POSITIONER_GRAVITY_BOTTOM;
            a.offsetY = 6;
        } else {
            a.y = static_cast<int>(b.top + DirectionalOffset());
            a.h = 1;
            a.anchor = XDG_POSITIONER_ANCHOR_TOP;
            a.gravity = XDG_POSITIONER_GRAVITY_TOP;
            a.offsetY = -6;
        }
        return a;
    }

    // Sequential toggle shield: a click that just dismissed a menu shouldn't
    // immediately reopen it.
    bool MenuJustClosed() const {
        return NowMs() - gMenus.LastClosedAt() < 150;
    }

    void OpenMenu(const HRect& anchorRect, std::vector<MenuItem> items, uint32_t serial,
        std::function<std::vector<MenuItem>()> live = nullptr, unsigned liveMs = 0) {
        gMenus.Open(layerSurface, AnchorAbove(anchorRect), std::move(items), serial, std::move(live), liveMs);
    }

    void HandleMouseClick(float x, float y, int button, uint32_t serial) {
        fLayoutMouseX = x;
        fLayoutMouseY = y - DirectionalOffset();
        if (fDockState == STATE_HIDDEN) return;
        float lx = fLayoutMouseX, ly = fLayoutMouseY;

        for (const DockSlot& s : fLayout.slots) {
            // Widgets hit-test against the plate's full height like Haiku's
            // clock/CPU/workspace bounds; icons against themselves.
            HRect hit = s.bounds;
            if (s.kind == kSlotClock || s.kind == kSlotCpu || s.kind == kSlotWorkspaces || s.kind == kSlotVolume) {
                hit.top = std::min(hit.top, fLayout.plate.top);
                hit.bottom = std::max(hit.bottom, fLayout.plate.bottom);
            }
            if (!hit.Contains(lx, ly)) continue;

            switch (s.kind) {
                case kSlotLeaf:
                    if (button == kButtonRight) {
                        if (MenuJustClosed()) return;
                        OpenMenu(s.bounds, LeafMenuItems(), serial);
                    } else if (button == kButtonLeft) {
                        ToggleAppDrawer();
                        if (AppDrawerOpen()) TriggerEffect("leaf");
                    }
                    return;
                case kSlotApp:
                    ClickApp(fApps[s.appIndex], button, s.bounds, serial);
                    return;
                case kSlotTrash:
                    if (button == kButtonLeft) {
                        OpenTrash();
                        TriggerEffect("trash");
                    } else if (button == kButtonMiddle) {
                        EmptyTrash();
                        fLastTrashCheck = 0;
                        TriggerEffect("trash");
                    } else if (button == kButtonRight) {
                        if (MenuJustClosed()) return;
                        std::vector<MenuItem> items;
                        MenuItem empty;
                        empty.label = "Empty Trash";
                        empty.iconName = "trash-empty";
                        empty.enabled = fTrashFull;
                        empty.action = [this]() { EmptyTrash(); fLastTrashCheck = 0; };
                        items.push_back(empty);
                        MenuItem open;
                        open.label = "Open";
                        open.iconName = "document-open";
                        open.action = [this]() { OpenTrash(); TriggerEffect("trash"); };
                        items.push_back(open);
                        OpenMenu(s.bounds, items, serial);
                    }
                    return;
                case kSlotTray:
                    ClickTray(lx, ly, button, serial);
                    return;
                case kSlotClock:
                    if (button == kButtonLeft) LaunchCommand(ClockCommand());
                    return;
                case kSlotVolume:
                    if (button == kButtonMiddle) {
                        gVolume.SetMuted(!gVolume.muted);
                    } else if (button == kButtonLeft) {
                        // A click opens the mixer; a drag sets the level.
                        fVolumePressed = true;
                        fVolumeDragging = false;
                        fVolumePressX = x;
                    }
                    return;
                case kSlotCpu:
                    if ((button == kButtonLeft || button == kButtonRight) && !MenuJustClosed()) {
                        OpenCpuMenu(s.bounds, serial);
                    }
                    return;
                case kSlotWorkspaces:
                    if (button == kButtonLeft) {
                        // Left click: switch to the workspace tile that was clicked.
                        int cols, rows, count;
                        WorkspaceGrid(cols, rows, count);
                        for (int ws = 0; ws < count; ++ws) {
                            if (WorkspaceTile(s.bounds, ws, fIconSize / 48.0f).Contains(lx, ly)) {
                                gWorkspaces.Activate(ws);
                                break;
                            }
                        }
                    } else if (button == kButtonRight) {
                        // Right click, like Haiku: the workspace preview, where a mini desktop is
                        // clicked to switch and window boxes can be dragged between them.
                        if (WorkspacePopupOpen()) {
                            CloseWorkspacePopup();
                        } else if (!MenuJustClosed() && NowMs() - gWsPopupClosedAt > 150) {
                            gMenus.CloseAll();
                            OpenWorkspacePopup(layerSurface, AnchorAbove(s.bounds), serial);
                        }
                    }
                    return;
            }
        }
        if (button == kButtonRight) SeparatorClick(lx, ly, serial);
    }

    void ActivateApp(const DockApp& app) {
        // Restore every minimized window, then focus the most recently active.
        Toplevel* best = nullptr;
        for (Toplevel* t : app.windows) {
            if (t->minimized) gToplevels.Unminimize(t);
            if (best == nullptr || t->lastActivated > best->lastActivated) best = t;
        }
        gToplevels.Activate(best);
    }

    void ClickApp(DockApp& app, int button, const HRect& b, uint32_t serial) {
        if (app.closing) return;
        if (app.waiting && button != kButtonRight) {     // a docked app that is not running: start it
            if (button == kButtonLeft) {
                gMenus.CloseHover();
                StartDockedApp(app);
            }
            return;
        }
        if (button == kButtonMiddle) {
            // Close the app (all of its windows).
            if (gSettings.closeEffect != kEffectNone) {
                fEffectKey.clear();
                fEffectStart = 0;
            }
            for (Toplevel* t : app.windows) gToplevels.Close(t);
            return;
        }
        if (button == kButtonRight) {
            if (MenuJustClosed()) return;
            gMenus.CloseHover();
            OpenMenu(b, AppMenuItems(app), serial);
            return;
        }
        if (button != kButtonLeft) return;
        gMenus.CloseHover();
        if (app.tracker && app.windows.empty()) {
            OpenPath(HomeDir()); // opens in the file manager
            if (gSettings.openEffect != kEffectNone) TriggerEffect("app:" + app.key);
            return;
        }
        if (app.foreground && !app.minimized) {
            // Haiku: AS_MINIMIZE_TEAM when the app is already up front.
            for (Toplevel* t : app.windows) gToplevels.Minimize(t);
        } else {
            ActivateApp(app);
            if (gSettings.openEffect != kEffectNone) TriggerEffect("app:" + app.key);
        }
    }

    void ClickTray(float lx, float ly, int button, uint32_t serial) {
        for (TrayItem* it : gTray.VisibleItems()) {
            if (!it->rect.Contains(lx, ly)) continue;
            // Output-local coordinates, the best a Wayland client can offer.
            int ox = static_cast<int>((it->rect.left + it->rect.right) / 2);
            int oy = static_cast<int>(it->rect.top + DirectionalOffset());
            Output* out = enteredOutputs.empty() ? nullptr : *enteredOutputs.begin();
            if (out && gSettings.dockLocation == kDockLocationBottom) oy = out->height - (fHeight - oy);
            const HRect rect = it->rect;
            if (button == kButtonRight && MenuJustClosed()) return;
            TrayItemClick(it, button, ox, oy,
                [this, rect, serial](std::vector<MenuItem> items) { OpenMenu(rect, std::move(items), serial); });
            return;
        }
    }

    // A click on a tray item: its action, or its menu, shown by `open`.
    static void TrayItemClick(TrayItem* it, int button, int ox, int oy,
        std::function<void(std::vector<MenuItem>)> open) {
        const std::string service = it->service, path = it->path;
        auto showMenu = [service, path, ox, oy, open]() {
            TrayItem* item = nullptr;
            for (TrayItem* t : gTray.VisibleItems()) if (t->service == service && t->path == path) item = t;
            if (item == nullptr) return;
            if (!gTray.HasMenu(item)) {
                gTray.ContextMenu(item, ox, oy);
                return;
            }
            gTray.FetchMenu(item, [service, path, ox, oy, open](std::vector<MenuItem> items) {
                TrayItem* still = nullptr;
                for (TrayItem* t : gTray.VisibleItems()) if (t->service == service && t->path == path) still = t;
                if (still == nullptr) return;
                if (items.empty()) {
                    gTray.ContextMenu(still, ox, oy);
                    return;
                }
                open(std::move(items));
            });
        };
        if (button == kButtonLeft) {
            if (it->itemIsMenu) showMenu();
            else gTray.Activate(it, ox, oy);
        } else if (button == kButtonMiddle) {
            gTray.SecondaryActivate(it, ox, oy);
        } else if (button == kButtonRight) {
            showMenu();
        }
    }

    // HandleMouseWheel(): volume over the slider, workspace over the switcher,
    // tray items get Scroll().
    void HandleMouseWheel(int step) {
        float lx = fMouseX, ly = fMouseY - DirectionalOffset();
        for (const DockSlot& s : fLayout.slots) {
            HRect hit = s.bounds;
            hit.top = std::min(hit.top, fLayout.plate.top);
            hit.bottom = std::max(hit.bottom, fLayout.plate.bottom);
            if (!hit.Contains(lx, ly)) continue;
            if (s.kind == kSlotVolume) {
                gVolume.SetLevel(gVolume.level + step * 0.02f);
            } else if (s.kind == kSlotWorkspaces) {
                int count = gWorkspaces.Count();
                int next = std::clamp(gWorkspaces.ActiveIndex() - step, 0, count - 1);
                gWorkspaces.Activate(next);
            } else if (s.kind == kSlotTray) {
                for (TrayItem* it : gTray.VisibleItems()) {
                    if (it->rect.Contains(lx, ly)) gTray.Scroll(it, -step * 120);
                }
            }
            RequestRender();
            return;
        }
    }

    // =====================================================================
    // MENUS
    // =====================================================================
    std::vector<MenuItem> LeafMenuItems() {
        std::vector<MenuItem> items;
        MenuItem prefs;
        prefs.label = "Preferences…";
        prefs.iconName = "preferences-system";
        prefs.action = []() { ShowConfigPanel(); };
        items.push_back(prefs);
        items.push_back(MenuItem::Separator());
        MenuItem about;
        about.label = "About hDesktop";
        about.iconName = "help-about";
        about.action = []() { ShowAboutAlert(); };
        items.push_back(about);
        return items;
    }

    std::vector<MenuItem> AppMenuItems(DockApp& app) {
        std::vector<MenuItem> items;
        if (app.waiting) {
            items.push_back(MenuItem::Header(app.displayName));
            MenuItem open;
            open.label = "Open";
            open.iconName = "document-open";
            const std::string id = app.dockId;
            open.action = [this, id]() { for (const auto& a : fApps) if (a.waiting && a.dockId == id) { StartDockedApp(a); break; } };
            items.push_back(open);
            items.push_back(MenuItem::Separator());
            AddIconItems(items, app);
            items.push_back(DockMenuItem(app));
            return items;
        }
        if (app.windows.size() > 1 || !app.windows.empty()) {
            items.push_back(MenuItem::Header(app.displayName));
            for (Toplevel* t : app.windows) {
                MenuItem m;
                m.label = t->title.empty() ? app.displayName : t->title;
                m.check = t->activated ? kRadioOn : kCheckNone;
                uint64_t uid = t->uid;
                m.action = [uid]() {
                    for (Toplevel* w : gToplevels.Windows()) if (w->uid == uid) gToplevels.Activate(w);
                };
                items.push_back(m);
            }
            items.push_back(MenuItem::Separator());
        }
        if (app.tracker) {
            // Tracker's nav menus: hover a folder to walk into it, click it
            // (or a file) to open it.
            auto folder = [](const std::string& label, const std::string& icon, const std::string& path) {
                MenuItem m;
                m.label = label;
                m.iconName = icon;
                m.submenu = [path]() { return BuildNavMenu(path); };
                m.action = [path]() { OpenPath(path); };
                return m;
            };
            items.push_back(folder("/", "drive-harddisk", "/"));
            items.push_back(folder("Home", "user-home", HomeDir()));
            if (app.windows.empty()) {
                items.push_back(MenuItem::Separator());
                AddIconItems(items, app);
                return items;
            }
            items.push_back(MenuItem::Separator());
        } else if (app.entry && app.entry->isFileManager) {
            // Tracker's right-click BNavMenu over the file system.
            MenuItem browse;
            browse.label = "Browse";
            browse.iconName = "folder";
            browse.submenu = []() { return BuildPlacesMenu(); };
            items.push_back(browse);
        }
        if (app.entry) {
            MenuItem launch;
            launch.label = "New Window";
            launch.iconName = "window-new";
            std::string id = app.entry->id;
            launch.action = [id]() { if (AppEntry* e = gApps->ById(id)) LaunchApp(e); };
            items.push_back(launch);
        }
        bool anyVisible = false;
        for (Toplevel* t : app.windows) if (!t->minimized) anyVisible = true;
        MenuItem minimize;
        minimize.label = anyVisible ? "Minimize All" : "Restore All";
        minimize.iconName = anyVisible ? "window-minimize" : "window-restore";
        std::string key = app.key;
        minimize.action = [this, key, anyVisible]() {
            for (auto& a : fApps) {
                if (a.key != key) continue;
                if (anyVisible) for (Toplevel* t : a.windows) gToplevels.Minimize(t);
                else ActivateApp(a);
            }
        };
        items.push_back(minimize);
        MenuItem quit;
        quit.label = app.windows.size() > 1 ? "Close All Windows" : "Close";
        quit.iconName = "window-close";
        quit.action = [this, key]() {
            for (auto& a : fApps) if (a.key == key) for (Toplevel* t : a.windows) gToplevels.Close(t);
        };
        items.push_back(quit);
        items.push_back(MenuItem::Separator());
        AddIconItems(items, app);
        if (!app.tracker) items.push_back(DockMenuItem(app));
        return items;
    }

    // AsyncCpuMenuRunner::_DisplayCPUGraphMenu()
    void OpenCpuMenu(const HRect& b, uint32_t serial) { OpenMenu(b, CpuMenuItems(), serial); }

    std::vector<MenuItem> CpuMenuItems() {
        std::vector<MenuItem> items;

        MenuItem quitApps;
        quitApps.label = "Quit an application";
        quitApps.iconName = "application-exit";
        quitApps.submenu = [this]() { return QuitApplicationItems(); };
        quitApps.noArrow = true;
        items.push_back(quitApps);

        MenuItem memory;
        memory.label = "Memory usage";
        memory.iconName = "memory";
        memory.submenu = []() { return MemoryItems(); };
        memory.liveMs = 500;
        memory.noArrow = true;
        items.push_back(memory);

        MenuItem threads;
        threads.label = "Processes and CPU usage";
        threads.iconName = "utilities-system-monitor";
        auto sampler = std::make_shared<ProcessSampler>();
        sampler->Sample(); // prime the deltas
        threads.submenu = [this, sampler]() { return CpuProcessItems(*sampler); };
        threads.liveMs = 1000;
        threads.noArrow = true;
        items.push_back(threads);

        std::string profile = CurrentPowerProfile();
        if (!profile.empty()) {
            MenuItem power;
            power.label = "Power saving";
            power.check = (profile == "power-saver") ? kCheckOn : kCheckOff;
            bool saving = (profile == "power-saver");
            power.action = [saving]() {
                RunDetached(std::string("powerprofilesctl set ") + (saving ? "balanced" : "power-saver"));
            };
            items.push_back(power);
        }
        return items;
    }

    static bool IsSessionCritical(const std::string& name) {
        static const char* kProtected[] = {
            "systemd", "dbus-daemon", "dbus-broker", "dbus-broker-launch", "pipewire", "pipewire-pulse",
            "wireplumber", "kwin_wayland", "kwin_wayland_wrapper", "Hyprland", "sway", "niri", "labwc",
            "plasmashell", "ksmserver", "kded6", "Xwayland", "xdg-desktop-portal", "gnome-keyring-daemon",
            "kwalletd6", "polkit-kde-authentication-agent-1", "startplasma-wayland", "sddm", "sddm-helper",
            "hdesktop", "hdesktop_linux", "(sd-pam)", "at-spi-bus-launcher", "at-spi2-registryd",
        };
        for (const char* p : kProtected) if (name == p) return true;
        return g_str_has_prefix(name.c_str(), "xdg-desktop-portal") || g_str_has_prefix(name.c_str(), "xdg-");
    }

    std::vector<MenuItem> QuitApplicationItems() {
        ProcessSampler sampler;
        auto procs = sampler.Sample();
        uid_t me = getuid();
        std::map<std::string, std::vector<pid_t>> byName;
        std::map<std::string, std::string> iconFor;
        for (const auto& p : procs) {
            if (p.uid != me || p.exe.empty() || p.pid == getpid()) continue;
            std::string name = AppDatabase::Basename(p.exe);
            if (IsSessionCritical(name) || IsSessionCritical(p.name)) continue;
            byName[name].push_back(p.pid);
            if (!iconFor.count(name)) {
                AppEntry* e = gApps->ResolveExecutable(name);
                iconFor[name] = e ? e->iconName : "application-x-executable";
            }
        }
        std::vector<MenuItem> items;
        for (const auto& kv : byName) {
            MenuItem m;
            m.label = kv.first;
            m.iconName = iconFor[kv.first];
            std::string name = kv.first;
            std::vector<pid_t> pids = kv.second;
            m.action = [name, pids]() {
                ShowAlert("Close Application",
                    "Do you want to close '" + name + "' smoothly?\n\n"
                    "This will send a standard termination request (SIGTERM) to the application.",
                    {"Cancel", "Close App"}, [pids](int choice) {
                        if (choice == 1) for (pid_t p : pids) kill(p, SIGTERM);
                    }, 1);
            };
            items.push_back(m);
        }
        if (items.empty()) {
            MenuItem none;
            none.label = "No applications running";
            none.enabled = false;
            items.push_back(none);
        }
        return items;
    }

    // ProcessController's Memory usage menu: "System resources & caches..", then a row for every process: its icon and name,
    // what it has written to and all the RAM it has, and a bar of the two against the memory in use (written: dark blue, the
    // rest: light blue). The system row's bar is what is cached (dark blue), what else is in use (lavender) and what is free.
    static std::vector<MenuItem> MemoryItems() {
        MemInfo m = MemInfo::Read();
        const long long physical = static_cast<long long>(m.totalKb);
        const long long inUse = physical - static_cast<long long>(m.freeKb);
        const long long cached = static_cast<long long>(m.cachedKb);
        std::vector<MenuItem> items;

        MenuItem system;
        system.label = "System resources & caches\u2026";
        system.iconName = "computer";
        system.memRow = true;
        system.memSystem = true;
        system.memFirstKb = inUse;
        system.memSecondKb = cached;
        if (physical > 0) {
            system.memBarFirst = static_cast<double>(cached) / physical;
            system.memBarSecond = static_cast<double>(inUse) / physical;
        }
        system.action = []() {};
        items.push_back(system);

        struct Row { MenuItem item; long long all; };
        std::vector<Row> rows;
        ProcessSampler sampler;
        for (const auto& p : sampler.Sample()) {
            long long all = 0, written = 0;
            if (!ReadProcessMemory(p.pid, &all, &written)) continue;
            MenuItem row;
            row.label = p.name;
            AppEntry* e = p.exe.empty() ? nullptr : gApps->ResolveExecutable(AppDatabase::Basename(p.exe));
            row.iconName = e ? e->iconName : "application-x-executable";
            row.memRow = true;
            row.memFirstKb = written;
            row.memSecondKb = all;
            if (inUse > 0) {
                row.memBarFirst = static_cast<double>(written) / inUse;
                row.memBarSecond = static_cast<double>(all) / inUse;
            }
            row.action = []() {};
            rows.push_back({row, all});
        }
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.all > b.all; });
        for (const auto& r : rows) items.push_back(r.item);
        return items;
    }

    std::vector<MenuItem> CpuProcessItems(ProcessSampler& sampler) {
        auto procs = sampler.Sample();
        std::sort(procs.begin(), procs.end(), [](const ProcessInfo& a, const ProcessInfo& b) {
            return a.cpuPercent > b.cpuPercent;
        });
        std::vector<MenuItem> items;
        for (const auto& p : procs) {
            MenuItem m;
            m.label = p.name;
            m.barPercent = p.cpuPercent;
            char buf[16];
            snprintf(buf, sizeof(buf), "%3.1f%%", p.cpuPercent);
            m.valueText = buf;
            AppEntry* e = p.exe.empty() ? nullptr : gApps->ResolveExecutable(AppDatabase::Basename(p.exe));
            m.iconName = e ? e->iconName : "application-x-executable";
            pid_t pid = p.pid;
            std::string name = p.name;
            bool mine = (p.uid == getuid());
            // Sampled only once the submenu opens; the first pass primes the CPU deltas
            auto threads = std::make_shared<ThreadSampler>(pid);
            m.submenu = [pid, name, mine, threads]() { return ThreadItems(pid, name, mine, *threads); };
            m.noArrow = true;
            m.liveMs = 1000;
            items.push_back(m);
        }
        return items;
    }

    // Whether this user may raise priorities / touch other users' threads:
    // root or CAP_SYS_NICE. Without it, the kernel only lets a thread's nice
    // value go up (lower priority), down to 20 - RLIMIT_NICE at most.
    static bool HasNiceCapability() {
        if (geteuid() == 0) return true;
        std::string status = ReadFile("/proc/self/status");
        size_t p = status.find("CapEff:");
        if (p == std::string::npos) return false;
        unsigned long long caps = strtoull(status.c_str() + p + 7, nullptr, 16);
        return (caps >> 23) & 1; // CAP_SYS_NICE
    }

    static int LowestNiceAllowed() {
        if (HasNiceCapability()) return -20;
        struct rlimit rl;
        if (getrlimit(RLIMIT_NICE, &rl) != 0) return 20;
        if (rl.rlim_cur == RLIM_INFINITY) return -20;
        return std::clamp(20 - static_cast<int>(rl.rlim_cur), -20, 20);
    }

    // ProcessController's priority submenu, in Linux terms: nice values from
    // 19 (lowest priority) to -20 (highest), the current one selected. Options
    // the kernel would refuse are greyed out rather than failing on click.
    static std::vector<MenuItem> ThreadPriorityItems(pid_t tid, bool mine) {
        std::vector<MenuItem> items;
        errno = 0;
        int current = getpriority(PRIO_PROCESS, static_cast<id_t>(tid));
        if (errno != 0) {
            items.push_back(MenuItem::Header("Thread has exited"));
            return items;
        }
        const bool privileged = HasNiceCapability();
        const bool canChange = mine || privileged;
        const int lowestAllowed = LowestNiceAllowed();
        static const struct { const char* name; int nice; } kLevels[] = {
            {"Lowest priority", 19}, {"Low priority", 10}, {"Below normal priority", 5},
            {"Normal priority", 0}, {"Above normal priority", -5}, {"High priority", -10},
            {"Highest priority", -20},
        };
        bool anyBlocked = false;
        auto add = [&](const std::string& label, int nice) {
            MenuItem m;
            m.label = label + " [nice " + std::to_string(nice) + "]";
            m.check = (nice == current) ? kRadioOn : kRadioOff;
            m.enabled = canChange && (nice >= current || nice >= lowestAllowed);
            if (!m.enabled && nice != current) anyBlocked = true;
            m.action = [tid, nice]() {
                if (setpriority(PRIO_PROCESS, static_cast<id_t>(tid), nice) != 0) {
                    ShowAlert("Couldn't Change Priority",
                        "Setting thread " + std::to_string(tid) + " to nice " + std::to_string(nice) +
                        " failed: " + strerror(errno) + ".", {"OK"}, nullptr, 0);
                }
            };
            items.push_back(m);
        };
        bool named = false;
        for (const auto& level : kLevels) named = named || level.nice == current;
        bool customAdded = named;
        for (const auto& level : kLevels) {
            if (!customAdded && current > level.nice) { // not a named level: show it where it sorts
                add("Custom priority", current);
                customAdded = true;
            }
            add(level.name, level.nice);
        }
        if (!customAdded) add("Custom priority", current);
        if (!canChange) {
            items.push_back(MenuItem::Separator());
            items.push_back(MenuItem::Header("Not your process"));
        } else if (anyBlocked) {
            items.push_back(MenuItem::Separator());
            items.push_back(MenuItem::Header("Raising priority needs root"));
        }
        return items;
    }

    // One process's threads (ProcessController's team submenu): each thread
    // row opens its priority submenu. Single threads can't be killed -- Linux
    // has no way to do that from outside a process, and it would leave the
    // app broken anyway -- so the only kill is the process-level one on top.
    static std::vector<MenuItem> ThreadItems(pid_t pid, const std::string& name, bool mine, ThreadSampler& sampler) {
        std::vector<MenuItem> items;
        MenuItem killItem;
        killItem.label = mine ? "Force Kill \u201c" + name + "\u201d\u2026" : "Force Kill (not your process)";
        killItem.iconName = "process-stop";
        killItem.enabled = mine;
        killItem.action = [pid, name]() {
            ShowAlert("Force Terminate",
                "Are you sure you want to force terminate the process '" + name + "' (PID: " +
                std::to_string(pid) + ")?\n\nUnsaved progress inside this application will be lost.",
                {"Cancel", "Force Kill"}, [pid](int choice) {
                    if (choice == 1) kill(pid, SIGKILL);
                }, 0);
        };
        items.push_back(killItem);
        items.push_back(MenuItem::Separator());

        auto threads = sampler.Sample();
        std::stable_sort(threads.begin(), threads.end(), [](const ThreadInfo& a, const ThreadInfo& b) {
            if (a.cpuPercent != b.cpuPercent) return a.cpuPercent > b.cpuPercent;
            return a.tid < b.tid;
        });
        if (threads.empty()) {
            items.push_back(MenuItem::Header("No threads (process has exited)"));
            return items;
        }
        char header[96];
        snprintf(header, sizeof(header), "Threads: %zu", threads.size());
        items.push_back(MenuItem::Header(header));
        for (const ThreadInfo& t : threads) {
            MenuItem row;
            row.label = t.name + "  (" + std::to_string(t.tid) + ")";
            row.barPercent = t.cpuPercent;
            char buf[16];
            snprintf(buf, sizeof(buf), "%3.1f%%", t.cpuPercent);
            row.valueText = buf;
            pid_t tid = t.tid;
            row.submenu = [tid, mine]() { return ThreadPriorityItems(tid, mine); };
            row.noArrow = true;
            items.push_back(row);
        }
        return items;
    }

    // =====================================================================
    // STATE
    // =====================================================================
    int fWidth = 0, fHeight = 0;
    int fPixelW = 0, fPixelH = 0;
    bool fConfigured = false;
    bool fThemeCleared = false;     // (a theme is on, and the dock has been drawn empty)
    bool fDirty = true;
    guint fRenderIdle = 0;
    wl_callback* fFrameCallback = nullptr;
    wl_egl_window* fEglWindow = nullptr;
    EGLSurface fEglSurface = EGL_NO_SURFACE;
    int fRegionX = -1, fRegionY = -1, fRegionW = -1, fRegionH = -1;
    int fRegionBand = -1, fRegionBandX = 0;

    std::vector<DockApp> fApps;
    AppEntry* fFileManager = nullptr;
    bool fInitialSyncDone = false;
    DockLayout fLayout;

    float fMouseX = -1000, fMouseY = -1000;
    float fLayoutMouseX = -1000, fLayoutMouseY = -1000;
    bool fPointerInside = false;
    bool fHoverActive = false;
    float fZoomBlend = 0.0f;              // 0..1 strength of the hover magnification
    float fZoomApproach = 0.0f;           // how far in the pointer has been since it came (ZoomDepth())
    uint64_t fZoomBlendMs = 0;
    float fZoomPointX = -1000, fZoomPointY = -1000;

    GLTexture fLeafIcon, fTrashIcon, fClockTexture, fCpuTooltip;
    std::string fLastClockString, fCpuTooltipText;
    std::map<std::string, GLTexture> fLabelCache;
    bool fTrashFull = false;
    uint64_t fLastTrashCheck = 0;

    CpuSampler fCpu;
    std::vector<float> fCpuHistory;

    HRect fVolumeRect;
    bool fVolumePressed = false, fVolumeDragging = false;
    float fVolumePressX = 0;

    std::string fEffectKey;
    uint64_t fEffectStart = 0;
    std::map<std::string, uint64_t> fDockStarted;      // when a docked app was started from its icon
    GLuint fBackdropTexture = 0, fMirrorTexture = 0;
    int fBackdropSerial = 0;
    int fScreenW = 1920, fScreenH = 1080;       // the dock's output, in the compositor's units
    std::string fClosingKey;
    uint64_t fCloseStart = 0;

    std::string fHoverKey;
    HRect fHoverRect;
    size_t fHoverWindowCount = 0;
    std::string fHoverLayout;   // see HoverLayout()
    guint fHoverCloseTimer = 0;
    uint64_t fLabelHoverStart = 0;
    std::string fLabelHoverKey;

    AutoHideState fDockState = STATE_VISIBLE;
    float fCurrentY = 0.0f, fTargetY = 0.0f;
    uint64_t fLastAnimTime = 0;
    uint64_t fHideDelayStart = 0;
};

const zwlr_layer_surface_v1_listener DockEngine::kLayerListener = {
    .configure = [](void* data, zwlr_layer_surface_v1*, uint32_t serial, uint32_t w, uint32_t h) {
        static_cast<DockEngine*>(data)->Configure(serial, w, h);
    },
    .closed = [](void*, zwlr_layer_surface_v1*) {
        WarnLog("the compositor closed the dock surface\n");
        QuitApplication();
    },
};

const wl_callback_listener DockEngine::kFrameListener = {
    .done = [](void* data, wl_callback* cb, uint32_t) {
        auto* self = static_cast<DockEngine*>(data);
        wl_callback_destroy(cb);
        self->fFrameCallback = nullptr;
        if (self->fDirty) self->RenderNow();
    },
};

static DockEngine* gDock = nullptr;

#include "linux/xp_theme.h"
#include "linux/eleven_theme.h"
#include "linux/qnx_theme.h"
#include "linux/shell_decor.h"
#include "linux/shell_themes.h"

// =========================================================================
// APP DRAWER (HaikuAppDrawerWindow + DrawerView)
// =========================================================================
// Full-width grid of every installed application (from .desktop files rather
// than /boot/system/apps), favorites first, power buttons in the header. New
// on Linux: type to search, Enter launches the first match.
// A raised pill (or rounded rectangle) lit from the top left, as a premultiplied ARGB32 image in device pixels: a smooth round
// bar worked out from the shape's exact distance to its edge, with a thin darker rim, so the edge is a clean line.
static cairo_surface_t* MakeRaisedPillSurface(int w, int h, double radius, RGBA color, double scale) {
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    uint8_t* data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    const float fw = static_cast<float>(w), fh = static_cast<float>(h), rad = static_cast<float>(radius);
    auto inside = [&](float px, float py) -> float {
        const float hx = fw / 2.0f, hy = fh / 2.0f;
        const float qx = std::fabs(px - hx) - hx + rad, qy = std::fabs(py - hy) - hy + rad;
        const float outside = std::sqrt(std::max(qx, 0.0f) * std::max(qx, 0.0f) + std::max(qy, 0.0f) * std::max(qy, 0.0f));
        return -(std::min(std::max(qx, qy), 0.0f) + outside - rad);
    };
    const float crown = std::max(static_cast<float>(2.0 * scale), std::min(static_cast<float>(6.0 * scale), fh * 0.22f));
    auto height = [&](float px, float py) -> float {
        const float t = std::min(1.0f, std::max(0.0f, inside(px, py)) / crown);
        return crown * std::sqrt(std::max(0.0f, 1.0f - (1.0f - t) * (1.0f - t)));
    };
    const float lx = -0.45f, ly = -0.75f, lz = 0.55f;
    const float ln = std::sqrt(lx * lx + ly * ly + lz * lz);
    const float one = static_cast<float>(scale);
    for (int y = 0; y < h; ++y) {
        uint32_t* row = reinterpret_cast<uint32_t*>(data + y * stride);
        for (int x = 0; x < w; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            const float di = inside(px, py);
            const float cover = std::max(0.0f, std::min(1.0f, 0.5f + di));
            float rs = 0.0f;
            if (cover > 0.0f) {
                const float gx = (height(px + 1.0f, py) - height(px - 1.0f, py)) * 0.5f;
                const float gy = (height(px, py + 1.0f) - height(px, py - 1.0f)) * 0.5f;
                const float nn = std::sqrt(gx * gx + gy * gy + 1.0f);
                rs = ((-gx * lx - gy * ly + lz) / (nn * ln) - lz / ln) * 0.6f;
            }
            float r = static_cast<float>(color.r) * 255.0f, g = static_cast<float>(color.g) * 255.0f,
                b = static_cast<float>(color.b) * 255.0f;
            if (rs > 0.0f) { r += (255.0f - r) * rs; g += (255.0f - g) * rs; b += (255.0f - b) * rs; }
            else if (rs < 0.0f) { r *= 1.0f + rs; g *= 1.0f + rs; b *= 1.0f + rs; }
            const float rim = 1.0f - 0.2f * std::max(0.0f, std::min(1.0f, 1.5f * one - di) / one);
            r = std::min(255.0f, r * rim) * cover; g = std::min(255.0f, g * rim) * cover; b = std::min(255.0f, b * rim) * cover;
            row[x] = (static_cast<uint32_t>(std::lround(cover * 255.0f)) << 24) | (static_cast<uint32_t>(std::lround(r)) << 16)
                | (static_cast<uint32_t>(std::lround(g)) << 8) | static_cast<uint32_t>(std::lround(b));
        }
    }
    cairo_surface_mark_dirty(surface);
    return surface;
}

class AppDrawer : public LayerPanel {
public:
    AppDrawer() {
        Config cfg;
        cfg.layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
        cfg.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                     ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        const bool dockTop = gSettings.dockLocation == kDockLocationTop;
        // 30px gap on the free edge, 170px on the dock's edge, 40px at the sides.
        cfg.marginLeft = cfg.marginRight = 40;
        cfg.marginTop = !ThemedShell() && dockTop ? 170 : 30;
        cfg.marginBottom = ThemedShell() || dockTop ? 30 : 170;
        cfg.keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
        cfg.nameSpace = "hdesktop-drawer";
        RebuildList();
        CreateLayer(cfg);
    }

    ~AppDrawer() override {
        if (fCloseTimer) g_source_remove(fCloseTimer);
        for (auto& entry : fPillCache) cairo_surface_destroy(entry.second);
    }

    void RebuildList() {
        fItems.clear();
        std::set<std::string> seen;
        for (const auto& e : gApps->Entries()) {
            if (!e->show || seen.count(e->id)) continue;
            seen.insert(e->id);
            // (the picture chosen for the program with "Choose Icon...", else its own)
            const auto chosen = gSettings.customIcons.find(e->id);
            fItems.push_back(Item{e->id, e->name, chosen != gSettings.customIcons.end() ? chosen->second : e->iconName});
        }
        std::sort(fItems.begin(), fItems.end(), [](const Item& a, const Item& b) {
            return g_utf8_collate(a.name.c_str(), b.name.c_str()) < 0;
        });
        Redraw();
    }

    // The drawer is a lavender panel (the Selector Color's light tint) with raised pills, as on Haiku: the buttons, the title
    // and the section tabs, and a raised card for the app under the pointer.
    void DrawRaisedPill(cairo_t* cr, double x, double y, double w, double h, double radius, RGBA color) {
        const int dw = std::max(2, static_cast<int>(std::lround(w * scale))), dh = std::max(2, static_cast<int>(std::lround(h * scale)));
        const uint64_t key = (static_cast<uint64_t>(dw & 0xFFF) << 44) | (static_cast<uint64_t>(dh & 0xFFF) << 32)
            | (static_cast<uint64_t>(std::lround(radius * scale) & 0xFF) << 24)
            | (static_cast<uint64_t>(std::lround(color.r * 255)) << 16) | (static_cast<uint64_t>(std::lround(color.g * 255)) << 8)
            | static_cast<uint64_t>(std::lround(color.b * 255));
        auto it = fPillCache.find(key);
        if (it == fPillCache.end())
            it = fPillCache.emplace(key, MakeRaisedPillSurface(dw, dh, radius * scale, color, scale)).first;
        cairo_save(cr);
        cairo_translate(cr, x, y);
        cairo_scale(cr, w / dw, h / dh);
        cairo_set_source_surface(cr, it->second, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
    }

    // Text centred in a rectangle, on whole pixels, with a dark shadow behind it.
    void DrawShadowedText(cairo_t* cr, const std::string& text, const HRect& r, double size, RGBA face) {
        double tw = 0, th = 0;
        MeasureText(text, size, true, &tw, &th);
        const double x = std::floor(r.left + (r.Width() - tw) / 2), y = std::floor(r.top + (r.Height() - th) / 2);
        DrawText(cr, text, x + 1, y + 1, size, true, RGBA{10 / 255.0, 8 / 255.0, 30 / 255.0, 0.75});
        DrawText(cr, text, x, y, size, true, face);
    }

    void DrawGroove(cairo_t* cr, double x0, double x1, double y) {
        const RGBA fill = PillGfx::Fill();
        const RGBA dark = PillGfx::Mix(fill, RGBA{0, 0, 0, 1}, 0.22), light = PillGfx::Mix(fill, RGBA{1, 1, 1, 1}, 0.55);
        cairo_set_source_rgba(cr, dark.r, dark.g, dark.b, 1);
        cairo_rectangle(cr, x0, y, x1 - x0, 1);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, light.r, light.g, light.b, 1);
        cairo_rectangle(cr, x0, y + 1, x1 - x0, 1);
        cairo_fill(cr);
    }

    void DrawHeaderButton(cairo_t* cr, const HRect& r, const char* label, RGBA face) {
        const RGBA fill = PillGfx::Fill(), hot = PillGfx::Hot();
        const bool hovered = r.Contains(fMouseX, fMouseY);
        DrawRaisedPill(cr, r.left, r.top, r.Width(), r.Height(), 16,
            PillGfx::Mix(fill, hot, hovered ? 0.55 : 0.38));
        DrawShadowedText(cr, label, r, 12, face);
    }

    void Paint(cairo_t* cr) override {
        const double w = width, h = height;
        const RGBA fill = PillGfx::Fill(), hot = PillGfx::Hot();
        const RGBA raised = PillGfx::Mix(fill, hot, 0.38), lit = PillGfx::Mix(fill, hot, 0.55);
        const RGBA text = PillGfx::TextOn(fill);
        const RGBA tabColor = PillGfx::Mix(AccentColor(), RGBA{0, 0, 0, 1}, 0.38);

        RoundedRectPath(cr, 0, 0, w, h, 22);
        cairo_set_source_rgba(cr, fill.r, fill.g, fill.b, 1.0 - gSettings.drawerTransparency / 100.0);
        cairo_fill(cr);

        // ---- Header -----------------------------------------------------
        double tw = 0, th = 0;
        MeasureText("hDesktop", 20, true, &tw, &th);
        const HRect titleRect{static_cast<float>((w - (tw + 44)) / 2), 10, static_cast<float>((w + (tw + 44)) / 2), 50};
        DrawRaisedPill(cr, titleRect.left, titleRect.top, titleRect.Width(), titleRect.Height(), 20, raised);
        DrawShadowedText(cr, "hDesktop", titleRect, 20, RGBA{18 / 255.0, 38 / 255.0, 130 / 255.0, 1});

        DrawHeaderButton(cr, PowerOffRect(), "Power off", RGBA{200 / 255.0, 28 / 255.0, 28 / 255.0, 1});
        DrawHeaderButton(cr, LogoutRect(), "Log out", RGBA{40 / 255.0, 44 / 255.0, 70 / 255.0, 1});
        DrawHeaderButton(cr, RebootRect(), "Restart system", RGBA{28 / 255.0, 60 / 255.0, 200 / 255.0, 1});

        // Search field: a sunken pill
        HRect sr = SearchRect();
        RoundedRectPath(cr, sr.left, sr.top, sr.Width(), sr.Height(), 16);
        const RGBA well = PillGfx::Mix(fill, RGBA{0, 0, 0, 1}, 0.12);
        cairo_set_source_rgba(cr, well.r, well.g, well.b, 1);
        cairo_fill_preserve(cr);
        if (fSearch.empty()) {
            const RGBA edge = PillGfx::Mix(fill, RGBA{0, 0, 0, 1}, 0.3);
            cairo_set_source_rgba(cr, edge.r, edge.g, edge.b, 1);
        } else
            SetAccent(cr, 0.9);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
        std::string shown = fSearch.empty() ? "Type to search…" : fSearch;
        RGBA sc = fSearch.empty() ? PillGfx::Mix(text, fill, 0.45) : text;
        double sth = 0;
        MeasureText("Ag", 12, false, nullptr, &sth);
        DrawText(cr, shown, sr.left + 14, sr.top + (sr.Height() - sth) / 2, 12, false, sc, sr.Width() - 28);
        if (!fSearch.empty()) {
            double cw = 0;
            MeasureText(fSearch, 12, false, &cw, nullptr);
            double cx = std::min(sr.left + 14 + cw + 1, static_cast<double>(sr.right) - 14);
            cairo_set_source_rgba(cr, text.r, text.g, text.b, 0.8);
            cairo_rectangle(cr, cx, sr.top + 8, 1, sr.Height() - 16);
            cairo_fill(cr);
        }

        DrawGroove(cr, 20, w - 20, 90);

        // ---- Grid ---------------------------------------------------------
        cairo_save(cr);
        cairo_rectangle(cr, 0, 92, w, h - 97);
        cairo_clip(cr);
        LayoutGrid();
        for (size_t si = 0; si < fSections.size(); ++si) {
            const auto& sec = fSections[si];
            // each tab hangs from the groove above it: the header's, or the one after the favorites
            const double y = (si == 0 ? 93.0 : sec.headerY - 1.0) - fScroll;
            if (y > 60 && y < h) {
                double stw = 0, sth2 = 0;
                MeasureText(sec.title, 12, true, &stw, &sth2);
                DrawRaisedPill(cr, kStartX, y, stw + 24, 22, 8, tabColor);
                DrawText(cr, sec.title, kStartX + 12, y + (22 - sth2) / 2, 12, true, PillGfx::TextOn(tabColor));
            }
            if (sec.dividerY > 0)
                DrawGroove(cr, kStartX, w - kStartX, sec.dividerY - fScroll);
        }
        for (const auto& cell : fCells) {
            double x = cell.rect.left, y = cell.rect.top - fScroll;
            if (y + kItemH < 92 || y > h) continue;
            const Item& item = fItems[cell.item];
            bool hovered = (&cell - fCells.data()) == fHoveredCell;
            if (hovered) DrawRaisedPill(cr, x, y, kItemW, kItemH, 16, lit);
            IconRef icon = CachedIcon(item.icon, static_cast<int>(std::ceil(48 * scale)));
            if (!icon) {
                icon = MakeIconRef(MakePlaceholderIcon(static_cast<int>(std::ceil(48 * scale)), item.name));
            }
            if (icon) {
                double s = 48.0 / cairo_image_surface_get_width(icon.get());
                cairo_save(cr);
                cairo_translate(cr, x + kItemW / 2 - 24, y + 15);
                cairo_scale(cr, s, s);
                cairo_set_source_surface(cr, icon.get(), 0, 0);
                cairo_paint(cr);
                cairo_restore(cr);
            }
            if (!hovered)
                DrawText(cr, item.name, x + 6, y + 77, 11, false, RGBA{1, 1, 1, 0.43}, kItemW - 10, true);
            DrawText(cr, item.name, x + 5, y + 76, 11, false, hovered ? RGBA{15 / 255.0, 12 / 255.0, 40 / 255.0, 1} : text,
                kItemW - 10, true);
        }
        if (fCells.empty()) {
            std::string msg = fSearch.empty() ? "No applications found" : "No matches for “" + fSearch + "”";
            double mw = 0;
            MeasureText(msg, 13, false, &mw, nullptr);
            DrawText(cr, msg, (w - mw) / 2, 140, 13, false, PillGfx::Mix(text, fill, 0.35));
        }
        cairo_restore(cr);

        // Scroll position indicator
        double viewH = h - 97;
        if (fContentHeight > viewH + 1) {
            double barH = std::max(30.0, viewH * viewH / fContentHeight);
            double barY = 92 + (viewH - barH) * (fScroll / (fContentHeight - viewH));
            RoundedRectPath(cr, w - 14, barY, 5, barH, 2.5);
            cairo_set_source_rgba(cr, hot.r, hot.g, hot.b, 0.7);
            cairo_fill(cr);
        }
    }

    void PointerEnter(double x, double y) override {
        fEntered = true;
        CancelClose();
        PointerMotion(x, y);
    }

    void PointerMotion(double x, double y) override {
        fMouseX = x;
        fMouseY = y;
        int hit = CellAt(x, y);
        bool headerHover = PowerOffRect().Contains(x, y) || LogoutRect().Contains(x, y) || RebootRect().Contains(x, y);
        if (hit != fHoveredCell || headerHover != fHeaderHover) {
            fHoveredCell = hit;
            fHeaderHover = headerHover;
            Redraw();
        }
    }

    // Leaving the drawer closes it (unless a context menu from it is open, or
    // the pointer went back to the dock), like the Haiku drawer's 'tick' check.
    void PointerLeave() override {
        fHoveredCell = -1;
        fHeaderHover = false;
        fMouseX = fMouseY = -1;
        Redraw();
        if (fEntered) ScheduleClose();
    }

    void PointerButton(int button, bool pressed, uint32_t serial) override {
        if (!pressed) return;
        double x = gWl.pointerX, y = gWl.pointerY;
        if (button == kButtonLeft && PowerOffRect().Contains(x, y)) {
            RunDetached("systemctl poweroff");
            CloseAppDrawer();
            return;
        }
        if (button == kButtonLeft && LogoutRect().Contains(x, y)) {
            // End this login session. XDG_SESSION_ID is normally the graphical one, but a dock
            // started from a terminal or over SSH carries that shell's session instead; in that
            // case (or with none set) fall back to the user's graphical session.
            RunDetached(R"sh(sid="$XDG_SESSION_ID"; t=$(loginctl show-session "$sid" -p Type --value 2>/dev/null); )sh"
                R"sh(if [ -z "$sid" ] || [ "$t" = tty ] || [ "$t" = unspecified ]; then )sh"
                R"sh(sid=$(loginctl show-user "$(id -u)" -p Display --value); fi; )sh"
                R"sh(loginctl terminate-session "$sid")sh");
            CloseAppDrawer();
            return;
        }
        if (button == kButtonLeft && RebootRect().Contains(x, y)) {
            RunDetached("systemctl reboot");
            CloseAppDrawer();
            return;
        }
        int cell = CellAt(x, y);
        if (cell < 0) return;
        const Item& item = fItems[fCells[cell].item];
        if (button == kButtonLeft) {
            Launch(item.id);
        } else if (button == kButtonRight) {
            std::string id = item.id;
            bool fav = gSettings.favorites.count(id) > 0;
            MenuItem toggle;
            toggle.label = fav ? "Remove Favorite" : "Add Favorite";
            toggle.iconName = fav ? "starred-symbolic" : "non-starred-symbolic";
            toggle.action = [this, id, fav]() {
                if (fav) gSettings.favorites.erase(id);
                else gSettings.favorites.insert(id);
                SaveConfiguration();
                Redraw();
            };
            MenuItem launch;
            launch.label = "Open";
            launch.action = [this, id]() { Launch(id); };
            PopupAnchor a;
            a.x = static_cast<int>(x);
            a.y = static_cast<int>(y);
            a.anchor = XDG_POSITIONER_ANCHOR_TOP_LEFT;
            a.gravity = XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT;
            a.constraints = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y |
                XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y;
            gMenus.Open(layerSurface, a, {launch, toggle}, serial);
        }
    }

    void PointerAxis(double dy) override {
        fScroll -= dy * 30.0 * 2;  // B_MOUSE_WHEEL_CHANGED: 30px per notch (x2 to match wheel step feel)
        ClampScroll();
        PointerMotion(fMouseX, fMouseY);
        Redraw();
    }

    void Key(xkb_keysym_t sym, const std::string& utf8) override {
        if (sym == XKB_KEY_Escape || (sym == XKB_KEY_space && fSearch.empty())) {
            CloseAppDrawer();
            return;
        }
        if (sym == XKB_KEY_BackSpace) {
            if (!fSearch.empty()) {
                const char* start = fSearch.c_str();
                const char* prev = g_utf8_find_prev_char(start, start + fSearch.size());
                fSearch.resize(prev ? prev - start : 0);
            }
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            LayoutGrid();
            if (!fCells.empty()) Launch(fItems[fCells.front().item].id);
            return;
        } else if (sym == XKB_KEY_Page_Down || sym == XKB_KEY_Down) {
            fScroll += (sym == XKB_KEY_Down) ? kItemH : height - 150;
        } else if (sym == XKB_KEY_Page_Up || sym == XKB_KEY_Up) {
            fScroll -= (sym == XKB_KEY_Up) ? kItemH : height - 150;
        } else if (!utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 0x20 && utf8[0] != 0x7f) {
            fSearch += utf8;
            fScroll = 0;
        } else {
            return;
        }
        ClampScroll();
        Redraw();
    }

private:
    struct Item {
        std::string id, name, icon;
    };
    struct Cell {
        size_t item;
        HRect rect;   // content coordinates (before scrolling)
    };
    struct Section {
        std::string title;
        double headerY;
        double dividerY;
        bool favorites;
    };

    static constexpr double kItemW = 100, kItemH = 110, kStartX = 30, kSpacingX = 24, kSpacingY = 20;

    HRect PowerOffRect() const { return HRect{30, 14, 140, 46}; }
    HRect LogoutRect() const { return HRect{152, 14, 262, 46}; }
    HRect RebootRect() const { return HRect{274, 14, 414, 46}; }
    HRect SearchRect() const { return HRect{static_cast<float>(width - 330), 14, static_cast<float>(width - 30), 46}; }
    std::map<uint64_t, cairo_surface_t*> fPillCache;

    bool Matches(const Item& item) const {
        if (fSearch.empty()) return true;
        std::string needle = ToLower(fSearch);
        if (ToLower(item.name).find(needle) != std::string::npos) return true;
        if (ToLower(item.id).find(needle) != std::string::npos) return true;
        AppEntry* e = gApps->ById(item.id);
        if (e && e->info) {
            const char* const* kw = g_desktop_app_info_get_keywords(e->info);
            for (; kw && *kw; ++kw) if (ToLower(*kw).find(needle) != std::string::npos) return true;
            const char* generic = g_desktop_app_info_get_generic_name(e->info);
            if (generic && ToLower(generic).find(needle) != std::string::npos) return true;
        }
        return false;
    }

    void LayoutGrid() {
        fCells.clear();
        fSections.clear();
        int cols = std::max(1, static_cast<int>((width - kStartX * 2) / (kItemW + kSpacingX)));
        double y = 115;
        auto addSection = [&](const std::string& title, bool favorites, const std::vector<size_t>& indices) {
            if (indices.empty()) return;
            Section sec{title, y, -1, favorites};
            y += 25;
            for (size_t i = 0; i < indices.size(); ++i) {
                int c = static_cast<int>(i) % cols, r = static_cast<int>(i) / cols;
                double x = kStartX + c * (kItemW + kSpacingX);
                double cy = y + r * (kItemH + kSpacingY);
                fCells.push_back(Cell{indices[i], HRect{static_cast<float>(x), static_cast<float>(cy),
                    static_cast<float>(x + kItemW), static_cast<float>(cy + kItemH)}});
            }
            int rows = (static_cast<int>(indices.size()) + cols - 1) / cols;
            y += rows * (kItemH + kSpacingY) + 15;
            if (favorites) sec.dividerY = y - 5;
            fSections.push_back(sec);
        };
        std::vector<size_t> favs, rest;
        for (size_t i = 0; i < fItems.size(); ++i) {
            if (!Matches(fItems[i])) continue;
            if (fSearch.empty() && gSettings.favorites.count(fItems[i].id)) favs.push_back(i);
            else rest.push_back(i);
        }
        addSection("Favorites", true, favs);
        addSection(fSearch.empty() ? "Applications" : "Results", false, rest);
        fContentHeight = y + 25 - 95;
    }

    void ClampScroll() {
        LayoutGrid();
        double viewH = height - 100;
        fScroll = std::clamp(fScroll, 0.0, std::max(0.0, fContentHeight - viewH));
    }

    int CellAt(double x, double y) const {
        if (y < 95) return -1;
        for (size_t i = 0; i < fCells.size(); ++i) {
            HRect r = fCells[i].rect;
            r.top -= fScroll;
            r.bottom -= fScroll;
            if (r.Contains(x, y)) return static_cast<int>(i);
        }
        return -1;
    }

    void Launch(const std::string& id) {
        if (AppEntry* e = gApps->ById(id)) LaunchApp(e);
        CloseAppDrawer();
    }

    void ScheduleClose();
    void CancelClose() {
        if (fCloseTimer) g_source_remove(fCloseTimer);
        fCloseTimer = 0;
    }

    std::vector<Item> fItems;
    std::vector<Cell> fCells;
    std::vector<Section> fSections;
    std::string fSearch;
    double fScroll = 0, fContentHeight = 0;
    double fMouseX = -1, fMouseY = -1;
    int fHoveredCell = -1;
    bool fHeaderHover = false;
    bool fEntered = false;
    guint fCloseTimer = 0;
};

static std::unique_ptr<AppDrawer> gDrawer;

static bool AppDrawerOpen() { return gDrawer != nullptr; }

static void CloseAppDrawer() {
    if (!gDrawer) return;
    AppDrawer* raw = gDrawer.release();
    RunLater([raw]() { delete raw; });
    if (gDock) gDock->RequestRender();
}

static void ToggleAppDrawer() {
    if (gDrawer) {
        CloseAppDrawer();
        return;
    }
    gDrawer = std::make_unique<AppDrawer>();
    gDrawer->onClosed = []() { CloseAppDrawer(); };
}

void AppDrawer::ScheduleClose() {
    CancelClose();
    fCloseTimer = g_timeout_add(250, [](gpointer p) -> gboolean {
        auto* self = static_cast<AppDrawer*>(p);
        // Keep it while its own context menu is up or while the pointer is
        // back over the dock (Haiku: "protects the dock area").
        if (gMenus.IsOpen() || gWl.pointerFocus == self || (gDock && gWl.pointerFocus == gDock)) {
            return G_SOURCE_CONTINUE;
        }
        self->fCloseTimer = 0;
        if (gWl.pointerFocus != nullptr && dynamic_cast<PopupMenu*>(gWl.pointerFocus)) return G_SOURCE_REMOVE;
        CloseAppDrawer();
        return G_SOURCE_REMOVE;
    }, this);
}

// =========================================================================
// ALERTS (BAlert)
// =========================================================================
class AlertPanel : public LayerPanel {
public:
    AlertPanel(std::string title, std::string text, std::vector<std::string> buttons,
        std::function<void(int)> onChoice, int defaultButton)
        : fTitle(std::move(title)), fText(std::move(text)), fButtons(std::move(buttons)),
          fOnChoice(std::move(onChoice)), fDefault(defaultButton) {
        if (fButtons.empty()) fButtons.push_back("OK");
        if (fDefault < 0 || fDefault >= static_cast<int>(fButtons.size())) fDefault = fButtons.size() - 1;
        // Measure the wrapped text to size the panel.
        cairo_surface_t* scratch = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
        cairo_t* cr = cairo_create(scratch);
        PangoLayout* layout = MakeLayout(cr, fText, 12, false);
        pango_layout_set_width(layout, (kWidth - 48) * PANGO_SCALE);
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
        int tw, th;
        pango_layout_get_pixel_size(layout, &tw, &th);
        g_object_unref(layout);
        cairo_destroy(cr);
        cairo_surface_destroy(scratch);
        fTextHeight = th;
        Config cfg;
        cfg.width = kWidth;
        cfg.height = static_cast<int>(24 + 24 + 10 + th + 24 + 30 + 20);
        cfg.keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND;
        cfg.nameSpace = "hdesktop-alert";
        CreateLayer(cfg);
    }

    std::function<void()> onDone;

    void Paint(cairo_t* cr) override {
        RoundedRectPath(cr, 0.5, 0.5, width - 1, height - 1, 8);
        cairo_set_source_rgba(cr, 24 / 255.0, 24 / 255.0, 28 / 255.0, 0.98);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 70 / 255.0, 72 / 255.0, 84 / 255.0, 1);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
        DrawText(cr, fTitle, 24, 20, 14, true, RGBA{230 / 255.0, 232 / 255.0, 240 / 255.0, 1});
        PangoLayout* layout = MakeLayout(cr, fText, 12, false);
        pango_layout_set_width(layout, (kWidth - 48) * PANGO_SCALE);
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
        cairo_set_source_rgba(cr, 200 / 255.0, 202 / 255.0, 210 / 255.0, 1);
        cairo_move_to(cr, 24, 52);
        pango_cairo_show_layout(cr, layout);
        g_object_unref(layout);
        for (size_t i = 0; i < fButtons.size(); ++i) {
            HRect r = ButtonRect(i);
            bool hovered = r.Contains(fMouseX, fMouseY);
            bool isDefault = static_cast<int>(i) == fDefault;
            RoundedRectPath(cr, r.left + 0.5, r.top + 0.5, r.Width() - 1, r.Height() - 1, 4);
            if (isDefault) SetAccent(cr, hovered ? 1.0 : 0.85);
            else cairo_set_source_rgba(cr, hovered ? 55 / 255.0 : 40 / 255.0, hovered ? 57 / 255.0 : 42 / 255.0,
                hovered ? 66 / 255.0 : 50 / 255.0, 1);
            cairo_fill(cr);
            double tw, th;
            MeasureText(fButtons[i], 12, isDefault, &tw, &th);
            DrawText(cr, fButtons[i], r.left + (r.Width() - tw) / 2, r.top + (r.Height() - th) / 2, 12, isDefault,
                RGBA{1, 1, 1, 1});
        }
    }

    void PointerMotion(double x, double y) override { fMouseX = x; fMouseY = y; Redraw(); }
    void PointerEnter(double x, double y) override { PointerMotion(x, y); }
    void PointerLeave() override { fMouseX = fMouseY = -1; Redraw(); }

    void PointerButton(int button, bool pressed, uint32_t) override {
        if (pressed || button != kButtonLeft) return;
        for (size_t i = 0; i < fButtons.size(); ++i) {
            if (ButtonRect(i).Contains(gWl.pointerX, gWl.pointerY)) {
                Finish(static_cast<int>(i));
                return;
            }
        }
    }

    void Key(xkb_keysym_t sym, const std::string&) override {
        if (sym == XKB_KEY_Escape) Finish(0);
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) Finish(fDefault);
    }

    void Finish(int choice) {
        if (fFinished) return;
        fFinished = true;
        auto cb = fOnChoice;
        auto done = onDone;
        RunLater([cb, choice]() { if (cb) cb(choice); });
        if (done) done();
    }

private:
    static constexpr int kWidth = 440;

    HRect ButtonRect(size_t i) const {
        float bw = 110, bh = 30, gap = 10;
        float right = width - 24.0f;
        size_t fromRight = fButtons.size() - 1 - i;
        float r = right - fromRight * (bw + gap);
        float bottom = height - 20.0f;
        return HRect{r - bw, bottom - bh, r, bottom};
    }

    std::string fTitle, fText;
    std::vector<std::string> fButtons;
    std::function<void(int)> fOnChoice;
    int fDefault = 0;
    int fTextHeight = 0;
    double fMouseX = -1, fMouseY = -1;
    bool fFinished = false;
};

static std::vector<std::unique_ptr<AlertPanel>> gAlerts;

static void ShowAlert(const std::string& title, const std::string& text, std::vector<std::string> buttons,
    std::function<void(int)> onChoice, int defaultButton) {
    auto alert = std::make_unique<AlertPanel>(title, text, std::move(buttons), std::move(onChoice), defaultButton);
    AlertPanel* raw = alert.get();
    auto remove = [raw]() {
        for (auto it = gAlerts.begin(); it != gAlerts.end(); ++it) {
            if (it->get() == raw) {
                AlertPanel* p = it->release();
                gAlerts.erase(it);
                RunLater([p]() { delete p; });
                return;
            }
        }
    };
    raw->onDone = remove;
    raw->onClosed = remove;
    gAlerts.push_back(std::move(alert));
}

static void ShowAboutAlert() {
    ShowAlert("About hDesktop",
        "hDesktop OpenGL Dock\nMIT License\nVersion " APP_LOCAL_VERSION " (Wayland)\n(c) 2026 ablyss\n\nEnjoy!",
        {"Awesome!"}, nullptr, 0);
}

// =========================================================================
// NOTIFICATION SERVER (org.freedesktop.Notifications)
// =========================================================================
// Haiku has its own notification_server; on Linux the desktop normally
// supplies one (Plasma's systray applet, GNOME Shell, dunst...). When none is
// running, every libnotify client blocks for ~25 s per notification waiting
// for the D-Bus call to time out -- which freezes Electron apps whose main
// thread sends them synchronously. So hDesktop serves the spec itself: toasts
// are layer-shell panels stacked in the top-right corner. If another server
// already owns the name we stay queued for it and take over when it exits.
// Disable with `notifications=false` in the config file.
class ToastPanel : public LayerPanel {
public:
    struct Content {
        std::string app, summary, body;
        std::vector<std::pair<std::string, std::string>> actions; // key, label (excluding "default")
        bool hasDefault = false;
        bool critical = false;
        IconRef icon;
    };

    static constexpr int kWidth = 360;

    ToastPanel(const Content& c, int marginTop) : fContent(c) {
        fMarkup = BodyMarkup(c.body);
        const int textLeft = c.icon ? kPad + kIcon + 10 : kPad;
        fTextWidth = kWidth - textLeft - kPad;
        int bodyH = 0;
        if (!fMarkup.empty()) {
            cairo_surface_t* scratch = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
            cairo_t* cr = cairo_create(scratch);
            PangoLayout* l = BodyLayout(cr);
            int w;
            pango_layout_get_pixel_size(l, &w, &bodyH);
            g_object_unref(l);
            cairo_destroy(cr);
            cairo_surface_destroy(scratch);
        }
        int textH = 18 + (bodyH > 0 ? 4 + bodyH : 0);
        int h = kPad + std::max(textH, c.icon ? kIcon : 0);
        if (!c.actions.empty()) h += 8 + kButtonH;
        h += kPad;
        Config cfg;
        cfg.layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
        cfg.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        cfg.width = kWidth;
        cfg.height = h;
        cfg.marginTop = marginTop;
        cfg.marginRight = 12;
        cfg.keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
        cfg.nameSpace = "hdesktop-notification";
        CreateLayer(cfg);
        fHeight = h;
    }

    int Height() const { return fHeight; }

    void SetTop(int marginTop) {
        if (!layerSurface) return;
        zwlr_layer_surface_v1_set_margin(layerSurface, marginTop, 12, 0, 0);
        wl_surface_commit(surface);
    }

    // Called with (action key or "" for plain dismissal, user clicked).
    std::function<void(const std::string&)> onClick;

    void Paint(cairo_t* cr) override {
        RoundedRectPath(cr, 0.5, 0.5, width - 1, height - 1, 8);
        cairo_set_source_rgba(cr, 24 / 255.0, 24 / 255.0, 28 / 255.0, 0.96);
        cairo_fill_preserve(cr);
        if (fContent.critical) cairo_set_source_rgba(cr, 220 / 255.0, 80 / 255.0, 70 / 255.0, 1);
        else cairo_set_source_rgba(cr, 70 / 255.0, 72 / 255.0, 84 / 255.0, 1);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);

        const int textLeft = fContent.icon ? kPad + kIcon + 10 : kPad;
        if (fContent.icon) {
            cairo_surface_t* ic = fContent.icon.get();
            int iw = cairo_image_surface_get_width(ic), ih = cairo_image_surface_get_height(ic);
            if (iw > 0 && ih > 0) {
                cairo_save(cr);
                double sc = static_cast<double>(kIcon) / std::max(iw, ih);
                cairo_translate(cr, kPad + (kIcon - iw * sc) / 2, kPad + (kIcon - ih * sc) / 2);
                cairo_scale(cr, sc, sc);
                cairo_set_source_surface(cr, ic, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
                cairo_paint(cr);
                cairo_restore(cr);
            }
        }
        std::string title = fContent.summary.empty() ? fContent.app : fContent.summary;
        DrawText(cr, title, textLeft, kPad, 13, true, RGBA{230 / 255.0, 232 / 255.0, 240 / 255.0, 1}, fTextWidth);
        if (!fMarkup.empty()) {
            PangoLayout* l = BodyLayout(cr);
            cairo_set_source_rgba(cr, 200 / 255.0, 202 / 255.0, 210 / 255.0, 1);
            cairo_move_to(cr, textLeft, kPad + 22);
            pango_cairo_show_layout(cr, l);
            g_object_unref(l);
        }
        for (size_t i = 0; i < fContent.actions.size(); ++i) {
            HRect r = ButtonRect(i);
            bool hovered = r.Contains(fMouseX, fMouseY);
            RoundedRectPath(cr, r.left + 0.5, r.top + 0.5, r.Width() - 1, r.Height() - 1, 4);
            cairo_set_source_rgba(cr, hovered ? 70 / 255.0 : 48 / 255.0, hovered ? 110 / 255.0 : 52 / 255.0,
                hovered ? 200 / 255.0 : 62 / 255.0, 1);
            cairo_fill(cr);
            DrawText(cr, fContent.actions[i].second, r.left + 4, r.top + 5, 11, false, RGBA{1, 1, 1, 1},
                r.Width() - 8, true);
        }
    }

    void PointerMotion(double x, double y) override { fMouseX = x; fMouseY = y; Redraw(); }
    void PointerEnter(double x, double y) override { PointerMotion(x, y); }
    void PointerLeave() override { fMouseX = fMouseY = -1; Redraw(); }

    void PointerButton(int button, bool pressed, uint32_t) override {
        if (pressed || !onClick) return;
        if (button == kButtonRight) { onClick(""); return; }
        if (button != kButtonLeft) return;
        for (size_t i = 0; i < fContent.actions.size(); ++i) {
            if (ButtonRect(i).Contains(gWl.pointerX, gWl.pointerY)) { onClick(fContent.actions[i].first); return; }
        }
        onClick(fContent.hasDefault ? "default" : "");
    }

private:
    static constexpr int kPad = 12, kIcon = 40, kButtonH = 24;

    // The spec's body markup is a small HTML subset; Pango's parser accepts
    // <b> <i> <u>, and anything it rejects (<a>, <img>, stray '&') is shown as
    // plain text instead.
    static std::string BodyMarkup(const std::string& body) {
        if (body.empty()) return std::string();
        std::string md = body;
        // Pango understands <b>/<i>/<u> but not <br> or <a>; flatten those.
        for (size_t pos; (pos = md.find("<br>")) != std::string::npos;) md.replace(pos, 4, "\n");
        for (size_t pos; (pos = md.find("<br/>")) != std::string::npos;) md.replace(pos, 5, "\n");
        GError* err = nullptr;
        if (pango_parse_markup(md.c_str(), -1, 0, nullptr, nullptr, nullptr, &err)) return md;
        g_clear_error(&err);
        char* esc = g_markup_escape_text(body.c_str(), -1);
        std::string out = esc;
        g_free(esc);
        return out;
    }

    PangoLayout* BodyLayout(cairo_t* cr) const {
        PangoLayout* l = MakeLayout(cr, std::string(), 12, false);
        pango_layout_set_markup(l, fMarkup.c_str(), -1);
        pango_layout_set_width(l, fTextWidth * PANGO_SCALE);
        pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
        pango_layout_set_height(l, -4); // at most four lines
        return l;
    }

    HRect ButtonRect(size_t i) const {
        const float gap = 6;
        size_t n = fContent.actions.size();
        float bw = (width - 2.0f * kPad - gap * (n - 1)) / n;
        if (bw > 110) bw = 110;
        float left = kPad + i * (bw + gap);
        float bottom = height - static_cast<float>(kPad);
        return HRect{left, bottom - kButtonH, left + bw, bottom};
    }

    Content fContent;
    std::string fMarkup;
    int fTextWidth = 0;
    int fHeight = 0;
    double fMouseX = -1, fMouseY = -1;
};

static const char* kNotificationsXml =
    "<node>"
    " <interface name='org.freedesktop.Notifications'>"
    "  <method name='GetCapabilities'><arg type='as' direction='out'/></method>"
    "  <method name='Notify'>"
    "   <arg type='s' name='app_name' direction='in'/>"
    "   <arg type='u' name='replaces_id' direction='in'/>"
    "   <arg type='s' name='app_icon' direction='in'/>"
    "   <arg type='s' name='summary' direction='in'/>"
    "   <arg type='s' name='body' direction='in'/>"
    "   <arg type='as' name='actions' direction='in'/>"
    "   <arg type='a{sv}' name='hints' direction='in'/>"
    "   <arg type='i' name='expire_timeout' direction='in'/>"
    "   <arg type='u' name='id' direction='out'/>"
    "  </method>"
    "  <method name='CloseNotification'><arg type='u' direction='in'/></method>"
    "  <method name='GetServerInformation'>"
    "   <arg type='s' direction='out'/><arg type='s' direction='out'/>"
    "   <arg type='s' direction='out'/><arg type='s' direction='out'/>"
    "  </method>"
    "  <signal name='NotificationClosed'><arg type='u'/><arg type='u'/></signal>"
    "  <signal name='ActionInvoked'><arg type='u'/><arg type='s'/></signal>"
    " </interface>"
    "</node>";

class NotificationServer {
public:
    void Init() {
        GError* err = nullptr;
        fBus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
        if (fBus == nullptr) {
            WarnLog("no D-Bus session bus, notification server disabled: %s\n", err ? err->message : "?");
            g_clear_error(&err);
            return;
        }
        GDBusNodeInfo* node = g_dbus_node_info_new_for_xml(kNotificationsXml, nullptr);
        static const GDBusInterfaceVTable vtable = {
            .method_call = &MethodCall,
            .get_property = nullptr,
            .set_property = nullptr,
            .padding = {nullptr},
        };
        fRegistration = g_dbus_connection_register_object(fBus, "/org/freedesktop/Notifications",
            node->interfaces[0], &vtable, this, nullptr, nullptr);
        g_dbus_node_info_unref(node);
        // Allow replacement so a real desktop's server can take over; don't
        // request replacement so we never steal the name from one.
        fNameOwner = g_bus_own_name_on_connection(fBus, "org.freedesktop.Notifications",
            G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT,
            [](GDBusConnection*, const char*, gpointer) { DebugLog("notifications: serving org.freedesktop.Notifications\n"); },
            [](GDBusConnection*, const char*, gpointer) { DebugLog("notifications: another server owns the name, queued\n"); },
            nullptr, nullptr);
    }

    // Settings toggle: start/stop serving without restarting the dock.
    void SetEnabled(bool on) {
        if (on && fNameOwner == 0) Init();
        else if (!on && fNameOwner != 0) Shutdown();
    }

    void Shutdown() {
        for (auto& n : fToasts) if (n->timer) g_source_remove(n->timer);
        fToasts.clear();
        if (fBus && fRegistration) g_dbus_connection_unregister_object(fBus, fRegistration);
        if (fNameOwner) g_bus_unown_name(fNameOwner);
        fRegistration = 0;
        fNameOwner = 0;
    }

private:
    struct Toast {
        uint32_t id = 0;
        std::unique_ptr<ToastPanel> panel;
        guint timer = 0;
    };

    static constexpr size_t kMaxVisible = 5;
    static constexpr int kGap = 8, kTopMargin = 12;

    static void MethodCall(GDBusConnection*, const char*, const char*, const char*, const char* method,
        GVariant* params, GDBusMethodInvocation* inv, gpointer data) {
        auto* self = static_cast<NotificationServer*>(data);
        if (strcmp(method, "GetCapabilities") == 0) {
            const char* caps[] = {"body", "body-markup", "actions", "icon-static", nullptr};
            g_dbus_method_invocation_return_value(inv, g_variant_new("(^as)", caps));
        } else if (strcmp(method, "GetServerInformation") == 0) {
            g_dbus_method_invocation_return_value(inv,
                g_variant_new("(ssss)", "hdesktop", "hDesktop", APP_LOCAL_VERSION, "1.2"));
        } else if (strcmp(method, "CloseNotification") == 0) {
            uint32_t id;
            g_variant_get(params, "(u)", &id);
            self->Close(id, 3);
            g_dbus_method_invocation_return_value(inv, nullptr);
        } else if (strcmp(method, "Notify") == 0) {
            uint32_t id = self->Notify(params);
            g_dbus_method_invocation_return_value(inv, g_variant_new("(u)", id));
        } else {
            g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", method);
        }
    }

    static IconRef IconFromImageData(GVariant* v) {
        int w, h, stride, bps, ch;
        gboolean alpha;
        GVariant* bytes = nullptr;
        g_variant_get(v, "(iiibii@ay)", &w, &h, &stride, &alpha, &bps, &ch, &bytes);
        IconRef out;
        gsize len = 0;
        const uint8_t* src = static_cast<const uint8_t*>(g_variant_get_fixed_array(bytes, &len, 1));
        if (w > 0 && h > 0 && w <= 512 && h <= 512 && bps == 8 && ch >= 3 && stride >= w * ch
            && len >= static_cast<gsize>(stride) * (h - 1) + static_cast<gsize>(w) * ch) {
            cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
            uint8_t* dst = cairo_image_surface_get_data(s);
            int dstStride = cairo_image_surface_get_stride(s);
            cairo_surface_flush(s);
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const uint8_t* p = src + static_cast<size_t>(y) * stride + static_cast<size_t>(x) * ch;
                    uint32_t a = (alpha && ch >= 4) ? p[3] : 255;
                    uint32_t px = (a << 24) | ((p[0] * a / 255) << 16) | ((p[1] * a / 255) << 8) | (p[2] * a / 255);
                    memcpy(dst + static_cast<size_t>(y) * dstStride + static_cast<size_t>(x) * 4, &px, 4);
                }
            }
            cairo_surface_mark_dirty(s);
            out = MakeIconRef(s);
        }
        g_variant_unref(bytes);
        return out;
    }

    static IconRef ResolveIcon(const std::string& appIcon, GVariant* hints, const std::string& appName) {
        for (const char* key : {"image-data", "image_data", "icon_data"}) {
            GVariant* v = g_variant_lookup_value(hints, key, G_VARIANT_TYPE("(iiibiiay)"));
            if (v) {
                IconRef ic = IconFromImageData(v);
                g_variant_unref(v);
                if (ic) return ic;
            }
        }
        std::vector<std::string> names;
        for (const char* key : {"image-path", "image_path"}) {
            const char* s = nullptr;
            if (g_variant_lookup(hints, key, "&s", &s) && s && *s) names.push_back(s);
        }
        if (!appIcon.empty()) names.push_back(appIcon);
        const char* entry = nullptr;
        if (g_variant_lookup(hints, "desktop-entry", "&s", &entry) && entry && *entry) names.push_back(entry);
        if (!appName.empty()) names.push_back(ToLower(appName));
        for (std::string n : names) {
            if (n.compare(0, 7, "file://") == 0) n = n.substr(7);
            IconRef ic = CachedIcon(n, ToastPxIcon());
            if (ic) return ic;
        }
        return nullptr;
    }

    static int ToastPxIcon() { return 80; } // 40 logical, rendered at 2x so HiDPI stays sharp

    uint32_t Notify(GVariant* params) {
        const char *app, *icon, *summary, *body;
        uint32_t replaces;
        GVariantIter* actionIter;
        GVariant* hints;
        int32_t expire;
        g_variant_get(params, "(&su&s&s&sas@a{sv}i)", &app, &replaces, &icon, &summary, &body, &actionIter, &hints,
            &expire);

        ToastPanel::Content c;
        c.app = app;
        c.summary = summary;
        c.body = body;
        const char *key, *label;
        while (g_variant_iter_next(actionIter, "&s", &key) && g_variant_iter_next(actionIter, "&s", &label)) {
            if (strcmp(key, "default") == 0) c.hasDefault = true;
            else if (c.actions.size() < 3) c.actions.emplace_back(key, label);
        }
        g_variant_iter_free(actionIter);
        uint8_t urgency = 1;
        g_variant_lookup(hints, "urgency", "y", &urgency);
        c.critical = urgency >= 2;
        c.icon = ResolveIcon(icon, hints, app);

        // transient/resident hints don't matter without a notification center.
        int timeoutMs = expire < 0 ? 6000 : expire;
        if (c.critical && expire < 0) timeoutMs = 0; // critical sticks until dismissed
        g_variant_unref(hints);

        uint32_t id = replaces;
        size_t slot = fToasts.size();
        if (replaces != 0) {
            for (size_t i = 0; i < fToasts.size(); ++i) {
                if (fToasts[i]->id == replaces) { slot = i; break; }
            }
        }
        if (slot < fToasts.size()) {
            DisposeToast(*fToasts[slot]);
        } else {
            id = fNextId++;
            if (fNextId == 0) fNextId = 1;
            fToasts.push_back(std::make_unique<Toast>());
            fToasts.back()->id = id;
            slot = fToasts.size() - 1;
            while (fToasts.size() > kMaxVisible) {
                uint32_t oldest = fToasts.front()->id;
                Close(oldest, 1);
                slot = fToasts.size() - 1;
            }
        }
        Toast* t = fToasts[slot].get();
        t->panel = std::make_unique<ToastPanel>(c, TopFor(slot));
        t->panel->onClick = [this, id](const std::string& action) {
            RunLater([this, id, action]() {
                if (!action.empty()) {
                    g_dbus_connection_emit_signal(fBus, nullptr, "/org/freedesktop/Notifications",
                        "org.freedesktop.Notifications", "ActionInvoked", g_variant_new("(us)", id, action.c_str()), nullptr);
                }
                Close(id, 2);
            });
        };
        t->panel->onClosed = [this, id]() { RunLater([this, id]() { Close(id, 2); }); };
        if (timeoutMs > 0) {
            t->timer = g_timeout_add_full(G_PRIORITY_DEFAULT, timeoutMs, [](gpointer p) -> gboolean {
                auto* arg = static_cast<std::pair<NotificationServer*, uint32_t>*>(p);
                arg->first->ExpireTimer(arg->second);
                return G_SOURCE_REMOVE;
            }, new std::pair<NotificationServer*, uint32_t>(this, id),
            [](gpointer p) { delete static_cast<std::pair<NotificationServer*, uint32_t>*>(p); });
        }
        Layout();
        return id;
    }

    // The timer source is removed when it fires; clear the stored id before closing.
    void ExpireTimer(uint32_t id) {
        for (auto& t : fToasts) if (t->id == id) t->timer = 0;
        Close(id, 1);
    }

    int TopFor(size_t slot) const {
        int top = kTopMargin;
        for (size_t i = 0; i < slot && i < fToasts.size(); ++i) {
            if (fToasts[i]->panel) top += fToasts[i]->panel->Height() + kGap;
        }
        return top;
    }

    void Layout() {
        int top = kTopMargin;
        for (auto& t : fToasts) {
            if (!t->panel) continue;
            t->panel->SetTop(top);
            top += t->panel->Height() + kGap;
        }
    }

    void DisposeToast(Toast& t) {
        if (t.timer) { g_source_remove(t.timer); t.timer = 0; }
        if (t.panel) {
            ToastPanel* p = t.panel.release();
            p->onClick = nullptr;
            p->onClosed = nullptr;
            RunLater([p]() { delete p; });
        }
    }

    void Close(uint32_t id, uint32_t reason) {
        for (auto it = fToasts.begin(); it != fToasts.end(); ++it) {
            if ((*it)->id != id) continue;
            DisposeToast(**it);
            fToasts.erase(it);
            if (fBus) {
                g_dbus_connection_emit_signal(fBus, nullptr, "/org/freedesktop/Notifications",
                    "org.freedesktop.Notifications", "NotificationClosed", g_variant_new("(uu)", id, reason), nullptr);
            }
            Layout();
            return;
        }
    }

    GDBusConnection* fBus = nullptr;
    guint fRegistration = 0;
    guint fNameOwner = 0;
    uint32_t fNextId = 1;
    std::vector<std::unique_ptr<Toast>> fToasts;
};

static NotificationServer gNotifications;

// =========================================================================
// DOCK COLOR PICKER (Linux only)
// =========================================================================
// Opened from the settings panel's "Adjust Dock Color" swatch: a
// saturation/brightness square with a hue strip, a row of presets (Haiku's
// panel grey first) and a new/current preview. The dock follows the color
// live while picking; Cancel (or Escape, or clicking outside) puts the old
// color back, Apply keeps it. It's a grabbing popup of the settings panel,
// so it always stacks above it and gets the keyboard.
static void RedrawConfigPanel();

class ColorPanel : public PopupSurface {
public:
    // Edits the RGB triple at `target` live; `title` heads the panel and `defaults`
    // is what the Default button restores.
    ColorPanel(zwlr_layer_surface_v1* parent, int parentWidth, int parentHeight, int* target, const char* title,
        const int* defaults)
        : fTarget(target), fTitle(title) {
        for (int i = 0; i < 3; ++i) { fDefault[i] = defaults[i]; fOriginal[i] = fTarget[i]; }
        RgbToHsv(fOriginal, fH, fS, fV);
        PopupAnchor a; // centered over the settings panel
        a.x = 0;
        a.y = 0;
        a.w = parentWidth;
        a.h = parentHeight;
        a.anchor = XDG_POSITIONER_ANCHOR_NONE;
        a.gravity = XDG_POSITIONER_GRAVITY_NONE;
        a.constraints = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y;
        CreatePopup(parent, nullptr, a, kWidth, kHeight, gWl.lastInputSerial);
    }

    std::function<void()> onDone;

    void Paint(cairo_t* cr) override {
        const RGBA text{220 / 255.0, 225 / 255.0, 235 / 255.0, 1};
        const RGBA dim{150 / 255.0, 155 / 255.0, 168 / 255.0, 1};
        RoundedRectPath(cr, 0.5, 0.5, width - 1, height - 1, 8);
        cairo_set_source_rgba(cr, 24 / 255.0, 24 / 255.0, 28 / 255.0, 0.98);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 70 / 255.0, 72 / 255.0, 84 / 255.0, 1);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
        DrawText(cr, fTitle, 24, 18, 14, true, RGBA{230 / 255.0, 232 / 255.0, 240 / 255.0, 1});

        // Saturation (left to right) / brightness (bottom to top) square
        int hue[3];
        HsvToRgb(fH, 1, 1, hue);
        cairo_rectangle(cr, kSV.left, kSV.top, kSV.Width(), kSV.Height());
        cairo_set_source_rgb(cr, hue[0] / 255.0, hue[1] / 255.0, hue[2] / 255.0);
        cairo_fill(cr);
        cairo_pattern_t* white = cairo_pattern_create_linear(kSV.left, 0, kSV.right, 0);
        cairo_pattern_add_color_stop_rgba(white, 0, 1, 1, 1, 1);
        cairo_pattern_add_color_stop_rgba(white, 1, 1, 1, 1, 0);
        cairo_rectangle(cr, kSV.left, kSV.top, kSV.Width(), kSV.Height());
        cairo_set_source(cr, white);
        cairo_fill(cr);
        cairo_pattern_destroy(white);
        cairo_pattern_t* black = cairo_pattern_create_linear(0, kSV.top, 0, kSV.bottom);
        cairo_pattern_add_color_stop_rgba(black, 0, 0, 0, 0, 0);
        cairo_pattern_add_color_stop_rgba(black, 1, 0, 0, 0, 1);
        cairo_rectangle(cr, kSV.left, kSV.top, kSV.Width(), kSV.Height());
        cairo_set_source(cr, black);
        cairo_fill(cr);
        cairo_pattern_destroy(black);
        StrokeFrame(cr, kSV);
        double mx = kSV.left + fS * kSV.Width(), my = kSV.top + (1 - fV) * kSV.Height();
        cairo_arc(cr, mx, my, 6, 0, 2 * M_PI);
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_set_line_width(cr, 3);
        cairo_stroke_preserve(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);
        cairo_set_line_width(cr, 1);

        // Hue strip
        cairo_pattern_t* hues = cairo_pattern_create_linear(0, kHue.top, 0, kHue.bottom);
        for (int i = 0; i <= 6; ++i) {
            int c[3];
            HsvToRgb(i / 6.0, 1, 1, c);
            cairo_pattern_add_color_stop_rgb(hues, i / 6.0, c[0] / 255.0, c[1] / 255.0, c[2] / 255.0);
        }
        cairo_rectangle(cr, kHue.left, kHue.top, kHue.Width(), kHue.Height());
        cairo_set_source(cr, hues);
        cairo_fill(cr);
        cairo_pattern_destroy(hues);
        StrokeFrame(cr, kHue);
        double hy = kHue.top + fH * kHue.Height();
        cairo_rectangle(cr, kHue.left - 3, hy - 3, kHue.Width() + 6, 6);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_stroke(cr);

        // New / current preview and hex value
        DrawText(cr, "New", kNew.left, kNew.top - 18, 11, false, dim);
        FillSwatch(cr, kNew, fTarget);
        DrawText(cr, "Current", kOld.left, kOld.top - 18, 11, false, dim);
        FillSwatch(cr, kOld, fOriginal);
        char hex[8];
        snprintf(hex, sizeof(hex), "#%02X%02X%02X", fTarget[0], fTarget[1], fTarget[2]);
        DrawText(cr, hex, kNew.left, kOld.bottom + 8, 12, true, text);

        // Presets
        DrawText(cr, "Presets", kSV.left, kPresetTop - 20, 12, true, text);
        for (size_t i = 0; i < kPresetCount; ++i) {
            HRect r = PresetRect(i);
            FillSwatch(cr, r, kPresets[i]);
            bool current = true;
            for (int k = 0; k < 3; ++k) current = current && kPresets[i][k] == fTarget[k];
            if (current || r.Contains(fMouseX, fMouseY)) {
                RoundedRectPath(cr, r.left - 2.5, r.top - 2.5, r.Width() + 5, r.Height() + 5, 4);
                { RGBA ring = AccentLight(); cairo_set_source_rgba(cr, ring.r, ring.g, ring.b, current ? 1.0 : 0.6); }
                cairo_set_line_width(cr, 2);
                cairo_stroke(cr);
                cairo_set_line_width(cr, 1);
            }
        }

        for (int i = 0; i < 3; ++i) {
            HRect r = ButtonRect(i);
            bool hovered = r.Contains(fMouseX, fMouseY);
            bool primary = (i == kApply);
            RoundedRectPath(cr, r.left + 0.5, r.top + 0.5, r.Width() - 1, r.Height() - 1, 4);
            if (primary) SetAccent(cr, hovered ? 1.0 : 0.85);
            else cairo_set_source_rgba(cr, hovered ? 55 / 255.0 : 40 / 255.0, hovered ? 57 / 255.0 : 42 / 255.0,
                hovered ? 66 / 255.0 : 50 / 255.0, 1);
            cairo_fill(cr);
            static const char* const kLabels[] = {"Default", "Cancel", "Apply"};
            double tw, th;
            MeasureText(kLabels[i], 12, primary, &tw, &th);
            DrawText(cr, kLabels[i], r.left + (r.Width() - tw) / 2, r.top + (r.Height() - th) / 2, 12, primary,
                primary ? AccentTextColor() : RGBA{1, 1, 1, 1});
        }
    }

    void PointerEnter(double x, double y) override { PointerMotion(x, y); }
    void PointerLeave() override { fMouseX = fMouseY = -1; Redraw(); }

    void PointerMotion(double x, double y) override {
        fMouseX = x;
        fMouseY = y;
        if (fDrag != kDragNone) DragTo(x, y);
        Redraw();
    }

    void PointerButton(int button, bool pressed, uint32_t) override {
        if (button != kButtonLeft) return;
        double x = gWl.pointerX, y = gWl.pointerY;
        if (pressed) {
            if (Grow(kSV, 4).Contains(x, y)) fDrag = kDragSV;
            else if (Grow(kHue, 4).Contains(x, y)) fDrag = kDragHue;
            if (fDrag != kDragNone) {
                DragTo(x, y);
                return;
            }
            for (size_t i = 0; i < kPresetCount; ++i) {
                if (PresetRect(i).Contains(x, y)) {
                    SetRgb(kPresets[i]);
                    return;
                }
            }
            return;
        }
        if (fDrag != kDragNone) {
            fDrag = kDragNone;
            return;
        }
        if (ButtonRect(kDefault).Contains(x, y)) SetRgb(fDefault);
        else if (ButtonRect(kCancel).Contains(x, y)) Cancel();
        else if (ButtonRect(kApply).Contains(x, y)) Apply();
    }

    void Key(xkb_keysym_t sym, const std::string&) override {
        if (sym == XKB_KEY_Escape) Cancel();
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) Apply();
    }

    void Apply() {
        SaveConfiguration();
        Finish();
    }

    void Cancel() {
        if (fFinished) return;
        for (int i = 0; i < 3; ++i) fTarget[i] = fOriginal[i];
        Changed();
        Finish();
    }

private:
    static constexpr int kWidth = 440;
    static constexpr int kHeight = 384;
    enum { kDefault = 0, kCancel = 1, kApply = 2 };
    enum { kDragNone, kDragSV, kDragHue };
    static constexpr HRect kSV{24, 52, 264, 212};
    static constexpr HRect kHue{280, 52, 302, 212};
    static constexpr HRect kNew{322, 70, 416, 118};
    static constexpr HRect kOld{322, 146, 416, 194};
    static constexpr float kPresetTop = 250;
    static constexpr size_t kPresetCount = 20;
    static constexpr int kPresets[kPresetCount][3] = {
        {216, 216, 216}, {245, 245, 245}, {190, 195, 205}, {140, 142, 150}, {90, 95, 110},
        {48, 50, 58}, {28, 28, 32}, {0, 0, 0}, {255, 203, 0}, {240, 140, 40},
        {200, 60, 60}, {220, 110, 160}, {130, 80, 190}, {70, 80, 170}, {60, 120, 210},
        {110, 170, 230}, {40, 150, 150}, {70, 160, 90}, {130, 140, 60}, {140, 95, 60},
    };

    static HRect Grow(const HRect& r, float d) { return HRect{r.left - d, r.top - d, r.right + d, r.bottom + d}; }

    static HRect PresetRect(size_t i) {
        const float w = 32, h = 24, gap = 8;
        float x = 24 + (i % 10) * (w + gap);
        float y = kPresetTop + (i / 10) * (h + gap);
        return HRect{x, y, x + w, y + h};
    }

    HRect ButtonRect(int i) const {
        float bw = 100, bh = 30, bottom = height - 20.0f;
        if (i == kDefault) return HRect{24, bottom - bh, 24 + bw, bottom};
        float right = width - 24.0f - (i == kCancel ? bw + 10 : 0);
        return HRect{right - bw, bottom - bh, right, bottom};
    }

    static void StrokeFrame(cairo_t* cr, const HRect& r) {
        cairo_rectangle(cr, r.left - 0.5, r.top - 0.5, r.Width() + 1, r.Height() + 1);
        cairo_set_source_rgba(cr, 90 / 255.0, 92 / 255.0, 104 / 255.0, 1);
        cairo_stroke(cr);
    }

    static void FillSwatch(cairo_t* cr, const HRect& r, const int* c) {
        RoundedRectPath(cr, r.left + 0.5, r.top + 0.5, r.Width() - 1, r.Height() - 1, 3);
        cairo_set_source_rgb(cr, c[0] / 255.0, c[1] / 255.0, c[2] / 255.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 110 / 255.0, 115 / 255.0, 130 / 255.0, 1);
        cairo_stroke(cr);
    }

    void DragTo(double x, double y) {
        if (fDrag == kDragSV) {
            fS = std::clamp((x - kSV.left) / kSV.Width(), 0.0, 1.0);
            fV = 1.0 - std::clamp((y - kSV.top) / kSV.Height(), 0.0, 1.0);
        } else if (fDrag == kDragHue) {
            fH = std::clamp((y - kHue.top) / kHue.Height(), 0.0, 1.0);
        }
        HsvToRgb(fH, fS, fV, fTarget);
        Changed();
    }

    void SetRgb(const int* c) {
        for (int i = 0; i < 3; ++i) fTarget[i] = c[i];
        RgbToHsv(c, fH, fS, fV);
        Changed();
    }

    void Changed() {
        if (gDock) gDock->SettingsChanged();
        RedrawConfigPanel();
        Redraw();
    }

    void Finish() {
        if (fFinished) return;
        fFinished = true;
        if (onDone) onDone();
    }

    static void HsvToRgb(double h, double s, double v, int* out) {
        double r, g, b;
        double hh = std::fmod(h, 1.0) * 6.0;
        int sector = static_cast<int>(hh);
        double f = hh - sector, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
        switch (sector) {
            case 0: r = v; g = t; b = p; break;
            case 1: r = q; g = v; b = p; break;
            case 2: r = p; g = v; b = t; break;
            case 3: r = p; g = q; b = v; break;
            case 4: r = t; g = p; b = v; break;
            default: r = v; g = p; b = q; break;
        }
        out[0] = static_cast<int>(std::lround(r * 255));
        out[1] = static_cast<int>(std::lround(g * 255));
        out[2] = static_cast<int>(std::lround(b * 255));
    }

    static void RgbToHsv(const int* c, double& h, double& s, double& v) {
        double r = c[0] / 255.0, g = c[1] / 255.0, b = c[2] / 255.0;
        double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
        v = mx;
        s = mx > 0 ? d / mx : 0;
        if (d <= 0) return; // grey: keep the current hue so the strip marker doesn't jump
        if (mx == r) h = std::fmod((g - b) / d + 6.0, 6.0) / 6.0;
        else if (mx == g) h = ((b - r) / d + 2.0) / 6.0;
        else h = ((r - g) / d + 4.0) / 6.0;
    }

    int* fTarget;
    std::string fTitle;
    int fDefault[3] = {216, 216, 216};
    int fOriginal[3] = {216, 216, 216};
    double fH = 0, fS = 0, fV = 0;
    int fDrag = kDragNone;
    double fMouseX = -1, fMouseY = -1;
    bool fFinished = false;
};

static std::unique_ptr<ColorPanel> gColorPanel;

static std::function<void()> gColorPanelDoneHook;

static void ShowColorPanel(zwlr_layer_surface_v1* parent, int parentWidth, int parentHeight, int* target,
    const char* title, const int* defaults) {
    if (gColorPanel || parent == nullptr) return;
    gColorPanel = std::make_unique<ColorPanel>(parent, parentWidth, parentHeight, target, title, defaults);
    gColorPanel->onDone = []() {
        if (!gColorPanel) return;
        ColorPanel* raw = gColorPanel.release();
        RunLater([raw]() { delete raw; });
        if (gColorPanelDoneHook) gColorPanelDoneHook();
    };
    // Dismissed by the compositor (a click outside it): same as Cancel.
    gColorPanel->onDismissed = []() { if (gColorPanel) gColorPanel->Cancel(); };
}

// =========================================================================
// WALLPAPER (KDE Plasma) AND WORKSPACE EFFECTS (KWin)
// =========================================================================
// The wallpaper tab rotates the desktop picture from folders or from an online source and hands it to Plasma
// (plasma-apply-wallpaperimage); the workspaces tab picks the effect KWin plays when the workspace changes and writes it to
// kwinrc, the way System Settings does. Both only exist on KDE Plasma.
static void RedrawConfigPanel();
static void RebuildConfigPanel();   // the rows of the open settings panel are made again

static bool OnKdePlasma() {
    const char* d = g_getenv("XDG_CURRENT_DESKTOP");
    return d != nullptr && strstr(d, "KDE") != nullptr;
}

namespace Wallpaper {

struct Picture {
    std::string id;         // the name of the cached file, without its extension
    std::string url;
    std::string fallback;   // another address, if the first one is refused
    std::string title;      // what the picture is called
    std::string credit;     // who made it / where it is from (shown under the settings)
};

static std::string sStatus;                              // the line shown in the panel
static std::string sCurrentId;                           // the online picture on the desktop now (not picked twice in a row)
static std::string sCurrentFile;                         // the file put on the desktop last (what the credit line describes)
static std::atomic<bool> sBusy(false);
static guint sTimer = 0;
static std::string sLastWorkspace;                        // the workspace whose picture was put on last

static bool Available() {
    static int cached = -1;
    if (cached < 0) {
        char* tool = g_find_program_in_path("plasma-apply-wallpaperimage");
        cached = (OnKdePlasma() && tool != nullptr) ? 1 : 0;
        g_free(tool);
    }
    return cached == 1;
}

static void SetStatus(const std::string& text) {
    sStatus = text;
    RedrawConfigPanel();
}

static std::string CacheDir() { return std::string(g_get_user_cache_dir()) + "/hdesktop/wallpapers"; }

// --- a little JSON (the answers are read for a few strings and numbers only) ---
static void AppendUtf8(std::string* out, unsigned code) {
    if (code < 0x80) out->push_back(static_cast<char>(code));
    else if (code < 0x800) {
        out->push_back(static_cast<char>(0xC0 | (code >> 6)));
        out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
        out->push_back(static_cast<char>(0xE0 | (code >> 12)));
        out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

// The string value of "key": "..." found at or after `from` (decoded); `end`: just after it.
static bool JsonString(const std::string& text, const char* key, size_t from, std::string* value, size_t* end = nullptr) {
    const std::string quoted = std::string("\"") + key + "\"";
    size_t at = text.find(quoted, from);
    while (at != std::string::npos) {
        size_t i = at + quoted.size();
        while (i < text.size() && (text[i] == ' ' || text[i] == '\n' || text[i] == '\t')) i++;
        if (i < text.size() && text[i] == ':') {
            i++;
            while (i < text.size() && (text[i] == ' ' || text[i] == '\n' || text[i] == '\t')) i++;
            if (i < text.size() && text[i] == '"') {
                i++;
                value->clear();
                while (i < text.size() && text[i] != '"') {
                    if (text[i] == '\\' && i + 1 < text.size()) {
                        i++;
                        switch (text[i]) {
                            case 'n': value->push_back('\n'); break;
                            case 't': value->push_back('\t'); break;
                            case 'u':
                                if (i + 4 < text.size()) {
                                    AppendUtf8(value, static_cast<unsigned>(strtoul(text.substr(i + 1, 4).c_str(), nullptr, 16)));
                                    i += 4;
                                }
                                break;
                            default: value->push_back(text[i]); break;
                        }
                    } else
                        value->push_back(text[i]);
                    i++;
                }
                if (end != nullptr) *end = i;
                return true;
            }
        }
        at = text.find(quoted, at + 1);
    }
    return false;
}

static long JsonNumber(const std::string& text, const char* key, size_t from = 0) {
    const std::string quoted = std::string("\"") + key + "\":";
    size_t at = text.find(quoted, from);
    if (at == std::string::npos) return -1;
    at += quoted.size();
    while (at < text.size() && text[at] == ' ') at++;
    if (at >= text.size() || text[at] < '0' || text[at] > '9') return -1;
    return strtol(text.c_str() + at, nullptr, 10);
}

// The text from each occurrence of `marker` up to the next: one object of a list.
static std::vector<std::string> Objects(const std::string& json, const char* marker) {
    std::vector<std::string> objects;
    size_t at = json.find(marker);
    while (at != std::string::npos) {
        const size_t next = json.find(marker, at + 1);
        objects.push_back(json.substr(at, next == std::string::npos ? std::string::npos : next - at));
        at = next;
    }
    return objects;
}

// --- downloading ---
static size_t Append(char* data, size_t size, size_t count, void* user) {
    auto* text = static_cast<std::string*>(user);
    if (text->size() + size * count > 80u * 1024 * 1024) return 0;
    text->append(data, size * count);
    return size * count;
}

static bool HttpGet(const std::string& url, std::string* body, long timeout = 60) {
    CURL* curl = curl_easy_init();
    if (curl == nullptr) return false;
    body->clear();
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, Append);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, body);
    // (the Art Institute turns away a User-Agent that has an address in it)
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "hdesktop");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    const CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    return result == CURLE_OK && status == 200 && !body->empty();
}

static std::string DateString(time_t when, const char* format) {
    char text[32];
    struct tm local;
    localtime_r(&when, &local);
    strftime(text, sizeof(text), format, &local);
    return text;
}

// --- the online sources (the ones that need no key) ---
static void ListBing(std::vector<Picture>* pictures) {
    std::string json;
    if (!HttpGet("https://www.bing.com/HPImageArchive.aspx?format=js&idx=0&n=4&mkt=en-US", &json)) return;
    size_t at = 0;
    std::string date, base, copyright, title;
    while (JsonString(json, "startdate", at, &date, &at)) {
        if (!JsonString(json, "urlbase", at, &base, &at)) break;
        JsonString(json, "copyright", at, &copyright, &at);
        JsonString(json, "title", at, &title, &at);
        Picture picture;
        picture.id = "bing-" + date;
        picture.url = "https://www.bing.com" + base + "_1920x1080.jpg";
        picture.title = title;
        picture.credit = copyright.empty() ? "Bing" : copyright + " (Bing)";
        pictures->push_back(picture);
    }
}

static void ListWikimedia(std::vector<Picture>* pictures) {
    for (int back = 0; back < 3; back++) {
        const std::string day = DateString(time(nullptr) - back * 86400, "%Y/%m/%d");
        std::string json;
        if (!HttpGet("https://api.wikimedia.org/feed/v1/wikipedia/en/featured/" + day, &json)) continue;
        const size_t image = json.find("\"image\":{");
        if (image == std::string::npos) continue;
        std::string thumb, original, title;
        JsonString(json, "title", image, &title);
        const size_t thumbnail = json.find("\"thumbnail\"", image);
        size_t afterThumb = image;
        if (thumbnail != std::string::npos && JsonString(json, "source", thumbnail, &thumb, &afterThumb))
            JsonString(json, "source", afterThumb, &original);
        if (thumb.empty() && original.empty()) continue;
        Picture picture;
        std::string date = day;
        for (auto& c : date) if (c == '/') c = '-';
        picture.id = "wikimedia-" + date;
        // (the thumbnail's address names its width: ask for 1920)
        const size_t px = thumb.find("/960px-");
        picture.url = px != std::string::npos ? thumb.substr(0, px) + "/1920px-" + thumb.substr(px + 7) : thumb;
        picture.fallback = original;
        picture.title = title.compare(0, 5, "File:") == 0 ? title.substr(5) : title;
        picture.credit = "Wikimedia Commons, Picture of the Day";
        pictures->push_back(picture);
    }
}

static void ListWallhaven(std::vector<Picture>* pictures) {
    std::string json;
    if (!HttpGet("https://wallhaven.cc/api/v1/search?categories=100&purity=100&sorting=toplist&topRange=1d"
            "&ratios=16x9,16x10&atleast=1920x1080", &json, 30)) return;
    const std::string today = DateString(time(nullptr), "%Y%m%d");
    const std::vector<std::string> objects = Objects(json, "{\"id\":\"");
    int count = 0;
    for (size_t i = 0; i < objects.size() && count < 6; i++) {
        std::string id, path, page;
        if (!JsonString(objects[i], "id", 0, &id) || !JsonString(objects[i], "path", 0, &path)) continue;
        JsonString(objects[i], "url", 0, &page);
        Picture picture;
        picture.id = "wallhaven-" + today + "-" + id;
        picture.url = path;
        picture.title = "Wallhaven " + id;
        picture.credit = "wallhaven.cc" + (page.empty() ? std::string() : " - " + page);
        pictures->push_back(picture);
        count++;
    }
}

static void ListPicsum(std::vector<Picture>* pictures) {
    std::string json;
    char page[64];
    snprintf(page, sizeof(page), "page=%d&limit=40", 1 + rand() % 20);
    if (!HttpGet(std::string("https://picsum.photos/v2/list?") + page, &json, 30)) return;
    const std::string today = DateString(time(nullptr), "%Y%m%d");
    const std::vector<std::string> objects = Objects(json, "{\"id\":\"");
    std::vector<size_t> good;
    for (size_t i = 0; i < objects.size(); i++) {
        const long width = JsonNumber(objects[i], "width"), height = JsonNumber(objects[i], "height");
        if (width >= 3000 && height > 0 && width > height * 13 / 10) good.push_back(i);
    }
    for (int count = 0; count < 4 && !good.empty(); count++) {
        const size_t pick = static_cast<size_t>(rand()) % good.size();
        std::string id, author;
        if (JsonString(objects[good[pick]], "id", 0, &id)) {
            JsonString(objects[good[pick]], "author", 0, &author);
            Picture picture;
            picture.id = "picsum-" + today + "-" + id;
            picture.url = "https://picsum.photos/id/" + id + "/1920/1080.jpg";
            picture.title = "Picsum Photos";
            picture.credit = "Photo by " + (author.empty() ? std::string("a photographer") : author) + " (Picsum Photos)";
            pictures->push_back(picture);
        }
        good.erase(good.begin() + pick);
    }
}

static void ListArtic(std::vector<Picture>* pictures) {
    std::string json;
    char page[96];
    snprintf(page, sizeof(page), "&limit=40&page=%d", 1 + rand() % 20);
    if (!HttpGet(std::string("https://api.artic.edu/api/v1/artworks/search?q=landscape&query%5Bterm%5D%5Bis_public_domain%5D=true"
            "&fields=id,title,artist_display,image_id,thumbnail") + page, &json, 30)) return;
    const std::string today = DateString(time(nullptr), "%Y%m%d");
    const std::vector<std::string> objects = Objects(json, "{\"_score\":");
    std::vector<size_t> good;
    for (size_t i = 0; i < objects.size(); i++) {
        const long width = JsonNumber(objects[i], "width"), height = JsonNumber(objects[i], "height");
        if (width >= 2500 && height > 0 && width > height * 13 / 10) good.push_back(i);
    }
    for (int count = 0; count < 4 && !good.empty(); count++) {
        const size_t pick = static_cast<size_t>(rand()) % good.size();
        std::string image, title, artist;
        if (JsonString(objects[good[pick]], "image_id", 0, &image)) {
            JsonString(objects[good[pick]], "title", 0, &title);
            JsonString(objects[good[pick]], "artist_display", 0, &artist);
            const size_t newline = artist.find('\n');
            if (newline != std::string::npos) artist = artist.substr(0, newline);
            Picture picture;
            picture.id = "artic-" + today + "-" + image.substr(0, 8);
            picture.url = "https://www.artic.edu/iiif/2/" + image + "/full/1686,/0/default.jpg";
            picture.title = title.empty() ? "Art Institute of Chicago" : title;
            picture.credit = (artist.empty() ? std::string("Unknown artist") : artist) + " - Art Institute of Chicago (public domain)";
            pictures->push_back(picture);
        }
        good.erase(good.begin() + pick);
    }
}

static bool LooksLikePicture(const std::string& data) {
    const unsigned char* b = reinterpret_cast<const unsigned char*>(data.data());
    if (data.size() < 12) return false;
    return (b[0] == 0xFF && b[1] == 0xD8) || (b[0] == 0x89 && b[1] == 'P') || (b[0] == 'R' && b[1] == 'I' && b[2] == 'F');
}

// The picture as a file in the cache (downloaded unless it is there already); empty: it could not be had.
static std::string Download(const Picture& picture) {
    const std::string dir = CacheDir();
    g_mkdir_with_parents(dir.c_str(), 0755);
    struct stat st;
    // (the title and credit go in a small file beside the picture)
    auto describe = [&](const std::string& file) {
        const std::string note = file + ".txt";
        if (stat(note.c_str(), &st) == 0 || (picture.title.empty() && picture.credit.empty())) return;
        if (FILE* f = fopen(note.c_str(), "w")) {
            fprintf(f, "%s\n%s\n", picture.title.c_str(), picture.credit.c_str());
            fclose(f);
        }
    };
    for (const char* ext : {".jpg", ".png", ".webp"}) {
        const std::string cached = dir + "/" + picture.id + ext;
        if (stat(cached.c_str(), &st) == 0 && st.st_size > 1000) { describe(cached); return cached; }
    }
    std::string body;
    bool ok = HttpGet(picture.url, &body, 120) && LooksLikePicture(body);
    if (!ok && !picture.fallback.empty()) ok = HttpGet(picture.fallback, &body, 120) && LooksLikePicture(body);
    if (!ok) return "";
    // (named by what it is: Plasma and the file chooser go by the name)
    const unsigned char* magic = reinterpret_cast<const unsigned char*>(body.data());
    const char* ext = magic[0] == 0x89 ? ".png" : (magic[0] == 'R' ? ".webp" : ".jpg");
    const std::string file = dir + "/" + picture.id + ext;
    const std::string part = file + ".part";
    FILE* f = fopen(part.c_str(), "wb");
    if (f == nullptr) return "";
    const bool written = fwrite(body.data(), 1, body.size(), f) == body.size();
    fclose(f);
    if (!written || rename(part.c_str(), file.c_str()) != 0) { unlink(part.c_str()); return ""; }
    describe(file);

    // keep the newest thirty
    std::vector<std::pair<time_t, std::string>> files;
    if (GDir* d = g_dir_open(dir.c_str(), 0, nullptr)) {
        while (const char* name = g_dir_read_name(d)) {
            const std::string path = dir + "/" + name;
            if (path.size() > 4 && path.compare(path.size() - 4, 4, ".txt") == 0) continue;
            if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) files.push_back({st.st_mtime, path});
        }
        g_dir_close(d);
    }
    if (files.size() > 30) {
        std::sort(files.begin(), files.end());
        for (size_t i = 0; i + 30 < files.size(); i++) {
            unlink(files[i].second.c_str());
            unlink((files[i].second + ".txt").c_str());
        }
    }
    return file;
}

// --- folders ---
static void CollectImages(const std::string& dir, int depth, std::vector<std::string>* out) {
    GDir* d = g_dir_open(dir.c_str(), 0, nullptr);
    if (d == nullptr) return;
    while (const char* name = g_dir_read_name(d)) {
        if (name[0] == '.') continue;
        const std::string path = dir + "/" + name;
        struct stat st;
        if (stat(path.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 3) CollectImages(path, depth + 1, out);
        } else if (S_ISREG(st.st_mode)) {
            const std::string lower = ToLower(path);
            for (const char* ext : {".jpg", ".jpeg", ".png", ".webp", ".bmp"}) {
                const size_t n = strlen(ext);
                if (lower.size() > n && lower.compare(lower.size() - n, n, ext) == 0) { out->push_back(path); break; }
            }
        }
    }
    g_dir_close(d);
}

// --- the credit line ---
// The picture Plasma shows on the first screen, for when this run has not put one there yet.
static std::string PlasmaPicture() {
    std::string group, image;
    std::map<std::string, std::string> imageOf, screenOf;
    if (FILE* f = fopen((std::string(g_get_user_config_dir()) + "/plasma-org.kde.plasma.desktop-appletsrc").c_str(), "r")) {
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
            if (!text.empty() && text[0] == '[') { group = text; continue; }
            if (text.compare(0, 6, "Image=") == 0 && group.find("[Wallpaper][org.kde.image][General]") != std::string::npos)
                imageOf[group.substr(0, group.find(']') + 1)] = text.substr(6);
            else if (text == "lastScreen=0") screenOf[group.substr(0, group.find(']') + 1)] = "0";
        }
        fclose(f);
    }
    for (const auto& entry : screenOf) {
        auto it = imageOf.find(entry.first);
        if (it != imageOf.end()) { image = it->second; break; }
    }
    if (image.compare(0, 7, "file://") == 0) image = image.substr(7);
    return image;
}

// What to say about a picture: its title and credit when it came from the internet (saved beside it), else its file and folder.
static std::string Describe(const std::string& file) {
    if (file.empty()) return "";
    std::string title, credit;
    if (FILE* f = fopen((file + ".txt").c_str(), "r")) {
        char line[1024];
        if (fgets(line, sizeof(line), f)) { title = line; while (!title.empty() && title.back() == '\n') title.pop_back(); }
        if (fgets(line, sizeof(line), f)) { credit = line; while (!credit.empty() && credit.back() == '\n') credit.pop_back(); }
        fclose(f);
    }
    if (!title.empty() || !credit.empty()) return title.empty() ? credit : (credit.empty() ? title : title + " - " + credit);
    gchar* base = g_path_get_basename(file.c_str());
    gchar* dir = g_path_get_dirname(file.c_str());
    std::string text = std::string(base) + "  (" + dir + ")";
    g_free(base);
    g_free(dir);
    return text;
}

// The credit line for the picture on the desktop: the one put there now, or this workspace's, or what Plasma shows.
static std::string CurrentDescription() {
    std::string file = sCurrentFile;
    if (file.empty() && gSettings.wallpaperPerWorkspace) {
        auto it = gWallpaperByWorkspace.find(gWorkspaces.ActiveId());
        if (it != gWallpaperByWorkspace.end()) file = it->second;
    }
    if (file.empty()) file = PlasmaPicture();
    return Describe(file);
}

// --- Plasma ---
static void ApplyFile(const std::string& path) {
    sCurrentFile = path;
    RebuildConfigPanel();   // (the credit line under the settings is for this picture now)
    const char* argv[] = {"plasma-apply-wallpaperimage", path.c_str(), nullptr};
    g_spawn_async(nullptr, const_cast<char**>(argv), nullptr,
        static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
        nullptr, nullptr, nullptr, nullptr);
}

// How the picture fills the screen (Plasma keeps it for the pictures that follow).
static void ApplyFill() {
    if (!Available()) return;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus == nullptr) return;
    char script[512];
    snprintf(script, sizeof(script),
        "var all = desktops(); for (var i = 0; i < all.length; i++) { var d = all[i]; d.wallpaperPlugin = 'org.kde.image'; "
        "d.currentConfigGroup = ['Wallpaper', 'org.kde.image', 'General']; d.writeConfig('FillMode', %d); }",
        kWallpaperFillModes[std::clamp(gSettings.wallpaperFill, 0, 3)]);
    g_dbus_connection_call(bus, "org.kde.plasmashell", "/PlasmaShell", "org.kde.PlasmaShell", "evaluateScript",
        g_variant_new("(s)", script), nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, nullptr, nullptr);
}

// The file of the next picture from one source: the folders, or an online source's (downloaded into the cache).
static std::string PickFrom(const std::string& source, const std::vector<std::string>& folders, bool random, int index,
        const std::string& avoid, std::string* id, int* nextIndex, std::string* problem) {
    std::string file;
    if (source == "folders") {
        std::vector<std::string> images;
        for (const auto& f : folders) CollectImages(f, 0, &images);
        if (images.empty()) {
            *problem = folders.empty() ? "Add a folder with pictures first" : "No pictures in the folders";
        } else {
            std::sort(images.begin(), images.end());
            if (random) {
                file = images[static_cast<size_t>(rand()) % images.size()];
            } else {
                file = images[static_cast<size_t>(index) % images.size()];
                *nextIndex = (index + 1) % static_cast<int>(images.size());
            }
        }
    } else {
        std::vector<Picture> pictures;
        if (source == "bing") ListBing(&pictures);
        else if (source == "wikimedia") ListWikimedia(&pictures);
        else if (source == "wallhaven") ListWallhaven(&pictures);
        else if (source == "picsum") ListPicsum(&pictures);
        else if (source == "artic") ListArtic(&pictures);
        std::vector<Picture> fresh;
        for (const auto& p : pictures) if (p.id != avoid) fresh.push_back(p);
        if (fresh.empty()) fresh = pictures;
        if (fresh.empty()) {
            *problem = "Could not reach " + source;
        } else {
            const Picture& pick = fresh[static_cast<size_t>(rand()) % fresh.size()];
            file = Download(pick);
            if (file.empty()) *problem = "Could not download the picture";
            else *id = pick.id;
        }
    }
    return file;
}

// The file of the next picture: from one of the chosen sources, picked at random; when that one has nothing (no network, an empty
// folder) the others are tried. Empty: `problem` says why.
static std::string Pick(const std::set<std::string>& sources, const std::vector<std::string>& folders, bool random, int index,
        const std::string& avoid, std::string* id, int* nextIndex, std::string* problem) {
    std::vector<std::string> order(sources.begin(), sources.end());
    for (size_t i = order.size(); i > 1; --i) std::swap(order[i - 1], order[static_cast<size_t>(rand()) % i]);
    *nextIndex = index;
    for (const auto& source : order) {
        std::string why;
        const std::string file = PickFrom(source, folders, random, index, avoid, id, nextIndex, &why);
        if (!file.empty()) return file;
        *problem = why;
    }
    if (order.empty()) *problem = "Choose where the pictures come from";
    return "";
}

// Picks the next picture (in a thread: it may be a download) and puts it on the desktop. `workspace`: the workspace you are on
// when every workspace has a picture of its own, else empty. `everyWorkspace` (the timer and "Next picture"): the other
// workspaces get a new picture too, each its own, shown when you go to them; off, only `workspace` gets one (it had none yet).
static void Next(const std::string& workspace = "", bool everyWorkspace = true) {
    if (!Available() || sBusy.exchange(true)) return;
    const std::set<std::string> sources = gSettings.wallpaperSources;
    const std::vector<std::string> folders = gSettings.wallpaperFolders;
    const bool random = gSettings.wallpaperRandom;
    const int index = gSettings.wallpaperIndex;
    const std::string avoid = sCurrentId;
    std::vector<std::string> targets = {workspace};
    if (!workspace.empty() && everyWorkspace)
        for (const auto& w : gWorkspaces.List())
            if (!w.id.empty() && w.id != workspace) targets.push_back(w.id);
    SetStatus("Choosing a picture...");

    std::thread([=]() {
        std::set<std::string> taken;
        int nextIndex = index;
        std::string lastAvoid = avoid;
        for (size_t i = 0; i < targets.size(); ++i) {
            std::string id, problem, file;
            // (not the picture another workspace just got, when the sources have enough of them)
            for (int attempt = 0; attempt < 5; ++attempt) {
                int after = nextIndex;
                id.clear();
                file = Pick(sources, folders, random, nextIndex, lastAvoid, &id, &after, &problem);
                nextIndex = after;
                if (file.empty() || taken.count(file) == 0) break;
            }
            if (!file.empty()) taken.insert(file);
            if (!id.empty()) lastAvoid = id;
            const std::string target = targets[i];
            const bool last = i + 1 == targets.size();
            const int indexNow = nextIndex;
            RunLater([=]() {
                if (last) sBusy = false;
                if (file.empty()) { if (i == 0 || last) SetStatus(problem); return; }
                gSettings.wallpaperIndex = indexNow;
                sCurrentId = id;
                if (!target.empty()) { gWallpaperByWorkspace[target] = file; SaveConfiguration(); }
                // (only the workspace in front can be shown; it may not be the one this started on)
                if (target.empty() || target == gWorkspaces.ActiveId()) ApplyFile(file);
                SetStatus(last ? "" : "Choosing pictures for the other workspaces...");
            });
        }
    }).detach();
}

// The timer that changes the picture; started again whenever the settings change.
static void Schedule() {
    sLastWorkspace.clear();
    if (sTimer != 0) { g_source_remove(sTimer); sTimer = 0; }
    if (!gSettings.wallpaperOn || !Available()) return;
    const guint seconds = static_cast<guint>(kWallpaperMinutes[std::clamp(gSettings.wallpaperInterval, 0, kWallpaperIntervals - 1)]) * 60;
    sTimer = g_timeout_add_seconds(seconds, [](gpointer) -> gboolean {
        Next(gSettings.wallpaperPerWorkspace ? gWorkspaces.ActiveId() : std::string());
        return G_SOURCE_CONTINUE;
    }, nullptr);
}

// A workspace came to the front: with a picture per workspace, it gets its own (found again from the last time, or chosen now).
// This does not need the timer: the rotation only changes the picture of the workspace you are on.
static void WorkspaceChanged() {
    if (!gSettings.wallpaperPerWorkspace || !Available()) return;
    const std::string id = gWorkspaces.ActiveId();
    DebugLog("wallpaper: workspace %s (last %s)\n", id.c_str(), sLastWorkspace.c_str());
    if (id.empty() || id == sLastWorkspace) return;
    sLastWorkspace = id;
    auto it = gWallpaperByWorkspace.find(id);
    if (it != gWallpaperByWorkspace.end() && access(it->second.c_str(), R_OK) == 0) ApplyFile(it->second);
    else Next(id, false);
}

// "Add folder...": the desktop's own folder chooser.
static void ChooseFolder(std::function<void(std::string)> done) {
    std::thread([done]() {
        const char* start = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
        const std::string where = start != nullptr ? start : g_get_home_dir();
        std::string path;
        for (int tool = 0; tool < 2 && path.empty(); tool++) {
            const char* kdialog[] = {"kdialog", "--getexistingdirectory", where.c_str(), nullptr};
            const char* zenity[] = {"zenity", "--file-selection", "--directory", nullptr};
            gchar* out = nullptr;
            gint status = 0;
            if (g_spawn_sync(nullptr, const_cast<char**>(tool == 0 ? kdialog : zenity), nullptr,
                    static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL), nullptr, nullptr, &out, nullptr,
                    &status, nullptr) && out != nullptr && status == 0) {
                path = out;
                while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) path.pop_back();
            }
            g_free(out);
        }
        RunLater([done, path]() { if (!path.empty()) done(path); });
    }).detach();
}

}   // namespace Wallpaper

static void RebuildConfigPanel();

// =========================================================================
// ICON THEMES (Config > Look > Icon Theme)
// =========================================================================
// The themes hDesktop and SnakeTracker share on Haiku (icon_theme.h): a folder in an "IconThemes" folder with theme.info
// ("key=value" lines), "<supertype>/<subtype>" pictures for kinds of files and "tracker/<role>" ones for folders, disks and
// the Trash. Linux has its own way of theming icons, so the chosen theme is written out as a freedesktop theme that inherits
// the desktop's own: hDesktop looks there first, and (unless turned off) the desktop is switched to it, so that file
// managers and other programs show the same icons. "My icons" puts the desktop's theme back.
namespace SnakeIcons {

// (a test build may point these elsewhere)
#ifndef ICON_THEMES_RELEASE
#define ICON_THEMES_RELEASE "https://api.github.com/repos/ablyssx74/hdesktop/releases/tags/icon-themes-1"
#endif
static const char* const kPackage = "snake_icon_themes-1.tar.gz";
static const char* const kMarker = ".hdesktop-theme";   // only folders holding this are ever removed

struct Theme {
    std::string name, path, author, license, comment;
};

static std::string sStatus;                  // the line under the choices
static std::atomic<bool> sBusy(false);       // a download is running

static std::string UserFolder() { return std::string(g_get_user_data_dir()) + "/hdesktop/IconThemes"; }

static std::vector<std::string> Names(const std::string& folder) {
    std::vector<std::string> names;
    if (DIR* d = opendir(folder.c_str())) {
        while (struct dirent* e = readdir(d))
            if (e->d_name[0] != '.') names.push_back(e->d_name);
        closedir(d);
    }
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) { return ToLower(a) < ToLower(b); });
    return names;
}

// The themes there are; of two with the same name, the one found first.
static std::vector<Theme> List() {
    std::vector<std::string> folders;
    if (const char* env = g_getenv("ICON_THEMES_DIR")) folders.push_back(env);
    folders.push_back(std::string(g_get_user_config_dir()) + "/hdesktop/IconThemes");
    folders.push_back(UserFolder());
    for (const char* const* d = g_get_system_data_dirs(); d && *d; ++d) folders.push_back(std::string(*d) + "/hdesktop/IconThemes");

    std::vector<Theme> themes;
    std::set<std::string> seen;
    for (const std::string& folder : folders) {
        for (const std::string& entry : Names(folder)) {
            Theme theme;
            theme.path = folder + "/" + entry;
            const std::string info = ReadFile(theme.path + "/theme.info");
            if (info.empty()) continue;
            theme.name = entry;
            for (const std::string& line : SplitList(info, '\n')) {
                const size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string key = Trim(line.substr(0, eq)), value = Trim(line.substr(eq + 1));
                if (value.empty()) continue;
                if (key == "name") theme.name = value;
                else if (key == "author") theme.author = value;
                else if (key == "license") theme.license = value;
                else if (key == "comment") theme.comment = value;
            }
            if (seen.insert(theme.name).second) themes.push_back(theme);
        }
    }
    std::sort(themes.begin(), themes.end(), [](const Theme& a, const Theme& b) { return ToLower(a.name) < ToLower(b.name); });
    return themes;
}

// "png" or "svg" by what the file holds (the themes' pictures have no extensions); empty for anything else (HVIF included).
static const char* PictureKind(const std::string& path) {
    FILE* file = fopen(path.c_str(), "rb");
    if (file == nullptr) return "";
    std::string start(65536, '\0');
    start.resize(fread(&start[0], 1, start.size(), file));
    fclose(file);
    if (start.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0) return "png";
    return start.find("<svg") != std::string::npos ? "svg" : "";
}

static void RemoveTree(const std::string& path) {
    struct stat info;
    if (lstat(path.c_str(), &info) != 0) return;
    if (S_ISDIR(info.st_mode)) {
        if (DIR* d = opendir(path.c_str())) {
            std::vector<std::string> entries;
            while (struct dirent* e = readdir(d))
                if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) entries.push_back(e->d_name);
            closedir(d);
            for (const auto& entry : entries) RemoveTree(path + "/" + entry);
        }
        rmdir(path.c_str());
    } else
        unlink(path.c_str());
}

// Removes the themes written earlier, except the folder named.
static void RemoveMadeThemes(const std::string& keep = std::string()) {
    const std::string icons = std::string(g_get_user_data_dir()) + "/icons";
    for (const std::string& entry : Names(icons)) {
        const std::string folder = icons + "/" + entry;
        if (entry.compare(0, strlen(kMadeThemePrefix), kMadeThemePrefix) == 0 && folder != keep
            && FileExists(folder + "/" + kMarker)) RemoveTree(folder);
    }
}

// --- writing the freedesktop theme ---
struct Picture {
    const char* context;    // "places", "mimetypes" or "devices"
    std::string source;
};
typedef std::map<std::string, Picture> Pictures;   // by icon name

// a kind of file under its freedesktop names
static void AddKind(Pictures* pictures, const std::string& kind, const std::string& source) {
    static const struct { const char* kind; const char* context; const char* names; } kSpecial[] = {
        {"text/supertype", "mimetypes", "text-x-generic"},
        {"audio/supertype", "mimetypes", "audio-x-generic"},
        {"video/supertype", "mimetypes", "video-x-generic"},
        {"image/supertype", "mimetypes", "image-x-generic"},
        {"application/supertype", "mimetypes", "application-x-generic"},
        {"application/x-vnd.be-directory", "places", "folder inode-directory"},
        {"application/x-vnd.be-elfexecutable", "mimetypes", "application-x-executable"},
        {"application/octet-stream", "mimetypes", "application-octet-stream unknown"},
        {"application/x-vnd.be-symlink", "mimetypes", "inode-symlink"},
        {"application/x-vnd.be-volume", "devices", "drive-harddisk"},
        {"application/x-vnd.be-bookmark", "mimetypes", "application-x-mswinurl"},
        {"application/x-person", "mimetypes", "text-vcard text-x-vcard"},
        {"application/zip", "mimetypes", "application-zip package-x-generic"},
        {"application/x-gzip", "mimetypes", "application-x-gzip application-gzip"},
        {"application/x-rar-compressed", "mimetypes", "application-x-rar-compressed application-vnd.rar application-x-rar"},
        {"application/x-bzip2", "mimetypes", "application-x-bzip2 application-x-bzip"},
        {"application/x-truetype", "mimetypes", "application-x-truetype font-ttf font-x-generic"},
        {"application/pdf", "mimetypes", "application-pdf"},
        {"application/msword", "mimetypes", "application-msword x-office-document"},
        {"application/vnd.ms-excel", "mimetypes", "application-vnd.ms-excel x-office-spreadsheet"},
        {"text/x-source-code", "mimetypes", "text-x-source text-x-csrc text-x-c++src text-x-chdr text-x-c++hdr"},
        {"text/x-email", "mimetypes", "text-x-email message-rfc822"},
    };
    if (kind.compare(0, 18, "application/x-vnd.") == 0 && kind.compare(0, 20, "application/x-vnd.be") != 0
        && kind.compare(0, 20, "application/x-vnd.ms") != 0) return;   // Haiku programs' own kinds
    for (const auto& special : kSpecial) {
        if (kind != special.kind) continue;
        for (const std::string& name : SplitList(special.names, ' ')) (*pictures)[name] = Picture{special.context, source};
        return;
    }
    if (kind.compare(0, 20, "application/x-vnd.be") == 0) return;      // BeOS kinds that Linux has no name for
    std::string name = kind;
    std::replace(name.begin(), name.end(), '/', '-');
    (*pictures)[name] = Picture{"mimetypes", source};
}

static Pictures Collect(const Theme& theme) {
    Pictures pictures;
    // every kind of text, sound, video and picture the system knows takes the theme's icon for its group: the desktop's own
    // theme has one for many of them, which would otherwise show
    static const char* const kGroups[4] = {"text", "audio", "video", "image"};
    GList* types = g_content_types_get_registered();
    for (const char* group : kGroups) {
        const std::string general = theme.path + "/" + group + "/supertype";
        if (!FileExists(general)) continue;
        const std::string prefix = std::string(group) + "/";
        for (GList* l = types; l != nullptr; l = l->next) {
            const char* type = static_cast<const char*>(l->data);
            if (strncmp(type, prefix.c_str(), prefix.size()) == 0) AddKind(&pictures, ToLower(type), general);
        }
    }
    g_list_free_full(types, g_free);

    // the kinds the theme has pictures for
    for (const std::string& supertype : Names(theme.path)) {
        const std::string folder = theme.path + "/" + supertype;
        if (supertype == "tracker" || !IsDirectory(folder)) continue;
        for (const std::string& subtype : Names(folder)) AddKind(&pictures, supertype + "/" + subtype, folder + "/" + subtype);
    }

    // folders, disks and the Trash
    const std::string roles = theme.path + "/tracker/";
    auto role = [&](const char* name, const char* context, const char* icons, const char* otherwise = nullptr) {
        std::string source = roles + name;
        if (!FileExists(source)) {
            if (otherwise == nullptr) return;
            source = roles + otherwise;
            if (!FileExists(source)) return;
        }
        for (const std::string& icon : SplitList(icons, ' ')) pictures[icon] = Picture{context, source};
    };
    role("folder", "places", "folder inode-directory");
    role("dir_home", "places", "user-home folder-home", "folder");
    role("desktop", "places", "user-desktop folder-desktop", "folder");
    role("dir_documents", "places", "folder-documents", "folder");
    role("dir_download", "places", "folder-download folder-downloads", "folder");
    role("dir_pictures", "places", "folder-pictures folder-images", "folder");
    role("dir_develop", "places", "folder-development", "folder");
    role("dir_mail", "places", "folder-mail", "folder");
    role("dir_config", "places", "folder-config", "folder");
    role("dir_apps", "places", "folder-applications", "folder");
    role("dir_fonts", "places", "folder-fonts", "folder");
    role("dir_query", "places", "folder-saved-search", "folder");
    role("share", "places", "folder-publicshare folder-remote folder-network", "folder");
    role("folder", "places", "folder-music folder-sound folder-videos folder-video folder-templates folder-games");
    role("disks", "places", "folder-root");
    role("file", "mimetypes", "unknown application-octet-stream");
    role("printer", "devices", "printer");
    role("harddisk", "devices", "drive-harddisk drive-harddisk-system drive-harddisk-root");
    role("boot", "devices", "drive-harddisk-system drive-harddisk-root");
    role("cd", "devices", "media-optical drive-optical");
    role("floppy", "devices", "media-floppy");
    role("trash", "places", "user-trash trashcan_empty");
    role("trash-full", "places", "user-trash-full trashcan_full", "trash");
    return pictures;
}

// The desktop theme's own folder (for the settings its index.theme has besides the icons).
static std::map<std::string, std::string> BaseSettings(const std::string& base) {
    std::vector<std::string> folders = {std::string(g_get_user_data_dir()) + "/icons", HomeDir() + "/.icons"};
    for (const char* const* d = g_get_system_data_dirs(); d && *d; ++d) folders.push_back(std::string(*d) + "/icons");
    for (const std::string& folder : folders) {
        const std::string index = folder + "/" + base + "/index.theme";
        if (FileExists(index)) return ReadIni(index)["Icon Theme"];
    }
    return {};
}

// Writes the theme as a freedesktop one that inherits `base`.
static bool Write(const Theme& theme, const std::string& base, std::string* error) {
    const Pictures pictures = Collect(theme);
    const std::string folder = MadeThemeFolder(theme.name);
    const std::string fresh = folder + ".new";
    if (FileExists(folder + "/index.theme") && !FileExists(folder + "/" + kMarker)) {
        *error = "There is an icon theme called " + MadeThemeName(theme.name) + " that hDesktop did not write.";
        return false;
    }
    RemoveTree(fresh);
    for (const char* sub : {"places", "mimetypes", "devices"}) g_mkdir_with_parents((fresh + "/" + sub).c_str(), 0755);

    std::map<std::string, std::string> written;      // source -> where it was first put
    int count = 0;
    for (const auto& entry : pictures) {
        const std::string& source = entry.second.source;
        const char* kind = PictureKind(source);
        if (kind[0] == '\0') continue;
        const std::string relative = std::string(entry.second.context) + "/" + entry.first + "." + kind;
        auto first = written.find(source);
        if (first != written.end()) {
            if (symlink(("../" + first->second).c_str(), (fresh + "/" + relative).c_str()) == 0) count++;
            continue;
        }
        gchar* data = nullptr;
        gsize size = 0;
        if (g_file_get_contents(source.c_str(), &data, &size, nullptr)
            && g_file_set_contents((fresh + "/" + relative).c_str(), data, size, nullptr)) {
            written[source] = relative;
            count++;
        }
        g_free(data);
    }

    const std::map<std::string, std::string> settings = BaseSettings(base);
    std::string index = "[Icon Theme]\nName=" + theme.name + " (hDesktop)\nComment=Written by hDesktop\nInherits=" + base;
    if (base != "hicolor") index += ",hicolor";
    index += "\n";
    for (const char* key : {"FollowsColorScheme", "DesktopDefault", "DesktopSizes", "ToolbarDefault", "ToolbarSizes",
             "MainToolbarDefault", "MainToolbarSizes", "SmallDefault", "SmallSizes", "PanelDefault", "PanelSizes",
             "DialogDefault", "DialogSizes"}) {
        auto found = settings.find(key);
        if (found != settings.end()) index += std::string(key) + "=" + found->second + "\n";
    }
    index += "Directories=places,mimetypes,devices\n";
    static const char* const kContexts[3][2] = {{"places", "Places"}, {"mimetypes", "MimeTypes"}, {"devices", "Devices"}};
    for (const auto& context : kContexts)
        index += std::string("\n[") + context[0] + "]\nContext=" + context[1] + "\nSize=128\nMinSize=8\nMaxSize=512\nType=Scalable\n";

    if (count == 0) {
        *error = theme.name + " has no pictures hDesktop can show (PNG or SVG).";
        RemoveTree(fresh);
        return false;
    }
    if (!g_file_set_contents((fresh + "/index.theme").c_str(), index.c_str(), -1, nullptr)
        || !g_file_set_contents((fresh + "/" + kMarker).c_str(), theme.path.c_str(), -1, nullptr)) {
        *error = "The icon theme could not be written.";
        RemoveTree(fresh);
        return false;
    }
    RemoveTree(folder);
    if (rename(fresh.c_str(), folder.c_str()) != 0) {
        *error = "The icon theme could not be written.";
        return false;
    }
    return true;
}

// Switches the desktop's icon theme. False when there is no known way to.
static bool SetDesktopTheme(const std::string& name) {
    if (DesktopIs("KDE")) {
        for (const char* tool : {"/usr/lib/plasma-changeicons", "/usr/libexec/plasma-changeicons",
                 "/usr/lib/x86_64-linux-gnu/libexec/plasma-changeicons", "/usr/lib/aarch64-linux-gnu/libexec/plasma-changeicons",
                 "/usr/lib64/libexec/plasma-changeicons"}) {
            if (access(tool, X_OK) != 0) continue;
            const char* argv[] = {tool, name.c_str(), nullptr};
            gint status = 0;
            return g_spawn_sync(nullptr, const_cast<char**>(argv), nullptr,
                       static_cast<GSpawnFlags>(G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL), nullptr, nullptr,
                       nullptr, nullptr, &status, nullptr)
                && status == 0 && DesktopIconThemeName() == name;
        }
        return false;
    }
    GSettingsSchemaSource* source = g_settings_schema_source_get_default();
    GSettingsSchema* schema = source ? g_settings_schema_source_lookup(source, "org.gnome.desktop.interface", TRUE) : nullptr;
    if (schema == nullptr) return false;
    bool done = false;
    if (g_settings_schema_has_key(schema, "icon-theme")) {
        GSettings* settings = g_settings_new("org.gnome.desktop.interface");
        done = g_settings_set_string(settings, "icon-theme", name.c_str());
        g_settings_sync();
        g_object_unref(settings);
    }
    g_settings_schema_unref(schema);
    return done && DesktopIconThemeName() == name;
}

// Looks icons up anew and draws what shows them again.
static void Reload() {
    delete gIconTheme;
    gIconTheme = new IconTheme();
    sIconCache.clear();
    gThemeTrackerPicture.clear();
    for (const Theme& theme : List()) {
        if (theme.name == gSettings.snakeTheme && FileExists(theme.path + "/tracker/tracker"))
            gThemeTrackerPicture = theme.path + "/tracker/tracker";
    }
}

static void Redraw() {
    Reload();
    if (gDock) gDock->SettingsChanged();
    if (gDrawer) gDrawer->RebuildList();
    RebuildConfigPanel();
}

// Chooses a theme ("" = "My icons").
static void Apply(const std::string& name) {
    const std::string desktop = DesktopIconThemeName();
    const bool ours = desktop.compare(0, strlen(kMadeThemePrefix), kMadeThemePrefix) == 0;
    std::string base = ours ? gSettings.snakeThemeBefore : desktop;
    if (base.empty()) base = "breeze";
    sStatus.clear();

    if (name.empty()) {
        if (ours && !SetDesktopTheme(base)) sStatus = "The desktop's icon theme could not be changed back to " + base + ".";
        gSettings.snakeTheme.clear();
        gSettings.snakeThemeBefore.clear();
        RemoveMadeThemes();
    } else {
        const std::vector<Theme> themes = List();
        auto theme = std::find_if(themes.begin(), themes.end(), [&](const Theme& t) { return t.name == name; });
        if (theme == themes.end()) {
            sStatus = "The theme " + name + " is not there any more.";
        } else if (Write(*theme, base, &sStatus)) {
            gSettings.snakeTheme = name;
            gSettings.snakeThemeBefore.clear();
            if (gSettings.snakeThemeDesktop) {
                if (SetDesktopTheme(MadeThemeName(name))) gSettings.snakeThemeBefore = base;
                else sStatus = "Only hDesktop shows it: the desktop's icon theme could not be changed.";
            } else if (ours)
                SetDesktopTheme(base);
            RemoveMadeThemes(MadeThemeFolder(name));
        }
    }
    SaveConfiguration();
    Redraw();
}

// A theme chosen in the desktop's own settings counts over the one chosen here.
static bool Overruled() {
    if (gSettings.snakeTheme.empty()) return false;
    if (!FileExists(MadeThemeFolder(gSettings.snakeTheme) + "/index.theme")) return true;
    return !gSettings.snakeThemeBefore.empty() && DesktopIconThemeName() != MadeThemeName(gSettings.snakeTheme);
}

static void DropIfOverruled() {
    if (!Overruled()) return;
    gSettings.snakeTheme.clear();
    gSettings.snakeThemeBefore.clear();
    RemoveMadeThemes();
    SaveConfiguration();
}

// At the start, and then: the desktop's icon theme changing while hDesktop runs.
static void Start() {
    DropIfOverruled();
    Reload();
    static std::string sSeen = DesktopIconThemeName();
    const std::string kdeglobals = std::string(g_get_user_config_dir()) + "/kdeglobals";
    GFile* file = g_file_new_for_path(kdeglobals.c_str());
    if (GFileMonitor* monitor = g_file_monitor_file(file, G_FILE_MONITOR_NONE, nullptr, nullptr)) {   // (kept for good)
        g_signal_connect(monitor, "changed", G_CALLBACK(+[](GFileMonitor*, GFile*, GFile*, GFileMonitorEvent, gpointer) {
            RunLater([]() {
                const std::string now = DesktopIconThemeName();
                if (now == sSeen) return;
                sSeen = now;
                DropIfOverruled();
                Redraw();
            });
        }), nullptr);
    }
    g_object_unref(file);
}

// --- "Get Themes": the package of themes from hDesktop's releases on GitHub ---
static void Report(const std::string& text, bool done) {
    RunLater([text, done]() {
        sStatus = text;
        if (done) {
            sBusy = false;
            // (a theme in use is written again from the new files)
            if (!gSettings.snakeTheme.empty()) {
                const std::string status = sStatus;
                Apply(gSettings.snakeTheme);
                if (sStatus.empty()) sStatus = status;
            }
        }
        RebuildConfigPanel();
    });
}

static std::string Download() {
    std::string release;
    if (!Wallpaper::HttpGet(ICON_THEMES_RELEASE, &release)) return "The release could not be read from GitHub.";
    const size_t at = release.find(std::string("\"") + kPackage + "\"");   // (the asset's name; its address comes after)
    std::string digest, url;
    size_t digestEnd = 0, urlEnd = 0;
    if (at == std::string::npos || !Wallpaper::JsonString(release, "browser_download_url", at, &url, &urlEnd))
        return "The release has no package for Linux yet.";
    if (!Wallpaper::JsonString(release, "digest", at, &digest, &digestEnd) || digestEnd > urlEnd
        || digest.compare(0, 7, "sha256:") != 0) return "GitHub gives no checksum for the package: it was not fetched.";
    std::string data;
    if (!Wallpaper::HttpGet(url, &data, 600)) return "The download failed.";
    gchar* actual = g_compute_checksum_for_data(G_CHECKSUM_SHA256, reinterpret_cast<const guchar*>(data.data()), data.size());
    const bool good = actual != nullptr && digest.substr(7) == actual;
    g_free(actual);
    if (!good) return "The download's checksum does not match GitHub's: it was not installed.";

    const std::string target = UserFolder();
    if (g_mkdir_with_parents(target.c_str(), 0755) != 0) return "The folder " + target + " could not be made.";
    std::string work = target + "/.download-XXXXXX";
    if (g_mkdtemp(&work[0]) == nullptr) return "A folder to unpack in could not be made.";
    const std::string package = work + "/" + kPackage;
    const std::string unpacked = work + "/files";
    mkdir(unpacked.c_str(), 0755);
    int installed = 0;
    if (g_file_set_contents(package.c_str(), data.data(), data.size(), nullptr)) {
        const char* argv[] = {"tar", "-xzf", package.c_str(), "-C", unpacked.c_str(), "--no-same-owner", nullptr};
        gint status = 0;
        if (g_spawn_sync(nullptr, const_cast<char**>(argv), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, nullptr,
                &status, nullptr) && status == 0) {
            const std::string from = unpacked + "/IconThemes";
            for (const std::string& entry : Names(from)) {
                if (!FileExists(from + "/" + entry + "/theme.info")) continue;
                const std::string to = target + "/" + entry;
                // (only a theme that is one: nothing else of that name is removed)
                if (FileExists(to + "/theme.info")) RemoveTree(to);
                if (rename((from + "/" + entry).c_str(), to.c_str()) == 0) installed++;
            }
        }
    }
    RemoveTree(work);
    if (installed == 0) return "The package could not be unpacked.";
    return std::to_string(installed) + " themes were installed.";
}

static void GetThemes() {
    if (sBusy.exchange(true)) return;
    sStatus = "Downloading the icon themes…";
    RebuildConfigPanel();
    std::thread([]() { Report(Download(), true); }).detach();
}

}   // namespace SnakeIcons


// =========================================================================
// hDESKBAR (Config > Widgets)
// =========================================================================
// The SnakeTracker Deskbar for Wayland, a program of its own. It is fetched from its repository on GitHub and built in a
// terminal, where everything that happens is seen and the install is confirmed: as a package where makepkg is (Arch and
// its kin), else into ~/.local.
// "Start hDesktop When You Log In": an entry in the desktop's autostart folder (~/.config/autostart).
namespace Autostart {

static constexpr const char* kGroup = "Desktop Entry";

static std::string UserEntry() {
    return std::string(g_get_user_config_dir()) + "/autostart/hdesktop.desktop";
}

// Whether an entry is there and not switched off.
static bool Active(const std::string& path) {
    GKeyFile* file = g_key_file_new();
    bool active = false;
    if (g_key_file_load_from_file(file, path.c_str(), G_KEY_FILE_NONE, nullptr)) {
        active = !g_key_file_get_boolean(file, kGroup, "Hidden", nullptr);
        if (g_key_file_has_key(file, kGroup, "X-GNOME-Autostart-enabled", nullptr))
            active = active && g_key_file_get_boolean(file, kGroup, "X-GNOME-Autostart-enabled", nullptr);
    }
    g_key_file_free(file);
    return active;
}

static bool Enabled() {
    // (the user's own entry, when there is one, overrides the system's)
    return Active(FileExists(UserEntry()) ? UserEntry() : std::string("/etc/xdg/autostart/hdesktop.desktop"));
}

static void Set(bool on) {
    const std::string path = UserEntry();
    GKeyFile* file = g_key_file_new();
    // an entry that is there keeps what it says (its own command, say); switching off only marks it hidden
    if (!g_key_file_load_from_file(file, path.c_str(),
            static_cast<GKeyFileFlags>(G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS), nullptr)) {
        // the installed program, or else this very one
        char* found = g_find_program_in_path("hdesktop");
        if (found == nullptr) found = g_file_read_link("/proc/self/exe", nullptr);
        const std::string program = found != nullptr ? found : "hdesktop";
        g_free(found);
        g_key_file_set_string(file, kGroup, "Type", "Application");
        g_key_file_set_string(file, kGroup, "Name", "hDesktop");
        g_key_file_set_string(file, kGroup, "Comment", "Start the hDesktop dock with the session");
        g_key_file_set_string(file, kGroup, "Exec",
            (program.find(' ') == std::string::npos ? program : ShellQuote(program)).c_str());
        g_key_file_set_string(file, kGroup, "Icon", "user-desktop");
        g_key_file_set_boolean(file, kGroup, "Terminal", FALSE);
    }
    if (on) {
        g_key_file_remove_key(file, kGroup, "Hidden", nullptr);
        if (g_key_file_has_key(file, kGroup, "X-GNOME-Autostart-enabled", nullptr))
            g_key_file_set_boolean(file, kGroup, "X-GNOME-Autostart-enabled", TRUE);
    } else {
        g_key_file_set_boolean(file, kGroup, "Hidden", TRUE);
    }
    g_mkdir_with_parents((std::string(g_get_user_config_dir()) + "/autostart").c_str(), 0755);
    GError* error = nullptr;
    if (!g_key_file_save_to_file(file, path.c_str(), &error))
        WarnLog("cannot write %s: %s\n", path.c_str(), error ? error->message : "?");
    g_clear_error(&error);
    g_key_file_free(file);
}

}   // namespace Autostart

namespace Deskbar {

static std::string Program() {
    if (char* found = g_find_program_in_path("hdeskbar")) {
        const std::string path = found;
        g_free(found);
        return path;
    }
    const std::string local = HomeDir() + "/.local/bin/hdeskbar";
    return FileExists(local) ? local : std::string();
}

static bool Running() {
    bool running = false;
    if (DIR* d = opendir("/proc")) {
        while (struct dirent* e = readdir(d)) {
            if (!g_ascii_isdigit(e->d_name[0])) continue;
            if (Trim(ReadFile(std::string("/proc/") + e->d_name + "/comm")) == "hdeskbar") { running = true; break; }
        }
        closedir(d);
    }
    return running;
}

// The command that runs `script` in a terminal; empty when no terminal is known.
static std::string TerminalFor(const std::string& script) {
    if (!gSettings.terminalCommand.empty()) return gSettings.terminalCommand + " " + ShellQuote(script);
    static const char* const kTerminals[][2] = {{"xdg-terminal-exec", ""}, {"konsole", "-e"}, {"gnome-terminal", "--"},
        {"kgx", "-e"}, {"ptyxis", "--"}, {"xfce4-terminal", "-x"}, {"alacritty", "-e"}, {"kitty", ""}, {"foot", ""},
        {"wezterm", "start --"}, {"xterm", "-e"}};
    // (the desktop's own terminal first)
    std::vector<int> order;
    if (DesktopIs("KDE")) order.push_back(1);
    if (DesktopIs("GNOME")) order.push_back(2);
    for (int i = 0; i < static_cast<int>(sizeof(kTerminals) / sizeof(kTerminals[0])); ++i) order.push_back(i);
    for (int i : order) {
        char* found = g_find_program_in_path(kTerminals[i][0]);
        if (found == nullptr) continue;
        g_free(found);
        return std::string(kTerminals[i][0]) + " " + kTerminals[i][1] + " " + ShellQuote(script);
    }
    return std::string();
}

static const char* const kInstallScript = R"sh(#!/bin/sh
# written by hDesktop: fetches hDeskbar from GitHub, builds it and installs it
set -e
cache="${XDG_CACHE_HOME:-$HOME/.cache}/hdesktop"
source="$cache/hDeskbar"
finish() {
    status=$?
    echo
    [ $status = 0 ] || echo "hDeskbar was not installed."
    printf "Press Enter to close this window. "
    read answer || true
}
trap finish EXIT
echo "Fetching hDeskbar from https://github.com/ablyssx74/hDeskbar"
mkdir -p "$cache"
if [ -d "$source/.git" ]; then
    git -C "$source" fetch origin main
    git -C "$source" reset --hard FETCH_HEAD
else
    git clone https://github.com/ablyssx74/hDeskbar.git "$source"
fi
if command -v makepkg >/dev/null; then
    cd "$source/linux"
    makepkg -sif
    program=/usr/bin/hdeskbar
else
    make -C "$source" clean
    make -C "$source"
    make -C "$source" PREFIX="$HOME/.local" install
    program="$HOME/.local/bin/hdeskbar"
fi
echo
if pgrep -x hdeskbar >/dev/null; then
    echo "hDeskbar is installed. Quit it and start it again to use this version."
elif command -v systemd-run >/dev/null && systemd-run --user --collect -p KillMode=process "$program" >/dev/null 2>&1; then
    echo "hDeskbar is installed and running."
else
    echo "hDeskbar is installed. Start it from the applications menu."
fi
)sh";

static std::string sStatus;

static void Install() {
    const std::string folder = std::string(g_get_user_cache_dir()) + "/hdesktop";
    const std::string script = folder + "/install-hdeskbar.sh";
    sStatus.clear();
    if (g_mkdir_with_parents(folder.c_str(), 0755) != 0 || !g_file_set_contents(script.c_str(), kInstallScript, -1, nullptr)
        || chmod(script.c_str(), 0755) != 0) {
        sStatus = "The install script could not be written.";
    } else {
        const std::string command = TerminalFor(script);
        if (command.empty()) sStatus = "No terminal was found: run " + script + " in one.";
        else {
            LaunchCommand(command);
            sStatus = "The install runs in the terminal window.";
        }
    }
    RebuildConfigPanel();
}

static void Start() {
    const std::string program = Program();
    if (!program.empty()) LaunchCommand(ShellQuote(program));
    sStatus = "hDeskbar was started.";
    RebuildConfigPanel();
}

}   // namespace Deskbar

namespace KWinFx {

// What KWin plays when the workspace changes: Slide and Fade Desktop are the two effects of that kind, and only one of them can
// be on. The values are read from and written to kwinrc, the same file System Settings uses.
struct State {
    int effect = 1;                 // 0 none, 1 slide, 2 fade desktop
    int fadeMs = 250;               // Fade Desktop: how long it takes
    int gap = 45;                   // Slide: the space between workspaces
    bool slideBackground = true;    // Slide: the desktop background slides too
    bool osd = true;                // the name of the workspace shown when it changes
};

static State sState;
static bool sDirty = false;
static bool sLoaded = false;

static bool Available() {
    static int cached = -1;
    if (cached < 0) {
        char* tool = g_find_program_in_path("kwriteconfig6");
        cached = (OnKdePlasma() && tool != nullptr) ? 1 : 0;
        g_free(tool);
    }
    return cached == 1;
}

// kwinrc is a KDE config file (GLib's key file reader refuses some of its lines), so the few values are read by hand.
static State Read() {
    State st;
    std::map<std::string, std::string> values;   // "Group/Key" -> value
    const std::string rc = std::string(g_get_user_config_dir()) + "/kwinrc";
    if (FILE* f = fopen(rc.c_str(), "r")) {
        char line[1024];
        std::string group;
        while (fgets(line, sizeof(line), f)) {
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
            if (text.size() > 2 && text.front() == '[') {
                // ("[Effect-slide]"; a group inside a group is "[A][B]")
                group = text.substr(1, text.rfind(']') - 1);
            } else {
                const size_t eq = text.find('=');
                if (eq != std::string::npos && eq > 0 && text[0] != '#') values[group + "/" + text.substr(0, eq)] = text.substr(eq + 1);
            }
        }
        fclose(f);
    }
    auto flag = [&](const char* key, bool fallback) {
        auto it = values.find(key);
        return it == values.end() ? fallback : it->second == "true";
    };
    auto number = [&](const char* key, int fallback) {
        auto it = values.find(key);
        return it == values.end() || it->second.empty() ? fallback : atoi(it->second.c_str());
    };
    const bool slide = flag("Plugins/slideEnabled", true), fade = flag("Plugins/fadedesktopEnabled", false);
    st.effect = fade ? 2 : (slide ? 1 : 0);
    st.osd = flag("Plugins/desktopchangeosdEnabled", true);
    st.fadeMs = std::clamp(number("Effect-fadedesktop/AnimationDuration", 250), 50, 1000);
    st.gap = std::clamp(number("Effect-slide/HorizontalGap", 45), 0, 200);
    st.slideBackground = flag("Effect-slide/SlideBackground", true);
    return st;
}

static void Load() {
    if (sLoaded) return;
    sLoaded = true;
    sState = Read();
}

static void Write(const char* group, const char* key, const std::string& value) {
    const char* argv[] = {"kwriteconfig6", "--file", "kwinrc", "--group", group, "--key", key, value.c_str(), nullptr};
    g_spawn_sync(nullptr, const_cast<char**>(argv), nullptr,
        static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
}

// Writes the choices to kwinrc and tells KWin to read them again (in a thread: it starts a few programs).
static void Flush() {
    if (!sDirty || !Available()) return;
    sDirty = false;
    const State st = sState;
    std::thread([st]() {
        Write("Plugins", "slideEnabled", st.effect == 1 ? "true" : "false");
        Write("Plugins", "fadedesktopEnabled", st.effect == 2 ? "true" : "false");
        Write("Plugins", "desktopchangeosdEnabled", st.osd ? "true" : "false");
        Write("Effect-fadedesktop", "AnimationDuration", std::to_string(st.fadeMs));
        Write("Effect-slide", "HorizontalGap", std::to_string(st.gap));
        Write("Effect-slide", "VerticalGap", std::to_string(st.gap));
        Write("Effect-slide", "SlideBackground", st.slideBackground ? "true" : "false");
        // (KWin reads the file when it starts; to have it switch now the effects are loaded and unloaded by name, and the one in
        // use is told to read its settings again)
        RunLater([st]() {
            GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
            if (bus == nullptr) return;
            auto effect = [&](const char* method, const char* name) {
                g_dbus_connection_call(bus, "org.kde.KWin", "/Effects", "org.kde.kwin.Effects", method,
                    g_variant_new("(s)", name), nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, nullptr, nullptr);
            };
            effect(st.effect == 1 ? "loadEffect" : "unloadEffect", "slide");
            effect(st.effect == 2 ? "loadEffect" : "unloadEffect", "fadedesktop");
            effect(st.osd ? "loadEffect" : "unloadEffect", "desktopchangeosd");
            if (st.effect == 1) effect("reconfigureEffect", "slide");
            if (st.effect == 2) effect("reconfigureEffect", "fadedesktop");
        });
    }).detach();
}

}   // namespace KWinFx

// =========================================================================
// SETTINGS PANEL (ConfigView / HaikuConfigWindow)
// =========================================================================
class ConfigPanel : public LayerPanel {
public:
    ConfigPanel() {
        BuildWidgets();
        Config cfg;
        cfg.width = kWidth;
        cfg.height = static_cast<int>(fContentHeight);
        cfg.keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND;
        cfg.nameSpace = "hdesktop-settings";
        CreateLayer(cfg);
    }

    void Paint(cairo_t* cr) override {
        const RGBA text{220 / 255.0, 225 / 255.0, 235 / 255.0, 1};
        const RGBA dim{150 / 255.0, 155 / 255.0, 168 / 255.0, 1};
        RoundedRectPath(cr, 0.5, 0.5, width - 1, height - 1, 10);
        cairo_set_source_rgba(cr, 24 / 255.0, 24 / 255.0, 28 / 255.0, 0.98);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 60 / 255.0, 62 / 255.0, 72 / 255.0, 1);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);

        double tw;
        MeasureText("hDesktop settings", 16, true, &tw, nullptr);
        DrawText(cr, "hDesktop settings", (width - tw) / 2, 12, 16, true, text);

        for (size_t i = 0; i < fWidgets.size(); ++i) {
            Widget& w = fWidgets[i];
            bool hovered = static_cast<int>(i) == fHovered;
            switch (w.type) {
                case Widget::kButton: {
                    RoundedRectPath(cr, w.rect.left + 0.5, w.rect.top + 0.5, w.rect.Width() - 1, w.rect.Height() - 1, 4);
                    RGBA base = w.accent;
                    cairo_set_source_rgba(cr, base.r, base.g, base.b, hovered ? 0.35 : 0.18);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, base.r, base.g, base.b, hovered ? 1.0 : 0.7);
                    cairo_stroke(cr);
                    double bw, bh;
                    MeasureText(w.label, 12, false, &bw, &bh);
                    DrawText(cr, w.label, w.rect.left + (w.rect.Width() - bw) / 2, w.rect.top + (w.rect.Height() - bh) / 2,
                        12, false, text);
                    break;
                }
                case Widget::kCheck: {
                    bool on = w.getBool();
                    HRect box{w.rect.left, w.rect.top + 3, w.rect.left + 14, w.rect.top + 17};
                    RoundedRectPath(cr, box.left + 0.5, box.top + 0.5, 13, 13, 2);
                    if (on) SetAccent(cr);
                    else cairo_set_source_rgba(cr, 35 / 255.0, 36 / 255.0, 42 / 255.0, 1);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, 110 / 255.0, 115 / 255.0, 130 / 255.0, hovered ? 1 : 0.7);
                    cairo_stroke(cr);
                    if (on) {
                        cairo_set_source_rgb(cr, 1, 1, 1);
                        cairo_set_line_width(cr, 1.8);
                        cairo_move_to(cr, box.left + 3, box.top + 7);
                        cairo_line_to(cr, box.left + 6, box.top + 10.5);
                        cairo_line_to(cr, box.left + 11, box.top + 3.5);
                        cairo_stroke(cr);
                        cairo_set_line_width(cr, 1);
                    }
                    DrawText(cr, w.label, w.rect.left + 22, w.rect.top + 1, 12, false, w.enabled ? text : dim);
                    if (!w.help.empty()) {
                        bool hh = static_cast<int>(i) == fHelpHover;
                        double cx = (w.helpRect.left + w.helpRect.right) / 2, cy = (w.helpRect.top + w.helpRect.bottom) / 2;
                        cairo_new_path(cr);   // the label text leaves a current point; without this a hairline joins it to the circle
                        cairo_arc(cr, cx, cy, 7, 0, 2 * M_PI);
                        SetAccent(cr, hh ? 0.45 : 0.15);
                        cairo_fill_preserve(cr);
                        cairo_set_source_rgba(cr, 110 / 255.0, 115 / 255.0, 130 / 255.0, hh ? 1 : 0.7);
                        cairo_stroke(cr);
                        double qw, qh;
                        MeasureText("?", 10, true, &qw, &qh);
                        DrawText(cr, "?", cx - qw / 2, cy - qh / 2, 10, true, hh ? text : dim);
                    }
                    break;
                }
                case Widget::kLabel:
                    DrawText(cr, w.label, w.rect.left, w.rect.top, w.small ? 10 : 12, !w.small, w.small ? dim : text,
                        w.rect.Width());
                    break;
                case Widget::kColor: {
                    DrawText(cr, w.label, w.rect.left, w.rect.top, 12, true, text);
                    HRect sw{w.rect.right - 40, w.rect.top, w.rect.right, w.rect.bottom};
                    RoundedRectPath(cr, sw.left + 0.5, sw.top + 0.5, sw.Width() - 1, sw.Height() - 1, 3);
                    if (w.color == gSettings.menuColor) {
                        // (the menus' color: what is in use, which is the Selector Color's tint until it is set)
                        const RGBA inUse = PillGfx::Fill();
                        cairo_set_source_rgb(cr, inUse.r, inUse.g, inUse.b);
                    } else
                        cairo_set_source_rgb(cr, w.color[0] / 255.0, w.color[1] / 255.0, w.color[2] / 255.0);
                    cairo_fill_preserve(cr);
                    if (hovered) { RGBA ring = AccentLight(); cairo_set_source_rgba(cr, ring.r, ring.g, ring.b, 1); }
                    else cairo_set_source_rgba(cr, 110 / 255.0, 115 / 255.0, 130 / 255.0, 1);
                    cairo_set_line_width(cr, hovered ? 2 : 1);
                    cairo_stroke(cr);
                    cairo_set_line_width(cr, 1);
                    break;
                }
                case Widget::kSegmented: {
                    int count = static_cast<int>(w.options.size());
                    float segW = w.rect.Width() / count;
                    int current = w.getInt();
                    for (int s = 0; s < count; ++s) {
                        HRect r{w.rect.left + s * segW, w.rect.top, w.rect.left + (s + 1) * segW, w.rect.bottom};
                        bool sel = (s == current);
                        bool hov = hovered && r.Contains(fMouseX, fMouseY);
                        cairo_rectangle(cr, r.left + 0.5, r.top + 0.5, r.Width() - 1, r.Height() - 1);
                        if (sel) SetAccent(cr);
                        else cairo_set_source_rgba(cr, hov ? 50 / 255.0 : 35 / 255.0, hov ? 52 / 255.0 : 36 / 255.0,
                            hov ? 62 / 255.0 : 42 / 255.0, 1);
                        cairo_fill_preserve(cr);
                        cairo_set_source_rgba(cr, 60 / 255.0, 62 / 255.0, 72 / 255.0, 1);
                        cairo_stroke(cr);
                        double sw, sh;
                        MeasureText(w.options[s], 11, sel, &sw, &sh);
                        DrawText(cr, w.options[s], r.left + (r.Width() - sw) / 2, r.top + (r.Height() - sh) / 2, 11, sel, text);
                    }
                    break;
                }
                case Widget::kSlider: {
                    if (w.compact) {
                        const double v = w.getDouble();
                        char valueBuf[48];
                        snprintf(valueBuf, sizeof(valueBuf), "%s: %d%%", w.label.c_str(), static_cast<int>(std::lround(v)));
                        DrawText(cr, valueBuf, w.rect.left, w.rect.top + 1, 12, false, text);
                        const double trackY = w.rect.top + 9, left = w.trackLeft, tw2 = w.rect.right - w.trackLeft;
                        const double frac = (v - w.min) / (w.max - w.min);
                        RoundedRectPath(cr, left, trackY - 3, tw2, 6, 3);
                        cairo_set_source_rgba(cr, 45 / 255.0, 46 / 255.0, 54 / 255.0, 1);
                        cairo_fill(cr);
                        RoundedRectPath(cr, left, trackY - 3, tw2 * frac, 6, 3);
                        SetAccent(cr);
                        cairo_fill(cr);
                        cairo_arc(cr, left + tw2 * frac, trackY, hovered || fDragging == static_cast<int>(i) ? 8 : 7, 0, 2 * M_PI);
                        cairo_set_source_rgb(cr, 0.92, 0.93, 0.96);
                        cairo_fill(cr);
                        break;
                    }
                    double v = w.getDouble();
                    char valueBuf[48];
                    snprintf(valueBuf, sizeof(valueBuf), "%s: %d", w.label.c_str(), static_cast<int>(std::lround(v)));
                    DrawText(cr, valueBuf, w.rect.left, w.rect.top, 12, false, text);
                    double trackY = w.rect.top + 26;
                    double frac = (v - w.min) / (w.max - w.min);
                    RoundedRectPath(cr, w.rect.left, trackY - 3, w.rect.Width(), 6, 3);
                    cairo_set_source_rgba(cr, 45 / 255.0, 46 / 255.0, 54 / 255.0, 1);
                    cairo_fill(cr);
                    RoundedRectPath(cr, w.rect.left, trackY - 3, w.rect.Width() * frac, 6, 3);
                    SetAccent(cr);
                    cairo_fill(cr);
                    cairo_arc(cr, w.rect.left + w.rect.Width() * frac, trackY, hovered || fDragging == static_cast<int>(i) ? 8 : 7, 0, 2 * M_PI);
                    cairo_set_source_rgb(cr, 0.92, 0.93, 0.96);
                    cairo_fill(cr);
                    double lw;
                    DrawText(cr, w.minLabel, w.rect.left, trackY + 10, 10, false, dim);
                    MeasureText(w.maxLabel, 10, false, &lw, nullptr);
                    DrawText(cr, w.maxLabel, w.rect.right - lw, trackY + 10, 10, false, dim);
                    break;
                }
            }
        }

        if (fHelpHover >= 0) {
            const Widget& w = fWidgets[fHelpHover];
            double hw, hh;
            MeasureText(w.help, 11, false, &hw, &hh);
            double bw = hw + 16, bh = hh + 10;
            double bx = std::min<double>(w.helpRect.left, width - 8 - bw);
            double by = w.helpRect.bottom + 4;
            RoundedRectPath(cr, bx + 0.5, by + 0.5, bw - 1, bh - 1, 4);
            cairo_set_source_rgba(cr, 40 / 255.0, 42 / 255.0, 50 / 255.0, 1);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 110 / 255.0, 115 / 255.0, 130 / 255.0, 1);
            cairo_stroke(cr);
            DrawText(cr, w.help, bx + 8, by + 5, 11, false, text);
        }
    }

    void PointerEnter(double x, double y) override { PointerMotion(x, y); }
    void PointerLeave() override { fHovered = fHelpHover = -1; fMouseX = fMouseY = -1; Redraw(); }

    void PointerMotion(double x, double y) override {
        fMouseX = x;
        fMouseY = y;
        if (fDragging >= 0) {
            SetSliderFromX(fWidgets[fDragging], x);
            Redraw();
            return;
        }
        int hit = WidgetAt(x, y);
        int helpHit = -1;
        for (size_t i = 0; i < fWidgets.size(); ++i)
            if (!fWidgets[i].help.empty() && fWidgets[i].helpRect.Contains(x, y)) helpHit = static_cast<int>(i);
        if (hit != fHovered || helpHit != fHelpHover || (hit >= 0 && fWidgets[hit].type == Widget::kSegmented)) {
            fHovered = hit;
            fHelpHover = helpHit;
            Redraw();
        }
    }

    void PointerButton(int button, bool pressed, uint32_t) override {
        if (button != kButtonLeft) return;
        if (!pressed) {
            if (fDragging >= 0) {
                fDragging = -1;
                SaveConfiguration();
                KWinFx::Flush();
            }
            return;
        }
        int hit = WidgetAt(fMouseX, fMouseY);
        if (hit < 0) return;
        Widget& w = fWidgets[hit];
        switch (w.type) {
            case Widget::kButton:
            case Widget::kColor:
                if (w.onClick) RunLater(w.onClick);
                break;
            case Widget::kCheck:
                if (w.enabled) {
                    w.setBool(!w.getBool());
                    Apply();
                    if (w.changed) w.changed();
                }
                break;
            case Widget::kSegmented: {
                int count = static_cast<int>(w.options.size());
                int s = std::clamp(static_cast<int>((fMouseX - w.rect.left) / (w.rect.Width() / count)), 0, count - 1);
                w.setInt(s);
                Apply();
                if (w.changed) w.changed();
                break;
            }
            case Widget::kSlider:
                fDragging = hit;
                SetSliderFromX(w, fMouseX);
                break;
            default:
                break;
        }
        if (fBuiltPreviews != (gSettings.windowPreviews && gPreviews.Available()) || fRelayoutPending) {
            fRelayoutPending = false;
            Relayout();
        }
        Redraw();
    }

    void Key(xkb_keysym_t sym, const std::string&) override {
        if (sym == XKB_KEY_Escape) Close();
    }

    std::function<void()> onDone;

private:
    struct Widget {
        enum Type { kButton, kCheck, kLabel, kSegmented, kSlider, kColor } type;
        std::string label;
        HRect rect;
        bool enabled = true;
        bool small = false;
        RGBA accent{0.4, 0.45, 0.6, 1};
        std::function<void()> onClick;
        std::function<bool()> getBool;
        std::function<void(bool)> setBool;
        std::vector<std::string> options;
        std::function<int()> getInt;
        std::function<void(int)> setInt;
        double min = 0, max = 1;
        std::string minLabel, maxLabel;
        std::function<double()> getDouble;
        std::function<void(double)> setDouble;
        int* color = nullptr; // kColor: the RGB triple the swatch shows and edits
        std::string pickerTitle;
        const int* colorDefault = nullptr;
        bool compact = false;      // kSlider: the short one on a line of its own with something else
        float trackLeft = 0;       // (and where its track starts)
        std::string help;   // hover text for the [?] badge after a checkbox label
        HRect helpRect;
        std::function<void()> changed;   // called after a check or a segmented choice changed
    };

    static constexpr int kWidth = 560;

    static constexpr float kContentTop = 84;     // under the title and the tab bar
    static constexpr float kFooterHeight = 46;   // About / Shutdown / Close, on every tab
    static constexpr int kTabCount = 6;

    static const char* TabName(int tab) {
        static const char* const names[kTabCount] = {"Dock", "Widgets", "Look", "Wallpaper", "Workspaces", "Themes"};
        return names[tab];
    }

    void BuildWidgets() {
        // The panel is as tall as its tallest tab, so that it does not change size when you change tabs: every tab is built
        // once to measure it, then the one that is shown.
        float tallest = 0;
        for (int tab = 0; tab < kTabCount; ++tab) {
            fWidgets.clear();
            tallest = std::max(tallest, BuildTab(tab));
        }
        fWidgets.clear();
        fContentHeight = tallest + kFooterHeight;

        {
            Widget bar;
            bar.type = Widget::kSegmented;
            for (int tab = 0; tab < kTabCount; ++tab) bar.options.push_back(TabName(tab));
            bar.getInt = [this]() { return fTab; };
            bar.setInt = [this](int v) { if (v != fTab) { fTab = v; fRelayoutPending = true; } };
            bar.rect = HRect{40, 44, kWidth - 40.0f, 70};
            fWidgets.push_back(bar);
        }
        BuildTab(fTab);

        // the footer: the same three buttons on every tab
        const float fy = fContentHeight - kFooterHeight + 8;
        auto footerButton = [&](const std::string& label, RGBA accent, float left, std::function<void()> fn) {
            Widget w;
            w.type = Widget::kButton;
            w.label = label;
            w.accent = accent;
            w.onClick = std::move(fn);
            w.rect = HRect{left, fy, left + 150, fy + 26};
            fWidgets.push_back(w);
        };
        footerButton("About hDesktop", RGBA{0.35, 0.55, 0.86, 1}, 40, []() { ShowAboutAlert(); });
        footerButton("Shutdown hDesktop", RGBA{0.86, 0.3, 0.3, 1}, 205, []() { QuitApplication(); });
        footerButton("Close", RGBA{0.45, 0.47, 0.55, 1}, 370, [this]() { Close(); });
    }

    // The rows of one tab, starting under the tab bar; returns where they end.
    float BuildTab(int tab) {
        float y = kContentTop;
        auto slider = [&](const std::string& label, double min, double max, const char* minL, const char* maxL,
            std::function<double()> get, std::function<void(double)> set) {
            Widget w;
            w.type = Widget::kSlider;
            w.label = label;
            w.min = min;
            w.max = max;
            w.minLabel = minL;
            w.maxLabel = maxL;
            w.getDouble = std::move(get);
            w.setDouble = std::move(set);
            w.rect = HRect{40, y, kWidth - 40.0f, y + 52};
            fWidgets.push_back(w);
            y += 58;
        };
        auto check = [&](const std::string& label, bool* value, float x = 40, bool newRow = true, bool enabled = true,
            const char* help = nullptr, std::function<void()> changed = nullptr) {
            Widget w;
            w.type = Widget::kCheck;
            w.label = label;
            w.enabled = enabled;
            w.getBool = [value]() { return *value; };
            w.setBool = [value](bool v) { *value = v; };
            w.changed = std::move(changed);
            double tw;
            MeasureText(label, 12, false, &tw, nullptr);
            w.rect = HRect{x, y, static_cast<float>(x + 26 + tw), y + 20};
            if (help) {
                w.help = help;
                float cx = w.rect.right + 6;
                w.helpRect = HRect{cx, y + 2, cx + 16, y + 18};
            }
            fWidgets.push_back(w);
            if (newRow) y += 24;
        };
        auto note = [&](const std::string& text, float height = 20) {
            Widget info;
            info.type = Widget::kLabel;
            info.small = true;
            info.label = text;
            info.rect = HRect{40, y + 2, kWidth - 40.0f, y + 16};
            fWidgets.push_back(info);
            y += height;
        };
        // a labelled row of choices; with x0..x1 two of them can share a line (then `newRow` is false for the first)
        auto choice = [&](const std::string& label, std::vector<std::string> options, std::function<int()> get,
            std::function<void(int)> set, std::function<void()> changed = nullptr, float x0 = 40, float x1 = kWidth - 40.0f,
            bool newRow = true) {
            Widget l;
            l.type = Widget::kLabel;
            l.label = label;
            l.rect = HRect{x0, y, x1, y + 16};
            fWidgets.push_back(l);
            Widget c;
            c.type = Widget::kSegmented;
            c.options = std::move(options);
            c.getInt = std::move(get);
            c.setInt = std::move(set);
            c.changed = std::move(changed);
            c.rect = HRect{x0, y + 22, x1, y + 48};
            fWidgets.push_back(c);
            if (newRow) y += 58;
        };
        auto button = [&](const std::string& label, RGBA accent, float left, float width, std::function<void()> fn,
            bool newRow = true) {
            Widget w;
            w.type = Widget::kButton;
            w.label = label;
            w.accent = accent;
            w.onClick = std::move(fn);
            w.rect = HRect{left, y, left + width, y + 26};
            fWidgets.push_back(w);
            if (newRow) y += 34;
        };

        switch (tab) {
            case 0: {   // Dock
                choice("Dock Location:", {"Bottom", "Top"}, []() { return gSettings.dockLocation; },
                    [](int v) { gSettings.dockLocation = v; });
                check("Enable Auto-Hide", &gSettings.autoHide, 40, false);
                check("Keep Dock Above Windows", &gSettings.keepAboveWindows, 317);
                check("Reserve Screen Space", &gSettings.reserveSpace, 40, false, true, "Windows stop at the dock");
                check("Title Overlays: Popup List", &gSettings.titlePopup, 317);
                check("Window Previews", &gSettings.windowPreviews, 40, true, gPreviews.Available(),
                    "Thumbnails when hovering dock icons (KDE Plasma)");
                fBuiltPreviews = gSettings.windowPreviews && gPreviews.Available();
                y += 6;
                if (fBuiltPreviews) {
                    slider("Preview Size", 120, 360, "Small", "Large",
                        []() { return static_cast<double>(gSettings.previewWidth); },
                        [](double v) { gSettings.previewWidth = static_cast<int>(std::lround(v)); });
                }
                slider("Dock Transparency", 0, 100, "Transparent", "Opaque",
                    []() { return gSettings.dockAlpha * 100.0; },
                    [](double v) { gSettings.dockAlpha = static_cast<float>(v / 100.0); });
                slider("Icon Size", 32, 72, "Small", "Large",
                    []() { return static_cast<double>(gSettings.baseIconSize); },
                    [](double v) { gSettings.baseIconSize = static_cast<float>(std::lround(v)); });
                slider("Icon Zoom Size (%)", 100, 250, "None", "Large",
                    []() { return static_cast<double>(std::lround(gSettings.iconZoom * 100.0f)); },
                    [](double v) { gSettings.iconZoom = static_cast<float>(std::lround(v)) / 100.0f; });
                {
                    Widget w;
                    w.type = Widget::kCheck;
                    w.label = "Start hDesktop When You Log In";
                    w.getBool = []() { return Autostart::Enabled(); };
                    w.setBool = [](bool on) { Autostart::Set(on); };
                    double tw;
                    MeasureText(w.label, 12, false, &tw, nullptr);
                    w.rect = HRect{40, y, static_cast<float>(40 + 26 + tw), y + 20};
                    if (!DesktopIs("KDE") && !DesktopIs("GNOME") && !DesktopIs("XFCE")) {
                        w.help = "Hyprland, Sway, niri and the like start programs from their own configuration instead";
                        w.helpRect = HRect{w.rect.right + 6, y + 2, w.rect.right + 22, y + 18};
                    }
                    fWidgets.push_back(w);
                    y += 24;
                }
                note(std::string("Taskbar: ") + gToplevels.BackendName() + "   ·   Workspaces: " + gWorkspaces.BackendName());
                break;
            }
            case 1: {   // Widgets
                note("What the dock shows", 26);
                check("Show Clock", &gSettings.showClock, 40, false);
                check("24-Hour Clock", &gSettings.clock24h, 317);
                check("Show Volume", &gSettings.showVolume, 40, false);
                check("Show CPU Graph", &gSettings.showCpuGraph, 317);
                check("Enable System Tray", &gSettings.showSystemTray, 40, false);
                check("Show Workspace Switcher", &gSettings.workspaceSwitcher, 317, true, gWorkspaces.Available());
                y += 12;
                note("Programs", 26);
                check("Notifications", &gSettings.notificationServer, 40, false, true, "hDesktop shows desktop notifications");
                check("Check for Updates", &gSettings.checkForUpdates, 317);
                y += 12;
                {
                    note("hDeskbar, the SnakeTracker Deskbar", 26);
                    const bool installed = !Deskbar::Program().empty();
                    button(installed ? "Update hDeskbar\u2026" : "Install hDeskbar\u2026", RGBA{0.35, 0.55, 0.86, 1}, 40, 160,
                        []() { Deskbar::Install(); }, !installed || Deskbar::Running());
                    if (installed && !Deskbar::Running())
                        button("Start hDeskbar", RGBA{0.35, 0.55, 0.86, 1}, 215, 140, []() { Deskbar::Start(); });
                    note(!Deskbar::sStatus.empty() ? Deskbar::sStatus
                        : "Built from its source on GitHub, in a terminal where you confirm the install.");
                }
                break;
            }
            case 2: {   // Look
                // "Adjust Dock Color: [swatch]" and "Selector Color: [swatch]" -- a swatch opens the color picker
                static const int kDockDefault[3] = {216, 216, 216};
                static const int kAccentDefault[3] = {70, 110, 200};
                auto colorRow = [&](const char* label, const char* title, int* color, const int* defaults) {
                    Widget w;
                    w.type = Widget::kColor;
                    w.label = label;
                    w.color = color;
                    double tw;
                    MeasureText(w.label, 12, true, &tw, nullptr);
                    w.rect = HRect{40, y, static_cast<float>(40 + tw + 12 + 40), y + 18};
                    w.onClick = [this, color, title, defaults]() {
                        ShowColorPanel(layerSurface, width, height, color, title, defaults);
                    };
                    fWidgets.push_back(w);
                    y += 30;
                };
                {
                    // "Icon Theme": "My icons" and the themes there are, five to a row; "Get Themes" fetches more
                    std::vector<std::string> names = {""};
                    std::string about = "The desktop's own icons.";
                    for (const SnakeIcons::Theme& theme : SnakeIcons::List()) {
                        names.push_back(theme.name);
                        if (theme.name == gSettings.snakeTheme)
                            about = theme.author.empty() ? theme.comment : "By " + theme.author
                                + (theme.license.empty() ? "" : "  (" + theme.license + ")");
                    }
                    Widget l;
                    l.type = Widget::kLabel;
                    l.label = "Icon Theme:";
                    l.rect = HRect{40, y + 5, 200, y + 21};
                    fWidgets.push_back(l);
                    button(SnakeIcons::sBusy ? "Downloading\u2026" : "Get Themes\u2026", RGBA{0.35, 0.55, 0.86, 1},
                        kWidth - 170.0f, 130, []() { SnakeIcons::GetThemes(); }, false);
                    y += 32;
                    const size_t kPerRow = 5;
                    for (size_t first = 0; first < names.size(); first += kPerRow) {
                        Widget c;
                        c.type = Widget::kSegmented;
                        const size_t end = std::min(names.size(), first + kPerRow);
                        const std::vector<std::string> row(names.begin() + first, names.begin() + end);
                        for (const std::string& name : row) c.options.push_back(name.empty() ? "My icons" : name);
                        c.getInt = [row]() {
                            for (size_t i = 0; i < row.size(); ++i)
                                if (row[i] == gSettings.snakeTheme) return static_cast<int>(i);
                            return -1;
                        };
                        c.setInt = [row](int v) {
                            const std::string name = row[v];
                            if (name != gSettings.snakeTheme) RunLater([name]() { SnakeIcons::Apply(name); });
                        };
                        // (all rows as wide per choice as a full one)
                        const float each = (kWidth - 80.0f) / std::min(names.size(), kPerRow);
                        c.rect = HRect{40, y, 40 + each * row.size(), y + 26};
                        fWidgets.push_back(c);
                        y += 30;
                    }
                    note(SnakeIcons::sStatus.empty() ? about : SnakeIcons::sStatus);
                    check("Use the Icon Theme for the Desktop's Programs Too", &gSettings.snakeThemeDesktop, 40, true, true,
                        "File managers and other programs show its icons as well",
                        []() { if (!gSettings.snakeTheme.empty()) RunLater([]() { SnakeIcons::Apply(gSettings.snakeTheme); }); });
                    y += 6;
                }
                choice("Dock Style:", {"Vertical Shelf", "Horizontal Shelf"}, []() { return gSettings.dockShelf; },
                    [](int v) { gSettings.dockShelf = v; });
                check("Dock Background Follows Current Wallpaper", &gSettings.dockFollowWallpaper, 40, true, OnKdePlasma());
                check("Selector Color Follows Current Wallpaper", &gSettings.accentFollowWallpaper, 40, true, OnKdePlasma());
                y += 6;
                // (choosing a colour of one's own ends the following of the wallpaper's; closing the picker as it was does not)
                auto endsFollowing = [this](int* color, bool* follow) {
                    fWidgets.back().onClick = [color, follow, open = fWidgets.back().onClick]() {
                        static int before[3];
                        static int* sColor;
                        static bool* sFollow;
                        static bool followed;
                        sColor = color;
                        sFollow = follow;
                        for (int i = 0; i < 3; ++i) before[i] = color[i];
                        followed = *follow;
                        *follow = false;
                        gColorPanelDoneHook = []() {
                            if (std::equal(before, before + 3, sColor)) *sFollow = followed;
                            gColorPanelDoneHook = nullptr;
                        };
                        open();
                    };
                };
                colorRow("Adjust Dock Color:", "Dock Color", gSettings.dockColor, kDockDefault);
                endsFollowing(gSettings.dockColor, &gSettings.dockFollowWallpaper);
                colorRow("Selector Color:", "Selector Color", gSettings.accentColor, kAccentDefault);
                endsFollowing(gSettings.accentColor, &gSettings.accentFollowWallpaper);
                {
                    // "Menu & Drawer Color": the panel behind the menus and the drawer. Until it is set it is a light tint of
                    // the Selector Color; the picker starts from that, and "Defaults" in it (or choosing the same color again)
                    // puts it back to following the Selector Color.
                    static int sMenuDefault[3];
                    Widget w;
                    w.type = Widget::kColor;
                    w.label = "Menu & Drawer Color:";
                    w.color = gSettings.menuColor;
                    double tw;
                    MeasureText(w.label, 12, true, &tw, nullptr);
                    w.rect = HRect{40, y, static_cast<float>(40 + tw + 12 + 40), y + 18};
                    w.onClick = [this]() {
                        const RGBA derived = PillGfx::DerivedFill();
                        sMenuDefault[0] = static_cast<int>(std::lround(derived.r * 255));
                        sMenuDefault[1] = static_cast<int>(std::lround(derived.g * 255));
                        sMenuDefault[2] = static_cast<int>(std::lround(derived.b * 255));
                        if (gSettings.menuColorAuto)
                            for (int i = 0; i < 3; ++i) gSettings.menuColor[i] = sMenuDefault[i];
                        gSettings.menuColorAuto = false;
                        gColorPanelDoneHook = []() {
                            const RGBA d = PillGfx::DerivedFill();
                            const int want[3] = {static_cast<int>(std::lround(d.r * 255)), static_cast<int>(std::lround(d.g * 255)),
                                static_cast<int>(std::lround(d.b * 255))};
                            bool same = true;
                            for (int i = 0; i < 3; ++i) same = same && std::abs(gSettings.menuColor[i] - want[i]) <= 1;
                            if (same) gSettings.menuColorAuto = true;
                            gColorPanelDoneHook = nullptr;
                        };
                        ShowColorPanel(layerSurface, width, height, gSettings.menuColor, "Menu & Drawer Color", sMenuDefault);
                    };
                    fWidgets.push_back(w);
                    // the drawer's transparency, on the same line as the color
                    Widget t;
                    t.type = Widget::kSlider;
                    t.compact = true;
                    t.label = "Transparency";
                    t.min = 0;
                    t.max = 80;
                    t.getDouble = []() { return static_cast<double>(gSettings.drawerTransparency); };
                    t.setDouble = [](double v) { gSettings.drawerTransparency = static_cast<int>(std::lround(v)); };
                    const float left = w.rect.right + 36;
                    double lw = 0;
                    MeasureText("Transparency: 80%", 12, false, &lw, nullptr);
                    t.rect = HRect{left, y, kWidth - 40.0f, y + 18};
                    t.trackLeft = left + static_cast<float>(lw) + 12;
                    fWidgets.push_back(t);
                    y += 30;
                }
                y += 4;
                check("Snake Trail", &gSettings.snakeTrail, 40, false, true, "Menu highlight stays joined across submenus");
                check("Flat Selector", &gSettings.snakeFlat, 317, true, true,
                    "Menu highlight in one flat colour (off: light top and dark bottom edges)");
                y += 6;
                std::vector<std::string> effects(kEffectNames, kEffectNames + kEffectCount);
                effects[0] = "No Effects";
                std::vector<std::string> opening = effects;
                opening[kEffectExplode] = "Implode";
                choice("Open App Effects:", opening, []() { return gSettings.openEffect; }, [](int v) { gSettings.openEffect = v; });
                choice("Close App Effects:", effects, []() { return gSettings.closeEffect; }, [](int v) { gSettings.closeEffect = v; });
                slider("Effect Speed (ms)", 200, 1500, "Fast", "Slow",
                    []() { return static_cast<double>(gSettings.effectDurationMs); },
                    [](double v) { gSettings.effectDurationMs = static_cast<int>(std::lround(v)); });
                break;
            }
            case 3: {   // Wallpaper
                if (!Wallpaper::Available()) {
                    note("The wallpaper is changed through KDE Plasma (plasma-apply-wallpaperimage), which was not found here.", 24);
                    break;
                }
                note(Wallpaper::sStatus.empty() ? "Changes the desktop picture by itself" : Wallpaper::sStatus, 24);
                check("Change the wallpaper automatically", &gSettings.wallpaperOn, 40, true, true, nullptr, [this]() {
                    Wallpaper::Schedule();
                    if (gSettings.wallpaperOn) {
                        Wallpaper::ApplyFill();
                        Wallpaper::Next(gSettings.wallpaperPerWorkspace ? gWorkspaces.ActiveId() : std::string());
                    }
                });
                y += 4;
                {
                    // any number of sources can be on: each time, one of them is picked at random
                    Widget l;
                    l.type = Widget::kLabel;
                    l.label = "Pictures from (any of them):";
                    l.rect = HRect{40, y, kWidth - 40.0f, y + 16};
                    fWidgets.push_back(l);
                    y += 24;
                    static const char* const kKeys[] = {"folders", "bing", "wikimedia", "wallhaven", "picsum", "artic"};
                    static const char* const kNames[] = {"Folders", "Bing", "Wikimedia", "Wallhaven", "Picsum", "Art Institute"};
                    for (int i = 0; i < 6; ++i) {
                        const std::string key = kKeys[i];
                        Widget w;
                        w.type = Widget::kCheck;
                        w.label = kNames[i];
                        w.getBool = [key]() { return gSettings.wallpaperSources.count(key) > 0; };
                        w.setBool = [key](bool on) {
                            if (on) gSettings.wallpaperSources.insert(key);
                            else if (gSettings.wallpaperSources.size() > 1) gSettings.wallpaperSources.erase(key);   // (one stays on)
                        };
                        w.changed = [this]() { fRelayoutPending = true; Wallpaper::Schedule(); };
                        const float x = 40 + (i % 3) * 180;
                        double tw;
                        MeasureText(w.label, 12, false, &tw, nullptr);
                        w.rect = HRect{x, y, static_cast<float>(x + 26 + tw), y + 20};
                        fWidgets.push_back(w);
                        if (i % 3 == 2) y += 24;
                    }
                    y += 4;
                }
                if (gSettings.wallpaperSources.count("folders") > 0) {
                    for (size_t i = 0; i < gSettings.wallpaperFolders.size() && i < 4; ++i) {
                        Widget l;
                        l.type = Widget::kLabel;
                        l.small = true;
                        l.label = gSettings.wallpaperFolders[i];
                        l.rect = HRect{40, y + 5, kWidth - 130.0f, y + 19};
                        fWidgets.push_back(l);
                        button("Remove", RGBA{0.55, 0.4, 0.4, 1}, kWidth - 110.0f, 70, [this, i]() {
                            if (i < gSettings.wallpaperFolders.size()) {
                                gSettings.wallpaperFolders.erase(gSettings.wallpaperFolders.begin() + i);
                                SaveConfiguration();
                                Relayout();
                                Redraw();
                            }
                        }, false);
                        fWidgets.back().rect.bottom = y + 22;
                        y += 26;
                    }
                    if (gSettings.wallpaperFolders.size() < 4)
                        button("Add folder...", RGBA{0.35, 0.55, 0.86, 1}, 40, 130, [this]() {
                            Wallpaper::ChooseFolder([](std::string path) {
                                if (std::find(gSettings.wallpaperFolders.begin(), gSettings.wallpaperFolders.end(), path) ==
                                        gSettings.wallpaperFolders.end())
                                    gSettings.wallpaperFolders.push_back(path);
                                SaveConfiguration();
                                RebuildConfigPanel();
                            });
                        });
                    y += 4;
                }
                choice("Change every:", {"1 min", "5 min", "15 min", "30 min", "1 hour", "6 hours", "1 day"},
                    []() { return gSettings.wallpaperInterval; }, [](int v) { gSettings.wallpaperInterval = v; },
                    []() { Wallpaper::Schedule(); });
                choice("Order:", {"Random", "In order"}, []() { return gSettings.wallpaperRandom ? 0 : 1; },
                    [](int v) { gSettings.wallpaperRandom = (v == 0); }, nullptr, 40, 200, false);
                choice("Placement:", {"Fill", "Fit", "Stretch", "Tile"}, []() { return gSettings.wallpaperFill; },
                    [](int v) { gSettings.wallpaperFill = v; }, []() { Wallpaper::ApplyFill(); }, 220, kWidth - 40.0f);
                check("A picture of its own on each workspace", &gSettings.wallpaperPerWorkspace, 40, true,
                    gWorkspaces.Available(), nullptr, []() {
                        Wallpaper::Schedule();
                        // (the workspace you are on gets its picture now; the others when you go to them, or at the next change)
                        if (gSettings.wallpaperPerWorkspace) { Wallpaper::ApplyFill(); Wallpaper::WorkspaceChanged(); }
                    });
                y += 6;
                button("Next picture", RGBA{0.35, 0.55, 0.86, 1}, 40, 150, []() {
                    Wallpaper::Next(gSettings.wallpaperPerWorkspace ? gWorkspaces.ActiveId() : std::string());
                });
                {
                    // the title and credit of the picture on the desktop (this workspace's, when each has its own), on two lines
                    std::string text = Wallpaper::CurrentDescription();
                    for (int line = 0; line < 2 && !text.empty(); ++line) {
                        std::string shown = text;
                        double tw;
                        MeasureText(shown, 10, false, &tw, nullptr);
                        if (tw > kWidth - 80) {
                            size_t cut = shown.size();
                            while (cut > 8) {
                                cut = shown.rfind(' ', cut - 1);
                                if (cut == std::string::npos || cut < 8) { cut = std::min<size_t>(shown.size(), 70); break; }
                                MeasureText(shown.substr(0, cut), 10, false, &tw, nullptr);
                                if (tw <= kWidth - 80) break;
                            }
                            shown = text.substr(0, cut);
                            text = cut < text.size() ? text.substr(cut + (text[cut] == ' ' ? 1 : 0)) : "";
                        } else {
                            text.clear();
                        }
                        note(shown, 15);
                    }
                }
                break;
            }
            case 4: {   // Workspaces
                if (!KWinFx::Available()) {
                    note("The workspace effects are KWin's (KDE Plasma); kwriteconfig6 was not found here.", 24);
                    break;
                }
                KWinFx::Load();
                note("What KWin plays when you go to another workspace", 26);
                choice("Effect:", {"None", "Slide", "Fade Desktop"}, []() { return KWinFx::sState.effect; },
                    [](int v) { KWinFx::sState.effect = v; KWinFx::sDirty = true; }, [this]() { fRelayoutPending = true; });
                if (KWinFx::sState.effect == 1) {
                    slider("Gap between workspaces (px)", 0, 200, "None", "Wide",
                        []() { return static_cast<double>(KWinFx::sState.gap); },
                        [](double v) { KWinFx::sState.gap = static_cast<int>(std::lround(v)); KWinFx::sDirty = true; });
                    check("Slide the desktop background too", &KWinFx::sState.slideBackground, 40, true, true, nullptr,
                        []() { KWinFx::sDirty = true; });
                } else if (KWinFx::sState.effect == 2) {
                    slider("Fade time (ms)", 50, 1000, "Fast", "Slow",
                        []() { return static_cast<double>(KWinFx::sState.fadeMs); },
                        [](double v) { KWinFx::sState.fadeMs = static_cast<int>(std::lround(v)); KWinFx::sDirty = true; });
                }
                check("Show the workspace name when switching", &KWinFx::sState.osd, 40, true, true, nullptr,
                    []() { KWinFx::sDirty = true; });
                y += 8;
                note("These are KWin's own settings (the ones System Settings > Window Management >", 18);
                note("Desktop Effects changes), so they apply to every program.", 18);
                break;
            }
            case 5: {   // Themes
                choice("Theme:", {"Default", "XP Style", "XP Dark", "11 Style", "11 Dark", "QNX", "QNX Dark"}, []() { return gSettings.theme; },
                    [](int v) { gSettings.theme = v; }, [this]() { fRelayoutPending = true; });
                if (!ThemedShell()) {
                    note("Default is the dock. A theme puts a taskbar and a Start menu in its place.", 18);
                    if (OnKdePlasma() && FramesPluginInstalled() && FramesThemeInstalled("b6+r")) {
                        y += 8;
                        check("Haiku window title bars (b6+r)", &gSettings.haikuFrames, 40, true, true, nullptr,
                            []() { SwitchWindowFrames(true); });
                        note("Turn it off to go back to the title bars you had.", 18);
                    }
                    break;
                }
                if (OnKdePlasma()) {
                    if (ThemeFramesAvailable(gSettings.theme))
                        note("Window title bars change to match, and Default brings back the Haiku ones.", 18);
                    else note("Matching title bars need hDesktop installed with its window decoration (see the Readme).", 18);
                    y += 8;
                }
                if (QnxStyle(gSettings.theme)) {
                    note("A shelf down the right edge with the programs, a system monitor, a player and the", 18);
                    note("workspaces, and a taskbar with a Launch menu, in the look of QNX Neutrino.", 18);
                    if (OnKdePlasma()) note("A Plasma panel at the bottom moves to the top edge and hides until Default is back.", 18);
                    y += 8;
                    note("The Widgets tab chooses what the taskbar shows: clock, volume and tray. Click a", 18);
                    note("title on the shelf to close or open what is under it.", 18);
                    break;
                }
                if (ElevenStyle(gSettings.theme)) {
                    note("A taskbar along the bottom edge, with the Start button and the programs in its middle,", 18);
                    note("and a Start menu with a search line, in the look of Windows 11.", 18);
                } else {
                    note("A taskbar along the bottom edge, with a button for every program, the tray and the", 18);
                    note("clock, and a Start menu in two columns, in the look of Windows XP.", 18);
                }
                if (OnKdePlasma()) note("A Plasma panel at the bottom moves to the top edge and hides until Default is back.", 18);
                y += 8;
                check("Taskbar Background Follows Current Wallpaper", &gSettings.themeBarFollows);
                check("Selector Follows Current Wallpaper", &gSettings.themeSelectorFollows);
                y += 8;
                note("The Widgets tab chooses what the taskbar shows: clock, volume, CPU graph, tray", 18);
                note("and workspace switcher.", 18);
                break;
            }
        }
        return y;
    }

    int WidgetAt(double x, double y) const {
        for (size_t i = 0; i < fWidgets.size(); ++i) {
            HRect r = fWidgets[i].rect;
            if (fWidgets[i].type == Widget::kSlider && fWidgets[i].compact) { r.left = fWidgets[i].trackLeft - 8; r.right += 8; r.bottom += 4; }
            else if (fWidgets[i].type == Widget::kSlider) { r.top += 14; r.bottom = r.top + 26; r.left -= 8; r.right += 8; }
            if (fWidgets[i].type != Widget::kLabel && r.Contains(x, y)) return static_cast<int>(i);
        }
        return -1;
    }

    void SetSliderFromX(Widget& w, double x) {
        const double left = w.compact ? w.trackLeft : w.rect.left, span = w.compact ? w.rect.right - w.trackLeft : w.rect.Width();
        double frac = std::clamp((x - left) / span, 0.0, 1.0);
        double v = w.min + frac * (w.max - w.min);
        if (std::lround(v) == std::lround(w.getDouble())) return;
        w.setDouble(v);
        if (gDock) gDock->SettingsChanged();
        if (gDrawer) gDrawer->Redraw();
    }

    void Apply() {
        SaveConfiguration();
        gNotifications.SetEnabled(gSettings.notificationServer);
        KWinFx::Flush();
        if (gDock) gDock->SettingsChanged();
    }

    void Close() {
        if (onDone) onDone();
    }

public:
    void Rebuild() { Relayout(); Redraw(); }

private:

    // The preview-size slider only exists while previews are on: rebuild the
    // rows and resize the panel when that flips.
    void Relayout() {
        fWidgets.clear();
        fHovered = -1;
        fDragging = -1;
        BuildWidgets();
        if (layerSurface) {
            zwlr_layer_surface_v1_set_size(layerSurface, kWidth, static_cast<uint32_t>(fContentHeight));
            wl_surface_commit(surface);
        }
    }

    bool fBuiltPreviews = false;
    bool fRelayoutPending = false;   // a choice changed which rows there are
    int fTab = gInitialSettingsTab;
    std::vector<Widget> fWidgets;
    float fContentHeight = 560;
    int fHovered = -1;
    int fHelpHover = -1;
    int fDragging = -1;
    double fMouseX = -1, fMouseY = -1;
};

static std::unique_ptr<ConfigPanel> gConfig;

static void RedrawConfigPanel() {
    if (gConfig) gConfig->Redraw();
}

static void RebuildConfigPanel() {
    // (later: it may be asked for from inside a click handler of the very widgets that are made again)
    RunLater([]() { if (gConfig) gConfig->Rebuild(); });
}

static void ShowConfigPanel() {
    if (gConfig) return;
    gConfig = std::make_unique<ConfigPanel>();
    auto close = []() {
        if (!gConfig) return;
        // The color picker is a popup of this panel: it has to go first.
        if (gColorPanel) gColorPanel->Cancel();
        ConfigPanel* raw = gConfig.release();
        RunLater([raw]() { delete raw; });
    };
    gConfig->onDone = close;
    gConfig->onClosed = close;
}

// =========================================================================
// UPDATE CHECKER (libcurl, as in the Haiku build)
// =========================================================================
static size_t CurlWriteCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    static_cast<std::string*>(userp)->append(static_cast<char*>(contents), size * nmemb);
    return size * nmemb;
}

static int FlattenVersion(const char* s) {
    int a = 0, b = 0, c = 0;
    const char* v = strchr(s, 'v');
    if (v == nullptr || sscanf(v, "v%d.%d.%d", &a, &b, &c) != 3) {
        const char* d = s;
        while (*d && !isdigit(static_cast<unsigned char>(*d))) ++d;
        sscanf(d, "%d.%d.%d", &a, &b, &c);
    }
    return a * 1000000 + b * 1000 + c;
}

// Desktop notification (BNotification's equivalent). `done` is told whether a
// notification server actually took it -- there may be none running (bare
// compositors, or plasmashell not up), and then the caller can fall back.
static void SendNotification(const std::string& title, const std::string& body,
    std::function<void(bool shown)> done = nullptr) {
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus == nullptr) {
        if (done) done(false);
        return;
    }
    GVariantBuilder actions, hints;
    g_variant_builder_init(&actions, G_VARIANT_TYPE("as"));
    g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&hints, "{sv}", "desktop-entry", g_variant_new_string("hdesktop"));
    auto* cb = new std::function<void(bool)>(std::move(done));
    g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
        "org.freedesktop.Notifications", "Notify",
        g_variant_new("(susssasa{sv}i)", "hDesktop", 0u, "system-software-update", title.c_str(), body.c_str(),
            &actions, &hints, -1),
        G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
        [](GObject* source, GAsyncResult* res, gpointer data) {
            auto* cb = static_cast<std::function<void(bool)>*>(data);
            GError* err = nullptr;
            GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
            if (reply) {
                g_variant_unref(reply);
            } else {
                DebugLog("notification not shown: %s\n", err ? err->message : "unknown error");
                g_clear_error(&err);
            }
            if (*cb) (*cb)(reply != nullptr);
            delete cb;
        }, cb);
    g_object_unref(bus);
}

// The update window (linux/update_window.cpp, a program of its own, in Qt): what changed, the download with its checksum,
// the install. It is under build/ in a source tree, in ../lib/hdesktop once installed. False when it is not there.
static bool StartUpdateWindow(const std::string& remote)
{
    int a = 0, b = 0, c = 0;
    const char* digits = remote.c_str();
    while (*digits != '\0' && !g_ascii_isdigit(*digits))
        digits++;
    if (sscanf(digits, "%d.%d.%d", &a, &b, &c) != 3)
        return false;
    const std::string version = std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c);
    char* number = g_file_read_link("/proc/self/exe", nullptr);
    if (number == nullptr)
        return false;
    char* here = g_path_get_dirname(number);
    g_free(number);
    const std::string folder = here;
    g_free(here);
    const char* running = APP_LOCAL_VERSION;
    while (*running != '\0' && !g_ascii_isdigit(*running))
        running++;
    for (const std::string& program : {folder + "/build/linux/hdesktop-update", folder + "/../lib/hdesktop/hdesktop-update"}) {
        if (!g_file_test(program.c_str(), G_FILE_TEST_IS_EXECUTABLE))
            continue;
        char* quoted = g_shell_quote(program.c_str());
        // (in a scope of its own, so that restarting hDesktop from it does not end it)
        RunDetached(std::string(quoted) + " --name hDesktop --repo ablyssx74/hdesktop --package hdesktop-git --tag v" + version
            + " --version " + version + " --running " + running + " --pid " + std::to_string(getpid()));
        g_free(quoted);
        return true;
    }
    return false;
}

// The newest version that has a package of this program for this machine, as "v1.2.3", from GitHub's list of releases;
// empty when none has one. (The VERSION file also counts releases made only for other systems.)
static std::string NewestLinuxRelease(const std::string& releases)
{
    struct utsname machine;
    if (uname(&machine) != 0) return std::string();
    const std::string start = "/hdesktop-git-", end = std::string("-") + machine.machine + ".pkg.tar.zst";
    std::string newest;
    int best = 0;
    for (size_t at = releases.find(start); at != std::string::npos; at = releases.find(start, at + 1)) {
        const size_t name = at + start.size(), quote = releases.find('"', name);
        if (quote == std::string::npos) break;
        // (the end of a download address: the name, then the closing quote)
        const std::string rest = releases.substr(name, quote - name);
        if (rest.size() < end.size() || rest.compare(rest.size() - end.size(), end.size(), end) != 0
            || rest.find_first_of("/ \\") != std::string::npos) continue;
        int a = 0, b = 0, c = 0;
        if (sscanf(rest.c_str(), "%d.%d.%d", &a, &b, &c) != 3) continue;
        const int number = a * 1000000 + b * 1000 + c;
        if (number <= best) continue;
        best = number;
        newest = "v" + std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c);
    }
    return newest;
}

static void StartUpdateChecker() {
    if (!gSettings.checkForUpdates) return;
    std::thread([]() {
        // Let the dock finish its first frames first.
        std::this_thread::sleep_for(std::chrono::seconds(5));
        CURL* curl = curl_easy_init();
        if (curl == nullptr) return;
        std::string buffer;
        const char* url = getenv("HDESKTOP_UPDATE_URL");       // (for testing)
        curl_easy_setopt(curl, CURLOPT_URL, url != nullptr ? url
            : "https://api.github.com/repos/ablyssx74/hdesktop/releases?per_page=100");
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, CurlWriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "hdesktop/1.0");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        CURLcode res = curl_easy_perform(curl);
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(curl);
        if (res != CURLE_OK || (status != 200 && status != 0)) {     // (a file: URL has no HTTP status)
            DebugLog("update check failed: %s (HTTP %ld)\n", curl_easy_strerror(res), status);
            return;
        }
        std::string remote = NewestLinuxRelease(buffer);
        DebugLog("update check: local %s, remote %s\n", APP_LOCAL_VERSION, remote.c_str());
        if (!remote.empty() && FlattenVersion(remote.c_str()) > FlattenVersion(APP_LOCAL_VERSION)) {
            g_idle_add([](gpointer p) -> gboolean {
                auto* newer = static_cast<std::string*>(p);
                const std::string remote = *newer;
                delete newer;
                if (StartUpdateWindow(remote)) return G_SOURCE_REMOVE;
                const std::string message = "A newer version of hDesktop is available! (" + remote + ")";
                // Without that window: a desktop notification first; with no notification server
                // answering, the dock's own alert says it instead.
                SendNotification("Update Available", message, [message](bool shown) {
                    DebugLog("update notification %s\n", shown ? "shown" : "failed, showing an alert");
                    if (shown) return;
                    ShowAlert("Update Available", message + "\n\nYou are running " APP_LOCAL_VERSION ".",
                        {"Later", "Open GitHub"}, [](int choice) {
                            if (choice == 1) OpenUri("https://github.com/ablyssx74/hDesktop");
                        }, 1);
                });
                return G_SOURCE_REMOVE;
            }, new std::string(remote));
        } else if (!remote.empty()) {
            DebugLog("update check: up to date\n");
        }
    }).detach();
}

// =========================================================================
// MAIN
// =========================================================================
static void PrintUsage(const char* argv0) {
    printf("Usage: %s [options]\n"
           "  -d, --debug          print diagnostic output\n"
           "  -o, --output NAME    put the dock on this output (e.g. DP-1)\n"
           "  -v, --version        print the version and exit\n"
           "  -h, --help           show this help\n", argv0);
}

// A second dock on top of the first would be confusing; hold a bus name. The name
// includes the Wayland display, so one dock runs per compositor session: KDE on one
// tty and Sway on another both share the user's bus, and each gets its own dock.
static bool AcquireSingleInstance() {
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus == nullptr) return true; // no bus: nothing to coordinate with
    std::string name = "net.epluribusunix.hDesktop";
    if (const char* display = g_getenv("WAYLAND_DISPLAY")) {
        // Bus-name elements allow letters, digits, '_' and '-' and can't start with a digit.
        std::string element;
        for (const char* c = display; *c; ++c) element += (g_ascii_isalnum(*c) || *c == '_' || *c == '-') ? *c : '_';
        if (!element.empty()) {
            if (g_ascii_isdigit(element[0])) element = "d" + element;
            name += "." + element;
        }
    }
    GVariant* reply = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "RequestName", g_variant_new("(su)", name.c_str(), 4u /* DO_NOT_QUEUE */),
        G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
    if (reply == nullptr) return true;
    guint32 result = 0;
    g_variant_get(reply, "(u)", &result);
    g_variant_unref(reply);
    return result == 1 || result == 4; // primary owner / already owner
}

int main(int argc, char* argv[]) {
    std::string outputOverride;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--debug") == 0) {
            gDebugEnabled = true;
        } else if ((strcmp(argv[i], "-o") == 0 || strcmp(argv[i], "--output") == 0) && i + 1 < argc) {
            outputOverride = argv[++i];
        } else if (strcmp(argv[i], "--fetch-wallpaper") == 0 && i + 1 < argc) {
            // (for trying the wallpaper sources without the dock: fetches one picture, prints its file and leaves)
            curl_global_init(CURL_GLOBAL_DEFAULT);
            srand(static_cast<unsigned>(time(nullptr)));
            std::string id, problem;
            int next = 0;
            const std::string file = Wallpaper::Pick({argv[++i]}, {}, true, 0, "", &id, &next, &problem);
            printf("%s\n", file.empty() ? ("failed: " + problem).c_str() : file.c_str());
            return file.empty() ? 1 : 0;
        } else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("hDesktop %s (Wayland)\n", APP_LOCAL_VERSION);
            return 0;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            PrintUsage(argv[0]);
            return 0;
        } else {
            PrintUsage(argv[0]);
            return 1;
        }
    }

    // libcurl's global init isn't thread-safe; do it before the checker thread.
    curl_global_init(CURL_GLOBAL_DEFAULT);
    signal(SIGPIPE, SIG_IGN);

    LoadConfiguration();
    srand(static_cast<unsigned>(time(nullptr)) ^ static_cast<unsigned>(getpid()));
    Wallpaper::Schedule();
    if (!outputOverride.empty()) gSettings.output = outputOverride;

    // (HDESKTOP_TEST_INSTANCE=1: a second dock for a test next to the running one)
    if (!g_getenv("HDESKTOP_TEST_INSTANCE") && !AcquireSingleInstance()) {
        WarnLog("hDesktop is already running.\n");
        return 0;
    }

    gWl.display = wl_display_connect(nullptr);
    if (gWl.display == nullptr) {
        WarnLog("cannot connect to a Wayland compositor (is WAYLAND_DISPLAY set?)\n");
        return 1;
    }
    gWl.registry = wl_display_get_registry(gWl.display);
    wl_registry_add_listener(gWl.registry, &kRegistryListener, nullptr);
    wl_display_roundtrip(gWl.display);
    // Attach the window/workspace listeners before anything else dispatches:
    // the compositor announces existing windows right after the bind, and
    // events for a proxy without a listener are silently dropped.
    gToplevels.Init();
    gWorkspaces.Init();
    wl_display_roundtrip(gWl.display); // output names/scales, seat capabilities, initial windows

    if (gWl.compositor == nullptr || gWl.shm == nullptr) {
        WarnLog("the compositor is missing core Wayland interfaces\n");
        return 1;
    }
    if (gWl.layerShell == nullptr) {
        WarnLog("this compositor doesn't support wlr-layer-shell, which hDesktop needs to place the dock.\n"
                "Supported: KDE Plasma (KWin), Hyprland, Sway, niri, labwc, Wayfire, COSMIC, river.\n"
                "GNOME/Mutter is not supported.\n");
        return 1;
    }
    if (!gSettings.output.empty() && FindOutput(gSettings.output) == nullptr) {
        WarnLog("output '%s' not found, letting the compositor choose\n", gSettings.output.c_str());
    }
    if (!InitEgl()) {
        WarnLog("could not set up OpenGL through EGL\n");
        return 1;
    }

    InstallPreviewHooks();
    gMainLoop = g_main_loop_new(nullptr, FALSE);
    gIconTheme = new IconTheme();
    SnakeIcons::Start();
    gApps = new AppDatabase();

    // Installed/removed applications: refresh the database and every
    // pointer into it.
    GAppInfoMonitor* monitor = g_app_info_monitor_get();
    g_signal_connect(monitor, "changed", G_CALLBACK(+[](GAppInfoMonitor*, gpointer) {
        RunLater([]() {
            gApps->Reload();
            if (gDock) gDock->AppsReloaded();
            if (gDrawer) gDrawer->RebuildList();
        });
    }), nullptr);

    gVolume.Init();
    gTray.Init();
    if (gSettings.notificationServer) gNotifications.Init();
    if (!gToplevels.Available()) {
        WarnLog("no window-management protocol available: the taskbar part of the dock is disabled.\n");
        if (gWl.plasmaWindows == nullptr && DesktopIs("KDE")) {
            WarnLog("On KDE Plasma, install hDesktop (make -f Makefile.linux install) so KWin grants it "
                    "org_kde_plasma_window_management.\n");
        }
    }

    gDock = new DockEngine();
    gDock->Create();
    ApplyTheme();
    gOnOutputsChanged = []() { if (gDock) gDock->RequestRender(); };

    AttachWaylandSource();
    g_unix_signal_add(SIGINT, [](gpointer) -> gboolean { QuitApplication(); return G_SOURCE_REMOVE; }, nullptr);
    g_unix_signal_add(SIGTERM, [](gpointer) -> gboolean { QuitApplication(); return G_SOURCE_REMOVE; }, nullptr);

    StartUpdateChecker();
    // (for looking at the settings without a click: HDESKTOP_OPEN_SETTINGS=<tab number>)
    if (const char* open = g_getenv("HDESKTOP_OPEN_SETTINGS")) {
        gInitialSettingsTab = atoi(open);
        RunAfter(1500, []() { ShowConfigPanel(); });
    }
    g_main_loop_run(gMainLoop);

    LeaveTheme();       // (the Plasma panels back where they were)
    gMenus.CloseAll();
    gMenus.CloseHover();
    gDrawer.reset();
    gConfig.reset();
    gAlerts.clear();
    gNotifications.Shutdown();
    wl_display_flush(gWl.display);
    curl_global_cleanup();
    return 0;
}

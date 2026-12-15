// The wallpaper behind a taskbar, for the themes whose taskbar follows it, and the colour it suggests for the selector: the
// current wallpaper's file and placement as Tracker keeps them, the blurred picture of the whole screen (gDockBackdrop), and the
// accent colour (gWallpaperAccent). Shared by hDesktop and SnakeTracker's Deskbar. Needs of its host, defined before it: gDockLocation
// and kDockLocationTop (the bar's edge),.
#ifndef SHELL_WALLPAPER_H
#define SHELL_WALLPAPER_H

#include <Autolock.h>
#include <Bitmap.h>
#include <Directory.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <Locker.h>
#include <Node.h>
#include <Path.h>
#include <Screen.h>
#include <String.h>
#include <TranslationUtils.h>
#include <fs_attr.h>
#include <InterfaceDefs.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>

#include "shell_types.h"

#include "wallpaper_color.h"

// Mirrors BPrivate::BackgroundImage::Mode (tracker/BackgroundImage.h) -- the numeric
// values are what Tracker actually writes into the "be:bgndimginfomode" attribute.
enum HaikuWallpaperMode {
    kWallpaperAtOffset    = 0, // "Manual" placement in Backgrounds prefs
    kWallpaperCentered    = 1,
    kWallpaperScaledToFit = 2,
    kWallpaperTiled       = 3
};

struct HaikuWallpaperInfo {
    BString path;
    int32   mode = kWallpaperScaledToFit;
    BPoint  offset = BPoint(0.0f, 0.0f);
};


static HaikuWallpaperInfo GetActiveHaikuWallpaperInfo() {
    HaikuWallpaperInfo result;
    BPath desktopPath;

    // 1. Get the current active workspace index (0-indexed) and convert to a bitmask
    int32 currentWorkspaceIndex = current_workspace();
    uint32 currentWorkspaceMask = 1 << currentWorkspaceIndex;

    // 2. Resolve and attach to the Desktop directory node
    if (find_directory(B_DESKTOP_DIRECTORY, &desktopPath) == B_OK) {
        BNode desktopNode(desktopPath.Path());
        attr_info info;

        if (desktopNode.InitCheck() == B_OK &&
            desktopNode.GetAttrInfo("be:bgndimginfo", &info) == B_OK && info.size > 0) {

            char* buffer = new(std::nothrow) char[info.size];
            if (buffer != nullptr) {
                if (desktopNode.ReadAttr("be:bgndimginfo", info.type, 0, buffer, info.size) == info.size) {
                    BMessage container;
                    if (container.Unflatten(buffer) == B_OK) {

                        HaikuWallpaperInfo fallback;
                        bool haveFallback = false;
                        bool haveMatch = false;

                        // 3. Loop through the array to find the match for our current workspace
                        for (int32 index = 0; ; index++) {
                            int32 workspaceMask = 0;

                            // Check if we reached the end of the data matrix
                            if (container.FindInt32("be:bgndimginfoworkspaces", index, &workspaceMask) != B_OK) {
                                break;
                            }

                            bool matchesCurrentWorkspace =
                                (static_cast<uint32>(workspaceMask) & currentWorkspaceMask) != 0;

                            HaikuWallpaperInfo entry;
                            bool hasValidPath = false;

                            const char* extractedPath = nullptr;
                            if (container.FindString("be:bgndimginfopath", index, &extractedPath) == B_OK
                                && extractedPath != nullptr && extractedPath[0] != '\0') {

                                BEntry imageFile(extractedPath);
                                if (imageFile.Exists() && !imageFile.IsDirectory()) {
                                    hasValidPath = true;
                                    entry.path = extractedPath;

                                    // Placement mode and (for "Manual" placement) the offset,
                                    // both stored at the same array index as the path/workspaces.
                                    int32 mode = kWallpaperScaledToFit;
                                    container.FindInt32("be:bgndimginfomode", index, &mode);
                                    entry.mode = mode;

                                    BPoint offset(0.0f, 0.0f);
                                    container.FindPoint("be:bgndimginfooffset", index, &offset);
                                    entry.offset = offset;
                                }
                            }

                            // This array entry explicitly owns our current workspace -- whether
                            // or not it actually has an image assigned -- so it's authoritative
                            // either way. We never fall back to a different workspace's picture
                            // just because this one was set to "None".
                            if (matchesCurrentWorkspace) {
                                result = entry; // stays empty (no path) when hasValidPath is false
                                haveMatch = true;
                                break;
                            }

                            // Fallback if no specific workspace match is found later
                            if (hasValidPath && !haveFallback) {
                                fallback = entry;
                                haveFallback = true;
                            }
                        }

                        // If no specific workspace rule matched, fall back to the first valid image found
                        if (!haveMatch) {
                            result = fallback;
                        }
                    }
                }
                delete[] buffer;
            }
        }
    }

    return result;
}


// SnakeTracker's "One picture across all monitors" (Wallpaper tab): read from SnakeTracker's settings file (Tracker/SnakeSettings); false when not set, or with one monitor.
static bool WallpaperSpansMonitors() {
    // (asked for on every frame drawn, from more than one thread: the file is read twice a second at most, and the answer
    // is only ever replaced whole, so that no thread sees a false one while another is working it out)
    static volatile int32 answer = 0;
    static volatile int64 asked = -1000000;
    static BLocker lock("hDesktop wallpaper span");
    if (system_time() - asked < 500000) return answer != 0;
    BAutolock locked(lock);
    if (system_time() - asked < 500000) return answer != 0;
    bool span = false;
    BPath path;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK && path.Append("Tracker/SnakeSettings") == B_OK) {
        if (FILE* file = fopen(path.Path(), "r")) {
            char line[256];
            while (fgets(line, sizeof(line), file) != nullptr)
                if (strncmp(line, "SnakeWallpaperSpan ", 19) == 0)
                    span = strncmp(line + 19, "on", 2) == 0 || strncmp(line + 19, "1", 1) == 0 || strncmp(line + 19, "true", 4) == 0;
            fclose(file);
        }
    }
    if (span) {
        BScreen screen(B_MAIN_SCREEN_ID);
        span = screen.IsValid() && screen.SetToNext() == B_OK;
    }
    answer = span ? 1 : 0;
    asked = system_time();
    return span;
}

// The area the wallpaper's picture is placed on: the main screen, or all monitors together when the picture spans them.
static BRect WallpaperFrame() {
    BScreen screen(B_MAIN_SCREEN_ID);
    BRect frame = screen.Frame();
    if (WallpaperSpansMonitors()) {
        for (int32 i = 0; i < 16 && screen.SetToNext() == B_OK; i++)
            frame = frame | screen.Frame();
    }
    return frame;
}

// The blurred picture the dock's panel is drawn with: the whole screen as the wallpaper covers it, small (drawn large
// again, smoothly). Made by the thread below, taken over by the engine when its number changes.
struct DockBackdrop {
    std::vector<uint8> pixels;      // BGRA, width * height
    std::vector<uint8> plain;       // the same without the veil, for a style's taskbar
    int width = 0, height = 0;
    rgb_color mean = {0, 0, 0, 255};     // of the strip at the dock's edge of the screen
};
static DockBackdrop gDockBackdrop;
static BLocker gDockBackdropLock("hDesktop dock backdrop");
static volatile int32 gDockBackdropSerial = 0;     // 0: none yet

static void MakeDockBackdrop(const HaikuWallpaperInfo& info, const BBitmap* picture, rgb_color ground) {
    const BRect screen = WallpaperFrame();
    const float screenW = screen.Width() + 1.0f, screenH = screen.Height() + 1.0f;
    const int shrink = 12;
    const int width = std::max(2, static_cast<int>(screenW) / shrink), height = std::max(2, static_cast<int>(screenH) / shrink);
    const bool usable = picture != nullptr && picture->InitCheck() == B_OK
        && (picture->ColorSpace() == B_RGB32 || picture->ColorSpace() == B_RGBA32);
    const float imageW = usable ? picture->Bounds().Width() + 1.0f : 0.0f;
    const float imageH = usable ? picture->Bounds().Height() + 1.0f : 0.0f;
    std::vector<float> small(static_cast<size_t>(width) * height * 3), smooth;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            float sum[3] = { 0.0f, 0.0f, 0.0f };
            for (int j = 0; j < 3; ++j) {
                for (int i = 0; i < 3; ++i) {
                    const float sx = (x + (i + 0.5f) / 3.0f) * screenW / width;
                    const float sy = (y + (j + 0.5f) / 3.0f) * screenH / height;
                    float ix = -1.0f, iy = -1.0f;
                    if (usable) {     // (the places of the picture as DrawWallpaperLayer() puts it)
                        if (info.mode == kWallpaperCentered) {
                            ix = sx - (screenW - imageW) / 2.0f;
                            iy = sy - (screenH - imageH) / 2.0f;
                        } else if (info.mode == kWallpaperAtOffset) {
                            ix = sx - info.offset.x;
                            iy = sy - info.offset.y;
                        } else if (info.mode == kWallpaperTiled) {
                            ix = std::fmod(sx - (screenW - imageW) / 2.0f, imageW);
                            iy = std::fmod(sy - (screenH - imageH) / 2.0f, imageH);
                            if (ix < 0.0f) ix += imageW;
                            if (iy < 0.0f) iy += imageH;
                        } else {
                            const float scale = std::max(screenW / imageW, screenH / imageH);
                            ix = (sx - (screenW - imageW * scale) / 2.0f) / scale;
                            iy = (sy - (screenH - imageH * scale) / 2.0f) / scale;
                        }
                    }
                    if (ix >= 0.0f && iy >= 0.0f && ix < imageW && iy < imageH) {
                        const uint8* pixel = static_cast<const uint8*>(picture->Bits())
                            + static_cast<size_t>(iy) * picture->BytesPerRow() + static_cast<size_t>(ix) * 4;
                        sum[0] += pixel[0]; sum[1] += pixel[1]; sum[2] += pixel[2];
                    } else {
                        sum[0] += ground.blue; sum[1] += ground.green; sum[2] += ground.red;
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
    const int first = (gDockLocation == kDockLocationTop) ? 0 : height - strip;
    float mean[3] = { 0.0f, 0.0f, 0.0f };
    for (int y = first; y < first + strip; ++y)
        for (int x = 0; x < width; ++x)
            for (int c = 0; c < 3; ++c) mean[c] += small[(static_cast<size_t>(y) * width + x) * 3 + c];
    for (int c = 0; c < 3; ++c) mean[c] /= static_cast<float>(strip) * width;
    const bool dark = 0.0722f * mean[0] + 0.7152f * mean[1] + 0.2126f * mean[2] < 135.0f;
    const float veil = dark ? 0.0f : 255.0f, strength = dark ? 0.35f : 0.40f;

    BAutolock lock(gDockBackdropLock);
    gDockBackdrop.width = width;
    gDockBackdrop.height = height;
    gDockBackdrop.pixels.assign(static_cast<size_t>(width) * height * 4, 255);
    gDockBackdrop.plain.assign(static_cast<size_t>(width) * height * 4, 255);
    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i)
        for (int c = 0; c < 3; ++c) gDockBackdrop.plain[i * 4 + c] = static_cast<uint8>(small[i * 3 + c] + 0.5f);
    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i)
        for (int c = 0; c < 3; ++c)
            gDockBackdrop.pixels[i * 4 + c] = static_cast<uint8>(small[i * 3 + c] + (veil - small[i * 3 + c]) * strength + 0.5f);
    gDockBackdrop.mean = rgb_color{static_cast<uint8>(mean[2] + (veil - mean[2]) * strength),
        static_cast<uint8>(mean[1] + (veil - mean[1]) * strength), static_cast<uint8>(mean[0] + (veil - mean[0]) * strength), 255};
    atomic_add(const_cast<int32*>(&gDockBackdropSerial), 1);
}


// The two kinds of change a call of ShellFollowWallpaper() reports.
enum { kWallpaperBackdropMade = 1, kWallpaperAccentChanged = 2 };

// Follows the wallpaper of the workspace shown (called a couple of times a second): when it, its placement or the workspace's
// colour has changed since `seen`, the picture behind a taskbar is made again (`panel`) and the selector colour is taken from
// it (`selector`). Returns what was done, as the two flags above.
static int ShellFollowWallpaper(bool selector, bool panel, BString& seen) {
    const HaikuWallpaperInfo info = GetActiveHaikuWallpaperInfo();
    const rgb_color ground = BScreen(B_MAIN_SCREEN_ID).DesktopColor(current_workspace());
    BString key(info.path);
    time_t changed = 0;
    if (info.path.Length() > 0) BEntry(info.path.String()).GetModificationTime(&changed);
    key << "|" << static_cast<int64>(changed) << "|" << info.mode << "|" << info.offset.x << "," << info.offset.y
        << "|" << static_cast<int32>((ground.red << 16) | (ground.green << 8) | ground.blue) << "|" << selector
        << panel << "|" << static_cast<int32>(gDockLocation) << "|" << WallpaperSpansMonitors();
    if (key == seen) return 0;
    seen = key;
    int done = 0;
    BBitmap* picture = info.path.Length() > 0 ? BTranslationUtils::GetBitmap(info.path.String()) : nullptr;
    if (panel) {
        MakeDockBackdrop(info, picture, ground);
        done |= kWallpaperBackdropMade;
    }
    if (selector) {
        rgb_color color = {0, 0, 0, 255};
        const bool found = picture != nullptr && SnakeWallpaperColor::Suggest(picture, &color);
        if (found != gHaveWallpaperAccent || (found && (color.red != gWallpaperAccent.red
                || color.green != gWallpaperAccent.green || color.blue != gWallpaperAccent.blue))) {
            if (found) gWallpaperAccent = color;
            gHaveWallpaperAccent = found;
            done |= kWallpaperAccentChanged;
        }
    }
    delete picture;
    return done;
}

#endif

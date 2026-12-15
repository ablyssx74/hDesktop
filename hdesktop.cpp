/*
 * Copyright 2026, Kris Beazley hDesktop@epluribusunix.net
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include <Alert.h>
#include <strings.h>
#include <unistd.h>
#include <Region.h>
#include <functional>
#include <algorithm>
#include <AppKit.h>
#include <AppMisc.h>
#include <AppServerLink.h>
#include <atomic> // gDirectCaptureVerified and friends -- see their own comment
#include <Autolock.h>
#include <Bitmap.h>
#include <Button.h>
#include <CheckBox.h>
#include <ControlLook.h>
#include <cmath>
#include <csetjmp> // sigsetjmp/siglongjmp -- SetupDirectCaptureIfNeeded()'s SIGSEGV/SIGBUS safety net
#include <cstdint> // uintptr_t -- FastFramebufferCopy()'s own alignment check
#include <cstdio>
#include <fstream>
#include <sstream>
#include <image.h>
#include <FilePanel.h>
#include <set>
extern char** environ;
#include <cstdlib>
#include <cstdarg>
#include <cstring>
#include <ctime>
#include <curl/curl.h>
#include <DirectWindow.h> // BDirectWindow -- see SetupDirectCaptureIfNeeded()
#include <Deskbar.h>
#include <Directory.h>
#include <SymLink.h>
#include <Entry.h>
#include <File.h>
#include <AppFileInfo.h>
#include <FindDirectory.h>
#include <KernelExport.h>
#include <Font.h>
#include <fs_attr.h>
#include <GL/gl.h>
#include <GL/glu.h>
#include <DecoratorPrivate.h>
#include <memory>
#include "compat/hd_paths.h"
#include <pwd.h>
#include <GradientLinear.h>
#include <IconUtils.h>
#include <InterfaceDefs.h>
#include <InterfaceKit.h>
#include <iostream>
#include <Locker.h>
#include <map>
#ifndef HD_VITRUVIAN   // (Vitruvian has no Media Kit)
#include <MediaNode.h>
#include <MediaRoster.h>
#endif
#include <MessageRunner.h>
#include <MenuItem.h>
#include <Message.h>
#include <MessageFilter.h>
#include <Mime.h> // create_app_meta_mime() -- the tray helper
#include <Messenger.h>
#include <MenuField.h>
#include <Node.h>
#include <NodeInfo.h>
#include <NodeMonitor.h>
#include <Notification.h>
#include <OS.h>
#ifndef HD_VITRUVIAN
#include <ParameterWeb.h>
#endif
#include <Path.h>
#include <Picture.h> // BPicture -- TitleListPreviewView's own round-rect clip
#include <PopUpMenu.h>
#include <Rect.h>
#include <Roster.h>
#ifdef HD_VITRUVIAN
#include <RosterPrivate.h>
#endif
#include <Screen.h>
#include <ScrollView.h>
#include <signal.h> // sigaction/raise -- SetupDirectCaptureIfNeeded()'s SIGSEGV/SIGBUS safety net
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>

// ===========================================================================================================
// COMPOSITED DESKTOP (RenkuOS): when app_server composites the desktop, a window can be truly transparent
// (B_TRANSPARENT_WINDOW), so the dock does not paint the wallpaper behind itself to fake it. The dock is then
// drawn offscreen with an alpha channel and shown in a native transparent window. Haiku without a compositor
// keeps the old way: this is decided at run time (is_composited_desktop() is looked up by name).
// ===========================================================================================================
#ifndef B_TRANSPARENT_BACKGROUND
#define B_TRANSPARENT_BACKGROUND 0x00040000UL   // RenkuOS only (a view that draws no background of its own: the parent is drawn behind it)
#endif
#ifndef B_TRANSPARENT_WINDOW
#define B_TRANSPARENT_WINDOW 0x80000000   // RenkuOS only; on Haiku the flag does not exist (and the compositor path never runs)
#endif
// The window flag that makes a window's own alpha count: RenkuOS has B_TRANSPARENT_WINDOW; Looncraz's compositor (BPrivate::
// is_compositing_enabled(), in Haiku's own libbe) has B_COMPOSITE_WINDOW. Set where the compositor is detected.
static uint32 gHdTransparentWindowFlag = 0x80000000;
#undef B_TRANSPARENT_WINDOW
#define B_TRANSPARENT_WINDOW gHdTransparentWindowFlag
static bool gCompositor = false;
#ifdef HD_VITRUVIAN
// (the desktop user may not run systemctl for this: the system is asked as the Deskbar asks it)
static void HdShutDown(bool restart, bool askFirst = false) {
    BRoster roster;
    BRoster::Private(roster).ShutDown(restart, askFirst, false);
}

// The volume is PipeWire's, through wpctl (there is no Media Kit): a thread of its own runs it, so that the dock never waits
// for a program to start. It reads the level once a second and sends the latest one asked for.
static int32 gVolumeKnown = -1;    // the level in thousandths, 0 when muted; -1 until it has been read
static int32 gVolumeWanted = -1;   // the level to set, -1 when there is none
static sem_id gVolumeAsked = -1;

static int32 VolumeThread(void*) {
    for (;;) {
        const int32 wanted = atomic_get_and_set(&gVolumeWanted, -1);
        if (wanted >= 0) {
            char command[160];
            snprintf(command, sizeof(command), "wpctl set-volume @DEFAULT_AUDIO_SINK@ %d.%d%% >/dev/null 2>&1%s",
                (int)(wanted / 10), (int)(wanted % 10),
                wanted > 0 ? " && wpctl set-mute @DEFAULT_AUDIO_SINK@ 0 >/dev/null 2>&1" : "");
            std::system(command);
        } else if (FILE* out = popen("LC_ALL=C wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", "r")) {
            char line[128];
            int whole = 0, hundredths = 0;
            if (fgets(line, sizeof(line), out) != nullptr && sscanf(line, "Volume: %d.%2d", &whole, &hundredths) == 2) {
                const int32 level = strstr(line, "MUTED") != nullptr ? 0 : std::min(1000, whole * 1000 + hundredths * 10);
                if (atomic_get(&gVolumeWanted) < 0) atomic_set(&gVolumeKnown, level);
            }
            pclose(out);
        }
        acquire_sem_etc(gVolumeAsked, 1, B_RELATIVE_TIMEOUT, 1000000);
        while (acquire_sem_etc(gVolumeAsked, 1, B_RELATIVE_TIMEOUT, 0) == B_OK) {}
    }
    return 0;
}

static void StartVolumeThread() {
    if (gVolumeAsked >= 0) return;
    gVolumeAsked = create_sem(0, "hdesktop volume");
    const thread_id thread = spawn_thread(VolumeThread, "hdesktop volume", B_LOW_PRIORITY, nullptr);
    if (thread >= 0) resume_thread(thread);
}
#endif
// The dock is shown in a BWindow of hdesktop's own, drawn offscreen, not in SDL's window: on a composited desktop, and always
// on Vitruvian, whose SDL has no video driver for its app_server (there the transparency is faked, as without a compositor).
#ifdef HD_VITRUVIAN
static const bool gNativeDock = true;
#else
#define gNativeDock gCompositor
#endif
static PFNGLBLENDFUNCSEPARATEPROC gHdBlendFuncSeparate = nullptr;

// Alpha written by blending must stay "over" alpha: with the usual (SRC_ALPHA, ONE_MINUS_SRC_ALPHA) the colour channels are
// then premultiplied by alpha (the offscreen buffer starts as transparent black), and alpha accumulates correctly.
static inline void hdBlendFunc(GLenum sfactor, GLenum dfactor) {
    if (gCompositor && gHdBlendFuncSeparate != nullptr && sfactor == GL_SRC_ALPHA && dfactor == GL_ONE_MINUS_SRC_ALPHA)
        gHdBlendFuncSeparate(sfactor, dfactor, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    else
        glBlendFunc(sfactor, dfactor);
}
#define glBlendFunc(s, d) hdBlendFunc((s), (d))

// On a transparent window a shape drawn "over" the clear background has to keep its own alpha (B_ALPHA_COMPOSITE); the usual
// B_ALPHA_OVERLAY is for drawing over an opaque background and would leave the clear pixels clear.
static inline alpha_function hdAlphaOverlay() {
    static const bool legacy = (getenv("HDESKTOP_LEGACY_ALPHA") != nullptr);   // (for comparing: popups look wrong with it)
    return (gCompositor && !legacy) ? B_ALPHA_COMPOSITE : B_ALPHA_OVERLAY;
}
#define B_ALPHA_OVERLAY hdAlphaOverlay()
// The flag for the popups that used to paint a capture of the screen behind them to fake their round corners.
static inline uint32 hdTransparentPopupFlag() { return gCompositor ? (uint32)B_TRANSPARENT_WINDOW : 0u; }
#include <SDL2/SDL_syswm.h>
#include <dlfcn.h>
#include <set>
#include <Shape.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <StorageKit.h>
#include <String.h>
#include <string>
#include <SupportDefs.h>
#include <SupportKit.h>
#include <TranslationUtils.h>
#include <vector>
#include <View.h>
#include <Volume.h>
#include <VolumeRoster.h>
#include "shell/tray_helper.h"
#include "shell/wallpaper_color.h"
#include "icon_theme.h"
#include "Bitmaps.h"          // (Tracker's own pictures of the Trash)
#include <Window.h>
#include <NavMenu.h>
#include <WindowInfo.h>
#include <InterfacePrivate.h>

// The version comes from the VERSION file: the Makefile passes it in (-DAPP_LOCAL_VERSION="v1.0.62").
#ifndef APP_LOCAL_VERSION
#error "APP_LOCAL_VERSION is not set: build with the Makefile, which takes it from the VERSION file"
#endif

class HaikuGlDesktopEngine;
class HaikuAppDrawerWindow;
HaikuAppDrawerWindow* gActiveDrawerInstance = nullptr;
BWindow* gActiveConfigInstance = nullptr;
bool gDebugEnabled = false; // Set by -d / --debug on the command line

// Prints only when hdesktop was launched with -d / --debug; a no-op otherwise.
static void DebugLog(const char* fmt, ...) {
    if (!gDebugEnabled) return;
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fflush(stderr);
}

bool autoHideEnabled = false;
bool showSystemTray = true;
bool dockAlwaysOnTop = false;      // (a first start on a composited desktop turns it on, see main())
#include "shell/shell_types.h"
bool gKeepMaximizedClear = true;   // Config > Dock: a maximized window stops at the dock, as at the Deskbar
// Title overlays: Haiku mode (the popup window list -- see
// TitleListPreviewWindow's own comment for what it replaced and why) is the
// only mode offered now, and can still be switched off from the Config
// window. SDL mode (the original single-line hover label + auto-focus) is
// retired: its checkbox is hidden and it's forced off at load, so an old
// settings file can't turn it back on.
bool fShowTitleOverlaysHaiku = true;
bool fShowTitleOverlaysSDL = false;
bool fShowWorkspaceSwitcher = true;
// Dock widgets that can each be turned off from the Config window, the same
// way as the workspace switcher above. All shown by default.
bool fShowClock = true;
bool fShowVolume = true;
bool fShowCpuGraph = true;
// The Eyeballs widget: eyes of hdesktop's own that follow the pointer, in the system tray or beside the clock (also beside the
// clock while the system tray is off). Only one set of eyes shows: with the Deskbar's "Who is watching you?" there too, the
// user is asked which (gEyeballsOverOther: asked already, and Eyeballs was the answer).
bool fShowEyeballs = false;
enum EyeballsPlace { kEyeballsInTray = 0, kEyeballsBesideClock = 1 };
int32 gEyeballsPlace = kEyeballsInTray;
bool gEyeballsOverOther = false;
int32 gTrayIconPercent = 200;   // Config > Widgets: the size of the tray's items, 100 (as in the Deskbar) to 200
static const int32 kTrayIconPercentMin = 100, kTrayIconPercentMax = 200;
static const char* const kEyeballsItemName = "hDesktopEyeballs";   // its item in the dock's tray
static bool EyeballsBesideClock() { return fShowEyeballs && (gEyeballsPlace == kEyeballsBesideClock || !showSystemTray); }

// The CPU monitor that "Show CPU Graph" shows: hdesktop's own graph, or ProcessController's item in the dock's tray.
enum CpuMonitorStyle { kCpuMonitorGraph = 0, kCpuMonitorProcessController = 1 };
int32 gCpuMonitorStyle = kCpuMonitorGraph;   // (settings saved without the choice keep ProcessController: LoadConfiguration)

// The workspace switcher that "Show Workspace Switcher" shows: hdesktop's own, or the system's in the dock's tray. The
// system's is not a picture that could be taken from the Deskbar: app_server draws it, live, into any view that asks for
// it, so it is shown in a small window of its own laid over its place in the tray.
enum WorkspaceStyle { kWorkspaceStyleOwn = 0, kWorkspaceStyleSystem = 1 };
int32 gWorkspaceStyle = kWorkspaceStyleSystem;
static const char* const kSystemWorkspacesItemName = "hDesktopSystemWorkspaces";   // its item in the dock's tray
static bool SystemWorkspacesWanted() { return fShowWorkspaceSwitcher && gWorkspaceStyle == kWorkspaceStyleSystem && showSystemTray; }
// (hdesktop's own shows when it is chosen, and while the system tray is off)
static bool WorkspaceSwitcherShown() { return fShowWorkspaceSwitcher && !SystemWorkspacesWanted(); }

// Config > Widgets > Clock: hDesktop's own, or the Deskbar's clock in the dock's tray, with its tool tip and its menu.
enum ClockStyle { kClockStyleOwn = 0, kClockStyleDeskbar = 1 };
int32 gClockStyle = kClockStyleDeskbar;
static bool DeskbarClockWanted() { return fShowClock && gClockStyle == kClockStyleDeskbar && showSystemTray; }
static bool ClockWidgetShown() { return fShowClock && !DeskbarClockWanted(); }

// Config > Widgets > Volume: hDesktop's slider, or the system's volume item in the dock's tray; never both.
enum VolumeStyle { kVolumeStyleOwn = 0, kVolumeStyleSystem = 1 };
int32 gVolumeStyle = kVolumeStyleSystem;
bool gSystemVolumeMissing = false;     // chosen, but not in the Deskbar: the slider stands in
#ifdef HD_VITRUVIAN
const char* const kSystemVolumeItemName = "AudioMixer";         // (Vitruvian's volume item in the Deskbar)
#else
const char* const kSystemVolumeItemName = "MediaReplicant";
#endif
static bool SystemVolumeChosen() { return fShowVolume && gVolumeStyle == kVolumeStyleSystem; }
static bool VolumeSliderShown() { return fShowVolume && !(SystemVolumeChosen() && showSystemTray && !gSystemVolumeMissing); }

// The separators between the dock's parts, set with a right click in the space between two of them: the two the dock
// has of its own ("launchers", "trash") can be taken away, and one can be put after anything else.
static std::set<std::string> gSeparatorsOff = { "launchers", "trash" }, gSeparatorsAdded;   // (new installs: none)

bool fShowAppCpu = true;   // Config > Widgets > App CPU Overlays: how busy each app is, beside its icon

static bool IsProcessControllerItem(const std::string& name) {
    return name == "ProcessController" || name == "ProcessControllerView";
}
// hdesktop has a ProcessController of its own in the tray, made by that app's code, whether the Deskbar has one or not.
static const char* const kOwnProcessControllerItemName = "hDesktopProcessController";
static bool gProcessControllerMissing = false;   // it could not be loaded: the graph shows
static bool ProcessControllerWanted() {
    return fShowCpuGraph && gCpuMonitorStyle == kCpuMonitorProcessController && showSystemTray && !gProcessControllerMissing;
}
// (items that are windows of their own laid over the tray: the dock draws only their place, and gets no clicks there)
static bool IsHostedTrayItem(const std::string& name) {
    return name == kSystemWorkspacesItemName || name == kOwnProcessControllerItemName;
}
static BMessenger gConfigViewMessenger;   // the open settings view, told when the answer changes the check box

// Which screen edge the dock is pinned to. Left/Right are intentionally not
// offered in the settings UI yet -- the dock's layout, hit-testing, and
// drag/drop are all built around a horizontal strip, so supporting a
// vertical (left/right) dock needs a follow-up pass of its own.
enum DockLocation {
    kDockLocationBottom = 0,
    kDockLocationTop    = 1
};
int32 gDockLocation = kDockLocationBottom;

// If the user's Deskbar sits along the same edge of the screen as the dock (at the top, in either corner of it, or all along it;
// the same at the bottom), the dock goes to the other edge, so the two do not overlap. Done when hdesktop starts, from where the
// Deskbar is then; a Deskbar on the left or right edge leaves the dock where it was set.
static void AvoidDeskbarEdge() {
    BDeskbar deskbar;
    for (int i = 0; i < 25 && !deskbar.IsRunning(); ++i) snooze(200000);   // (the Deskbar may still be starting)
    if (!deskbar.IsRunning()) return;
    bool expanded = false;
    const deskbar_location location = deskbar.Location(&expanded);
    const bool atTop = location == B_DESKBAR_TOP || location == B_DESKBAR_LEFT_TOP || location == B_DESKBAR_RIGHT_TOP;
    const bool atBottom = location == B_DESKBAR_BOTTOM || location == B_DESKBAR_LEFT_BOTTOM || location == B_DESKBAR_RIGHT_BOTTOM;
    std::cout << "[i] hDesktop: the Deskbar is at the " << (atTop ? "top" : atBottom ? "bottom" : "side") << " (location "
        << static_cast<int>(location) << ")" << std::endl;
    if (atTop && gDockLocation == kDockLocationTop) {
        gDockLocation = kDockLocationBottom;
        std::cout << "[i] hDesktop: the dock moves to the bottom, clear of the Deskbar" << std::endl;
    } else if (atBottom && gDockLocation == kDockLocationBottom) {
        gDockLocation = kDockLocationTop;
        std::cout << "[i] hDesktop: the dock moves to the top, clear of the Deskbar" << std::endl;
    }
}

bool fShowWindowThumbnails = false;
// Settings > "Show thumbnails only when windows are": which windows get a thumbnail. Minimized: a card with a picture for each
// minimized window in the hover list (like the Linux build); Restored: the preview above the icon of a window that can be seen (the
// way it was before); Both.
enum { kThumbsMinimized = 0, kThumbsRestored = 1, kThumbsBoth = 2 };
int32 gThumbnailMode = kThumbsMinimized;
bool fShowAdvancedOptions = false;

rgb_color gNavAccent = {70, 110, 200, 255};
// Settings > Use System Colors (Selector Color): the dock's menus take Haiku's own menu colours (Appearance preferences)
// in place of the Selector Color. Settings > Drawer Color: the drawer's panel colour (until it is set, a light tint of
// the Selector Color), and its own Use System Colors.
// Settings > Rounded Edges: the popups' corners (the title overlays, the Tracker menu, the menus the dock opens) and the dock's
// small tiles (the CPU graph, the workspace switcher, the clock's capsule) are rounded, which for a window means a capture of the
// screen behind it. Off, they are square.
bool gNavRoundedEdges = true;
bool gNavUseSystemColors = false;
bool gDrawerUseSystemColors = false;
bool gDrawerColorAuto = true;
// "Drawer Color Follows Current Wallpaper": the drawer's panel and lit pills take their colour from the wallpaper, as the selector does.
bool gDrawerFollowWallpaper = true;
rgb_color gDrawerColor = {185, 200, 234, 255};
// Settings > Drawer Transparency (RenkuOS, where a window can be see-through): how see-through the drawer's panel is, in percent;
// the icons and the text stay as they are. 0 is the opaque panel. Without a compositor there is nothing to see through.
int gDrawerTransparency = 25;
inline bool DrawerIsTranslucent() { return gCompositor && gDrawerTransparency > 0; }

// "Selector/Deskbar Follow Current Wallpaper": the selector takes a colour from the wallpaper of the workspace shown (see
// wallpaper_color.h; SnakeTracker's Deskbar follows it too, with the wallpaper behind it). A wallpaper nearly without colour
// leaves the chosen one. On unless Haiku's own colours are asked for.
bool gNavFollowWallpaper = true;
// "Dock Background Follows Current Wallpaper": the dock's panel is the wallpaper behind it, softly blurred under a light or
// dark veil (as SnakeTracker's Deskbar is), in place of the colour of Haiku's Appearance settings.
bool gDockFollowWallpaper = true;
// Config > Look > Dock Style: the dock's panel stands upright behind the icons (the vertical shelf), or lies flat as a shelf
// the icons stand on, which mirrors them (the horizontal shelf; a dock at the top of the screen keeps the upright panel).
enum { kShelfVertical = 0, kShelfHorizontal = 1 };
int32 gDockShelf = kShelfHorizontal;

// The selector's colour in use: Haiku's menu selection colour, the wallpaper's, or the chosen one.
inline rgb_color NavAccentColor() {
    if (gNavUseSystemColors) {
        rgb_color c = ui_color(B_MENU_SELECTION_BACKGROUND_COLOR);
        c.alpha = 255;
        return c;
    }
    if (gNavFollowWallpaper && gHaveWallpaperAccent) return gWallpaperAccent;
    return gNavAccent;
}

// Live window preview thumbnails (taskbar hover). Sizing for the popup
// window's content area -- see ThumbnailPreviewWindow, which is a small
// separate BWindow - same pattern as WorkspacePreviewWindow's right-click popup
// Card width in px -- the "Thumbnail Size" slider's value; the height keeps
// the original 200:140 proportions.
int32 fThumbnailSize = 200;
// RenkuOS: the compositor keeps every window's pixels in a buffer of its own, and app_server hands them out with
// AS_READ_WINDOW_PIXELS ('RWpx'): the window as it is, scaled down to fit a size, also while other windows cover it, and a small
// picture of a window that is minimized. An app_server that does not know the request answers B_ERROR; it is then not tried again
// (0), and the screen is read as before. -1: not tried yet, 1: works.
static std::atomic<int> gServerWindowRead(-1);
// The hover list shows a picture of each window that is minimized (like the Linux build's list; with Restored or Both in the settings
// the preview popup of a window that can be seen is there too). On a composited desktop the pictures come from app_server; without one
// (Haiku) from the last pictures hdesktop took of the windows while they could be seen (WindowPictureKeeper, a frozen last frame).
inline bool ThumbnailCardsOn() {
    return fShowWindowThumbnails && gThumbnailMode != kThumbsRestored && (!gCompositor || gServerWindowRead.load() != 0);
}
// The preview popup of a window that can be seen (above the icon).
inline bool ThumbnailPreviewOn() { return fShowWindowThumbnails && gThumbnailMode != kThumbsMinimized; }
inline float ThumbnailMaxWidth()  { return (float)fThumbnailSize; }
inline float ThumbnailMaxHeight() { return (float)fThumbnailSize * 0.7f; }

// How often the popup re-captures while open, exposed as an Advanced-only
// slider for testing the tradeoff yourself: higher feels smoother but means
// more BScreen::ReadBitmap() calls hitting app_server.
int32 fThumbnailCaptureFps = 5;

bool fEffectBounceEnabled = false;
bool fEffectSpinEnabled = true;
bool fEffectIllusionEnabled = false;
bool fEffectWobbleEnabled = false;
bool fEffectExplodeEnabled = false;
bool fEffectMeltEnabled = false;
bool fEffectTornadoEnabled = false;
bool fEffectBubblesEnabled = false;

bool fEffectCloseBounceEnabled = false;
bool fEffectCloseSpinEnabled = false;
bool fEffectCloseIllusionEnabled = false;
bool fEffectCloseWobbleEnabled = false;
bool fEffectCloseExplodeEnabled = false;
bool fEffectCloseMeltEnabled = true;   // a closing program melts (settings saved before there was Melt keep theirs: LoadConfiguration)
bool fEffectCloseTornadoEnabled = false;
bool fEffectCloseBubblesEnabled = false;

void SaveConfiguration();
float fIconSizeSetting = 60.0f;   // Config > Icon Size
float fBaseIconSize = 60.0f;      // the size in use: smaller than the setting while the dock would not fit the screen
// Peak hover magnification of the dock icons/widgets (1.0 = no zoom). 1.8
// was the fixed value before this became a Config slider.
float fIconZoom = 2.42f;
// How much of that peak a part gets whose resting center is `distance` pixels from the pointer: a bell curve, as it was
// within 110 pixels, then fading to nothing at kDockZoomReach. It must reach nothing without a step: it was cut off at 180
// pixels, where it still gave over a third of the zoom, so a part (the wide tray most of all) jumped as the pointer moved.
static const float kDockZoomReach = 270.0f;
// How much of the zoom there is at all (0 = the resting dock, 1 = all of it). Beside the dock the bell curve below starts
// near nothing, but straight above it the pointer is already close to the icons where the dock's area begins, and they
// jumped to most of their size. So this follows the pointer in from that edge, and is eased in time as well, for a pointer
// that crosses the margin in one step, and for the way out.
static float gDockZoomEngage = 0.0f;
static bool gDockZoomSettling = false;     // (still on its way: frames follow each other quickly)
static inline float DockZoomFalloff(float distance) {
    if (distance >= kDockZoomReach) return 0.0f;
    const float ratio = distance / 180.0f;
    float bell = std::exp(-ratio * ratio);
    if (distance > 110.0f) {
        const float t = (distance - 110.0f) / (kDockZoomReach - 110.0f);
        bell *= 1.0f - t * t * (3.0f - 2.0f * t);
    }
    return bell * gDockZoomEngage;
}

// Shrink to fit: the icon size at which a dock that is `restWidth` wide at rest (with icons of `size`) is inside the screen,
// with the plate around it and the room the magnification takes when the pointer is on an end icon. Returns `size` when
// it fits. Not all of the width shrinks with the icons (gaps, the clock), so the caller asks again until it stays.
static const float kDockFitMinIconSize = 24.0f;
static float DockFittedIconSize(float size, float restWidth, float screenWidth) {
    const float need = restWidth + 100.0f + 2.5f * std::max(0.0f, fIconZoom - 1.0f) * size;
    if (need <= screenWidth || size <= kDockFitMinIconSize) return size;
    return std::max(kDockFitMinIconSize, size * screenWidth / need);
}
float maxDockHeight = 160.0f;
float fDockAlpha = 0.93f;
uint32 fSpinDurationMs = 750;
// how long an effect runs: the speed slider's time; Melt, which is slow, four times that (1.8 seconds at least), and
// Tornado and Bubbles three times (1.5 seconds at least)
static uint32 EffectDurationMs(bool melt, bool tornadoOrBubbles) {
    if (melt) return std::max<uint32>(1800, fSpinDurationMs * 4);
    return tornadoOrBubbles ? std::max<uint32>(1500, fSpinDurationMs * 3) : fSpinDurationMs;
}
static uint32 OpenEffectDurationMs() {
    return EffectDurationMs(fEffectMeltEnabled, fEffectTornadoEnabled || fEffectBubblesEnabled);
}
static uint32 CloseEffectDurationMs() {
    return EffectDurationMs(fEffectCloseMeltEnabled, fEffectCloseTornadoEnabled || fEffectCloseBubblesEnabled);
}
const char* const kSettingsIconSizeKey = "base_icon_size";
const char* const kSettingsIconZoomKey = "icon_zoom";

// Height of the dock's SDL window. Room for the largest zoomed icon plus the
// hover labels above it -- the original fixed 2x icon size, grown only when
// the zoom slider goes past its old 1.8 default.
static float DockWindowHeightFor(float iconSize) {
    return std::ceil(iconSize * (std::max(fIconZoom, 1.8f) + 0.2f) + 50.0f);
}
const char* const kSettingsAlphaKey = "dock_alpha";
const char* const kSettingsSpinDurationKey = "spin_duration";



rgb_color GetLiveSystemBackgroundColor() {
    // Default fallback color (Standard Haiku Grey)
    rgb_color color = { 216, 216, 216, 255 };

    BFile file(HdPath("/boot/home/config/settings/system/app_server/appearance"), B_READ_ONLY);
    if (file.InitCheck() != B_OK) return color;

    BMessage settingsMsg;
    if (settingsMsg.Unflatten(&file) != B_OK) return color;

    int32 packedColorValue = 0;
    if (settingsMsg.FindInt32("color2", &packedColorValue) == B_OK) {

        // CORRECTED BYTE OFFSET SHIFTS FOR LITTLE-ENDIAN HAIKU MESSAGES:
        color.red   = (uint8)(packedColorValue & 0xFF);
        color.green = (uint8)((packedColorValue >> 8) & 0xFF);
        color.blue  = (uint8)((packedColorValue >> 16) & 0xFF);
        color.alpha = (uint8)((packedColorValue >> 24) & 0xFF);

        // Safety fallback: if Alpha channel decodes to 0, force full opacity
        if (color.alpha == 0) color.alpha = 255;
    }

    return color;
}

// The real, authoritative desktop background color for a workspace -- whatever
// Haiku is actually showing behind a missing/undersized wallpaper on it, whether
// that color came from the Backgrounds preflet's per-workspace picker or from
// Haiku's own default. We read this rather than pushing our own guess at it, so
// per-workspace customization in Backgrounds is never overwritten, and it works
// the same regardless of whether the user last changed colors via Backgrounds or
// via Appearance.
rgb_color GetHaikuWorkspaceDesktopColor(int32 workspace) {
    BScreen screen(B_MAIN_SCREEN_ID);
    return screen.DesktopColor(workspace);
}

enum {
	SDL_EVENT_WALLPAPER_CHANGED = SDL_USEREVENT + 1,
    MSG_AUTOHIDE_TOGGLED   = 'ahtg',
    MSG_SYSTEMTRAY_TOGGLED = 'sttg',
    MSG_TEXTOVERLAYS_TOGGLED = 'totg', // Haiku mode (the BWindow popup) -- kept the old constant name, see fShowTitleOverlaysHaiku
    MSG_TEXTOVERLAYS_SDL_TOGGLED = 'tosd',
    MSG_THUMBNAILS_TOGGLED = 'thtg',
    MSG_ADVANCED_TOGGLED = 'advt',
    MSG_THUMBNAIL_FPS_SLIDER_CHANGED = 'tfps',
    MSG_THUMBNAIL_SIZE_SLIDER_CHANGED = 'tsiz',
    MSG_THUMBNAIL_MODE_CHANGED = 'thmd',
    MSG_SELECTOR_COLOR_OPEN = 'slco',
    MSG_SELECTOR_COLOR_CHANGED = 'slcc',
    MSG_SELECTOR_COLOR_DEFAULT = 'slcd',
    MSG_SELECTOR_COLOR_UPDATED = 'slcu',
    MSG_DRAWER_COLOR_OPEN = 'drco',
    MSG_DRAWER_COLOR_UPDATED = 'drcu',
    MSG_DRAWER_TRANSPARENCY_CHANGED = 'drtr',
    MSG_NAV_SYSTEM_COLORS_TOGGLED = 'nvsc',
    MSG_ROUNDED_EDGES_TOGGLED = 'rdge',
    MSG_DRAWER_SYSTEM_COLORS_TOGGLED = 'drsc',   // sent to the settings view so its swatch repaints
    MSG_WORKSPACESWITCHER_TOGGLED = 'wstg',
    MSG_CLOCK_TOGGLED = 'cktg',
    MSG_VOLUME_TOGGLED = 'vltg',
    MSG_CPUGRAPH_TOGGLED = 'cptg',
    MSG_EYEBALLS_TOGGLED = 'eytg',
    MSG_EYEBALLS_IN_TRAY = 'eyit',
    MSG_EYEBALLS_BESIDE_CLOCK = 'eybc',
    MSG_EYEBALLS_CHANGED = 'eych',
    MSG_CPUMONITOR_GRAPH = 'cmgr',
    MSG_CPUMONITOR_PROCESSCONTROLLER = 'cmpc',
    MSG_WSSTYLE_OWN = 'wsow',
    MSG_WSSTYLE_SYSTEM = 'wssy',
    MSG_CLOCKSTYLE_OWN = 'ckow',
    MSG_CLOCKSTYLE_DESKBAR = 'ckdb',
    MSG_APPCPU_TOGGLED = 'acpu',
    MSG_MAXCLEAR_TOGGLED = 'mxcl',
    MSG_THEME_DEFAULT = 'thdf',
    MSG_THEME_QNX = 'thqx',
    MSG_THEME_QNX_DARK = 'thqd',
    MSG_THEME_XP = 'thxp',
    MSG_THEME_XP_DARK = 'thxd',
    MSG_THEME_ELEVEN = 'th11',
    MSG_THEME_ELEVEN_DARK = 'th1d',
    MSG_HIDEDESKBAR_TOGGLED = 'hdsk',
    MSG_THEME_WIDGET_TOGGLED = 'twdg',
    MSG_VOLSTYLE_OWN = 'vlow',
    MSG_VOLSTYLE_SYSTEM = 'vlsy',
    MSG_DOCKLOCATION_BOTTOM_TOGGLED = 'dlbt',
    MSG_DOCKLOCATION_TOP_TOGGLED = 'dltp',
    MSG_LAUNCH_CONFIG_WINDOW = 'lcfg',
    MSG_AUTORAISE_TOGGLED  = 'srdt',
    MSG_EFFECT_SPEED_SLIDER_CHANGED = 'efsc',
    MSG_ALPHA_SLIDER_CHANGED = 'alsc',
    MSG_ICON_SIZE_CHANGED = 'isic',
    MSG_ICON_ZOOM_CHANGED = 'izsc',
    MSG_TRAY_SIZE_CHANGED = 'tisc',
    MSG_EFFECT_OPEN_NONE_TOGGLED = 'efon',
    MSG_EFFECT_BOUNCE_TOGGLED = 'efbn',
    MSG_EFFECT_SPIN_TOGGLED = 'efsp',
    MSG_EFFECT_ILLUSION_TOGGLED = 'efil',
    MSG_EFFECT_WOBBLE_TOGGLED = 'efwb',
    MSG_EFFECT_EXPLODE_TOGGLED = 'efex',
    MSG_EFFECT_MELT_TOGGLED = 'efml',
    MSG_EFFECT_CLOSE_MELT_TOGGLED = 'efcm',
    MSG_EFFECT_TORNADO_TOGGLED = 'eftn',
    MSG_EFFECT_BUBBLES_TOGGLED = 'efbu',
    MSG_EFFECT_CLOSE_TORNADO_TOGGLED = 'efct',
    MSG_EFFECT_CLOSE_BUBBLES_TOGGLED = 'efcu',
    MSG_EFFECT_CLOSE_NONE_TOGGLED = 'efcn',
    MSG_EFFECT_CLOSE_BOUNCE_TOGGLED = 'efcb',
    MSG_EFFECT_CLOSE_SPIN_TOGGLED = 'efcs',
    MSG_EFFECT_CLOSE_ILLUSION_TOGGLED = 'efci',
    MSG_EFFECT_CLOSE_WOBBLE_TOGGLED = 'efcw',
    MSG_EFFECT_CLOSE_EXPLODE_TOGGLED = 'efcx'
};



struct TrackedWindowInfo {
    BString title;
    BRect hitBox;
    // app_server's own token for this specific window (client_window_info's
    // server_token) -- see TitleListPreviewView::MouseDown()'s own comment
    // for why this is what actually activates the right window. -1 for
    // entries with no real, individually addressable window (the Rakarrack
    // guard, the no-windows-found fallback).
    int32 serverToken;
    // The window is minimized (its preview card shows a picture of it, on a composited desktop)
    bool minimized;

    // Explicit constructor to fix brace-enclosed initialization failures
    TrackedWindowInfo(BString t, BRect box, int32 token = -1, bool mini = false)
        : title(t), hitBox(box), serverToken(token), minimized(mini) {}
};


struct LeafMenuArgs {
    HaikuGlDesktopEngine* engine;
    int32 winX;
    int32 winY;
    int32 winBottom; // live screen-space bottom edge of the dock window, for top-anchored placement
    int32 mouseX;
    float currentDockH;
    float popupCenterY; // icon's own vertical center in screen space, so the popup opens over the icon
};


struct TrayItem {
    std::string name;
    int32 internalId;
    GLuint textureId;
    float currentRenderX;
    float currentRenderWidth;
    float currentRenderTop; // cached alongside X/width so click handling can hit-test and center popups on the real drawn icon
    float currentRenderHeight;
    GLuint liveTextureId;   // the item's own picture, as it draws itself in the Deskbar (0: none, the icon above is drawn)
    float liveAspect;       // that picture's width for each unit of height
    bool isEyes;            // "Who is watching you?": hdesktop draws its own eyes for it, which follow the pointer
};
std::vector<TrayItem> fLiveTrayItems;
bigtime_t fLastTrayUpdateTime = 0;

struct SystrayMenuArgs {
    HaikuGlDesktopEngine* engine;
    int32 winX;
    int32 winY;
    int32 mouseX;
    int32 mouseY;
    std::string itemName;
    float popupCenterX; // icon's own screen-space center, so the popup opens right over the icon
    float popupCenterY;
};


struct HaikuRect {
    float left, top, right, bottom;
    bool Contains(float x, float y) const {
        return (x >= left && x <= right && y >= top && y <= bottom);
    }
    float Width() const {
        return right - left;
    }
    float Height() const {
        return bottom - top;
    }
};

struct HaikuPoint {
    float x;
    float y;
};

struct HaikuTexture {
    GLuint id = 0;
    int width = 0;
    int height = 0;
};

// What is behind a piece of the dock's text (the clock, the date over it): read back from the picture the dock has just drawn
// there (the wallpaper of this workspace, the plate over it), a few times a second, to choose light or dark text.
struct BackdropSample {
    bool valid = false;
    bool lightText = false;   // the text over this is light (the backdrop is dark)
    bigtime_t when = 0;
    bigtime_t asked = 0;      // the last time the answer was asked for: a gap means the dock was hidden or idle
};

#include "shell/primary_monitor.h"
#include "shell/shell_wallpaper.h"

struct BrowserFileItem {
    std::string name;
    HaikuTexture icon;
    HaikuTexture textTex;
    int textW = 0, textH = 0;
    HaikuRect clickBounds;
    bool isFolder;
    std::string fullPath;
};

struct TaskbarItem {
    std::string title;
    std::string appName;
    HaikuTexture icon;
    bool isMinimized;
    // Whether any of the app's normal windows is actually showing on the
    // current workspace (set by RenderFrame). Unlike isMinimized, not forced
    // false just because the app is the active one.
    bool hasVisibleWindows = true;
    bool* openStateFlag;
    bool* minimizeStateFlag;
    team_id teamId;
    int32 windowIndex;
    float textAlpha = 0.0f;

    // Apps that start a separate team per window (Terminal) are shown as one
    // grouped icon, like Tracker's many windows under its single team.
    // teamId is the group's representative (oldest) team; groupTeams lists
    // every team the icon stands for, teamId included.
    std::string signature;
    bool isGroup = false;
    std::vector<team_id> groupTeams;

    // A Windows program under Wine: when the picture of its own icon, which Wine saves for its team, was last written
    // (0: there is none, the icon is Wine's)
    time_t savedIconTime = 0;

    // The app's name for a custom icon (empty: it has none to go by), and the stamp of the one it shows (0: its own)
    std::string iconKey;
    uint32 iconStamp = 0;

    // Docked to hDesktop: the DockedApp this entry stands for (empty: none); notRunning: only its dimmed icon is there
    // (teamId is then a negative number of its own, no team's)
    std::string dockKey;
    bool notRunning = false;

    bool HasTeam(team_id team) const {
        if (team == teamId) return true;
        for (size_t i = 0; i < groupTeams.size(); ++i) {
            if (groupTeams[i] == team) return true;
        }
        return false;
    }

    // Teams to act on: the whole group, or just teamId.
    std::vector<team_id> Teams() const {
        if (groupTeams.empty()) return std::vector<team_id>(1, teamId);
        return groupTeams;
    }
};

// Signatures whose teams get grouped under a single dock icon.
static bool IsGroupedAppSignature(const std::string& signature) {
    return signature == "application/x-vnd.Haiku-Terminal"
        || signature == "application/x-vnd.vos-Terminal";   // (Vitruvian's)
}

// Whether two taskbar entries (e.g. from consecutive roster scans) are the
// same dock icon -- by team, or by signature for a grouped app whose
// representative team changed because its oldest window closed.
static bool IsSameDockEntry(const TaskbarItem& a, const TaskbarItem& b) {
    if (!a.dockKey.empty() && a.dockKey == b.dockKey) return true;
    if (a.teamId == b.teamId) return true;
    return a.isGroup && b.isGroup && a.signature == b.signature;
}

#include "shell/shell_apps.h"
#include "shell/shell_settings.h"



struct DesktopIconItem {
    std::string name;
    HaikuTexture texture;
    HaikuTexture textTexture;
    HaikuRect bounds;
    HaikuRect textBounds;
    bool isFolder;
};


// Checks whether any OTHER real application window drawn in front of
// `candidateFrame` (i.e. anything at a lower index than `candidateIndex` in
// `windowTokens`, which get_window_order() returns frontmost-first)
// overlaps it at all, on the given workspace. hDesktop's own windows (the
// dock, the preview popup itself) are excluded via `ownTeam` -- being
// technically "in front" near screen edges doesn't count as the kind of
// occlusion this is checking for.
//
// Restricted to B_NORMAL_WINDOW_FEEL windows specifically -- the same
// filter the taskbar's own window-selection logic already applies (see
// RenderFrame()'s STEP 3) -- so the desktop backdrop window (which spans
// the *entire* screen and would otherwise "occlude" almost anything, but is
// simply the wallpaper, not another app drawn on top) and other special
// system windows (menus, tooltips, floating helpers) never count as
// occluders. This was the actual bug behind thumbnails only working for a
// window sitting in a screen corner: this check considered the full-screen
// desktop window an occluder everywhere except where it happened not to be
// -- nowhere, in other words, since the desktop backdrop legitimately
// covers the whole screen; the only reason corners ever "worked" was
// coincidental gaps in exactly which windows the earlier, unfiltered check
// happened to intersect.
//
// This exists because BScreen::ReadBitmap() -- the only capture mechanism
// available (see ThumbnailCaptureThreadFunc's own comment) -- reads
// whatever app_server has actually composited to the physical framebuffer,
// which for a covered window is whatever is drawn on top of it, not that
// window's own content; Haiku keeps no off-screen buffer for a window that
// isn't currently visible. So the covered *portion* of a window some other
// app overlaps literally cannot be captured correctly by any means
// available here -- a capture just shows the occluder's own pixels there.
//
// A single stray pixel of overlap used to be enough to call the whole
// window "occluded" and blank the thumbnail entirely, which was needlessly
// strict: a window that's only lightly clipped by another still has a
// mostly-correct, still-useful preview, wrong pixels and all. So this now
// measures roughly how much of the candidate's own area is actually
// covered -- via a coarse grid rather than summing each occluder's raw
// overlap area, since two overlapping occluders would otherwise double-
// count the same covered pixels -- and only calls it occluded past
// kOcclusionThreshold. Below that, the caller still shows the thumbnail; a
// small wrong patch in a corner is preferable to no preview at all.
const int32 kOcclusionGridSize = 8; // 8x8 = 64 cells, plenty for a threshold decision
const float kOcclusionThreshold = 0.5f; // >50% covered counts as occluded

#include "shell/shell_windows.h"


// Whether, at a point of the screen, the frontmost real window belongs to another program than this one (a full-screen game
// in Wine, any window placed over the dock): then the dock is not what the user sees there, and the popups that open over
// its icons are not for him. Windows are looked at front to back on the current workspace, skipping the ones that are
// hidden or minimized, and the Desktop, menus and the like (a feel of 1024 and up); the first one that holds the point
// decides. The dock's own popups belong to this program, so the pointer over one of them is not "covered".
bool OtherProgramWindowInFrontAt(BPoint where) {
    team_id ownTeam = (be_app != nullptr) ? be_app->Team() : -1;
    const int32 workspace = current_workspace();
    int32* tokens = nullptr;
    int32 count = 0;
    if (BPrivate::get_window_order(workspace, &tokens, &count) != B_OK || tokens == nullptr)
        return false;
    bool covered = false;
    for (int32 i = 0; i < count; ++i) { // frontmost first
        client_window_info* info = get_window_info(tokens[i]);
        if (info == nullptr) continue;
        const bool real = (int32)info->feel < 1024 && info->show_hide_level == 0 && !info->is_mini
            && (info->workspaces & (1 << workspace)) != 0;
        bool decided = false;
        if (real) {
            BRect frame(info->window_left, info->window_top, info->window_right, info->window_bottom);
            if (frame.Contains(where)) {
                covered = info->team != ownTeam;
                decided = true;
            }
        }
        free(info);
        if (decided) break;
    }
    free(tokens);
    return covered;
}

bool IsThumbnailCandidateOccluded(int32* windowTokens, int32 candidateIndex, BRect candidateFrame,
    int32 currentWorkspace, team_id ownTeam) {
    float candW = candidateFrame.Width();
    float candH = candidateFrame.Height();
    if (candW <= 0.0f || candH <= 0.0f) return false;

    bool covered[kOcclusionGridSize][kOcclusionGridSize];
    memset(covered, 0, sizeof(covered));

    for (int32 j = 0; j < candidateIndex; ++j) {
        client_window_info* front = get_window_info(windowTokens[j]);
        if (front == nullptr) continue;

        if (front->team != ownTeam && !front->is_mini &&
            front->feel == B_NORMAL_WINDOW_FEEL &&
            (front->workspaces & (1 << currentWorkspace))) {
            BRect frontRect(front->window_left, front->window_top,
                front->window_right, front->window_bottom);
            // Not BRect::Intersects() -- it counts merely-touching edges as
            // an intersection (see its own source: the comparisons are
            // <=/>=), which is right for hit-testing but wrong here: two
            // windows sitting edge-to-edge (snapped side by side, or just
            // butted up against another window) don't actually share a
            // single covered pixel, and were getting flagged "covered"
            // anyway. This requires genuine overlapping area instead.
            float overlapLeft = std::max(frontRect.left, candidateFrame.left);
            float overlapRight = std::min(frontRect.right, candidateFrame.right);
            float overlapTop = std::max(frontRect.top, candidateFrame.top);
            float overlapBottom = std::min(frontRect.bottom, candidateFrame.bottom);
            if (overlapRight > overlapLeft && overlapBottom > overlapTop) {
                // Mark every grid cell whose center falls inside this
                // occluder's overlap with the candidate -- cheap, and
                // sampling by center avoids fiddly partial-cell area math
                // for a decision that only needs to be roughly right.
                for (int32 gy = 0; gy < kOcclusionGridSize; ++gy) {
                    float centerY = candidateFrame.top + ((float)gy + 0.5f) * (candH / kOcclusionGridSize);
                    if (centerY < overlapTop || centerY >= overlapBottom) continue;
                    for (int32 gx = 0; gx < kOcclusionGridSize; ++gx) {
                        float centerX = candidateFrame.left + ((float)gx + 0.5f) * (candW / kOcclusionGridSize);
                        if (centerX < overlapLeft || centerX >= overlapRight) continue;
                        covered[gy][gx] = true;
                    }
                }
            }
        }
        free(front);
    }

    int32 coveredCells = 0;
    for (int32 gy = 0; gy < kOcclusionGridSize; ++gy) {
        for (int32 gx = 0; gx < kOcclusionGridSize; ++gx) {
            if (covered[gy][gx]) coveredCells++;
        }
    }

    const int32 totalCells = kOcclusionGridSize * kOcclusionGridSize;
    return (float)coveredCells / (float)totalCells > kOcclusionThreshold;
}


void GetTrackedWindowsFromTeam(team_id team, std::vector<TrackedWindowInfo>& outList) {
    outList.clear();

    app_info info;
    bool hasAppInfo = (be_roster->GetRunningAppInfo(team, &info) == B_OK);

    // 1. CRITICAL GUARD: Keep only the Rakarrack guard to prevent hard system freezes via FLTK
    if (hasAppInfo) {
        if (strcmp(info.signature, "application/x-vnd.rakarrack-haiku") == 0 ||
            BString(info.ref.name).ICompare("rakarrack") == 0) {
            outList.push_back(TrackedWindowInfo("Rakarrack", BRect()));
            return;
        }
    }

    bool isTrackerApp = (hasAppInfo && (strcmp(info.signature, "application/x-vnd.Benjamin-TRAK") == 0 ||
                         strcmp(info.signature, "application/x-vnd.Be-TRAK") == 0));
    // Pe isn't in the main Haiku source tree, so there's no known signature
    // to check against -- match its app name instead, the same way the
    // Rakarrack guard above does.
    bool isPeApp = (hasAppInfo && BString(info.ref.name).ICompare("Pe") == 0);

    // 2. Query raw App Server window order stack directly
    int32 currentWorkspace = current_workspace();
    int32* windowTokens = nullptr;
    int32 totalWindows = 0;

    BPrivate::get_window_order(currentWorkspace, &windowTokens, &totalWindows);

    if (windowTokens != nullptr && totalWindows > 0) {
        for (int32 i = 0; i < totalWindows; ++i) {
            client_window_info* wInfo = get_window_info(windowTokens[i]);
            if (wInfo == nullptr) continue;

            // A window that is hidden but not minimized is one its program keeps for later (Tracker's preferences window is
            // hidden, not closed, when it is closed): it is not one of the program's windows to the user, and offering it
            // (to bring forward, or to close) left Tracker with no way to open a folder, and its preferences window gone.
            if (wInfo->show_hide_level > 0 && !wInfo->is_mini) {
                free(wInfo);
                continue;
            }

            // B_NORMAL_WINDOW_FEEL only -- the same filter every other
            // window-enumeration path in this file already applies (the
            // occlusion check, WorkspacePreviewView, the taskbar's own
            // window counting). Dropped the B_NOT_ZOOMABLE heuristic this
            // used to also check: confirmed against real testing not to
            // distinguish WebPositive's/Pe's own Settings/Find/Save/
            // Downloads windows from their real content window after all.
            if (wInfo->team == team && wInfo->feel == B_NORMAL_WINDOW_FEEL) {
                BString subTitle(wInfo->name);

                if (subTitle.Length() > 0) {
                    // Tracker's own background windows (the desktop wallpaper
                    // layer, the transient file-progress dialog) are never
                    // real, clickable windows for the user -- filtered out
                    // here for both apps alike, but only Tracker ever
                    // actually produces one.
                    bool isTrackerBackgroundWindow = isTrackerApp &&
                        (((subTitle == "Desktop" || subTitle.EndsWith("/Desktop")) && wInfo->feel == 1024)
                            || subTitle == "Tracker status");
                    // Pe's own utility dialogs -- its Find bar and its
                    // "Open" file picker -- aren't real editor windows, so
                    // they're excluded by name the same way Tracker's
                    // background windows are above.
                    bool isPeUtilityWindow = isPeApp &&
                        (subTitle == "Find" || subTitle == "Pe: Open");
                    // Tracker and Pe both keep every one of their windows as
                    // its own entry -- being able to pick a specific folder
                    // (Tracker) or a specific open document (Pe) is the whole
                    // point there, and it's confirmed working for Tracker.
                    // Every other app is capped to its first (frontmost, per
                    // get_window_order()) qualifying window -- the same
                    // "just take index 0" SDL mode always did, confirmed to
                    // reliably land on the real content window rather than
                    // a Settings/Find/Save dialog, not by filtering those
                    // out individually (two attempts at that -- feel,
                    // B_NOT_ZOOMABLE -- didn't hold up) but by never
                    // looking past the first one at all.
                    if (!isTrackerBackgroundWindow && !isPeUtilityWindow
                        && (isTrackerApp || isPeApp || outList.empty())) {
                        // Every real window -- Tracker's folders and Pe's
                        // documents included -- gets its own entry carrying
                        // its own server_token, so TitleListPreviewWindow can
                        // list and activate each one individually instead of
                        // being folded into a single combined summary line.
                        outList.push_back(TrackedWindowInfo(subTitle, BRect(), wInfo->server_token, wInfo->is_mini != 0));
                    }
                }
            }
            free(wInfo);
        }
        free(windowTokens);
    }

    // Ultimate fallback if no window fields whatsoever were populated by the loop pass
    if (outList.empty()) {
        BString fallbackName = (hasAppInfo && info.ref.name) ? info.ref.name : "Application";
        if (hasAppInfo) {
            if (strcmp(info.signature, "application/x-vnd.Be-TRAK") == 0) fallbackName = "Tracker";
        }
        outList.push_back(TrackedWindowInfo(fallbackName, BRect()));
    }
}







// Every minimized window of a team, on every workspace (the list above only sees the current one): marks the ones already in
// `list` as minimized and adds the others.
static void AppendMinimizedWindowsOfTeam(team_id team, std::vector<TrackedWindowInfo>& list) {
    int32 count = 0;
    int32* tokens = get_token_list(team, &count);
    if (tokens == nullptr) return;
    for (int32 i = 0; i < count; ++i) {
        client_window_info* info = get_window_info(tokens[i]);
        if (info == nullptr) continue;
        if (info->is_mini && info->feel == B_NORMAL_WINDOW_FEEL && info->name[0] != '\0') {
            bool found = false;
            for (size_t k = 0; k < list.size(); ++k) {
                if (list[k].serverToken == info->server_token) {
                    list[k].minimized = true;
                    found = true;
                    break;
                }
            }
            if (!found) list.push_back(TrackedWindowInfo(BString(info->name), BRect(), info->server_token, true));
        }
        free(info);
    }
    free(tokens);
}

// Window list for a whole taskbar entry -- every team of a grouped app.
void GetTrackedWindowsForItem(const TaskbarItem& item, std::vector<TrackedWindowInfo>& outList) {
    outList.clear();
    if (item.notRunning) {      // a docked app that is not running: its name
        outList.push_back(TrackedWindowInfo(item.title.c_str(), BRect()));
        return;
    }
    std::vector<team_id> teams = item.Teams();
    std::vector<TrackedWindowInfo> fallbacks;
    for (size_t t = 0; t < teams.size(); ++t) {
        std::vector<TrackedWindowInfo> teamList;
        GetTrackedWindowsFromTeam(teams[t], teamList);
        for (size_t w = 0; w < teamList.size(); ++w) {
            // serverToken < 0 marks the "no real window found" placeholder;
            // only fall back to those if no member has a real window here.
            if (teamList[w].serverToken >= 0) outList.push_back(teamList[w]);
            else fallbacks.push_back(teamList[w]);
        }
    }
    if (ThumbnailCardsOn()) {      // the minimized windows of every workspace
        for (size_t t = 0; t < teams.size(); ++t) AppendMinimizedWindowsOfTeam(teams[t], outList);
    }
    if (outList.empty() && !fallbacks.empty()) outList.push_back(fallbacks[0]);
}

using BPrivate::BNavMenu;
// =========================================================================
// PRIVATE SYMBOL ACCESS LAYER: UNNESTED PUBLIC FLOATING NAVIGATOR SUBCLASS
// =========================================================================
class BPopupNavMenu : public BPrivate::BNavMenu {
public:
    // Own SetFont, so the vtable asks for nothing of BMenu's: a newer BMenu names its own SetFont, which an older libbe (RenkuOS) does not have.
    void SetFont(const BFont* font, uint32 mask = B_FONT_ALL) override { BView::SetFont(font, mask); }
    BPopupNavMenu(const char* title, uint32 message, const BMessenger& target)
        : BPrivate::BNavMenu(title, message, target) {}

    // Public bridge function to expose the protected base method to our click loop
    BMenuItem* PublicTrack() {
        return Track(true, nullptr);
    }
};



// =========================================================================
// CUSTOM TRACKER NAVIGATION MENU (looks like the Linux build's menus)
// =========================================================================
// The colours of the pill look, shared by the dock's pop-ups and the app drawer. (The Tracker icon's menu is Tracker's own
// BNavMenu again; the menu drawn by hdesktop itself, with its snake trail, is gone: Snake Tracker draws that now.)

namespace NavUI {

// Whether Snake Tracker's look is on, from its preferences (Tracker > Windows); on when it cannot be told.
inline bool SnakeLookPreference() {
    BPath path;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("Tracker/TrackerSettings") != B_OK) return true;
    FILE* file = fopen(path.Path(), "r");
    if (file == nullptr) return true;
    bool look = true;
    char line[256];
    while (fgets(line, sizeof(line), file) != nullptr) {
        if (strncmp(line, "SnakeLook ", 10) == 0)
            look = strncmp(line + 10, "off", 3) != 0 && strncmp(line + 10, "0", 1) != 0 && strncmp(line + 10, "false", 5) != 0;
    }
    fclose(file);
    return look;
}

inline float Clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

// The menu's own colours come from Haiku's current colour scheme (Appearance preferences), so a
// light theme gives a light menu and a dark one a dark menu -- it matches Tracker's and every
// other menu. Only the selector (the Selector Color, see NavAccentColor()) has a colour of its own.
struct Palette {
    rgb_color bg, text, border, disabled;
};
inline rgb_color MixColor(rgb_color a, rgb_color b, float t) {   // t = 0 -> a, 1 -> b
    return rgb_color{static_cast<uint8>(a.red + (b.red - a.red) * t), static_cast<uint8>(a.green + (b.green - a.green) * t),
        static_cast<uint8>(a.blue + (b.blue - a.blue) * t), 255};
}
inline Palette CurrentPalette() {
    Palette p;
    p.bg = ui_color(B_MENU_BACKGROUND_COLOR);
    p.text = ui_color(B_MENU_ITEM_TEXT_COLOR);
    p.border = tint_color(p.bg, B_DARKEN_2_TINT);
    p.disabled = MixColor(p.text, p.bg, 0.55f);
    return p;
}

// The pill look (shared with the title popup and the dock's menus): each row a pill in the Selector Color's light tint,
// the lit ones and the trail in the Selector Color itself.
inline float Luminance(rgb_color c) { return 0.299f * c.red + 0.587f * c.green + 0.114f * c.blue; }
inline bool DarkTheme() { return Luminance(ui_color(B_MENU_BACKGROUND_COLOR)) < 128.0f; }
inline rgb_color PillFill() {
    if (gNavUseSystemColors) return ui_color(B_MENU_BACKGROUND_COLOR);
    return MixColor(NavAccentColor(), rgb_color{255, 255, 255, 255}, DarkTheme() ? 0.62f : 0.42f);
}
inline rgb_color PillHot() {
    if (gNavUseSystemColors) return ui_color(B_MENU_SELECTION_BACKGROUND_COLOR);
    return MixColor(NavAccentColor(), rgb_color{255, 255, 255, 255}, DarkTheme() ? 0.18f : 0.0f);
}
inline rgb_color PillText(rgb_color fill) {
    return Luminance(fill) > 140.0f ? rgb_color{20, 22, 28, 255} : rgb_color{255, 255, 255, 255};
}


}  // namespace NavUI

// The drawer's colours: the panel (Haiku's menu background with Use System Colors, otherwise the colour chosen for it, and
// until it is chosen a light tint of the Selector Color), and the lit pills and tabs (Haiku's menu selection colour, or the
// Selector Color's tint).
inline rgb_color DrawerFill() {
    if (gDrawerUseSystemColors) return ui_color(B_MENU_BACKGROUND_COLOR);
    if (gDrawerFollowWallpaper && gHaveWallpaperAccent)
        return NavUI::MixColor(gWallpaperAccent, rgb_color{255, 255, 255, 255}, NavUI::DarkTheme() ? 0.62f : 0.42f);
    if (!gDrawerColorAuto) return gDrawerColor;
    return NavUI::PillFill();
}
inline rgb_color DrawerHot() {
    if (gDrawerUseSystemColors) return ui_color(B_MENU_SELECTION_BACKGROUND_COLOR);
    if (gDrawerFollowWallpaper && gHaveWallpaperAccent)
        return NavUI::MixColor(gWallpaperAccent, rgb_color{255, 255, 255, 255}, NavUI::DarkTheme() ? 0.18f : 0.0f);
    return NavUI::PillHot();
}
// The see-through panel's colour, with its alpha: the same bytes as the inside of DrawerFrameView's picture of the panel.
// The drawer's scrolling grid and scroll bar have it as their view colour, so that the app_server fills what is to be drawn
// again with the panel itself. (Left to show the panel behind them, they had it cleared to nothing first and drawn after,
// and the compositor showed the screen through those holes: bands across the drawer while it scrolled.)
inline rgb_color DrawerPanelColor() {
    rgb_color color = DrawerFill();
    color.alpha = static_cast<uint8>(std::lround(255.0f * (1.0f - gDrawerTransparency / 100.0f)));
    return color;
}

// The title popup is a row of pills (the same look as Tracker's selected labels). A BWindow is always a rectangle,
// so the corners next to a pill's round ends would show as squares; instead the screen behind the popup is captured
// just before it is shown and drawn as the window's background, which makes those corners look transparent.
static const float kTitlePillGap = 3.0f;

static BBitmap* CaptureScreenBehind(BRect screenRect) {
    BScreen screen(B_MAIN_SCREEN_ID);
    if (!screen.IsValid()) return nullptr;
    BRect clipped = screenRect & screen.Frame();
    if (!clipped.IsValid()) return nullptr;
    BBitmap* bitmap = nullptr;
    if (screen.GetBitmap(&bitmap, false, &clipped) != B_OK) return nullptr;
    return bitmap;
}

static float TitleColorLuminance(rgb_color c) {
    return (0.299f * c.red + 0.587f * c.green + 0.114f * c.blue);
}

// A raised pill (or rounded square), lit from the top left, as a bitmap with its own alpha: a smooth round bar worked out from the
// shape's exact distance to its edge (so it has no bands), with a thin darker rim that gives the edge a clean line.
static BBitmap* BuildRaisedPillBitmap(int w, int h, int radius, rgb_color color) {
    BBitmap* bitmap = new BBitmap(BRect(0, 0, w - 1, h - 1), B_RGBA32);
    const float fw = static_cast<float>(w), fh = static_cast<float>(h), rad = static_cast<float>(radius);
    auto inside = [&](float px, float py) -> float {
        const float hx = fw / 2.0f, hy = fh / 2.0f;
        const float qx = std::fabs(px - hx) - hx + rad, qy = std::fabs(py - hy) - hy + rad;
        const float outside = std::sqrt(std::max(qx, 0.0f) * std::max(qx, 0.0f) + std::max(qy, 0.0f) * std::max(qy, 0.0f));
        return -(std::min(std::max(qx, qy), 0.0f) + outside - rad);
    };
    const float crown = std::max(2.0f, std::min(6.0f, fh * 0.22f));
    auto height = [&](float px, float py) -> float {
        const float t = std::min(1.0f, std::max(0.0f, inside(px, py)) / crown);
        return crown * std::sqrt(std::max(0.0f, 1.0f - (1.0f - t) * (1.0f - t)));
    };
    const float lx = -0.45f, ly = -0.75f, lz = 0.55f;
    const float ln = std::sqrt(lx * lx + ly * ly + lz * lz);
    uint8* bits = static_cast<uint8*>(bitmap->Bits());
    const int32 bpr = bitmap->BytesPerRow();
    for (int y = 0; y < h; ++y) {
        uint8* row = bits + y * bpr;
        for (int x = 0; x < w; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            const float di = inside(px, py);
            const float cover = NavUI::Clamp01(0.5f + di);
            float rs = 0.0f;
            if (cover > 0.0f) {
                const float gx = (height(px + 1.0f, py) - height(px - 1.0f, py)) * 0.5f;
                const float gy = (height(px, py + 1.0f) - height(px, py - 1.0f)) * 0.5f;
                const float nn = std::sqrt(gx * gx + gy * gy + 1.0f);
                rs = ((-gx * lx - gy * ly + lz) / (nn * ln) - lz / ln) * 0.6f;
            }
            float r = color.red, g = color.green, b = color.blue;
            if (rs > 0.0f) { r += (255.0f - r) * rs; g += (255.0f - g) * rs; b += (255.0f - b) * rs; }
            else if (rs < 0.0f) { r *= 1.0f + rs; g *= 1.0f + rs; b *= 1.0f + rs; }
            const float rim = 1.0f - 0.2f * NavUI::Clamp01(1.5f - di);
            r *= rim; g *= rim; b *= rim;
            row[x * 4 + 0] = static_cast<uint8>(std::lround(std::min(255.0f, b)));
            row[x * 4 + 1] = static_cast<uint8>(std::lround(std::min(255.0f, g)));
            row[x * 4 + 2] = static_cast<uint8>(std::lround(std::min(255.0f, r)));
            row[x * 4 + 3] = static_cast<uint8>(std::lround(cover * 255.0f));
        }
    }
    return bitmap;
}

// =========================================================================
// Popup menus in the pill look of the title popup: each choice is a pill, in the Selector Color's light tint (the
// hovered one in the Selector Color itself), over a capture of the screen behind it so the corners look transparent.
// A stock BMenu is a plain rectangular window and can't have round ends, so the menus that should match use
// PillPopupMenu: it is called like a BPopUpMenu (AddItem, AddSeparatorItem, SetTargetForItems, Go) and returns the
// chosen BMenuItem. Submenus are not supported; menus that need them stay stock menus.
// =========================================================================
// One popup at a time. A pill popup captures the screen behind it when it opens, so another popup still visible then
// would be frozen into its corners (and blend with it while they settle). So: opening a pill popup closes any other
// pill popup and the dock's hover popups (title list, thumbnail, workspace preview) and waits until they are gone;
// the dock opens no hover popup while a menu is open (MenuPopupOpen()); and the stock menus (the Tracker folder menu,
// the CPU menu) close an open pill popup as they start (ClosePillPopup()).
class ThumbnailPreviewWindow;
class TitleListPreviewWindow;
class WorkspacePreviewWindow;
extern ThumbnailPreviewWindow* gActiveThumbnailPreview;
extern TitleListPreviewWindow* gActiveTitleListPreview;
extern WorkspacePreviewWindow* gActiveWorkspacePreview;
// The BDirectWindow of the thumbnails' capture (a 4x4 square just off the screen): shown while thumbnails are on
void SetDirectCaptureWindowVisible(bool visible);

static std::atomic<int> gPillPopupCount(0);
static BLocker gPillRegistryLock("pill popup registry");
static BMessenger gActivePillMessenger;

static bool PillPopupOpen() { return gPillPopupCount.load() > 0; }

// Asks the open pill popup (if any) to close; it closes on its own thread a moment later.
static void ClosePillPopup() {
    BAutolock lock(gPillRegistryLock);
    if (gActivePillMessenger.IsValid()) gActivePillMessenger.SendMessage('ppcl');
}

struct PillRow {
    BString label;
    bool separator;
    bool enabled;
    bool marked;
    PillRow() : separator(true), enabled(false), marked(false) {}
    PillRow(const char* l, bool e, bool m) : label(l), separator(false), enabled(e), marked(m) {}
};

typedef std::function<void(int32)> PillDoneFn;   // chosen row, or -1 for none; called once, on the popup's thread

class PillPopupView : public BView {
    std::vector<PillRow> fRows;
    std::vector<BRect> fRects;
    int32 fHovered;
    BBitmap* fBackdrop;
    PillDoneFn fOnDone;
    std::map<uint64_t, BBitmap*> fLit;   // the lit row's raised pill, for each size
public:
    static constexpr float kPanelR = 10.0f;   // the panel's round corners (with Rounded Edges)
    PillPopupView(BRect frame, const std::vector<PillRow>& rows, const std::vector<BRect>& rects, PillDoneFn onDone)
        : BView(frame, "PillPopupView", B_FOLLOW_ALL, B_WILL_DRAW),
          fRows(rows), fRects(rects), fHovered(-1), fBackdrop(nullptr), fOnDone(onDone) {
        SetViewColor(B_TRANSPARENT_COLOR);
    }
    virtual ~PillPopupView() {
        delete fBackdrop;
        for (std::map<uint64_t, BBitmap*>::iterator it = fLit.begin(); it != fLit.end(); ++it) delete it->second;
    }

    void SetBackdrop(BBitmap* bitmap) { delete fBackdrop; fBackdrop = bitmap; }

    // Ends the popup (-1 = no choice): the first call wins, the window then closes itself.
    void Finish(int32 row) {
        if (!fOnDone) return;
        PillDoneFn done = fOnDone;
        fOnDone = nullptr;
        done(row);
        if (Window() != nullptr) Window()->PostMessage(B_QUIT_REQUESTED);
    }

    int32 RowAt(BPoint p) const {
        for (size_t i = 0; i < fRects.size(); ++i)
            if (!fRows[i].separator && fRects[i].Contains(p)) return static_cast<int32>(i);
        return -1;
    }

    void UpdateHover(BPoint p) {
        int32 row = RowAt(p);
        if (row >= 0 && !fRows[row].enabled) row = -1;
        if (row != fHovered) { fHovered = row; Invalidate(); }
    }

    // One panel in the pill's color (like the Deskbar's menus), the lit row a raised pill in the Selector Color, grooves for the
    // separators. With Rounded Edges the panel's corners are round, over a capture of the screen behind; off, the window is the panel.
    virtual void Draw(BRect) {
        BRect bounds = Bounds();
        const rgb_color fill = NavUI::PillFill(), hot = NavUI::PillHot();
        const bool rounded = gNavRoundedEdges && (gCompositor || (fBackdrop != nullptr && fBackdrop->IsValid()));
        SetDrawingMode(B_OP_COPY);
        if (rounded) {
            if (!gCompositor) DrawBitmap(fBackdrop, fBackdrop->Bounds(), bounds);   // (a transparent window has nothing behind to paint)
            SetDrawingMode(B_OP_ALPHA);
            SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            SetHighColor(fill);
            FillRoundRect(bounds, kPanelR, kPanelR);
            SetDrawingMode(B_OP_COPY);
        } else {
            SetHighColor(fill);
            FillRect(bounds);
        }

        SetFont(be_plain_font);
        SetFontSize(11.0f);
        BFont font;
        GetFont(&font);
        font_height fh;
        font.GetHeight(&fh);
        const rgb_color dark = rgb_color{20, 22, 28, 255}, white = rgb_color{255, 255, 255, 255};

        for (size_t i = 0; i < fRows.size(); ++i) {
            BRect row = fRects[i];
            if (fRows[i].separator) {
                const float y = floorf((row.top + row.bottom) / 2.0f);
                SetHighColor(NavUI::MixColor(fill, rgb_color{0, 0, 0, 255}, 0.22f));
                StrokeLine(BPoint(row.left + 6.0f, y), BPoint(row.right - 6.0f, y));
                SetHighColor(NavUI::MixColor(fill, rgb_color{255, 255, 255, 255}, 0.55f));
                StrokeLine(BPoint(row.left + 6.0f, y + 1.0f), BPoint(row.right - 6.0f, y + 1.0f));
                continue;
            }
            const bool lit = (static_cast<int32>(i) == fHovered);
            rgb_color text = TitleColorLuminance(fill) > 140.0f ? dark : white;
            if (lit) {
                const int w = static_cast<int>(row.Width()) + 1, h = static_cast<int>(row.Height()) + 1;
                const int radius = std::min(w, h) / 2;
                const uint64_t key = (static_cast<uint64_t>(w & 0xFFF) << 44) | (static_cast<uint64_t>(h & 0xFFF) << 32)
                    | (static_cast<uint64_t>(hot.red) << 16) | (static_cast<uint64_t>(hot.green) << 8) | hot.blue;
                BBitmap*& bitmap = fLit[key];
                if (bitmap == nullptr) bitmap = BuildRaisedPillBitmap(w, h, radius, hot);
                SetDrawingMode(B_OP_ALPHA);
                SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
                DrawBitmap(bitmap, row.LeftTop());
                SetDrawingMode(B_OP_COPY);
                text = TitleColorLuminance(hot) > 140.0f ? dark : white;
            }
            if (!fRows[i].enabled) text = NavUI::MixColor(text, fill, 0.5f);
            SetHighColor(text);

            BString label = fRows[i].label;
            font.TruncateString(&label, B_TRUNCATE_END, row.Width() - 28.0f);
            DrawString(label.String(),
                BPoint(floorf(row.left + 14.0f), floorf(row.top + fh.ascent + ((row.Height() + 1.0f - (fh.ascent + fh.descent)) / 2.0f))));

            if (fRows[i].marked) {                 // the current choice of a dropdown: a dot in the left margin
                const float d = 5.0f;
                const float cx = row.left + 7.0f;
                const float cy = row.top + row.Height() / 2.0f;
                FillEllipse(BRect(cx - d / 2.0f, cy - d / 2.0f, cx + d / 2.0f, cy + d / 2.0f));
            }
        }
    }

    virtual void MouseMoved(BPoint where, uint32, const BMessage*) { UpdateHover(where); }

    virtual void MouseDown(BPoint where) {
        int32 row = RowAt(where);
        if (row >= 0 && fRows[row].enabled) Finish(row);
    }
};

class PillPopupWindow : public BWindow {
    PillPopupView* fView;
    BMessageRunner* fTicker;
    bigtime_t fOpenedAt;
public:
    PillPopupWindow(BPoint where, const std::vector<PillRow>& rows, float minWidth, PillDoneFn onDone, bool upward = false)
        : BWindow(BRect(0, 0, 10, 10), "Popup", B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
                  B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AVOID_FOCUS | (gNavRoundedEdges ? hdTransparentPopupFlag() : 0u)),
          fView(nullptr), fTicker(nullptr), fOpenedAt(system_time()) {
        // From now the dock opens no hover popups; close another pill popup, and wait (briefly) until the others are
        // gone, so the screen captured below holds none of them.
        gPillPopupCount++;
        ClosePillPopup();
        bool waited = false;
        for (int i = 0; i < 40; ++i) {
            bool others = gPillPopupCount.load() > 1 || gActiveTitleListPreview != nullptr
                || gActiveThumbnailPreview != nullptr || gActiveWorkspacePreview != nullptr;
            if (!others) break;
            waited = true;
            snooze(5000);
        }
        if (waited) snooze(30000);       // and the screen needs a moment to repaint without them

        BFont font(be_plain_font);
        font.SetSize(11.0f);
        font_height fh;
        font.GetHeight(&fh);
        float rowHeight = fh.ascent + fh.descent + fh.leading + 8.0f;

        // one panel: the rows inside it with a little margin, no gaps between them
        const float pad = 5.0f;
        float widest = 0.0f;
        for (size_t i = 0; i < rows.size(); ++i)
            if (!rows[i].separator) widest = std::max(widest, font.StringWidth(rows[i].label.String()));
        float w = std::max(std::max(100.0f, minWidth), widest + 28.0f + 2.0f * pad);

        std::vector<BRect> rects;
        float y = pad;
        for (size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].separator) {
                rects.push_back(BRect(pad, y, w - pad, y + 8.0f));
                y += 9.0f;
            } else {
                rects.push_back(BRect(pad, y, w - pad, y + rowHeight - 1.0f));
                y += rowHeight;
            }
        }
        float h = std::max(rowHeight, y + pad);

        // where is the top left corner, kept on the screen
        BScreen screen(B_MAIN_SCREEN_ID);
        BRect sf = PrimaryFrame();
        float x = std::min(where.x, sf.right - w - 4.0f);
        float top = std::min(upward ? where.y - h : where.y, sf.bottom - h - 4.0f);   // upward: where.y is the bottom edge
        MoveTo(std::max(x, sf.left + 4.0f), std::max(top, sf.top + 4.0f));
        ResizeTo(w, h);

        fView = new PillPopupView(Bounds(), rows, rects, onDone);
        AddChild(fView);
        if (gNavRoundedEdges && !gCompositor) fView->SetBackdrop(CaptureScreenBehind(Frame()));   // the screen behind, taken now: not shown yet
        {
            BAutolock lock(gPillRegistryLock);
            gActivePillMessenger = BMessenger(this);
        }

        BMessage tick('pptk');
        fTicker = new BMessageRunner(BMessenger(this), &tick, 30000);
    }

    virtual ~PillPopupWindow() {
        delete fTicker;
        {
            BAutolock lock(gPillRegistryLock);
            if (gActivePillMessenger == BMessenger(this)) gActivePillMessenger = BMessenger();
        }
        gPillPopupCount--;
    }

    virtual bool QuitRequested() {
        if (fView != nullptr) fView->Finish(-1);   // closed any other way: no choice
        return true;
    }

    virtual void MessageReceived(BMessage* message) {
        if (message->what == 'ppcl') {          // another popup is opening: this one closes
            if (fView != nullptr) fView->Finish(-1);
            return;
        }
        if (message->what != 'pptk') { BWindow::MessageReceived(message); return; }
        if (IsHidden() || fView == nullptr) return;
        BPoint p;
        uint32 buttons = 0;
        fView->GetMouse(&p, &buttons, false);
        fView->UpdateHover(p);
        // a press outside closes the popup (not in the first moments: the click that opened it may still be down)
        if (buttons != 0 && !fView->Bounds().Contains(p) && system_time() - fOpenedAt > 300000)
            fView->Finish(-1);
    }
};

// Shows the popup and returns at once; onDone gets the chosen row (-1: none) on the popup's own thread.
static void PillPopupShow(BPoint where, const std::vector<PillRow>& rows, float minWidth, PillDoneFn onDone, bool upward = false) {
    PillPopupWindow* window = new PillPopupWindow(where, rows, minWidth, onDone, upward);
    window->Show();
}

// Shows the popup and waits for the choice, like BPopUpMenu::Go(). Returns the chosen row or -1.
static int32 PillPopupGo(BPoint where, const std::vector<PillRow>& rows, float minWidth = 0.0f, bool upward = false) {
    if (rows.empty()) return -1;
    sem_id done = create_sem(0, "pill popup done");
    if (done < 0) return -1;
    int32 result = -1;
    PillPopupShow(where, rows, minWidth, [&result, done](int32 row) {
        result = row;
        release_sem(done);
    }, upward);
    acquire_sem(done);       // released by the popup when a choice was made or it was dismissed
    delete_sem(done);
    return result;
}

class PillPopupMenu {
    struct Entry { BMenuItem* item; };      // item == nullptr: a separator
    std::vector<Entry> fEntries;
    BHandler* fTarget;
    bool fUpward;
public:
    PillPopupMenu(const char* = nullptr, bool = false, bool = false) : fTarget(nullptr), fUpward(false) {}
    ~PillPopupMenu() {
        for (size_t i = 0; i < fEntries.size(); ++i) delete fEntries[i].item;
    }
    void SetRadioMode(bool) {}
    bool AddItem(BMenuItem* item) { fEntries.push_back(Entry{item}); return true; }
    bool AddSeparatorItem() { fEntries.push_back(Entry{nullptr}); return true; }
    status_t SetTargetForItems(BHandler* target) { fTarget = target; return B_OK; }
    // The menu opens upward: the point given to Go() is then its bottom edge instead of its top left.
    void SetOpensUpward(bool up) { fUpward = up; }

    std::vector<PillRow> Rows() const {
        std::vector<PillRow> rows;
        for (size_t i = 0; i < fEntries.size(); ++i) {
            BMenuItem* item = fEntries[i].item;
            rows.push_back(item == nullptr ? PillRow() : PillRow(item->Label(), item->IsEnabled(), item->IsMarked()));
        }
        return rows;
    }

    // Like BPopUpMenu::Go(): synchronous returns the chosen item (or nullptr). With async the popup is shown and
    // Go() returns nullptr at once; the chosen item's message (when deliverMessage) goes to the target and the menu
    // deletes itself afterwards, as a BPopUpMenu does.
    BMenuItem* Go(BPoint where, bool deliverMessage = false, bool = false, bool async = false) {
        std::vector<PillRow> rows = Rows();
        if (!async) {
            int32 row = PillPopupGo(where, rows, 0.0f, fUpward);
            BMenuItem* item = (row >= 0 && row < (int32)fEntries.size()) ? fEntries[row].item : nullptr;
            if (item != nullptr && deliverMessage && item->Message() != nullptr && fTarget != nullptr) {
                BMessage copy(*item->Message());
                BMessenger(fTarget).SendMessage(&copy);
            }
            return item;
        }
        PillPopupShow(where, rows, 0.0f, [this, deliverMessage](int32 row) {
            BMenuItem* item = (row >= 0 && row < (int32)fEntries.size()) ? fEntries[row].item : nullptr;
            if (item != nullptr && deliverMessage && item->Message() != nullptr && fTarget != nullptr) {
                BMessage copy(*item->Message());
                BMessenger(fTarget).SendMessage(&copy);
            }
            delete this;
        }, fUpward);
        return nullptr;
    }
};

// A dropdown (BMenuField) whose list should be pills: a transparent view laid over the field takes the click, shows the
// pill list under the field, and hands the choice to the field's own menu item, so whatever handles that item (its
// message, the marks, the label) works as before. Add it right after the field, so it is on top.
class PillMenuFieldOverlay : public BView {
    BMenuField* fField;
public:
    PillMenuFieldOverlay(BMenuField* field)
        : BView(field->Frame(), "pill_menu_overlay", B_FOLLOW_NONE, 0), fField(field) {
        SetViewColor(B_TRANSPARENT_COLOR);
    }

    virtual void MouseDown(BPoint) {
        BMenu* menu = fField->Menu();
        if (menu == nullptr) return;
        std::vector<PillRow> rows;
        for (int32 i = 0; i < menu->CountItems(); ++i) {
            BMenuItem* item = menu->ItemAt(i);
            rows.push_back(dynamic_cast<BSeparatorItem*>(item) != nullptr ? PillRow()
                : PillRow(item->Label(), item->IsEnabled(), item->IsMarked()));
        }
        BPoint below = ConvertToScreen(BPoint(0.0f, Bounds().Height() + 2.0f));
        BMessenger self(this);
        PillPopupShow(below, rows, Bounds().Width(), [self](int32 row) mutable {
            if (row < 0) return;
            BMessage choice('pmfc');
            choice.AddInt32("row", row);
            self.SendMessage(&choice);
        });
    }

    virtual void MessageReceived(BMessage* message) {
        if (message->what != 'pmfc') { BView::MessageReceived(message); return; }
        int32 row = -1;
        BMenu* menu = fField->Menu();
        if (menu == nullptr || message->FindInt32("row", &row) != B_OK) return;
        BMenuItem* item = menu->ItemAt(row);
        if (item == nullptr || !item->IsEnabled()) return;
        if (menu->IsRadioMode()) item->SetMarked(true);   // as the menu itself would
        if (item->Message() != nullptr) {                 // what BMenuItem::Invoke() sends
            BMessage copy(*item->Message());
            BHandler* target = item->Target();
            BMessenger(target != nullptr ? target : static_cast<BHandler*>(Window())).SendMessage(&copy);
        }
    }
};

// Where a dock icon's popup menu goes: clear of the icon at its full hover size (it is still growing when the menu
// opens, and the menu's corners show the screen behind it as captured at that moment). A bottom dock opens the menu
// upward from above the icon, a top dock downward from below it. iconCenterY is the icon's centre line, which icons
// grow around.
static void PillDockAnchor(PillPopupMenu* menu, float iconCenterY, BPoint* where) {
    const float clearance = fBaseIconSize * fIconZoom / 2.0f + 8.0f;
    if (gDockLocation == kDockLocationTop) {
        where->y = iconCenterY + clearance;
        menu->SetOpensUpward(false);
    } else {
        where->y = iconCenterY - clearance;
        menu->SetOpensUpward(true);
    }
}




static void ShellCpuMenuBegin(BMenu* menu, BPoint where);
static void ShellCpuMenuLevel(BMenu* menu);
static void ShellCpuMenuDone(void* engine);
#include "shell/shell_cpumenu.h"





#include "shell/shell_tray.h"

// Wheel turns over a tray item are passed on by one thread at a time, which takes what has gathered meanwhile.
static int32 gTrayWheelNotches = 0, gTrayWheelBusy = 0, gTrayWheelItem = -1;
static float gTrayWheelX = 0.0f, gTrayWheelY = 0.0f;

static int32 TrayWheelThread(void*) {
    for (;;) {
        const int32 notches = atomic_get_and_set(&gTrayWheelNotches, 0);
        if (notches == 0) break;
        ForwardClickToTrayItem(atomic_get(&gTrayWheelItem), 0, gTrayWheelX, gTrayWheelY, notches);
    }
    atomic_set(&gTrayWheelBusy, 0);
    return 0;
}

struct TrayForwardArgs {
    int32 itemId;
    int32 buttons;
    float screenX;
    float screenY;
};

// An item is drawn when there is something to show for it: one with no picture takes no room, so it leaves no blank space.
static bool TrayItemIsDrawn(const TrayItem& item) {
    return item.isEyes || IsHostedTrayItem(item.name) || item.liveTextureId != 0 || item.textureId != 0;
}

#include "shell/shell_native.h"

// The width of an item in the unzoomed dock; its height is 16. An item with a live picture is as wide as the picture says
// (the weather with its temperature), the eyes are wider than high, the others are square icons.
static float TrayItemBaseWidth(const TrayItem& item) {
    if (item.isEyes) return 24.0f;
    if (item.name == kSystemWorkspacesItemName) return SystemWorkspacesBaseWidth();
    if (item.name == kOwnProcessControllerItemName) return ProcessControllerBaseWidth();
    if (item.liveTextureId != 0) return 16.0f * item.liveAspect;
    return 16.0f;
}

// hdesktop's own graph shows when it is the chosen monitor, and in ProcessController's place while that cannot be shown
// (the system tray is off, or the app could not be loaded): there is always one while "Show CPU Graph" is on.
static bool CpuGraphShown() { return fShowCpuGraph && !ProcessControllerWanted(); }

// The tray in rows: a row holds the width of six icons (a wide item takes the room of several), the first row is at the
// bottom and further ones stack on it, four rows at most; with more items than that, all four rows get wider, so none is
// left out. Positions and sizes are in the unzoomed dock's units.
struct TraySlot {
    size_t item;     // index in fLiveTrayItems
    float x, y;      // from the tray block's top left corner
    float width;
};

struct TrayLayout {
    std::vector<TraySlot> slots;
    float width;
    float height;
    float itemHeight;
};

static const float kTraySpacing = 6.0f;
static const float kTrayRowSpacing = 3.0f;
static const size_t kTrayMaxRows = 4;

static TrayLayout ComputeTrayLayout(float baseSize) {
    TrayLayout layout;
    layout.width = layout.height = 0.0f;
    layout.itemHeight = 16.0f;

    std::vector<std::vector<size_t> > rows;
    std::vector<float> rowWidths;
    // Larger items (the user's choice) take fewer rows, as many as stay about the height of the dock's icons; the rows get
    // wider instead. At the normal size, up to four rows.
    const float chosen = gTrayIconPercent / 100.0f;
    size_t maxRows = kTrayMaxRows;
    if (gTrayIconPercent > 100) {
        const float fits = (baseSize * 1.4f / chosen + kTrayRowSpacing) / (16.0f + kTrayRowSpacing);
        maxRows = std::max(static_cast<size_t>(1), std::min(kTrayMaxRows, static_cast<size_t>(std::max(0.0f, fits))));
    }
    for (float capacity = 6 * 16.0f + 5 * kTraySpacing; ; capacity += 16.0f + kTraySpacing) {
        rows.clear();
        rowWidths.clear();
        for (size_t i = 0; i < fLiveTrayItems.size(); ++i) {
            if (!TrayItemIsDrawn(fLiveTrayItems[i])) continue;
            const float width = TrayItemBaseWidth(fLiveTrayItems[i]);
            if (rows.empty() || rowWidths.back() + kTraySpacing + width > capacity + 0.5f) {
                rows.push_back(std::vector<size_t>());
                rowWidths.push_back(width);
            } else {
                rowWidths.back() += kTraySpacing + width;
            }
            rows.back().push_back(i);
        }
        if (rows.size() <= maxRows) break;
    }
    if (rows.empty()) return layout;

    // One or two rows have the full size; more are made a little smaller, to stay near the height of the dock's icons.
    const float fullHeight = rows.size() * 16.0f + (rows.size() - 1) * kTrayRowSpacing;
    // The dock shrinks to fit the screen (see DockFittedIconSize): the tray's items shrink with its icons, so it gives room too.
    const float fit = (baseSize < fIconSizeSetting && fIconSizeSetting > 0.0f) ? std::max(0.4f, baseSize / fIconSizeSetting) : 1.0f;
    const float scale = chosen * fit
        * (rows.size() <= 2 ? 1.0f : std::max(0.7f, std::min(1.0f, baseSize * 1.2f / fullHeight)));
    layout.width = *std::max_element(rowWidths.begin(), rowWidths.end()) * scale;
    layout.height = fullHeight * scale;
    layout.itemHeight = 16.0f * scale;
    for (size_t r = 0; r < rows.size(); ++r) {
        float x = (layout.width - rowWidths[r] * scale) / 2.0f;
        const float y = (rows.size() - 1 - r) * (16.0f + kTrayRowSpacing) * scale;
        for (size_t k = 0; k < rows[r].size(); ++k) {
            TraySlot slot;
            slot.item = rows[r][k];
            slot.x = x;
            slot.y = y;
            slot.width = TrayItemBaseWidth(fLiveTrayItems[slot.item]) * scale;
            layout.slots.push_back(slot);
            x += slot.width + kTraySpacing * scale;
        }
    }
    return layout;
}

// How far the tray may be zoomed: as far as the icons, but a tall tray no further than to the height of a zoomed icon.
static float TrayZoomLimit(const TrayLayout& layout, float iconZoom, float baseSize) {
    if (layout.height <= 0.0f) return iconZoom;
    return std::min(iconZoom, std::max(1.0f, baseSize * iconZoom / layout.height));
}

// A tray icon's picture, kept sharp when the dock zooms it. Like the clock (rasterized large once, drawn smaller), the icon is
// taken from the app's vector icon at kTrayIconSource pixels, not blown up from the 16 pixel mini icon, and its picture is
// uploaded with mipmaps, so a zoom or the plain size scales it down from that picture. The color of the see-through pixels
// is first spread from the pixels next to them: they are black in the picture, and blended with their neighbours when it is
// scaled down they would draw a dark rim round the icon.
static const int32 kTrayIconSource = 128;

static void BleedIconEdges(std::vector<uint32>& pixels, int32 width, int32 height) {
    std::vector<uint8_t> hasColor((size_t)width * height, 0);
    for (size_t i = 0; i < pixels.size(); ++i) hasColor[i] = (pixels[i] >> 24) != 0 ? 1 : 0;
    for (int pass = 0; pass < 24; ++pass) {
        bool changed = false;
        std::vector<uint8_t> nextHas(hasColor);
        for (int32 y = 0; y < height; ++y) {
            for (int32 x = 0; x < width; ++x) {
                const size_t index = (size_t)y * width + x;
                if (hasColor[index]) continue;
                for (int dy = -1; dy <= 1 && !nextHas[index]; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int32 nx = x + dx, ny = y + dy;
                        if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= width || ny >= height) continue;
                        const size_t neighbour = (size_t)ny * width + nx;
                        if (!hasColor[neighbour]) continue;
                        pixels[index] = pixels[neighbour] & 0x00FFFFFFu;   // its color, still no alpha
                        nextHas[index] = 1;
                        changed = true;
                        break;
                    }
                }
            }
        }
        hasColor.swap(nextHas);
        if (!changed) break;
    }
}

// The texture of the picture of the file's icon; 0 when there is none.
static GLuint SharpTrayIconTexture(const entry_ref& appRef) {
    BBitmap big(BRect(0, 0, kTrayIconSource - 1, kTrayIconSource - 1), B_RGBA32);
    if (big.InitCheck() != B_OK) return 0;
    // The icon in the app file's own resources first: the system's file type database may have none for an app that was just
    // installed (rweather), and Tracker's icon call then gives the generic one.
    bool gotIcon = false;
    {
        BFile appFile(&appRef, B_READ_ONLY);
        BAppFileInfo appInfo(&appFile);
        if (appFile.InitCheck() == B_OK && appInfo.InitCheck() == B_OK)
            gotIcon = appInfo.GetIcon(&big, (icon_size)kTrayIconSource) == B_OK;
    }
    if (!gotIcon) {
        BNode fileNode(&appRef);
        BNodeInfo nodeInfo(&fileNode);
        if (nodeInfo.GetTrackerIcon(&big, (icon_size)kTrayIconSource) != B_OK) return 0;
    }

    std::vector<uint32> pixels((size_t)kTrayIconSource * kTrayIconSource);
    const uint8* rows = (const uint8*)big.Bits();
    for (int32 y = 0; y < kTrayIconSource; ++y)
        memcpy(&pixels[(size_t)y * kTrayIconSource], rows + (size_t)y * big.BytesPerRow(), kTrayIconSource * sizeof(uint32));
    BleedIconEdges(pixels, kTrayIconSource, kTrayIconSource);

    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gluBuild2DMipmaps(GL_TEXTURE_2D, GL_RGBA8, kTrayIconSource, kTrayIconSource, GL_BGRA,
        GL_UNSIGNED_INT_8_8_8_8_REV, pixels.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

// =============================================================================
// Live tray pictures: the items as they draw themselves in the Deskbar, hidden or not
// =============================================================================
// hdesktop puts a small item of its own in the Deskbar's tray (tray_helper.cpp). Asked once a second by a thread here,
// it lets the other items draw into bitmaps and sends those back; the dock shows them in place of the still icons. An item
// that gives no picture keeps its still icon. The clock and ProcessController are left out (the dock has its own), and so
// are the eyes (the dock draws its own). HDESKTOP_STILL_TRAY in the environment turns all of this off.


static BLocker gLiveTrayLock("hdesktop live tray");
static std::map<std::string, LiveTrayPicture> gLiveTrayPictures;   // under gLiveTrayLock
static int32 gLiveTrayGeneration = 0;                              // under gLiveTrayLock: raised when the pictures change
static int32 gLiveTrayApplied = -1;                                // the main thread's: the generation in the textures
static volatile bool gLiveTrayQuit = false;
static std::string gTrayHoverName;                                 // under gLiveTrayLock: the item under the pointer
static std::string gTrayTipName, gTrayTipText;                     // under gLiveTrayLock: the tool tip last sent, whose
static thread_id gLiveTrayThread = -1;

static bool IsEyesItem(const std::string& name) {
    return strcasestr(name.c_str(), "eyes") != nullptr;
}

static bool TrayItemIsLeftOut(const std::string& name) {
    // (hdesktop has its own CPU graph or ProcessController, and its own workspace switcher; the helper is not something to show)
    return IsProcessControllerItem(name) || name == HDESKTOP_TRAY_HELPER_NAME
        || strcasecmp(name.c_str(), "workspaces") == 0;
}

// The helper's file: next to the program (a build that is not installed), else in a data directory.
static bool FindTrayHelper(entry_ref& ref) {
    std::vector<std::string> paths;
    image_info info;
    int32 cookie = 0;
    while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
        if (info.type != B_APP_IMAGE) continue;
        std::string path(info.name);
        size_t slash = path.rfind('/');
        if (slash != std::string::npos) paths.push_back(path.substr(0, slash + 1) + HDESKTOP_TRAY_HELPER_NAME);
        break;
    }
    const directory_which directories[] = { B_USER_NONPACKAGED_DATA_DIRECTORY, B_USER_DATA_DIRECTORY,
        B_SYSTEM_NONPACKAGED_DATA_DIRECTORY, B_SYSTEM_DATA_DIRECTORY };
    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); ++i) {
        BPath path;
        if (find_directory(directories[i], &path) == B_OK && path.Append("hdesktop/" HDESKTOP_TRAY_HELPER_NAME) == B_OK)
            paths.push_back(path.Path());
    }
    for (size_t i = 0; i < paths.size(); ++i) {
        BEntry entry(paths[i].c_str(), true);
        if (entry.Exists() && entry.IsFile() && entry.GetRef(&ref) == B_OK) {
            // the Deskbar finds an item's code by its signature, so the system has to know the file
            create_app_meta_mime(paths[i].c_str(), false, true, false);
#ifdef HD_VITRUVIAN
            // Vitruvian does not enter a library that way, and its Deskbar looks the file up by the signature
            BMimeType type(HDESKTOP_TRAY_HELPER_SIGNATURE);
            if (!type.IsInstalled()) type.Install();
            type.SetAppHint(&ref);
#endif
            return true;
        }
    }
    return false;
}

static void PublishLiveTrayPictures(std::map<std::string, LiveTrayPicture>& pictures) {
    BAutolock locked(gLiveTrayLock);
    bool same = pictures.size() == gLiveTrayPictures.size();
    std::map<std::string, LiveTrayPicture>::const_iterator a = pictures.begin(), b = gLiveTrayPictures.begin();
    for (; same && a != pictures.end(); ++a, ++b)
        same = a->first == b->first && a->second.width == b->second.width && a->second.pixels == b->second.pixels;
    if (same) return;
    gLiveTrayPictures.swap(pictures);
    ++gLiveTrayGeneration;
}

static void RemoveTrayHelper() {
    BDeskbar deskbar;
    if (deskbar.HasItem(HDESKTOP_TRAY_HELPER_NAME)) deskbar.RemoveItem(HDESKTOP_TRAY_HELPER_NAME);
}

// ----- sharp and live: the items that show a vector icon -----
// Most icon items draw a small picture of a vector icon in their program's resources, and switch between such icons to
// show their state. When an item's live picture (at its own size) is one of those icons, the dock draws that icon large
// instead; when it matches none, the live picture itself is shown.

struct TrayVectorIcon {
    std::vector<uint8_t> data;                      // the icon (HVIF)
    std::map<int, std::vector<uint32> > rendered;   // size -> its pixels at that size
};

struct TrayIconMatch {
    int icon;      // -1: none
    int size, x, y;
};

// the add-on images of the Deskbar: the programs the tray items come from
static std::vector<std::string> DeskbarAddonImages(team_id team) {
    std::vector<std::string> images;
    image_info info;
    int32 cookie = 0;
    while (get_next_image_info(team, &cookie, &info) == B_OK) {
#ifdef HD_VITRUVIAN
        // Vitruvian calls every loaded file a library, add-ons too: all but the program itself and the Linux libraries
        if (info.type != B_ADD_ON_IMAGE && info.type != B_LIBRARY_IMAGE) continue;
        std::string path(info.name);
        const size_t leaf = path.rfind('/');
        if (leaf == std::string::npos || path.compare(leaf + 1, 3, "lib") == 0 || path.find("/x86_64-linux-gnu/") != std::string::npos
            || path.compare(0, 6, "/memfd") == 0)
            continue;
#else
        if (info.type != B_ADD_ON_IMAGE) continue;
        std::string path(info.name);
#endif
        // (not the system's own kinds of add-on: the control look, the decorators and so on. A program's own add-on is in a folder
        // of its name, like hrecord's /boot/system/add-ons/hrecord/hrecord_tray, which holds the icon its tray item draws.)
        const size_t at = path.find("/add-ons/");
        bool systemKind = false;
        if (at != std::string::npos) {
            const std::string kind = path.substr(at + 9, path.find('/', at + 9) == std::string::npos ? std::string::npos
                : path.find('/', at + 9) - (at + 9));
            for (const char* known : { "control_look", "decorators", "Translators", "media", "input_server", "kernel", "accelerants",
                    "opengl", "Tracker", "Screen Savers", "Print", "mail_daemon", "disk_systems", "bluetooth", "x86", "locale",
                    "bus_managers", "drivers", "network", "mail" })
                if (kind == known) { systemKind = true; break; }
        }
        if (!systemKind) images.push_back(path);
    }
    return images;
}

// A vector picture by its first bytes, whatever kind of resource a program keeps it as: an icon (HVIF, "ncif"), or one in
// Icon-O-Matic's own form (a flattened message, "IMSG", as the Weather program's pictures are). Both draw as icons.
static bool IsVectorPicture(const void* data, size_t size) {
    return data != nullptr && size > 8 && (memcmp(data, "ncif", 4) == 0 || memcmp(data, "IMSG", 4) == 0);
}

static const size_t kMaxTrayVectorIcons = 192;

static void LoadTrayVectorIcons(const std::vector<std::string>& files, std::vector<TrayVectorIcon>& icons) {
    icons.clear();
    for (size_t f = 0; f < files.size() && icons.size() < kMaxTrayVectorIcons; ++f) {
        BFile file(files[f].c_str(), B_READ_ONLY);
        BResources resources;
        if (file.InitCheck() != B_OK || resources.SetTo(&file) != B_OK) continue;
        type_code type;
        int32 id;
        const char* name;
        size_t size;
        for (int32 k = 0; icons.size() < kMaxTrayVectorIcons && resources.GetResourceInfo(k, &type, &id, &name, &size); ++k) {
            if (size > 512 * 1024) continue;
            const void* data = resources.LoadResource(type, id, &size);
            if (!IsVectorPicture(data, size)) continue;
            TrayVectorIcon icon;
            icon.data.assign((const uint8_t*)data, (const uint8_t*)data + size);
            icons.push_back(icon);
        }
    }
}

static bool RenderTrayVectorIcon(const TrayVectorIcon& icon, int size, std::vector<uint32>& pixels) {
    BBitmap bitmap(BRect(0, 0, size - 1, size - 1), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
    if (bitmap.InitCheck() != B_OK || BIconUtils::GetVectorIcon(icon.data.data(), icon.data.size(), &bitmap) != B_OK)
        return false;
    pixels.resize((size_t)size * size);
    for (int y = 0; y < size; ++y)
        memcpy(&pixels[(size_t)y * size], (const uint8_t*)bitmap.Bits() + (size_t)y * bitmap.BytesPerRow(), size * 4);
    return true;
}

// Which icon, at which size and place, gives this picture: the two are compared laid over the same color (the picture's
// own background when it painted one, else gray). A fit must be close as a whole and may differ clearly in hardly any
// pixel, so an item that draws something on top of its icon (a mark, a number) keeps its live picture.
static TrayIconMatch MatchTrayIcon(const LiveTrayPicture& picture, std::vector<TrayVectorIcon>& icons) {
    TrayIconMatch match = { -1, 0, 0, 0 };
    const int width = picture.width, height = picture.height;
    const bool painted = (picture.pixels[0] >> 24) == 0xff;
    const int ground[3] = { painted ? (int)(picture.pixels[0] & 0xff) : 128,
        painted ? (int)((picture.pixels[0] >> 8) & 0xff) : 128, painted ? (int)((picture.pixels[0] >> 16) & 0xff) : 128 };
    std::vector<int> shown((size_t)width * height * 3);
    for (size_t i = 0; i < picture.pixels.size(); ++i) {
        const uint32 p = picture.pixels[i];
        const int a = (int)(p >> 24);
        for (int c = 0; c < 3; ++c)
            shown[i * 3 + c] = ((int)((p >> (8 * c)) & 0xff) * a + ground[c] * (255 - a)) / 255;
    }
    const int maxBad = std::max(2, width * height / 100);
    long best = 3L * width * height * 3 + 1;     // a mean difference of 3 for each channel at most
    const int largest = std::min(40, std::max(width, height) + 2);
    for (size_t n = 0; n < icons.size() && !gLiveTrayQuit; ++n) {
        for (int size = 12; size <= largest; ++size) {
            std::vector<uint32>& icon = icons[n].rendered[size];
            if (icon.empty() && !RenderTrayVectorIcon(icons[n], size, icon)) break;
            for (int oy = std::min(0, height - size) - 2; oy <= std::max(0, height - size) + 2; ++oy) {
                for (int ox = std::min(0, width - size) - 2; ox <= std::max(0, width - size) + 2; ++ox) {
                    long sum = 0;
                    int bad = 0;
                    for (int y = 0; y < height && sum < best && bad <= maxBad; ++y) {
                        for (int x = 0; x < width; ++x) {
                            const int ix = x - ox, iy = y - oy;
                            const uint32 q = (ix >= 0 && iy >= 0 && ix < size && iy < size) ? icon[(size_t)iy * size + ix] : 0;
                            const int a = (int)(q >> 24);
                            int worst = 0;
                            for (int c = 0; c < 3; ++c) {
                                const int over = ((int)((q >> (8 * c)) & 0xff) * a + ground[c] * (255 - a)) / 255;
                                const int d = abs(over - shown[((size_t)y * width + x) * 3 + c]);
                                sum += d;
                                worst = std::max(worst, d);
                            }
                            if (worst > 48) ++bad;
                        }
                    }
                    if (sum < best && bad <= maxBad) {
                        best = sum;
                        match.icon = (int)n;
                        match.size = size;
                        match.x = ox;
                        match.y = oy;
                    }
                }
            }
        }
    }
    DebugLog("[hdesktop] tray icon %d x %d: %s (icon %d, size %d, difference %.2f)\n", width, height,
        match.icon >= 0 ? "matched" : "no match", match.icon, match.size,
        match.icon >= 0 ? best / (3.0 * width * height) : 0.0);
    return match;
}

// The item's picture made large from the matched icon: the same layout, the icon rendered at about 128 pixels.
static bool SharpTrayPicture(const LiveTrayPicture& small, const TrayIconMatch& match,
    const TrayVectorIcon& icon, LiveTrayPicture& out) {
    const int factor = std::max(1, 128 / match.size);
    std::vector<uint32> pixels;
    if (!RenderTrayVectorIcon(icon, match.size * factor, pixels)) return false;
    out.width = small.width * factor;
    out.height = small.height * factor;
    out.pixels.assign((size_t)out.width * out.height, 0);
    const int size = match.size * factor;
    for (int y = 0; y < size; ++y) {
        const int ty = y + match.y * factor;
        if (ty < 0 || ty >= out.height) continue;
        for (int x = 0; x < size; ++x) {
            const int tx = x + match.x * factor;
            if (tx >= 0 && tx < out.width) out.pixels[(size_t)ty * out.width + tx] = pixels[(size_t)y * size + x];
        }
    }
    return true;
}

// one item's picture out of the helper's reply
static bool ReadTrayPicture(const BMessage& answer, int32 i, const char* widthName, const char* heightName,
    const char* dataName, LiveTrayPicture& picture) {
    const void* data = nullptr;
    ssize_t size = 0;
    if (answer.FindInt32(widthName, i, &picture.width) != B_OK || answer.FindInt32(heightName, i, &picture.height) != B_OK
        || answer.FindData(dataName, B_RAW_TYPE, i, &data, &size) != B_OK
        || picture.width <= 0 || picture.height <= 0 || picture.width > 1024 || picture.height > 256
        || size != (ssize_t)picture.width * picture.height * 4)
        return false;
    picture.pixels.assign((const uint32*)data, (const uint32*)data + (size_t)picture.width * picture.height);
    return true;
}

static int32 gAskForClock = 0;   // the capture thread: the Deskbar's clock is wanted too

#ifdef HD_VITRUVIAN
// the pictures come in an area of the helper's (see shell/tray_helper.h): copied into the answer, where the rest looks
static void UnpackTrayPictures(BMessage& answer) {
    int32 id;
    if (answer.FindInt32("area", &id) != B_OK) return;
    void* address = nullptr;
    const area_id clone = clone_area("hDesktop tray pictures", &address, B_ANY_ADDRESS, B_READ_AREA, id);
    if (clone < 0) return;
    area_info info;
    if (get_area_info(clone, &info) == B_OK) {
        const uint8* pictures = static_cast<const uint8*>(address);
        size_t at = 0;
        int32 size, smallSize;
        for (int32 i = 0; answer.FindInt32("pixels size", i, &size) == B_OK
             && answer.FindInt32("small size", i, &smallSize) == B_OK; ++i) {
            if (size < 0 || smallSize < 0 || at + size + smallSize > info.size) break;
            answer.AddData("pixels", B_RAW_TYPE, pictures + at, size, false);
            answer.AddData("small", B_RAW_TYPE, pictures + at + size, smallSize, false);
            at += size + smallSize;
        }
    }
    delete_area(clone);
}
#endif

static int32 LiveTrayThread(void*) {
    bigtime_t nextCapture = 0, nextAdd = 0;
    int timeouts = 0;
    std::vector<std::string> iconFiles;
    std::vector<TrayVectorIcon> icons;
    // for each item's picture at its own size that has been looked up: the icon that fits it
    std::map<std::string, std::map<std::vector<uint32>, TrayIconMatch> > matches;
    std::map<std::string, bigtime_t> nextMatch;
    std::string askedTip;   // the item whose tool tip was asked for last
    while (!gLiveTrayQuit) {
        snooze(100000);
        std::string hover;
        { BAutolock locked(gLiveTrayLock); hover = gTrayHoverName; }
        // (an item that the pointer has just come to is asked about at once)
        if (!hover.empty() && hover != askedTip && nextCapture - system_time() <= 1000000) nextCapture = 0;
        askedTip = hover;
        if (system_time() < nextCapture) continue;
        nextCapture = system_time() + 1000000;

        std::map<std::string, LiveTrayPicture> pictures;
        if (!showSystemTray) {
            RemoveTrayHelper();
            PublishLiveTrayPictures(pictures);
            continue;
        }
        BMessenger deskbarMessenger("application/x-vnd.be-tskb");
        if (!deskbarMessenger.IsValid()) { PublishLiveTrayPictures(pictures); continue; }

        BDeskbar deskbar;
        if (!deskbar.HasItem(HDESKTOP_TRAY_HELPER_NAME)) {
            PublishLiveTrayPictures(pictures);
            if (system_time() < nextAdd) continue;
            nextAdd = system_time() + 30000000;
            entry_ref helper;
            if (!FindTrayHelper(helper)) { DebugLog("[hdesktop] tray helper: file not found\n"); continue; }
            const status_t added = deskbar.AddItem(&helper);
            DebugLog("[hdesktop] tray helper: added to the Deskbar: %s\n", strerror(added));
            nextCapture = system_time() + 300000;
            continue;
        }

        std::vector<std::pair<int32, std::string> > items = AllDeskbarItems();
        std::vector<int32> trayPath;
        int32 trayChildren = 0;
        if (!FindDeskbarTrayView(deskbarMessenger, (int32)items.size(), trayPath, trayChildren)) continue;
        BMessage find(B_GET_PROPERTY), found;
        find.AddSpecifier("Messenger");
        find.AddSpecifier("View", HDESKTOP_TRAY_HELPER_NAME);
        DeskbarSpecifiers(find, nullptr, trayPath);
        BMessenger helper;
        if (deskbarMessenger.SendMessage(&find, &found, 1000000, 1000000) != B_OK
            || found.FindMessenger("result", &helper) != B_OK)
            continue;

        BMessage ask(kTrayHelperCapture), answer;
        ask.AddFloat("scale", 4.0f);
        for (size_t i = 0; i < items.size(); ++i)
            if (!TrayItemIsLeftOut(items[i].second) && !IsEyesItem(items[i].second))
                ask.AddString("name", items[i].second.c_str());

        if (atomic_get(&gAskForClock) != 0) ask.AddString("name", kDeskbarClockViewName);

        if (!hover.empty()) ask.AddString("tip", hover.c_str());

        const team_id team = deskbarMessenger.Team();
        const status_t sent = helper.SendMessage(&ask, &answer, 1000000, 3000000);
        if (sent != B_OK || answer.what != kTrayHelperPictures) {
            // The Deskbar went away while the items drew: one of them may not bear being asked, so no more for this run.
            snooze(1000000);
            team_info teamInfo;
            if (get_team_info(team, &teamInfo) != B_OK) {
                DebugLog("[hdesktop] tray helper: the Deskbar quit during a capture; still icons from here on\n");
                PublishLiveTrayPictures(pictures);
                break;
            }
            if (++timeouts >= 3) {     // it does not answer: still icons, and another try later
                PublishLiveTrayPictures(pictures);
                nextCapture = system_time() + 30000000;
            }
            continue;
        }
        timeouts = 0;
#ifdef HD_VITRUVIAN
        UnpackTrayPictures(answer);
#endif
        if (answer.GetInt32("version", 0) != kTrayHelperVersion) {   // another version's helper: put ours in
            RemoveTrayHelper();
            if (nextAdd < system_time()) nextAdd = 0;
            continue;
        }

        if (!hover.empty()) {
            const char* tip = answer.GetString("tip", "");
            BAutolock locked(gLiveTrayLock);
            gTrayTipName = hover;
            gTrayTipText = tip;
        }

        const std::vector<std::string> images = DeskbarAddonImages(team);
        if (images != iconFiles) {
            iconFiles = images;
            LoadTrayVectorIcons(iconFiles, icons);
            matches.clear();
            nextMatch.clear();
        }

        const char* name = nullptr;
        for (int32 i = 0; answer.FindString("name", i, &name) == B_OK; ++i) {
            LiveTrayPicture picture;
            if (!ReadTrayPicture(answer, i, "width", "height", "pixels", picture)) continue;
            int32 backs[3] = { -1, -1, -1 };
            for (int32 k = 0; k < 3; ++k) answer.FindInt32("back", i * 3 + k, &backs[k]);
            RemoveTrayBackground(picture, backs, 3);
            size_t visible = 0;
            for (size_t k = 0; k < picture.pixels.size(); ++k) if ((picture.pixels[k] >> 24) > 32) ++visible;
            if (visible < 16) continue;   // it drew nothing to speak of: its still icon stays

            // an item about as wide as high, and small, may be showing an icon
            LiveTrayPicture small;
            if (ReadTrayPicture(answer, i, "swidth", "sheight", "small", small)
                && small.width <= 40 && small.height <= 40 && small.width * 2 <= small.height * 3) {
                std::map<std::vector<uint32>, TrayIconMatch>& known = matches[name];
                std::map<std::vector<uint32>, TrayIconMatch>::const_iterator found = known.find(small.pixels);
                // (an item whose picture keeps changing and fits nothing, a graph, is looked up only now and then)
                if (found == known.end() && (known.size() < 12 || system_time() >= nextMatch[name])) {
                    if (known.size() >= 64) known.clear();
                    found = known.insert(std::make_pair(small.pixels, MatchTrayIcon(small, icons))).first;
                    nextMatch[name] = system_time() + 30000000;
                }
                if (found != known.end() && found->second.icon >= 0) {
                    LiveTrayPicture sharp;
                    if (SharpTrayPicture(small, found->second, icons[found->second.icon], sharp)) picture = sharp;
                }
            }
            pictures[name] = picture;
        }
        PublishLiveTrayPictures(pictures);
    }
    return B_OK;
}

static void StartLiveTray() {
    if (getenv("HDESKTOP_STILL_TRAY") != nullptr) { RemoveTrayHelper(); return; }
    gLiveTrayThread = spawn_thread(LiveTrayThread, "hdesktop live tray", B_LOW_PRIORITY, nullptr);
    if (gLiveTrayThread >= 0) resume_thread(gLiveTrayThread);
}

static void StopLiveTray() {
    if (gLiveTrayThread < 0) return;
    gLiveTrayQuit = true;
    status_t result;
    wait_for_thread(gLiveTrayThread, &result);
    gLiveTrayThread = -1;
    RemoveTrayHelper();
}

// ----- the tool tips of the tray items -----
// The pointer never reaches the real items, so the dock shows their tool tips itself: the helper sends the text of the item
// under the pointer, and a small window of hdesktop's shows it beside the dock, in the look of the dock's menus.

class TrayTipView : public BView {
    std::vector<BString> fLines;
    BBitmap* fBackdrop;
    float fLineHeight, fAscent;
public:
    static constexpr float kPadX = 10.0f, kPadY = 6.0f, kRadius = 8.0f;
    TrayTipView(BRect frame, const std::vector<BString>& lines, float lineHeight, float ascent)
        : BView(frame, "TrayTipView", B_FOLLOW_ALL, B_WILL_DRAW), fLines(lines), fBackdrop(nullptr),
          fLineHeight(lineHeight), fAscent(ascent) {
        SetViewColor(B_TRANSPARENT_COLOR);
        SetFont(be_plain_font);
    }
    virtual ~TrayTipView() { delete fBackdrop; }
    void SetBackdrop(BBitmap* bitmap) { delete fBackdrop; fBackdrop = bitmap; }

    virtual void Draw(BRect) {
        const BRect bounds = Bounds();
        const rgb_color fill = NavUI::PillFill();
        SetDrawingMode(B_OP_COPY);
        if (gNavRoundedEdges && (gCompositor || (fBackdrop != nullptr && fBackdrop->IsValid()))) {
            if (!gCompositor) DrawBitmap(fBackdrop, fBackdrop->Bounds(), bounds);
            SetDrawingMode(B_OP_ALPHA);
            SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            SetHighColor(fill);
            FillRoundRect(bounds, kRadius, kRadius);
        } else {
            SetHighColor(fill);
            FillRect(bounds);
        }
        SetDrawingMode(B_OP_OVER);
        SetHighColor(TitleColorLuminance(fill) > 140.0f ? rgb_color{20, 22, 28, 255} : rgb_color{255, 255, 255, 255});
        SetLowColor(fill);
        for (size_t i = 0; i < fLines.size(); ++i)
            DrawString(fLines[i].String(), BPoint(kPadX, floorf(kPadY + fAscent + i * fLineHeight)));
    }
};

static BMessenger gTrayTipWindow;

static void HideTrayTip() {
    if (gTrayTipWindow.IsValid()) gTrayTipWindow.SendMessage(B_QUIT_REQUESTED);
    gTrayTipWindow = BMessenger();
}

// Shows `text` centred on the item at `item` (screen coordinates): above it, or below it with the dock at the top.
static void ShowTrayTip(const std::string& text, BRect item) {
    HideTrayTip();
    std::vector<BString> lines;
    float widest = 0.0f;
    size_t from = 0;
    while (from <= text.size() && lines.size() < 24) {
        size_t end = text.find('\n', from);
        if (end == std::string::npos) end = text.size();
        BString line(text.substr(from, end - from).c_str());
        line.ReplaceAll("\t", "    ");
        be_plain_font->TruncateString(&line, B_TRUNCATE_END, 440.0f);
        widest = std::max(widest, be_plain_font->StringWidth(line.String()));
        lines.push_back(line);
        from = end + 1;
    }
    while (!lines.empty() && lines.back().Length() == 0) lines.pop_back();
    if (lines.empty()) return;
    font_height fh;
    be_plain_font->GetHeight(&fh);
    const float lineHeight = ceilf(fh.ascent + fh.descent + fh.leading);
    const float width = ceilf(widest + 2.0f * TrayTipView::kPadX);
    const float height = ceilf(lines.size() * lineHeight + 2.0f * TrayTipView::kPadY);

    const BRect screen = PrimaryFrame();
    float x = floorf((item.left + item.right) / 2.0f - width / 2.0f);
    x = std::max(screen.left + 4.0f, std::min(x, screen.right - width - 4.0f));
    float y = gDockLocation == kDockLocationTop ? item.bottom + 8.0f : item.top - height - 8.0f;
    y = floorf(std::max(screen.top + 4.0f, std::min(y, screen.bottom - height - 4.0f)));

    BWindow* window = new BWindow(BRect(x, y, x + width - 1.0f, y + height - 1.0f), "Tray Tip", B_NO_BORDER_WINDOW_LOOK,
        B_FLOATING_ALL_WINDOW_FEEL, B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_CLOSABLE | B_AVOID_FOCUS
            | (gNavRoundedEdges ? hdTransparentPopupFlag() : 0u));
    TrayTipView* view = new TrayTipView(window->Bounds(), lines, lineHeight, fh.ascent);
    window->AddChild(view);
    if (gNavRoundedEdges && !gCompositor) view->SetBackdrop(CaptureScreenBehind(window->Frame()));
    gTrayTipWindow = BMessenger(window);
    window->Show();
}

// Called on every pass of the main loop: `allowed` says that the dock is up, the pointer on it, no button held and no menu
// open; the pointer is in the coordinates the items were drawn in, whose x starts at the dock window's left edge.
static void UpdateTrayTip(bool allowed, float mouseX, float mouseY, float windowX) {
    static std::string hover, shown;
    static bigtime_t since = 0;
    static BRect shownAt;
    static bool dismissed = false;

    std::string name;
    BRect item;
    for (size_t i = 0; showSystemTray && i < fLiveTrayItems.size(); ++i) {
        const TrayItem& hit = fLiveTrayItems[i];
        if (!TrayItemIsDrawn(hit) || hit.currentRenderWidth <= 0.0f || hit.name == kEyeballsItemName
            || IsHostedTrayItem(hit.name)) continue;
        if (mouseX >= hit.currentRenderX && mouseX <= hit.currentRenderX + hit.currentRenderWidth
            && mouseY >= hit.currentRenderTop && mouseY <= hit.currentRenderTop + hit.currentRenderHeight) {
            name = hit.name;
            item.Set(windowX + hit.currentRenderX, hit.currentRenderTop,
                windowX + hit.currentRenderX + hit.currentRenderWidth, hit.currentRenderTop + hit.currentRenderHeight);
            break;
        }
    }
    // a click or an open menu puts the tip away until the pointer has left the item
    if (!allowed) dismissed = !name.empty();
    if (name != hover) {
        hover = name;
        since = system_time();
        dismissed = false;
        BAutolock locked(gLiveTrayLock);
        gTrayHoverName = name;
        gTrayTipName.clear();
        gTrayTipText.clear();
    }

    std::string text;
    if (allowed && !dismissed && !name.empty() && system_time() - since >= 500000) {
        BAutolock locked(gLiveTrayLock);
        if (gTrayTipName == name) text = gTrayTipText;
    }
    if (text.empty()) {
        if (!shown.empty()) { HideTrayTip(); shown.clear(); }
        return;
    }
    // (the item can still be growing under the zoom: the tip follows it when it has moved noticeably)
    if (text != shown || fabsf(item.top - shownAt.top) > 6.0f
        || fabsf((item.left + item.right) - (shownAt.left + shownAt.right)) > 24.0f) {
        ShowTrayTip(text, item);
        shown = text;
        shownAt = item;
    }
}

// Puts new pictures into the items' textures (the main thread: it owns the GL context). True when something changed.
static bool ApplyLiveTrayPictures() {
    BAutolock locked(gLiveTrayLock);
    if (gLiveTrayApplied == gLiveTrayGeneration) return false;
    gLiveTrayApplied = gLiveTrayGeneration;
    for (size_t i = 0; i < fLiveTrayItems.size(); ++i) {
        TrayItem& item = fLiveTrayItems[i];
        std::map<std::string, LiveTrayPicture>::const_iterator found = gLiveTrayPictures.find(item.name);
        if (found == gLiveTrayPictures.end()) {
            if (item.liveTextureId != 0) { glDeleteTextures(1, &item.liveTextureId); item.liveTextureId = 0; }
            continue;
        }
        std::vector<uint32> pixels(found->second.pixels);
        // (the Deskbar's clock writes in its menus' text colour, dark in a light theme: on the dock it is white, as ours)
        if (item.name == kDeskbarClockViewName)
            for (size_t k = 0; k < pixels.size(); ++k) pixels[k] |= 0x00ffffff;
        BleedIconEdges(pixels, found->second.width, found->second.height);
        if (item.liveTextureId == 0) glGenTextures(1, &item.liveTextureId);
        glBindTexture(GL_TEXTURE_2D, item.liveTextureId);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, found->second.width, found->second.height, 0,
            GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels.data());
        glBindTexture(GL_TEXTURE_2D, 0);
        // (the clock is as wide as what it is set to show)
        const float widest = item.name == kDeskbarClockViewName ? 16.0f : 5.0f;
        item.liveAspect = std::max(0.5f, std::min(widest, found->second.width / (float)found->second.height));
    }
    return true;
}

// ----- "Who is watching you?" -----

static GLuint UploadCircleTexture(const std::vector<uint32>& pixels, int size) {
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

// A smooth filled circle as a picture (white, or black), with a dark ring of the given share of its radius.
static GLuint CircleTexture(uint8_t fill, float ring) {
    const int size = 128;
    std::vector<uint32> pixels(size * size);
    const float radius = size / 2.0f - 1.0f;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float dx = x + 0.5f - size / 2.0f, dy = y + 0.5f - size / 2.0f;
            const float d = std::sqrt(dx * dx + dy * dy);
            const float coverage = std::max(0.0f, std::min(1.0f, radius - d + 0.5f));
            const float inner = std::max(0.0f, std::min(1.0f, radius * (1.0f - ring) - d + 0.5f));
            const uint32 value = (uint32)(20.0f + (fill - 20.0f) * (ring > 0.0f ? inner : 1.0f));
            const uint32 gray = ring > 0.0f ? value : fill;
            pixels[y * size + x] = ((uint32)(coverage * 255.0f) << 24) | (gray << 16) | (gray << 8) | gray;
        }
    }
    return UploadCircleTexture(pixels, size);
}

// The white of an eye, a little rounder than a flat disc: a light from the top left shades it towards the lower right, inside the
// same dark ring.
static GLuint ShadedEyeTexture() {
    const int size = 128;
    std::vector<uint32> pixels(size * size);
    const float radius = size / 2.0f - 1.0f;
    const float ring = 0.14f;
    const float lightX = -0.28f * radius, lightY = -0.32f * radius;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float dx = x + 0.5f - size / 2.0f, dy = y + 0.5f - size / 2.0f;
            const float d = std::sqrt(dx * dx + dy * dy);
            const float coverage = std::max(0.0f, std::min(1.0f, radius - d + 0.5f));
            const float inner = std::max(0.0f, std::min(1.0f, radius * (1.0f - ring) - d + 0.5f));
            const float away = std::min(1.0f, std::sqrt((dx - lightX) * (dx - lightX) + (dy - lightY) * (dy - lightY)) / (1.6f * radius));
            const float white = 252.0f - 42.0f * away * away;
            const uint32 gray = (uint32)(20.0f + (white - 20.0f) * inner);
            pixels[y * size + x] = ((uint32)(coverage * 255.0f) << 24) | (gray << 16) | (gray << 8) | gray;
        }
    }
    return UploadCircleTexture(pixels, size);
}

static void TrayQuad(GLuint texture, float centerX, float centerY, float radiusX, float radiusY) {
    glBindTexture(GL_TEXTURE_2D, texture);
    glBegin(GL_QUADS);
        glTexCoord2f(0.0f, 0.0f); glVertex2f(centerX - radiusX, centerY - radiusY);
        glTexCoord2f(1.0f, 0.0f); glVertex2f(centerX + radiusX, centerY - radiusY);
        glTexCoord2f(1.0f, 1.0f); glVertex2f(centerX + radiusX, centerY + radiusY);
        glTexCoord2f(0.0f, 1.0f); glVertex2f(centerX - radiusX, centerY + radiusY);
    glEnd();
}

// Where the pointer is, in the dock's coordinates (the main loop keeps it up to date).
static float gEyesMouseX = 0.0f;
static float gEyesMouseY = 0.0f;

// Two eyes in the box at (left, top), their pupils turned to the pointer. Each eye is shaded round, its black pupil throws a soft
// shadow on the white, on the side the eye looks to, and a small light is on the pupil's upper left.
static void DrawTrayEyes(float left, float top, float width, float height, float zoom = 1.0f) {
    static GLuint white = 0, pupil = 0, light = 0;
    if (white == 0) { white = ShadedEyeTexture(); pupil = CircleTexture(0, 0.0f); light = CircleTexture(255, 0.0f); }
    const float radiusX = width * 0.24f, radiusY = height * 0.5f;
    const float pupilRadius = height * 0.18f;
    for (int eye = 0; eye < 2; ++eye) {
        const float centerX = left + width * (eye == 0 ? 0.25f : 0.75f), centerY = top + height * 0.5f;
        TrayQuad(white, centerX, centerY, radiusX, radiusY);
        const float reachX = std::max(0.1f, radiusX * 0.84f - pupilRadius), reachY = std::max(0.1f, radiusY * 0.84f - pupilRadius);
        float dx = gEyesMouseX - centerX, dy = gEyesMouseY - centerY;
        const float length = std::sqrt((dx / reachX) * (dx / reachX) + (dy / reachY) * (dy / reachY));
        if (length > 1.0f) { dx /= length; dy /= length; }
        const float pupilX = centerX + dx, pupilY = centerY + dy;
        // (the shadow is always the same size. Straight ahead it falls to the lower right; as the pupil turns it swings round to the
        // side away from where the eye looks, which is the side towards the middle of the white, where it can be seen)
        const float lookX = std::max(-1.0f, std::min(1.0f, dx / reachX)), lookY = std::max(-1.0f, std::min(1.0f, dy / reachY));
        const float lookLength = std::sqrt(lookX * lookX + lookY * lookY);
        const float restAngle = std::atan2(0.76f, 0.65f);
        float turn = lookLength > 0.01f ? std::atan2(-lookY, -lookX) - restAngle : 0.0f;
        while (turn > 3.14159265f) turn -= 6.2831853f;
        while (turn < -3.14159265f) turn += 6.2831853f;
        const float shadowAngle = restAngle + turn * std::min(1.0f, lookLength / 0.5f);
        const float shadowX = std::cos(shadowAngle), shadowY = std::sin(shadowAngle);
        // (the shadow is for the size the dock has them at rest: as the dock magnifies the eyes it fades away, gone by 1.6 times)
        float shadowFade = std::max(0.0f, std::min(1.0f, (1.6f - zoom) / 0.5f));
        shadowFade = shadowFade * shadowFade * (3.0f - 2.0f * shadowFade);
        if (shadowFade > 0.01f) {
            glColor4f(1.0f, 1.0f, 1.0f, 0.34f * shadowFade);
            TrayQuad(pupil, pupilX + pupilRadius * 0.34f * shadowX, pupilY + pupilRadius * 0.34f * shadowY, pupilRadius, pupilRadius);
        }
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        TrayQuad(pupil, pupilX, pupilY, pupilRadius, pupilRadius);
        TrayQuad(light, pupilX - pupilRadius * 0.38f, pupilY - pupilRadius * 0.40f, pupilRadius * 0.22f, pupilRadius * 0.22f);
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    }
}

// Is "Who is watching you?" in the Deskbar's tray?
static bool DeskbarHasEyes() {
    BDeskbar deskbar;
    for (int32 id = 0; id < 150; ++id) {
        const char* name = nullptr;
        if (deskbar.GetItemInfo(id, &name) != B_OK || name == nullptr) continue;
        const bool eyes = IsEyesItem(name);
        free(const_cast<char*>(name));
        if (eyes) return true;
    }
    return false;
}

static int32 gEyesQuestionOpen = 0;

static int32 EyesQuestionThread(void*) {
    BAlert* alert = new BAlert("Eyeballs",
        "\"Who is watching you?\" is already in the Deskbar's tray. Only one set of eyes can show in hDesktop.\n\n"
        "Which would you like? (The Deskbar's tray is not changed.)",
        "Who is watching you?", "Eyeballs", nullptr, B_WIDTH_AS_USUAL, B_IDEA_ALERT);
    alert->CenterOnScreen();
    const int32 choice = alert->Go();
    fShowEyeballs = (choice == 1);
    gEyeballsOverOther = (choice == 1);
    SaveConfiguration();
    gConfigViewMessenger.SendMessage(MSG_EYEBALLS_CHANGED);
    atomic_set(&gEyesQuestionOpen, 0);
    return 0;
}

// Asks which set of eyes the user prefers, in a thread of its own so that the dock keeps drawing.
static void AskWhichEyes() {
    if (atomic_get_and_set(&gEyesQuestionOpen, 1) != 0) return;
    const thread_id thread = spawn_thread(EyesQuestionThread, "hdesktop eyes question", B_NORMAL_PRIORITY, nullptr);
    if (thread < 0 || resume_thread(thread) != B_OK) atomic_set(&gEyesQuestionOpen, 0);
}

// "Who is watching you?" may come while Eyeballs is on (at the start, or added later): ask then, too.
static void CheckForOtherEyes() {
    static bigtime_t next = 0;
    if (!fShowEyeballs || gEyeballsOverOther || system_time() < next) return;
    next = system_time() + 3000000;
    if (DeskbarHasEyes()) AskWhichEyes();
}

void SyncDynamicSystrayTextures() {
    bigtime_t currentTime = system_time();
    // Throttle: Only probe Deskbar twice per second (500,000 microseconds)
    if (currentTime - fLastTrayUpdateTime < 500000) {
        return;
    }
    fLastTrayUpdateTime = currentTime;

    BDeskbar deskbarControl;
    std::vector<std::pair<std::string, int32>> activeSnapshot;

    // =========================================================================
    // VERIFIED SYSTEM METHOD: CAPTURE RUNNING APPS VIA THE STABLE ROSTER PROBER
    // =========================================================================
    bool volumeThere = false;
    for (int32 idProber = 0; idProber < 150; ++idProber) {
        const char* foundName = nullptr;
        if (deskbarControl.GetItemInfo(idProber, &foundName) == B_OK) {
            if (foundName != nullptr && strlen(foundName) > 0) {
                std::string itemNameStr(foundName);

                if (TrayItemIsLeftOut(itemNameStr)) continue;
                if (itemNameStr == kSystemVolumeItemName) {
                    volumeThere = true;
                    if (!SystemVolumeChosen()) continue;
                }
                // (one set of eyes: Eyeballs, when on, takes the place of the Deskbar's)
                if (fShowEyeballs && gEyeballsOverOther && IsEyesItem(itemNameStr)) continue;

                activeSnapshot.push_back({itemNameStr, idProber});
            }
        }
    }
    if (fShowEyeballs && gEyeballsPlace == kEyeballsInTray) {
        // (while the question is open the Deskbar's eyes stay, and ours wait)
        bool otherEyes = false;
        for (const auto& snap : activeSnapshot) otherEyes = otherEyes || IsEyesItem(snap.first);
        if (!otherEyes) activeSnapshot.push_back({kEyeballsItemName, -1});
    }
    if (SystemWorkspacesWanted()) activeSnapshot.push_back({kSystemWorkspacesItemName, -1});
    if (ProcessControllerWanted()) activeSnapshot.push_back({kOwnProcessControllerItemName, -1});
    gSystemVolumeMissing = !volumeThere;
    atomic_set(&gAskForClock, DeskbarClockWanted() ? 1 : 0);
    if (DeskbarClockWanted()) activeSnapshot.push_back({kDeskbarClockViewName, kDeskbarClockItemId});

    // 2. Diff check: Rebuild GL textures if a structural change occurred
    bool structureChanged = (activeSnapshot.size() != fLiveTrayItems.size());
    if (!structureChanged) {
        for (size_t i = 0; i < activeSnapshot.size(); ++i) {
            if (activeSnapshot[i].first != fLiveTrayItems[i].name) {
                structureChanged = true;
                break;
            }
        }
    }

    // 3. Rebuild GL textures using verified 16x16 -> 32x32 upscale matrix mechanics
    if (structureChanged) {
        // Free old GL texture allocations cleanly out of GPU VRAM
        for (auto& oldItem : fLiveTrayItems) {
            if (oldItem.textureId != 0) {
                glDeleteTextures(1, &oldItem.textureId);
            }
            if (oldItem.liveTextureId != 0) {
                glDeleteTextures(1, &oldItem.liveTextureId);
            }
        }
        fLiveTrayItems.clear();

        BRect nativeBounds(0, 0, 15, 15);
        int32 destSize = 32;
        std::map<int32, std::string> addonFiles = TrayItemAppFiles();

        for (const auto& snap : activeSnapshot) {
            BBitmap scratchBitmap(nativeBounds, B_RGBA32);
            entry_ref appRef;
            bool assetResolved = false;

            BString itemName(snap.first.c_str());
            BString signature = "application/x-vnd.Haiku-";

#ifdef HD_VITRUVIAN
            if (itemName == kSystemVolumeItemName) {
                signature = "application/x-vnd.vos-AudioMixer";
            } else
#endif
            if (itemName == "MediaReplicant") {
                itemName = "Media";
                signature = "application/x-vnd.Haiku-MediaPreferences";
            } else if (itemName == "NetworkStatus") {
                signature = "application/x-vnd.Haiku-NetworkStatus";
            } else if (itemName == "SuperMusicTrayIcon") {
                itemName = "HaikuSuperMusicThingy";
                signature = "application/x-vnd.HaikuSuperMusicThingy";
            } else {
                signature << itemName;
            }

            if (be_roster->FindApp(signature.String(), &appRef) == B_OK) {
                assetResolved = true;
            } else {
                const char* fallbackDirectories[] = {
                    HdPath("/boot/system/apps"),
                    HdPath("/boot/system/preferences")
                };

                for (const char* dir : fallbackDirectories) {
                    BPath pathProber(dir);
                    pathProber.Append(itemName.String());
                    BEntry checkEntry(pathProber.Path());
                    // (a file: /boot/system/apps/DeskbarEyes is a folder, with the app inside)
                    if (checkEntry.Exists() && checkEntry.IsFile()) {
                        checkEntry.GetRef(&appRef);
                        assetResolved = true;
                        break;
                    }
                }

                // the guesses found nothing: the app file that the Deskbar loaded for this item
                if (!assetResolved) {
                    std::map<int32, std::string>::const_iterator addonFile = addonFiles.find(snap.second);
                    if (addonFile != addonFiles.end() && BEntry(addonFile->second.c_str()).GetRef(&appRef) == B_OK)
                        assetResolved = true;
                }
            }

            GLuint textureID = 0;

            if (assetResolved) {
                textureID = SharpTrayIconTexture(appRef);
            }

            if (assetResolved && textureID == 0) {
                // (no vector picture of the icon: the old way, from the 16 pixel mini icon)
                BNode fileNode(&appRef);
                BNodeInfo nodeInfo(&fileNode);

                if (nodeInfo.GetTrackerIcon(&scratchBitmap, B_MINI_ICON) == B_OK) {
                    uint32* srcPtr = (uint32*)scratchBitmap.Bits();

                    if (srcPtr != nullptr) {
                        std::vector<uint32> highDefBuffer(destSize * destSize, 0x00000000);
                        uint32* destPtr = highDefBuffer.data();

                        for (int y = 0; y < destSize; ++y) {
                            for (int x = 0; x < destSize; ++x) {
                                int srcX = (x * 16) / destSize;
                                int srcY = (y * 16) / destSize;
                                destPtr[y * destSize + x] = srcPtr[srcY * 16 + srcX];
                            }
                        }

                        glGenTextures(1, &textureID);
                        glBindTexture(GL_TEXTURE_2D, textureID);

                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

                        glTexImage2D(
                            GL_TEXTURE_2D, 0, GL_RGBA8,
                            destSize, destSize, 0,
                            GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
                            highDefBuffer.data()
                        );

                        glBindTexture(GL_TEXTURE_2D, 0);
                    }
                }
            }

            // ALWAYS PUSH TARGET INTO THE REGISTRY ARRAY EVEN IF TEXTURE IS 0!
            // This balances array sizes perfectly, preventing the infinite reallocation loop.
            TrayItem newItem;
            newItem.name = snap.first;
            newItem.internalId = snap.second;
            newItem.textureId = textureID;
            newItem.currentRenderX = 0.0f;
            newItem.currentRenderWidth = 0.0f;
            newItem.currentRenderTop = 0.0f;
            newItem.currentRenderHeight = 0.0f;
            newItem.liveTextureId = 0;
            newItem.liveAspect = 1.0f;
            newItem.isEyes = snap.first == kEyeballsItemName || IsEyesItem(snap.first);
            fLiveTrayItems.push_back(newItem);
        }
        gLiveTrayApplied = -1;     // the new list takes the pictures there are
        ApplyLiveTrayPictures();
    }
}

class ColoredMenuField : public BMenuField {
public:
    ColoredMenuField(BRect frame, const char* name, const char* label, BMenu* menu)
        : BMenuField(frame, name, label, menu) {}

    virtual void Draw(BRect updateRect) override {
        // Always use light text since the settings window background is hardcoded dark
        SetHighColor(rgb_color{220, 225, 235, 255});
        BMenuField::Draw(updateRect);
    }
};

class ColoredCheckBox : public BCheckBox {
public:
    ColoredCheckBox(BRect frame, const char* name, const char* label, BMessage* message)
        : BCheckBox(frame, name, label, message) {
        SetViewColor(rgb_color{24, 24, 28, 255}); // Solid background matching the window
        SetHighColor(rgb_color{220, 225, 235, 255});
    }

    virtual void Draw(BRect updateRect) override {
        SetHighColor(rgb_color{220, 225, 235, 255});
        BCheckBox::Draw(updateRect);
    }
};

// The settings window has tabs (as the Linux build's): Dock, Widgets, Look, Effects, Thumbnails. The window is as tall as its tallest
// tab (Dock), so that it does not change size when the tab changes; each tab's controls are in a pane of their own.
// =========================================================================
// THE LEAF MENU'S, TRACKER'S AND THE TRASH'S ICONS, AS CHOSEN IN THE SETTINGS
// =========================================================================
// (the Trash has two: one for when it is empty and one for when it holds something)
enum { kDockIconLeaf = 0, kDockIconTracker = 1, kDockIconTrashEmpty = 2, kDockIconTrashFull = 3, kDockIconCount = 4 };

static std::string CustomIconPath(int which) {
    static const char* const kFiles[kDockIconCount] = { "hdesktop_leaf_icon", "hdesktop_tracker_icon",
        "hdesktop_trash_empty_icon", "hdesktop_trash_full_icon" };
    BPath path;
    if (which < 0 || which >= kDockIconCount || find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK
        || path.Append(kFiles[which]) != B_OK) return std::string();
    return path.Path();
}

// Whether the Trash of any disk holds something.
static bool TrashHasItems() {
    BVolumeRoster roster;
    BVolume volume;
    while (roster.GetNextVolume(&volume) == B_OK) {
        BPath path;
        if (!volume.IsPersistent() || volume.IsReadOnly()
            || find_directory(B_TRASH_DIRECTORY, &path, false, &volume) != B_OK) continue;
        BDirectory trash(path.Path());
        BEntry entry;
        if (trash.InitCheck() == B_OK && trash.GetNextEntry(&entry) == B_OK) return true;
    }
    return false;
}

#include "shell/shell_icons.h"

static BBitmap* BitmapFromIconFile(const char* path, int size) {
    BFile file(path, B_READ_ONLY);
    off_t length = 0;
    if (file.InitCheck() != B_OK || file.GetSize(&length) != B_OK || length < 4 || length > 8 * 1024 * 1024) return nullptr;
    std::vector<uint8> data(static_cast<size_t>(length));
    if (file.Read(data.data(), data.size()) != static_cast<ssize_t>(data.size())) return nullptr;
    return BitmapFromIconData(data, size);
}

// The icon as the dock shows it now, for the settings window.
static BBitmap* DockIconBitmap(int which, int size) {
    BBitmap* bitmap = BitmapFromIconFile(CustomIconPath(which).c_str(), size);
    if (bitmap == nullptr && which == kDockIconTracker) {
        BPath path;
        if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK && path.Append("snaketracker_tracker_icon.hvif") == B_OK)
            bitmap = BitmapFromIconFile(path.Path(), size);
    }
    if (bitmap != nullptr) return bitmap;
    if (which == kDockIconTrashEmpty || which == kDockIconTrashFull) {     // Tracker's own pictures of it
        bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
        if (BPrivate::GetTrackerResources()->GetIconResource(which == kDockIconTrashFull ? R_TrashFullIcon
                : R_TrashIcon, static_cast<icon_size>(size), bitmap) != B_OK) {
            delete bitmap;
            return nullptr;
        }
        return bitmap;
    }
    entry_ref ref;
    if (which == kDockIconTracker ? be_roster->FindApp("application/x-vnd.Be-TRAK", &ref) != B_OK
        : get_ref_for_path(HdPath("/boot/system/apps/AboutSystem"), &ref) != B_OK) return nullptr;
    bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
    if (BNodeInfo::GetTrackerIcon(&ref, bitmap, static_cast<icon_size>(size)) != B_OK) {
        delete bitmap;
        return nullptr;
    }
    return bitmap;
}

// A file without an icon of its own shows its kind's icon. For an icon theme's pictures the system's list of file types
// holds only 16 and 32 pixels, which look blocky when enlarged; the theme also keeps the full picture
// (settings/Tracker/SnakeIcons, see icon_theme.h), and that one is drawn here. false: the system's way is the right one.
static bool DrawThemedKindIcon(const char* path, BBitmap* bitmap) {
    BFile file(path, B_READ_ONLY);   // (a folder does not open, and keeps its own ways)
    BNodeInfo node(&file);
    char kind[B_MIME_TYPE_LENGTH];
    if (file.InitCheck() != B_OK || !file.IsFile() || node.InitCheck() != B_OK) return false;
    if (node.GetType(kind) != B_OK) {
        // (a file nothing has labelled yet, as programs installed from a .deb are on Vitruvian: the kind Tracker would find)
        entry_ref ref;
        BMimeType guessed;
        if (get_ref_for_path(path, &ref) != B_OK || BMimeType::GuessMimeType(&ref, &guessed) != B_OK) return false;
        strlcpy(kind, guessed.Type(), sizeof(kind));
    }

    uint8* vector = nullptr;
    size_t length = 0;
    type_code type = 0;
    const bool nodeVector = node.GetIcon(&vector, &length, &type) == B_OK;
    delete[] vector;
    vector = nullptr;
    BAppFileInfo app(&file);
    vector = nullptr;
    const bool appVector = app.InitCheck() == B_OK && app.GetIcon(&vector, &length) == B_OK;
    // (a program's own icon may be in its resources only, a .deb carrying no attributes, as on Vitruvian:
    // BNodeInfo::GetTrackerIcon() does not look there and would give the kind's small icon)
    // An icon kept on the file itself comes before what its resources say: the copy of the window server that vos-wine
    // makes for a Windows program has the program's icon there, and Wine's glass in its resources.
    BBitmap old(BRect(0, 0, B_LARGE_ICON - 1, B_LARGE_ICON - 1), B_CMAP8);
    const bool nodeOld = node.GetIcon(&old, B_LARGE_ICON) == B_OK;
    const bool drawn = !nodeVector && !nodeOld && appVector
        && BIconUtils::GetVectorIcon(vector, length, bitmap) == B_OK;
    delete[] vector;
    if (drawn) return true;
    if (nodeVector || appVector || nodeOld
        || (app.InitCheck() == B_OK && app.GetIcon(&old, B_LARGE_ICON) == B_OK)) return false;

    BPath kept;
    std::vector<char> picture;
    const BString name = BString("Tracker/SnakeIcons/") << IconThemes::TypeName(kind);
    return IconThemes::SettingsFile(name.String(), &kept) && IconThemes::ReadAll(kept.Path(), picture) && !picture.empty()
        && IconThemes::DrawPicture(&picture[0], picture.size(), bitmap);
}

// The picture of a chosen file: the file's own bytes if it is an icon or an image, else the icon the file has.
// Why no icon could be had from a file, for the user.
static const char* NoIconText(const entry_ref& ref) {
    BPath path(&ref);
    BString name(path.InitCheck() == B_OK ? path.Leaf() : "");
    if (name.IFindLast(".svg") == name.Length() - 4 && name.Length() > 4 && LoadSvgLibrary() == nullptr)
        return "SVG pictures need the librsvg package, which is not installed. Install it with HaikuDepot (or "
#ifdef IS_HAIKU_32BIT
            "\"pkgman install librsvg_x86\""
#else
            "\"pkgman install librsvg\""
#endif
            " in Terminal), then choose the file again.";
    return "No icon could be read from that file. Choose an HVIF icon (as Icon-O-Matic exports it), a PNG or SVG picture or "
        "another image, or a file that has an icon of its own.";
}

static status_t PictureOfFile(const entry_ref& ref, std::vector<uint8>& data) {
    BPath source(&ref);
    if (source.InitCheck() != B_OK) return source.InitCheck();
    data.clear();
    BBitmap* picture = BitmapFromIconFile(source.Path(), 64);
    if (picture != nullptr) {
        delete picture;
        BFile file(source.Path(), B_READ_ONLY);
        off_t length = 0;
        if (file.GetSize(&length) != B_OK) return B_IO_ERROR;
        data.resize(static_cast<size_t>(length));
        if (file.Read(data.data(), data.size()) != static_cast<ssize_t>(data.size())) return B_IO_ERROR;
    } else {
        BFile file(source.Path(), B_READ_ONLY);
        uint8* icon = nullptr;
        size_t length = 0;
        type_code type = 0;
        BNodeInfo node(&file);
        bool found = node.GetIcon(&icon, &length, &type) == B_OK && type == B_VECTOR_ICON_TYPE;
        if (!found) {
            free(icon);
            icon = nullptr;
            BAppFileInfo app(&file);
            found = app.GetIcon(&icon, &length) == B_OK;
        }
        if (found && icon != nullptr) data.assign(icon, icon + length);
        free(icon);
        if (data.empty()) return B_BAD_TYPE;
    }
    return B_OK;
}

static status_t SetCustomIcon(int which, const entry_ref& ref) {
    std::vector<uint8> data;
    const status_t read = PictureOfFile(ref, data);
    if (read != B_OK) return read;
    BFile out(CustomIconPath(which).c_str(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
    if (out.InitCheck() != B_OK) return out.InitCheck();
    return out.Write(data.data(), data.size()) == static_cast<ssize_t>(data.size()) ? B_OK : B_IO_ERROR;
}

// =========================================================================
// "EDIT ICON": THE ICON OF ONE APP IN THE DOCK
// =========================================================================
class EditIconWindow;
static BMessenger gEditIconWindow;

// What the window needs to know of the app.
struct EditIconApp {
    std::string key, name;
    std::string path;       // its program, whose icon is its own one
    std::string wineIcon;   // a Windows program: the file with its own icon, as Wine saved it
};

class EditIconView : public BView {
public:
    EditIconView(BRect frame, const EditIconApp& app) : BView(frame, "edit_icon", B_FOLLOW_ALL, B_WILL_DRAW), fApp(app) {
        SetViewColor(rgb_color{24, 24, 28, 255});
        const float width = frame.Width();
        fChoose = new BButton(BRect(110.0f, 48.0f, width - 15.0f, 72.0f), "choose", "Choose Icon" B_UTF8_ELLIPSIS,
            new BMessage('eich'));
        fChoose->SetToolTip("Choose an HVIF icon, a PNG or SVG picture, or any file whose icon you want.");
        fRestore = new BButton(BRect(110.0f, 80.0f, width - 15.0f, 104.0f), "restore", "Restore Original",
            new BMessage('eirs'));
        BButton* close = new BButton(BRect(width - 95.0f, 122.0f, width - 15.0f, 146.0f), "close", "Close",
            new BMessage(B_QUIT_REQUESTED));
        AddChild(fChoose);
        AddChild(fRestore);
        AddChild(close);
        fPicture = AppIconData(fApp.key);
        fRestore->SetEnabled(!fPicture.empty());
    }

    ~EditIconView() override { delete fPanel; }

    void AttachedToWindow() override {
        fChoose->SetTarget(this);
        fRestore->SetTarget(this);
        if (BButton* close = dynamic_cast<BButton*>(FindView("close"))) close->SetTarget(Window());
    }

    void Draw(BRect) override {
        SetHighColor(rgb_color{220, 225, 235, 255});
        SetLowColor(ViewColor());
        BFont bold(be_bold_font);
        bold.SetSize(13.0f);
        SetFont(&bold);
        BString name(fApp.name.c_str());
        bold.TruncateString(&name, B_TRUNCATE_END, Bounds().Width() - 30.0f);
        DrawString(name.String(), BPoint(15.0f, 28.0f));
        BBitmap* icon = Picture(64);
        if (icon != nullptr) {
            SetDrawingMode(B_OP_ALPHA);
            SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            DrawBitmap(icon, BRect(24.0f, 46.0f, 87.0f, 109.0f));
            SetDrawingMode(B_OP_COPY);
            delete icon;
        }
    }

    void MessageReceived(BMessage* message) override {
        if (message->what == 'eich') {
            delete fPanel;
            BMessenger self(this);
            fPanel = new BFilePanel(B_OPEN_PANEL, &self, nullptr, B_FILE_NODE, false, new BMessage('eifp'));
            if (fPanel->Window()->Lock()) {
                BString title;
                title.SetToFormat("Choose an icon for %s", fApp.name.c_str());
                fPanel->Window()->SetTitle(title.String());
                fPanel->Window()->Unlock();
            }
            fPanel->Show();
        } else if (message->what == 'eifp') {
            entry_ref ref;
            std::vector<uint8> data;
            if (message->FindRef("refs", &ref) != B_OK) return;
            if (PictureOfFile(ref, data) != B_OK) {
                BAlert* alert = new BAlert("hDesktop", NoIconText(ref), "OK", nullptr, nullptr,
                    B_WIDTH_AS_USUAL, B_WARNING_ALERT);
                alert->Go(nullptr);
                return;
            }
            Apply(data);
        } else if (message->what == 'eirs') {
            Apply(std::vector<uint8>());
        } else {
            BView::MessageReceived(message);
        }
    }

private:
    // The icon as the dock shows it: the chosen one, else the app's own.
    BBitmap* Picture(int size) {
        if (!fPicture.empty()) return BitmapFromIconData(fPicture, size);
        if (!fApp.wineIcon.empty()) {
            // Wine's saved picture: "WICN", width, height, then the pixels
            std::ifstream in(fApp.wineIcon.c_str(), std::ios::binary);
            char magic[4];
            int32 dims[2] = { 0, 0 };
            if (in.read(magic, 4) && memcmp(magic, "WICN", 4) == 0 && in.read(reinterpret_cast<char*>(dims), 8)
                && dims[0] > 0 && dims[1] > 0 && dims[0] <= 512 && dims[1] <= 512) {
                BBitmap* bitmap = new BBitmap(BRect(0, 0, dims[0] - 1, dims[1] - 1), B_RGBA32);
                for (int32 y = 0; y < dims[1]; ++y)
                    in.read(static_cast<char*>(bitmap->Bits()) + y * bitmap->BytesPerRow(), dims[0] * 4);
                if (in && !IsStockWineIcon(dims[0], dims[1], bitmap->Bits())) return bitmap;
                delete bitmap;
            }
        }
        entry_ref ref;
        BEntry entry(fApp.path.c_str(), true);
        if (entry.GetRef(&ref) != B_OK) return nullptr;
        BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
        BPath target(&entry);
        if (!DrawThemedKindIcon(target.Path(), bitmap)
            && BNodeInfo::GetTrackerIcon(&ref, bitmap, static_cast<icon_size>(size)) != B_OK) {
            delete bitmap;
            return nullptr;
        }
        return bitmap;
    }

    // Shows it here and hands it to the dock's main loop, which keeps it and draws it.
    void Apply(const std::vector<uint8>& data) {
        fPicture = data;
        fRestore->SetEnabled(!data.empty());
        Invalidate();
        DockRequest* request = new DockRequest();
        request->iconKey = fApp.key;
        request->icon = data;
        SDL_Event event;
        SDL_zero(event);
        event.type = SDL_EVENT_WALLPAPER_CHANGED;
        event.user.code = 5;
        event.user.data1 = request;
        if (SDL_PushEvent(&event) != 1) delete request;
    }

    EditIconApp fApp;
    std::vector<uint8> fPicture;
    BButton* fChoose;
    BButton* fRestore;
    BFilePanel* fPanel = nullptr;
};

// One such window at a time.
static void ShowEditIconWindow(const EditIconApp& app) {
    if (gEditIconWindow.IsValid()) gEditIconWindow.SendMessage(B_QUIT_REQUESTED);
    const BRect screen = PrimaryFrame();
    const float width = 320.0f, height = 160.0f;
    const float left = std::floor(screen.left + (screen.Width() - width) / 2.0f);
    const float top = std::floor(screen.top + (screen.Height() - height) / 2.0f);
    BWindow* window = new BWindow(BRect(left, top, left + width, top + height), "Edit Icon", B_TITLED_WINDOW,
        B_NOT_ZOOMABLE | B_NOT_RESIZABLE);
    window->AddChild(new EditIconView(window->Bounds(), app));
    gEditIconWindow = BMessenger(window);
    window->Show();
}

// Tells the dock's main loop that one of the two icons has changed.
static void AnnounceDockIcon(int which) {
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_EVENT_WALLPAPER_CHANGED;
    event.user.code = which == kDockIconLeaf ? 6 : which == kDockIconTracker ? 4 : 8;
    SDL_PushEvent(&event);
}

enum { kConfigTabCount = 6 };
static const char* const kConfigTabNames[kConfigTabCount] = { "Dock", "Widgets", "Look", "Effects", "Thumbnails", "Themes" };
static const float kConfigTabBarTop = 76.0f, kConfigTabBarBottom = 102.0f;
static const float kConfigPaneTop = 112.0f, kConfigPaneHeight = 292.0f;
static BRect ConfigShutdownRect(float w) { return BRect(25.0f, 44.0f, w / 2.0f - 6.0f, 68.0f); }
static BRect ConfigAboutRect(float w) { return BRect(w / 2.0f + 6.0f, 44.0f, w - 25.0f, 68.0f); }
static BRect ConfigTabRect(int tab, float w) {
    const float left = 25.0f, width = (w - 50.0f) / kConfigTabCount;
    return BRect(left + tab * width, kConfigTabBarTop, left + (tab + 1) * width - 3.0f, kConfigTabBarBottom);
}
// the buttons of the bottom margin: Back up settings, Close, Restore settings
static BRect ConfigBackupRect(float, float h) { return BRect(25.0f, h - 45.0f, 185.0f, h - 18.0f); }
static BRect ConfigCloseRect(float w, float h) { return BRect((w - 100.0f) / 2.0f, h - 45.0f, (w + 100.0f) / 2.0f, h - 18.0f); }
static BRect ConfigRestoreRect(float w, float h) { return BRect(w - 185.0f, h - 45.0f, w - 25.0f, h - 18.0f); }
static float ConfigContentBottom() { return kConfigPaneTop + kConfigPaneHeight + 8.0f; }
static float ConfigWindowHeight() { return ConfigContentBottom() + 82.0f; }

// Settings > Selector Color and > Drawer Color: Haiku's own colour control, applied live (to the Tracker menu's selector,
// or to the drawer's panel). The settings view's swatch beside the button follows it as it changes.
class SelectorColorWindow;
SelectorColorWindow* gSelectorColorWindow = nullptr;
SelectorColorWindow* gDrawerColorWindow = nullptr;

class SelectorColorWindow : public BWindow {
public:
    SelectorColorWindow(BPoint where, const BMessenger& settingsView, bool drawer = false)
        : BWindow(BRect(where.x, where.y, where.x + 100, where.y + 100), drawer ? "Drawer Color" : "Selector Color",
              B_TITLED_WINDOW, B_NOT_ZOOMABLE | B_NOT_RESIZABLE | B_ASYNCHRONOUS_CONTROLS),
          fDrawer(drawer),
          fSettingsView(settingsView) {
        BView* root = new BView(Bounds(), "selector_color_root", B_FOLLOW_ALL, B_WILL_DRAW);
        root->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
        AddChild(root);
        fControl = new BColorControl(BPoint(10, 10), B_CELLS_32x8, 8, "selector_color_control",
            new BMessage(MSG_SELECTOR_COLOR_CHANGED), true);
        fControl->SetValue(fDrawer ? DrawerFill() : gNavAccent);
        root->AddChild(fControl);
        fControl->ResizeToPreferred();
        BRect cb = fControl->Frame();
        fDefault = new BButton(BRect(10, cb.bottom + 12, 110, cb.bottom + 34), "selector_color_default", "Default",
            new BMessage(MSG_SELECTOR_COLOR_DEFAULT));
        root->AddChild(fDefault);
        BButton* close = new BButton(BRect(cb.right - 100, cb.bottom + 12, cb.right, cb.bottom + 34),
            "selector_color_close", "Close", new BMessage(B_QUIT_REQUESTED));
        root->AddChild(close);
        ResizeTo(cb.right + 10, cb.bottom + 46);
    }
    ~SelectorColorWindow() {
        if (fDrawer) gDrawerColorWindow = nullptr;
        else gSelectorColorWindow = nullptr;
    }

    virtual void MessageReceived(BMessage* message) {
        switch (message->what) {
            case MSG_SELECTOR_COLOR_CHANGED:
                if (fDrawer) {
                    gDrawerColor = fControl->ValueAsColor();
                    gDrawerColor.alpha = 255;
                    gDrawerColorAuto = false;
                    gDrawerFollowWallpaper = false;
                } else {
                    gNavAccent = fControl->ValueAsColor();
                    gNavAccent.alpha = 255;
                }
                Applied();
                break;
            case MSG_SELECTOR_COLOR_DEFAULT:
                if (fDrawer) {
                    // back to following the Selector Color
                    gDrawerColorAuto = true;
                    gDrawerFollowWallpaper = false;
                    fControl->SetValue(DrawerFill());
                } else {
                    gNavAccent = rgb_color{70, 110, 200, 255};
                    fControl->SetValue(gNavAccent);
                    if (gDrawerColorAuto) {}   // (the drawer's own tint follows it)
                }
                Applied();
                break;
            default:
                BWindow::MessageReceived(message);
                break;
        }
    }

private:
    void Applied() {
        SaveConfiguration();
        fSettingsView.SendMessage(fDrawer ? MSG_DRAWER_COLOR_UPDATED : MSG_SELECTOR_COLOR_UPDATED);
    }
    bool fDrawer;
    BColorControl* fControl;
    BButton* fDefault;
    BMessenger fSettingsView;
};

// A compact slider for the settings window: its label centred over a slim track, with the limit labels at the two ends of the
// track on the same line (the stock slider puts them below, which takes twice the height). It is a BSlider, so the value,
// the keys, the mouse and the message are the stock ones; only the shape of the bar and thumb, and the drawing, are its own.
class CompactSlider : public BSlider {
public:
    CompactSlider(BRect frame, const char* name, const char* label, BMessage* message, int32 minValue, int32 maxValue)
        : BSlider(frame, name, label, message, minValue, maxValue) {
        SetViewColor(rgb_color{30, 31, 37, 255});
    }

    virtual BRect BarFrame() const {
        const BRect b = Bounds();
        float left = 10.0f, right = b.Width() - 10.0f;
        if (MinLimitLabel() != nullptr) left += StringWidth(MinLimitLabel()) + 10.0f;
        if (MaxLimitLabel() != nullptr) right -= StringWidth(MaxLimitLabel()) + 10.0f;
        return BRect(left, 27.0f, right, 33.0f);
    }

    virtual BRect ThumbFrame() const {
        const BRect bar = BarFrame();
        const float x = floorf(Position() * ((bar.right - 1.0f) - (bar.left + 1.0f)) + bar.left + 1.0f);
        return BRect(x - 7.0f, bar.top - 5.0f, x + 7.0f, bar.bottom + 5.0f);
    }

    virtual void Draw(BRect) {
        const BRect b = Bounds();
        SetDrawingMode(B_OP_COPY);
        SetHighColor(rgb_color{30, 31, 37, 255});
        FillRect(b);
        SetFont(be_plain_font);
        SetFontSize(12.0f);
        font_height fh;
        GetFontHeight(&fh);

        SetHighColor(rgb_color{220, 225, 235, 255});
        if (Label() != nullptr)
            DrawString(Label(), BPoint(floorf((b.Width() - StringWidth(Label())) / 2.0f), 14.0f));
        const float midY = 30.0f + (fh.ascent - fh.descent) / 2.0f;
        SetHighColor(rgb_color{200, 205, 215, 255});
        if (MinLimitLabel() != nullptr) DrawString(MinLimitLabel(), BPoint(4.0f, midY));
        if (MaxLimitLabel() != nullptr) DrawString(MaxLimitLabel(), BPoint(b.Width() - 4.0f - StringWidth(MaxLimitLabel()), midY));

        // the track: a groove
        const BRect bar = BarFrame();
        SetHighColor(rgb_color{8, 8, 11, 255});
        FillRoundRect(bar, 3.0f, 3.0f);
        SetHighColor(rgb_color{62, 64, 74, 255});
        StrokeLine(BPoint(bar.left + 3.0f, bar.bottom + 1.0f), BPoint(bar.right - 3.0f, bar.bottom + 1.0f));

        // the thumb: a small raised block
        const BRect t = ThumbFrame();
        SetHighColor(rgb_color{18, 18, 22, 255});
        FillRoundRect(t, 3.0f, 3.0f);
        BRect face = t.InsetByCopy(1.0f, 1.0f);
        for (float y = face.top; y <= face.bottom; y += 1.0f) {
            const float f = (y - face.top) / std::max(1.0f, face.Height());
            const uint8 v = static_cast<uint8>(120 - 52 * f);
            SetHighColor(rgb_color{v, static_cast<uint8>(v + 2), static_cast<uint8>(v + 12), 255});
            StrokeLine(BPoint(face.left + 1.0f, y), BPoint(face.right - 1.0f, y));
        }
        SetHighColor(rgb_color{150, 154, 168, 255});
        StrokeLine(BPoint(face.left + 1.0f, face.top), BPoint(face.right - 1.0f, face.top));
    }
};

// The "[?]" after a setting: its explanation shows as a tool tip when the pointer rests on it.
class HelpMark : public BView {
public:
    HelpMark(BPoint where, const char* tip)
        : BView(BRect(where.x, where.y, where.x + 20.0f, where.y + 16.0f), "help_mark", B_FOLLOW_NONE, B_WILL_DRAW),
          fHover(false) {
        SetViewColor(rgb_color{24, 24, 28, 255});
        SetToolTip(tip);
    }
    virtual void Draw(BRect) {
        SetFont(be_plain_font);
        SetFontSize(12.0f);
        font_height fh;
        GetFontHeight(&fh);
        SetHighColor(fHover ? rgb_color{170, 190, 240, 255} : rgb_color{130, 140, 165, 255});
        DrawString("[?]", BPoint(0.0f, (Bounds().Height() + fh.ascent - fh.descent) / 2.0f));
    }
    virtual void MouseMoved(BPoint, uint32 transit, const BMessage*) {
        const bool hover = transit != B_EXITED_VIEW;
        if (hover != fHover) { fHover = hover; Invalidate(); }
    }
private:
    bool fHover;
};

// The picture of Haiku's Appearance preferences (an HVIF icon), shown beside "Icon Theme:" in the settings.
static const uint8 kAppearanceIcon[] = {
    0x6e, 0x63, 0x69, 0x66, 0x05, 0x05, 0x00, 0x02, 0x01, 0x06, 0x02, 0x3a, 0xb0, 0x9c, 0x38, 0x72,
    0x75, 0xba, 0x11, 0xfb, 0x3c, 0x46, 0x90, 0x48, 0x52, 0x30, 0x4a, 0x0d, 0xe3, 0x00, 0xff, 0xe7,
    0xdc, 0xff, 0xe2, 0x9c, 0x7a, 0x02, 0x00, 0x02, 0x04, 0x3c, 0x23, 0x3c, 0x3a, 0xf0, 0x73, 0xbe,
    0x44, 0x20, 0x3f, 0x4b, 0xd1, 0x4a, 0x79, 0xeb, 0x41, 0x7f, 0xf5, 0x0d, 0xf1, 0xf6, 0xff, 0xcb,
    0x7b, 0x82, 0x88, 0xac, 0x67, 0xd4, 0xf2, 0xf7, 0xf9, 0xb1, 0xff, 0xb4, 0xbd, 0xd7, 0x97, 0x04,
    0x01, 0x6b, 0x05, 0xff, 0x0c, 0x06, 0x09, 0xbf, 0x2e, 0x03, 0x4c, 0x52, 0x4c, 0x52, 0x50, 0x52,
    0x58, 0x50, 0xc8, 0x6d, 0xc7, 0x73, 0x5c, 0x4a, 0x60, 0x40, 0x60, 0x44, 0x60, 0x3c, 0x5e, 0x3a,
    0x5c, 0x3c, 0xcb, 0x50, 0xbf, 0xba, 0x5e, 0x3e, 0xca, 0x9e, 0xc1, 0x1f, 0x58, 0x4a, 0x50, 0x54,
    0x4e, 0xc8, 0x19, 0xc4, 0x90, 0xc7, 0x4d, 0xc6, 0x28, 0x06, 0x06, 0x2f, 0x0f, 0x32, 0x3a, 0x3a,
    0x3c, 0x3c, 0x3a, 0x40, 0x34, 0xbf, 0x59, 0x35, 0x42, 0x32, 0x42, 0x30, 0x44, 0x42, 0x36, 0x44,
    0x32, 0xc0, 0x40, 0xbc, 0x5a, 0x38, 0x3e, 0x3e, 0x3e, 0x38, 0x3e, 0x06, 0x07, 0xa2, 0x2b, 0x30,
    0x58, 0x36, 0x3a, 0x5c, 0x40, 0x5a, 0x44, 0x5a, 0x44, 0x5a, 0x48, 0x5a, 0x46, 0x50, 0x3a, 0x48,
    0x02, 0x04, 0xb4, 0x4b, 0x2f, 0xb5, 0x17, 0x2d, 0xb3, 0x7f, 0x31, 0xb3, 0xe5, 0x3a, 0xb3, 0xe5,
    0x38, 0xb3, 0xe5, 0x3c, 0xb9, 0x93, 0x42, 0xb8, 0xc7, 0x44, 0xba, 0x5f, 0x40, 0xb9, 0x93, 0x35,
    0xba, 0x5f, 0x37, 0xb8, 0xc7, 0x33, 0x02, 0x04, 0xbe, 0xa7, 0x3c, 0xbf, 0x73, 0x3a, 0xbd, 0xdb,
    0x3e, 0xbe, 0xa7, 0x48, 0xbe, 0x26, 0xc1, 0xed, 0xbf, 0x73, 0x4c, 0xc4, 0xd4, 0x50, 0xc4, 0x08,
    0x52, 0xc5, 0x64, 0xc5, 0x8f, 0xc4, 0xd4, 0x42, 0xc5, 0xa0, 0x44, 0xc4, 0x08, 0x40, 0x02, 0x04,
    0x36, 0x3e, 0xbd, 0x35, 0x3e, 0x32, 0x3e, 0x2c, 0x4c, 0x28, 0x48, 0x30, 0x50, 0xbd, 0xdb, 0xc4,
    0x3b, 0xbd, 0x0f, 0xc5, 0x07, 0xbe, 0x2c, 0xc3, 0xea, 0xbd, 0x60, 0xc2, 0x0f, 0xbd, 0x47, 0xc3,
    0x05, 0xbd, 0x86, 0xc0, 0x96, 0x06, 0x0b, 0xee, 0xec, 0x2e, 0x30, 0x46, 0x26, 0x4a, 0x26, 0x46,
    0x26, 0x4c, 0x28, 0x4e, 0x26, 0x52, 0x24, 0x50, 0x28, 0x54, 0x2c, 0x2c, 0x58, 0x28, 0x56, 0x30,
    0x5a, 0x34, 0x56, 0x38, 0x5c, 0x34, 0x5c, 0x3c, 0x5c, 0x3c, 0x58, 0x44, 0x5a, 0xc0, 0x37, 0xcb,
    0x3c, 0x48, 0x56, 0x3c, 0x4a, 0x04, 0x03, 0x2e, 0x24, 0xb8, 0x7a, 0x3e, 0xb5, 0xbd, 0x3a, 0xb4,
    0x25, 0x42, 0xb7, 0x55, 0x42, 0x2e, 0x04, 0x03, 0x2e, 0x4e, 0x42, 0x5a, 0x32, 0x56, 0x34, 0x5e,
    0x30, 0x5e, 0x3a, 0x02, 0x02, 0x26, 0x30, 0x28, 0x30, 0x22, 0x30, 0x26, 0x36, 0x24, 0x36, 0x2a,
    0x36, 0x02, 0x02, 0x41, 0x3e, 0x43, 0x3e, 0x3d, 0x3e, 0x40, 0x46, 0x3e, 0x46, 0x44, 0x46, 0x02,
    0x02, 0x4b, 0x49, 0x4c, 0x4c, 0x4b, 0x4b, 0x48, 0x4e, 0x4b, 0x4e, 0x4c, 0x4f, 0x07, 0x0a, 0x03,
    0x03, 0x00, 0x01, 0x02, 0x00, 0x0a, 0x00, 0x04, 0x03, 0x04, 0x07, 0x08, 0x10, 0x01, 0x17, 0x84,
    0x20, 0x04, 0x0a, 0x02, 0x02, 0x03, 0x04, 0x00, 0x0a, 0x00, 0x01, 0x06, 0x00, 0x0a, 0x00, 0x01,
    0x05, 0x10, 0x01, 0x17, 0x84, 0x00, 0x04, 0x0a, 0x01, 0x01, 0x05, 0x00, 0x0a, 0x04, 0x03, 0x09,
    0x0a, 0x0b, 0x00,
};

static BBitmap* AppearanceIconBitmap() {
    static BBitmap* sBitmap = nullptr;
    if (sBitmap == nullptr) {
        BBitmap* bitmap = new BBitmap(BRect(0, 0, 31, 31), B_RGBA32);
        if (bitmap->InitCheck() == B_OK && BIconUtils::GetVectorIcon(kAppearanceIcon, sizeof(kAppearanceIcon), bitmap) == B_OK)
            sBitmap = bitmap;
        else
            delete bitmap;
    }
    return sBitmap;
}

// The controls of one tab of the settings window sit on a pane that paints the backing colour and the tab's labels (the controls
// are children of it, so the window's own drawing would be under them).
#include "shell/qnx_decor.h"
#include "update_helper.h"
#include "settings_backup.h"

#include "shell/shell_decorator.h"

// hDesktop's helper programs lie beside hDesktop (a build that is not installed) or in a data directory.
static bool FindHelper(const char* name, entry_ref& ref) {
    std::vector<std::string> paths;
    image_info info;
    int32 cookie = 0;
    while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
        if (info.type != B_APP_IMAGE) continue;
        const std::string path(info.name);
        const size_t slash = path.rfind('/');
        if (slash != std::string::npos) paths.push_back(path.substr(0, slash + 1) + name);
        break;
    }
    for (directory_which which : { B_USER_NONPACKAGED_DATA_DIRECTORY, B_USER_DATA_DIRECTORY,
            B_SYSTEM_NONPACKAGED_DATA_DIRECTORY, B_SYSTEM_DATA_DIRECTORY }) {
        BPath path;
        if (find_directory(which, &path) == B_OK && path.Append("hdesktop") == B_OK && path.Append(name) == B_OK)
            paths.push_back(path.Path());
    }
    for (const std::string& path : paths) {
        BEntry entry(path.c_str(), true);
        if (entry.Exists() && entry.IsFile() && entry.GetRef(&ref) == B_OK) return true;
    }
    return false;
}

// Opens its window, or brings it forward when it is open already.
static void ShowQnxDecorWindow() {
    const team_id running = be_roster->TeamFor(HDESKTOP_DECOR_HELPER_SIGNATURE);
    if (running >= 0) {
        be_roster->ActivateApp(running);
        return;
    }
    entry_ref ref;
    const char* arguments[] = { ThemeDecoratorName(gTheme) };
    if (!FindHelper(HDESKTOP_DECOR_HELPER_NAME, ref) || be_roster->Launch(&ref, 1, arguments) != B_OK) {
        BAlert* alert = new BAlert("hDesktop", "The program that fetches the window frames could not be started. Install "
            "xfwm_decorators from its releases on GitHub instead.", "OK", nullptr, nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
        alert->Go(nullptr);
    }
}

#include "shell/shell_media.h"

// The menu of them, as FileTypes offers a type's preferred application: the programs that say they open music, by name,
// and "Select…" for any other.
static void FillMediaAppMenu(BMenu* menu) {
    while (menu->CountItems() > 0) delete menu->RemoveItem(static_cast<int32>(0));
    std::vector<std::string> signatures = { kSuperMusicSignature, kMediaPlayerSignature };
    for (const char* type : { "audio/mpeg", "audio/x-wav", "audio/x-flac", "audio/ogg", "audio/x-vorbis" }) {
        BMessage apps;
        if (BMimeType(type).GetSupportingApps(&apps) != B_OK) continue;
        const char* signature = nullptr;
        for (int32 i = 0; apps.FindString("applications", i, &signature) == B_OK; ++i) signatures.push_back(signature);
    }
    const std::string current = QnxMediaApp();
    signatures.push_back(current);
    std::map<std::string, std::string> byName;   // (a program listed twice, or installed twice, shows once)
    for (const std::string& signature : signatures) {
        entry_ref ref;
        if (be_roster->FindApp(signature.c_str(), &ref) != B_OK) continue;
        if (byName.count(ref.name) == 0 || strcasecmp(signature.c_str(), current.c_str()) == 0) byName[ref.name] = signature;
    }
    for (const auto& app : byName) {
        BMessage* message = new BMessage('qxma');
        message->AddString("signature", app.second.c_str());
        BMenuItem* item = new BMenuItem(app.first.c_str(), message);
        menu->AddItem(item);
        if (strcasecmp(app.second.c_str(), current.c_str()) == 0) item->SetMarked(true);
    }
    menu->AddSeparatorItem();
    menu->AddItem(new BMenuItem("Select" B_UTF8_ELLIPSIS, new BMessage('qxms')));
}

// A "?" in a circle, with what it explains in its tool tip.
class HelpBadge : public BView {
public:
    HelpBadge(BRect frame, const char* text) : BView(frame, "help_badge", B_FOLLOW_NONE, B_WILL_DRAW) {
        SetViewColor(rgb_color{24, 24, 28, 255});
        SetToolTip(text);
    }
    virtual void Draw(BRect) {
        SetHighColor(rgb_color{140, 150, 170, 255});
        StrokeEllipse(Bounds().InsetByCopy(0.5f, 0.5f));
        SetFont(be_bold_font);
        SetFontSize(11.0f);
        SetLowColor(ViewColor());
        SetHighColor(rgb_color{220, 225, 235, 255});
        DrawString("?", BPoint(floorf((Bounds().Width() + 1 - StringWidth("?")) / 2.0f), Bounds().Height() - 4.0f));
    }
};

static const char* ThemeDescription(int32 theme) {
    if (IsElevenTheme(theme)) return "11 style: a taskbar with the programs in its middle and a Start menu with a\n"
        "search line, in the look of Windows 11. It brings the \"11\" window decorator;\nthe default theme brings back yours.";
    if (IsXpTheme(theme)) return "XP style: a taskbar with a Start menu in two columns, in the look of\nWindows XP. It brings the "
        "\"xp\" window decorator; the default theme\nbrings back yours.";
    return "QNX: a shelf on the right and a taskbar at the bottom,\nin the look of QNX Neutrino. It brings the \"qnx\" window "
        "decorator;\nthe default theme brings back yours.";
}

class ConfigPane : public BView {
public:
    ConfigPane(BRect frame, std::function<void(BView*)> drawLabels)
        : BView(frame, "config_pane", B_FOLLOW_NONE, B_WILL_DRAW), fDrawLabels(drawLabels) {
        SetViewColor(rgb_color{24, 24, 28, 255});
    }
    virtual void Draw(BRect) {
        SetDrawingMode(B_OP_COPY);
        SetHighColor(rgb_color{24, 24, 28, 255});
        FillRect(Bounds());
        if (fDrawLabels) fDrawLabels(this);
    }
private:
    std::function<void(BView*)> fDrawLabels;
};

// An icon theme is applied by a thread of its own: it writes many icons, and the programs are told when they are there.
struct IconThemeJob {
    std::string name;
    BMessenger view;
};

static int32 ApplyIconTheme(void* data) {
    IconThemeJob* job = static_cast<IconThemeJob*>(data);
    int failed = 0;
    const status_t result = IconThemes::Apply(job->name.c_str(), &failed);
    BMessage done('ictd');
    done.AddInt32("result", result);
    done.AddInt32("failed", failed);
    job->view.SendMessage(&done);
    delete job;
    return 0;
}

// "Start Automatically": a link to hDesktop in the folder of programs that start with the system. The check box shows what
// is there, so a link made or removed by hand counts too.
static std::string StartupFolder() {
    BPath path;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("boot/launch") != B_OK) return std::string();
    return path.Path();
}

#ifndef HD_VITRUVIAN
// the links in that folder that lead to hDesktop (only links: nothing else is ever removed)
static std::vector<std::string> StartupLinks() {
    std::vector<std::string> links;
    const std::string folder = StartupFolder();
    BDirectory directory(folder.c_str());
    BEntry entry;
    while (!folder.empty() && directory.InitCheck() == B_OK && directory.GetNextEntry(&entry, false) == B_OK) {
        BSymLink link(&entry);
        char target[B_PATH_NAME_LENGTH];
        BPath path;
        if (!entry.IsSymLink() || entry.GetPath(&path) != B_OK) continue;
        const ssize_t length = link.ReadLink(target, sizeof(target) - 1);
        if (length <= 0) continue;
        target[length] = '\0';
        const char* leaf = std::strrchr(target, '/');
        if (std::strcmp(leaf != nullptr ? leaf + 1 : target, "hdesktop") == 0) links.push_back(path.Path());
    }
    return links;
}

static status_t SetStartAutomatically(bool start) {
    const std::vector<std::string> links = StartupLinks();
    if (!start) {
        for (const std::string& link : links) {
            const status_t removed = BEntry(link.c_str(), false).Remove();
            if (removed != B_OK) return removed;
        }
        return B_OK;
    }
    if (!links.empty()) return B_OK;
    const std::string folder = StartupFolder();
    if (folder.empty()) return B_ERROR;
    status_t result = create_directory(folder.c_str(), 0755);
    if (result != B_OK) return result;
    // the installed program; else the one that is running
    std::string program = HdPath("/boot/system/apps/hdesktop");
    if (!BEntry(program.c_str()).Exists()) {
        image_info info;
        int32 cookie = 0;
        while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK)
            if (info.type == B_APP_IMAGE) program = info.name;
    }
    return BDirectory(folder.c_str()).CreateSymLink("hdesktop", program.c_str(), nullptr);
}
#else
// Vitruvian runs config/settings/boot/UserBootscript at login, and no boot/launch folder: hDesktop has one line in it,
// told by its ending; every other line is the user's and stays.
static const char* const kStartupMark = "# hDesktop: Start Automatically";

// (asked for by its own path: Vitruvian has no boot/launch folder, and a path through it with ".." is not found)
static std::string StartupScript() {
    BPath path;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("boot/UserBootscript") != B_OK)
        return std::string();
    return path.Path();
}

static std::vector<std::string> StartupScriptLines() {
    std::vector<std::string> lines;
    std::ifstream script(StartupScript().c_str());
    for (std::string line; std::getline(script, line);) lines.push_back(line);
    return lines;
}

// not empty when the line is there
static std::vector<std::string> StartupLinks() {
    std::vector<std::string> found;
    for (const std::string& line : StartupScriptLines())
        if (line.find(kStartupMark) != std::string::npos) found.push_back(line);
    return found;
}

static status_t SetStartAutomatically(bool start) {
    BPath path;
    status_t result = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
    if (result != B_OK || (result = path.Append("boot")) != B_OK) return result;
    if ((result = create_directory(path.Path(), 0755)) != B_OK) return result;
    if ((result = path.Append("UserBootscript")) != B_OK) return result;
    std::string text;
    for (const std::string& line : StartupScriptLines())
        if (line.find(kStartupMark) == std::string::npos) text += line + "\n";
    if (start) {
        image_info info;
        int32 cookie = 0;
        std::string program = "/system/apps/hDesktop";
        while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK)
            if (info.type == B_APP_IMAGE) program = info.name;
        text += "[ -x '" + program + "' ] && '" + program + "' >/dev/null 2>&1 &  " + kStartupMark + "\n";
    }
    BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
    if (file.InitCheck() != B_OK) return file.InitCheck();
    if (file.Write(text.data(), text.size()) != (ssize_t)text.size()) return B_IO_ERROR;
    return file.SetPermissions(0755);
}
#endif

static bool StartThemeDownload();     // (below, beside the update helper's start)

class ConfigView : public BView {
private:
    BCheckBox* fAutoHideCheckbox;
    int32 fHoverButton = -1;   // which of the three buttons the pointer is over (see MouseMoved())
    BCheckBox* fSystemTrayCheckbox;
    BCheckBox* fAutoRaiseCheckbox;
    BCheckBox* fTextOverlaysCheckbox;    // Haiku mode
    BCheckBox* fTextOverlaysSDLCheckbox; // SDL mode -- mutually exclusive with the above
    BCheckBox* fRoundedEdgesCheckbox;
    BButton*   fSelectorColorButton;
    BButton*   fDrawerColorButton;
    BSlider*   fDrawerTransparencySlider = nullptr;
    BCheckBox* fNavSystemColorsCheckbox;
    BCheckBox* fNavWallpaperCheckbox = nullptr;
    BCheckBox* fDockWallpaperCheckbox = nullptr;
    BCheckBox* fDrawerWallpaperCheckbox = nullptr;
    int        fLookSnakeApplied = 1;   // the controls start shown
    HelpMark*  fLookMark[6] = {};   // Rounded Edges, the two Use System Colors, the three wallpaper rows
    BMenuField* fDockShelfField = nullptr;
    BCheckBox* fDrawerSystemColorsCheckbox;
    BCheckBox* fThumbnailsCheckbox;
    BCheckBox* fAdvancedCheckbox;
    BSlider*   fThumbnailFpsSlider;
    BSlider*   fThumbnailSizeSlider;
    BCheckBox* fWorkspaceSwitcherCheckbox;
    BCheckBox* fClockCheckbox;
    BCheckBox* fVolumeCheckbox;
    BCheckBox* fCpuGraphCheckbox;
    BCheckBox* fEyeballsCheckbox;
    BMenuField* fEyeballsPlaceField;
    BMenuField* fCpuMonitorField;
    BMenuField* fWorkspaceStyleField;
    BMenuField* fClockStyleField;
    BCheckBox*  fAppCpuCheckbox;
    BMenuField* fVolumeStyleField;
    BCheckBox*  fMaxClearCheckbox;
    BCheckBox*  fStartAutoCheckbox;
    BCheckBox*  fHideDeskbarCheckbox;
    BCheckBox*  fThemeWidgetCheckbox[kWidgetCount] = {};
    BCheckBox*  fThemeWallpaperCheckbox[2] = {};     // the taskbar's background, the selector
    BMenuField* fThemeField;
    BMenuField* fDockLocationMenuField;
    BMenuField* fThumbnailModeField = nullptr;
    BMenuField* fEffectsMenuField;
    BMenuField* fCloseEffectsMenuField;
    BSlider*   fEffectSpeedSlider;
    BSlider*   fAlphaSlider;
    BSlider*   fIconSizeSlider;
    BSlider*   fIconZoomSlider;
    BSlider*   fTraySizeSlider;
    BButton*   fIconChooseButton[kDockIconCount] = {};    // Look: the leaf's, Tracker's and the Trash's icons
    BButton*   fIconDefaultButton[kDockIconCount] = {};
    BFilePanel* fIconPanel = nullptr;
    BFilePanel* fBackupPanel = nullptr;      // saving a backup of the settings, or choosing one to restore

    void ChooseBackupFile(bool save) {
        delete fBackupPanel;
        BMessenger self(this);
        BMessage chosen(save ? 'bkto' : 'rsfr');
        fBackupPanel = new BFilePanel(save ? B_SAVE_PANEL : B_OPEN_PANEL, &self, nullptr, B_FILE_NODE, false, &chosen);
        if (save) {
            char name[80];
            const time_t now = time(nullptr);
            strftime(name, sizeof(name), "hDesktop settings %Y-%m-%d.hdbackup", localtime(&now));
            fBackupPanel->SetSaveText(name);
        }
        if (fBackupPanel->Window()->Lock()) {
            fBackupPanel->Window()->SetTitle(save ? "Back up hDesktop's settings" : "Restore hDesktop's settings");
            fBackupPanel->Window()->Unlock();
        }
        fBackupPanel->Show();
    }

    static BAlert* BackupAlert(const char* text, const char* first, const char* second = nullptr) {
        return new BAlert("hDesktop", text, first, second, nullptr, B_WIDTH_AS_USUAL, B_INFO_ALERT);
    }

    bool RestartHDesktop() { return RestartHDesktopProgram(); }
    BMenuField* fMediaField = nullptr;
    BMenuField* fThemeStyleField[2] = { nullptr, nullptr };   // the theme's CPU indicator and workspace switcher: whose
    BMenuField* fWorldViewField = nullptr;                     // the QNX themes' World View: whose
    HelpBadge* fThemeHelp = nullptr;
    BFilePanel* fMediaPanel = nullptr;
    BMenuField* fIconThemeField = nullptr;
    HelpBadge* fIconThemeHelp = nullptr;
    BButton* fGetThemesButton = nullptr;
    bool fApplyingIcons = false;
    bool fIconThemeShown = true;
    BView* fIconThemeOverlay = nullptr;   // (the pill menu's click catcher, over the field)

    // The icon themes there are, with the one applied marked; the "?" says what that one is and who made it.
    void FillIconThemes() {
        BMenu* menu = fIconThemeField->Menu();
        while (menu->CountItems() > 0) delete menu->RemoveItem(static_cast<int32>(0));
        const BString current = IconThemes::Current();
        BString help;
        auto add = [menu, &current, &help](const char* label, const char* name, const BString& note) {
            BMessage* message = new BMessage('icts');
            message->AddString("name", name);
            BMenuItem* item = new BMenuItem(label, message);
            menu->AddItem(item);
            if (current == name) {
                item->SetMarked(true);
                help = note;
            }
        };
        add("My icons", "", "The icons you had before choosing a theme,\nwith those you picked yourself.");
        add("Haiku icons", IconThemes::kStock, "The icons the system came with.");
        const std::vector<IconThemes::Theme> themes = IconThemes::List();
        if (!themes.empty()) menu->AddSeparatorItem();
        for (const IconThemes::Theme& theme : themes) {
            BString note(theme.comment);
            note << "\nBy " << theme.author;
            if (theme.license.Length() > 0) note << "\n" << theme.license;
            add(theme.name.String(), theme.name.String(), note);
        }
        help << "\n\nChanges the icons of files, folders, disks and the Trash,\n"
            "for hDesktop, SnakeTracker and other programs.\n\"My icons\" brings yours back.";
        fIconThemeHelp->SetToolTip(help.String());
        menu->SetTargetForItems(this);
    }

    void ChooseIconTheme(const char* name) {
        if (fApplyingIcons || IconThemes::Current() == name) return;
        IconThemeJob* job = new IconThemeJob{ name, BMessenger(this) };
        const thread_id thread = spawn_thread(ApplyIconTheme, "icon theme", B_NORMAL_PRIORITY, job);
        if (thread < 0 || resume_thread(thread) != B_OK) {
            delete job;
            FillIconThemes();
            return;
        }
        fApplyingIcons = true;
        fIconThemeField->SetEnabled(false);
    }

    // Whether SnakeTracker's Tracker is running: only then are icons drawn sharp at every size (stock Tracker keeps 16 and 32 px
    // pictures, which look pixelated when an SVG or PNG theme is shown larger), so the Icon Theme choice is offered only then.
    static bool SnakeTrackerRunning() {
        app_info info;
        if (be_roster->GetAppInfo("application/x-vnd.Be-TRAK", &info) != B_OK) return false;
        image_info image; int32 cookie = 0;
        while (get_next_image_info(info.team, &cookie, &image) == B_OK)
            if (strstr(image.name, "SnakeTracker") != nullptr) return true;
#ifdef HD_VITRUVIAN
            else if (strstr(image.name, "/snaketracker/") != nullptr) return true;   // its package's library folder
#endif
        return false;
    }

    void ShowIconThemeChoice() {
        const bool shown = SnakeTrackerRunning();
        if (shown == fIconThemeShown) return;
        fIconThemeShown = shown;
        for (BView* view : { (BView*)fIconThemeField, fIconThemeOverlay, (BView*)fIconThemeHelp, (BView*)fGetThemesButton }) {
            if (shown) view->Show();
            else view->Hide();
        }
        ApplyLookLayout();
        fPane[2]->Invalidate();
    }

    void WindowActivated(bool active) override {
        if (active) ShowIconThemeChoice();
        BView::WindowActivated(active);
    }

    // the theme changed, here or in SnakeTracker: the menu and the dock's icons shown in this window
    void IconThemeChanged() {
        FillIconThemes();
        for (int which = 0; which < kDockIconCount; ++which)
            fIconDefaultButton[which]->SetEnabled(BEntry(CustomIconPath(which).c_str()).Exists());
        fPane[2]->Invalidate();
    }

    // the [?] of a theme with a desktop of its own, and the setting only the QNX themes have
    void ShowQnxOptions(int32 theme) {
        BView* pane = fMediaField->Parent();
        auto set = [](BView* view, bool show) {
            const bool hidden = view->IsHidden(view);
            if (show && hidden) view->Show();
            else if (!show && !hidden) view->Hide();
        };
        set(fThemeHelp, IsShellTheme(theme));
        set(fMediaField, IsQnxTheme(theme));
        for (int i = 0; i < kWidgetCount; ++i) {
            float x = 0, line = 0;
            const bool there = ThemeWidgetPlace(theme, i, x, line);
            if (there) fThemeWidgetCheckbox[i]->MoveTo(x - 20.0f, line - 12.0f);      // (the pane starts 20 px in)
            set(fThemeWidgetCheckbox[i], there);
            fThemeWidgetCheckbox[i]->SetValue(((gThemeWidgets[theme] & (1 << i)) != 0) != ((1 << i) == kWidgetTitles)
                ? B_CONTROL_ON : B_CONTROL_OFF);
        }
        for (int32 i = 0; pane != nullptr && i < pane->CountChildren(); ++i) {
            PillMenuFieldOverlay* overlay = dynamic_cast<PillMenuFieldOverlay*>(pane->ChildAt(i));
            if (overlay != nullptr && overlay->Frame() == fMediaField->Frame()) set(overlay, IsQnxTheme(theme));
        }
        const bool taskbar = IsXpTheme(theme) || IsElevenTheme(theme);
        for (int which = 0; which < 2; ++which) {
            set(fThemeWallpaperCheckbox[which], taskbar);
            fThemeWallpaperCheckbox[which]->SetValue((gThemeWidgets[theme]
                & (which == 0 ? kThemeBarPlain : kThemeSelectorPlain)) == 0 ? B_CONTROL_ON : B_CONTROL_OFF);
            BMenuField* field = fThemeStyleField[which];
            const bool own = (gThemeWidgets[theme] & (which == 0 ? kWidgetCpuOwn : kWidgetWorkspacesOwn)) != 0;
            BMenuItem* item = field->Menu()->ItemAt(own ? 1 : 0);
            if (item != nullptr) item->SetMarked(true);
            set(field, taskbar);
            for (int32 i = 0; pane != nullptr && i < pane->CountChildren(); ++i) {
                PillMenuFieldOverlay* overlay = dynamic_cast<PillMenuFieldOverlay*>(pane->ChildAt(i));
                if (overlay != nullptr && overlay->Frame() == field->Frame()) set(overlay, taskbar);
            }
        }
        {
            BMenuItem* item = fWorldViewField->Menu()->ItemAt((gThemeWidgets[theme] & kWidgetWorkspacesOwn) != 0 ? 1 : 0);
            if (item != nullptr) item->SetMarked(true);
            set(fWorldViewField, IsQnxTheme(theme));
            for (int32 i = 0; pane != nullptr && i < pane->CountChildren(); ++i) {
                PillMenuFieldOverlay* overlay = dynamic_cast<PillMenuFieldOverlay*>(pane->ChildAt(i));
                if (overlay != nullptr && overlay->Frame() == fWorldViewField->Frame()) set(overlay, IsQnxTheme(theme));
            }
        }
        if (pane != nullptr) pane->Invalidate();
    }
    BButton*   fAboutButton;
    BView*     fPane[kConfigTabCount] = {};   // the controls of each tab
    int32      fTab = 0;
    float      fHelpWidth[2] = { 0.0f, 0.0f };

public:

ConfigView(BRect frame) : BView(frame, "ConfigView", B_FOLLOW_ALL, B_WILL_DRAW) {
        SetViewColor(rgb_color{24, 24, 28, 255});

		// Row 1: Auto-Hide (Compact rect for box only)
        BRect checkboxRect(35.0f, 122.0f, 55.0f, 138.0f);
        fAutoHideCheckbox = new BCheckBox(checkboxRect, "auto_hide_cb", nullptr,
            new BMessage(MSG_AUTOHIDE_TOGGLED));
        fAutoHideCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fAutoHideCheckbox->SetValue(autoHideEnabled ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fAutoHideCheckbox);

        // Row 2: System Tray
        BRect trayCheckboxRect(35.0f, 142.0f, 55.0f, 158.0f);
        fSystemTrayCheckbox = new BCheckBox(trayCheckboxRect, "sys_tray_cb", nullptr,
            new BMessage(MSG_SYSTEMTRAY_TOGGLED));
        fSystemTrayCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fSystemTrayCheckbox->SetValue(showSystemTray ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fSystemTrayCheckbox);

        // Row 3: Auto-Raise
        BRect autoRaiseRect(35.0f, 162.0f, 55.0f, 178.0f);
        fAutoRaiseCheckbox = new BCheckBox(autoRaiseRect, "auto_raise_cb", nullptr,
            new BMessage(MSG_AUTORAISE_TOGGLED));
        fAutoRaiseCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fAutoRaiseCheckbox->SetValue(dockAlwaysOnTop ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fAutoRaiseCheckbox);

        {
            BPopUpMenu* menu = new BPopUpMenu("theme_menu");
            BMenuItem* standard = new BMenuItem("hDesktop (default)", new BMessage(MSG_THEME_DEFAULT));
            standard->SetMarked(gTheme == kThemeDefault);
            menu->AddItem(standard);
            BMenuItem* neutrino = new BMenuItem("QNX", new BMessage(MSG_THEME_QNX));
            neutrino->SetMarked(gTheme == kThemeQnx);
            menu->AddItem(neutrino);
            BMenuItem* night = new BMenuItem("QNX (dark)", new BMessage(MSG_THEME_QNX_DARK));
            night->SetMarked(gTheme == kThemeQnxDark);
            menu->AddItem(night);
            BMenuItem* xp = new BMenuItem("XP style", new BMessage(MSG_THEME_XP));
            xp->SetMarked(gTheme == kThemeXp);
            menu->AddItem(xp);
            BMenuItem* xpNight = new BMenuItem("XP style (dark)", new BMessage(MSG_THEME_XP_DARK));
            xpNight->SetMarked(gTheme == kThemeXpDark);
            menu->AddItem(xpNight);
            BMenuItem* eleven = new BMenuItem("11 style", new BMessage(MSG_THEME_ELEVEN));
            eleven->SetMarked(gTheme == kThemeEleven);
            menu->AddItem(eleven);
            BMenuItem* elevenNight = new BMenuItem("11 style (dark)", new BMessage(MSG_THEME_ELEVEN_DARK));
            elevenNight->SetMarked(gTheme == kThemeElevenDark);
            menu->AddItem(elevenNight);
            fThemeField = new BMenuField(BRect(150.0f, 580.0f, 300.0f, 605.0f), "theme_field", nullptr, menu);
            fThemeField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fThemeField);
            AddChild(new PillMenuFieldOverlay(fThemeField));
        }

        {
            BPopUpMenu* menu = new BPopUpMenu("media_menu");
            FillMediaAppMenu(menu);
            fMediaField = new BMenuField(BRect(150.0f, 640.0f, 400.0f, 665.0f), "media_field", nullptr, menu);
            fMediaField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fMediaField);
            AddChild(new PillMenuFieldOverlay(fMediaField));
        }
        fThemeHelp = new HelpBadge(BRect(96.0f, 700.0f, 112.0f, 716.0f), ThemeDescription(gTheme));
        AddChild(fThemeHelp);

        {   // Look: the icon theme, shared with SnakeTracker
            BPopUpMenu* menu = new BPopUpMenu("icon_theme_menu");
            fIconThemeField = new BMenuField(BRect(150.0f, 920.0f, 330.0f, 945.0f), "icon_theme_field", nullptr, menu);
            fIconThemeField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fIconThemeField);
            fIconThemeOverlay = new PillMenuFieldOverlay(fIconThemeField);
            AddChild(fIconThemeOverlay);
            fIconThemeHelp = new HelpBadge(BRect(96.0f, 960.0f, 112.0f, 976.0f), "");
            AddChild(fIconThemeHelp);
            fGetThemesButton = new BButton(BRect(360.0f, 1000.0f, 470.0f, 1024.0f), "get_themes_btn",
                "Get Themes" B_UTF8_ELLIPSIS, new BMessage('icgt'));
            fGetThemesButton->SetToolTip("Download the icon theme package from hDesktop's releases on GitHub.");
            AddChild(fGetThemesButton);
        }

        for (int i = 0; i < kWidgetCount; ++i) {
            BMessage* toggle = new BMessage(MSG_THEME_WIDGET_TOGGLED);
            toggle->AddInt32("widget", i);
            BString name;
            name.SetToFormat("theme_widget_cb%d", i);
            fThemeWidgetCheckbox[i] = new BCheckBox(BRect(35.0f, 730.0f + i * 20.0f, 55.0f, 746.0f + i * 20.0f), name.String(),
                nullptr, toggle);
            fThemeWidgetCheckbox[i]->SetViewColor(rgb_color{24, 24, 28, 255});
            fThemeWidgetCheckbox[i]->SetValue(((gThemeWidgets[gTheme] & (1 << i)) != 0) != ((1 << i) == kWidgetTitles) ? B_CONTROL_ON : B_CONTROL_OFF);
            AddChild(fThemeWidgetCheckbox[i]);
        }

        for (int which = 0; which < 2; ++which) {
            BMessage* toggle = new BMessage('twwp');
            toggle->AddInt32("which", which);
            fThemeWallpaperCheckbox[which] = new BCheckBox(BRect(35.0f, 880.0f + which * 20.0f, 55.0f, 896.0f + which * 20.0f),
                which == 0 ? "theme_bar_wallpaper_cb" : "theme_selector_wallpaper_cb", nullptr, toggle);
            fThemeWallpaperCheckbox[which]->SetViewColor(rgb_color{24, 24, 28, 255});
            fThemeWallpaperCheckbox[which]->SetValue((gThemeWidgets[gTheme]
                & (which == 0 ? kThemeBarPlain : kThemeSelectorPlain)) == 0 ? B_CONTROL_ON : B_CONTROL_OFF);
            AddChild(fThemeWallpaperCheckbox[which]);
        }

        for (int which = 0; which < 2; ++which) {
            BPopUpMenu* menu = new BPopUpMenu(which == 0 ? "theme_cpu_menu" : "theme_workspaces_menu");
            for (int own = 0; own < 2; ++own) {
                BMessage* choice = new BMessage('twds');
                choice->AddInt32("which", which);
                choice->AddBool("own", own != 0);
                menu->AddItem(new BMenuItem(own != 0 ? "hDesktop style"
                    : which == 0 ? "ProcessController (system tray)" : "Workspaces (system tray)", choice));
            }
            menu->ItemAt(0)->SetMarked(true);
            const float top = 760.0f + which * 40.0f;
            fThemeStyleField[which] = new BMenuField(BRect(312.0f, top, frame.Width() - 35.0f, top + 25.0f),
                which == 0 ? "theme_cpu_field" : "theme_workspaces_field", nullptr, menu);
            fThemeStyleField[which]->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fThemeStyleField[which]);
            AddChild(new PillMenuFieldOverlay(fThemeStyleField[which]));
        }

        {   // the QNX themes' World View: the system's switcher, or the theme's own
            BPopUpMenu* menu = new BPopUpMenu("theme_world_view_menu");
            for (int own = 0; own < 2; ++own) {
                BMessage* choice = new BMessage('twds');
                choice->AddInt32("which", 1);
                choice->AddBool("own", own != 0);
                menu->AddItem(new BMenuItem(own != 0 ? "QNX style" : "Workspaces (system tray)", choice));
            }
            menu->ItemAt(0)->SetMarked(true);
            fWorldViewField = new BMenuField(BRect(150.0f, 840.0f, frame.Width() - 100.0f, 865.0f),
                "theme_world_view_field", nullptr, menu);
            fWorldViewField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fWorldViewField);
            AddChild(new PillMenuFieldOverlay(fWorldViewField));
        }

        fHideDeskbarCheckbox = new BCheckBox(BRect(35.0f, 610.0f, 55.0f, 626.0f), "hide_deskbar_cb", nullptr,
            new BMessage(MSG_HIDEDESKBAR_TOGGLED));
        fHideDeskbarCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fHideDeskbarCheckbox->SetValue(gHideDeskbar[gTheme] ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fHideDeskbarCheckbox);

        fMaxClearCheckbox = new BCheckBox(BRect(290.0f, 560.0f, 310.0f, 576.0f), "max_clear_cb", nullptr,
            new BMessage(MSG_MAXCLEAR_TOGGLED));
        fMaxClearCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fMaxClearCheckbox->SetValue(gKeepMaximizedClear ? B_CONTROL_ON : B_CONTROL_OFF);
        fMaxClearCheckbox->SetToolTip("A maximized window stops at the dock, as it does at the Deskbar (not with Auto-Hide).");
        AddChild(fMaxClearCheckbox);

        fStartAutoCheckbox = new BCheckBox(BRect(35.0f, 590.0f, 55.0f, 606.0f), "start_auto_cb", nullptr,
            new BMessage('stau'));
        fStartAutoCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fStartAutoCheckbox->SetValue(StartupLinks().empty() ? B_CONTROL_OFF : B_CONTROL_ON);
#ifdef HD_VITRUVIAN
        fStartAutoCheckbox->SetToolTip("hDesktop starts when you log in (a line in config/settings/boot/UserBootscript).");
#else
        fStartAutoCheckbox->SetToolTip("hDesktop starts with the system (a link in config/settings/boot/launch).");
#endif
        AddChild(fStartAutoCheckbox);

        // Rows 1-4, right-hand column: dock widget toggles (Clock / Volume /
        // CPU Graph here, Workspace Switcher below). They share rows with the
        // left-hand checkboxes so nothing further down has to be reflowed.
        BRect clockCheckboxRect(290.0f, 122.0f, 310.0f, 138.0f);
        fClockCheckbox = new BCheckBox(clockCheckboxRect, "clock_cb", nullptr,
            new BMessage(MSG_CLOCK_TOGGLED));
        fClockCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fClockCheckbox->SetValue(fShowClock ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fClockCheckbox);

        BRect volumeCheckboxRect(290.0f, 142.0f, 310.0f, 158.0f);
        fVolumeCheckbox = new BCheckBox(volumeCheckboxRect, "volume_cb", nullptr,
            new BMessage(MSG_VOLUME_TOGGLED));
        fVolumeCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fVolumeCheckbox->SetValue(fShowVolume ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fVolumeCheckbox);

        BRect cpuGraphCheckboxRect(290.0f, 162.0f, 310.0f, 178.0f);
        fCpuGraphCheckbox = new BCheckBox(cpuGraphCheckboxRect, "cpu_graph_cb", nullptr,
            new BMessage(MSG_CPUGRAPH_TOGGLED));
        fCpuGraphCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fCpuGraphCheckbox->SetValue(fShowCpuGraph ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fCpuGraphCheckbox);

        {
            BPopUpMenu* monitorPopup = new BPopUpMenu("CPU Monitor");
            BMenuItem* graph = new BMenuItem("hDesktop style", new BMessage(MSG_CPUMONITOR_GRAPH));
            graph->SetMarked(gCpuMonitorStyle == kCpuMonitorGraph);
            monitorPopup->AddItem(graph);
            BMenuItem* controller = new BMenuItem("ProcessController (system tray)",
                new BMessage(MSG_CPUMONITOR_PROCESSCONTROLLER));
            controller->SetMarked(gCpuMonitorStyle == kCpuMonitorProcessController);
            monitorPopup->AddItem(controller);
            fCpuMonitorField = new BMenuField(BRect(300.0f, 420.0f, frame.Width() - 35.0f, 445.0f),
                "cpu_monitor_field", nullptr, monitorPopup);
            fCpuMonitorField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fCpuMonitorField);
            AddChild(new PillMenuFieldOverlay(fCpuMonitorField));
        }

        {   // the volume: hDesktop's or the system's
            BPopUpMenu* menu = new BPopUpMenu("volume_style_menu");
            BMenuItem* own = new BMenuItem("hDesktop style", new BMessage(MSG_VOLSTYLE_OWN));
            own->SetMarked(gVolumeStyle == kVolumeStyleOwn);
            menu->AddItem(own);
            BMenuItem* system = new BMenuItem("Volume (system tray)", new BMessage(MSG_VOLSTYLE_SYSTEM));
            system->SetMarked(gVolumeStyle == kVolumeStyleSystem);
            menu->AddItem(system);
            fVolumeStyleField = new BMenuField(BRect(300.0f, 540.0f, frame.Width() - 35.0f, 565.0f),
                "volume_style_field", nullptr, menu);
            fVolumeStyleField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fVolumeStyleField);
            AddChild(new PillMenuFieldOverlay(fVolumeStyleField));
        }
        {   // the clock: hDesktop's or the Deskbar's
            BPopUpMenu* menu = new BPopUpMenu("clock_style_menu");
            BMenuItem* own = new BMenuItem("hDesktop style", new BMessage(MSG_CLOCKSTYLE_OWN));
            own->SetMarked(gClockStyle == kClockStyleOwn);
            menu->AddItem(own);
            BMenuItem* deskbar = new BMenuItem("Deskbar clock (system tray)", new BMessage(MSG_CLOCKSTYLE_DESKBAR));
            deskbar->SetMarked(gClockStyle == kClockStyleDeskbar);
            menu->AddItem(deskbar);
            fClockStyleField = new BMenuField(BRect(300.0f, 480.0f, frame.Width() - 35.0f, 505.0f),
                "clock_style_field", nullptr, menu);
            fClockStyleField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fClockStyleField);
            AddChild(new PillMenuFieldOverlay(fClockStyleField));
            fAppCpuCheckbox = new BCheckBox(BRect(35.0f, 510.0f, 55.0f, 526.0f), "app_cpu_cb", nullptr,
                new BMessage(MSG_APPCPU_TOGGLED));
            fAppCpuCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
            fAppCpuCheckbox->SetValue(fShowAppCpu ? B_CONTROL_ON : B_CONTROL_OFF);
            fAppCpuCheckbox->SetToolTip("A bar beside each running app's icon shows how much of a processor it uses.");
            AddChild(fAppCpuCheckbox);
        }
        {
            BPopUpMenu* stylePopup = new BPopUpMenu("Workspace Style");
            BMenuItem* own = new BMenuItem("hDesktop style", new BMessage(MSG_WSSTYLE_OWN));
            own->SetMarked(gWorkspaceStyle == kWorkspaceStyleOwn);
            stylePopup->AddItem(own);
            BMenuItem* system = new BMenuItem("Workspaces (system tray)", new BMessage(MSG_WSSTYLE_SYSTEM));
            system->SetMarked(gWorkspaceStyle == kWorkspaceStyleSystem);
            stylePopup->AddItem(system);
            fWorkspaceStyleField = new BMenuField(BRect(300.0f, 450.0f, frame.Width() - 35.0f, 475.0f),
                "workspace_style_field", nullptr, stylePopup);
            fWorkspaceStyleField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fWorkspaceStyleField);
            AddChild(new PillMenuFieldOverlay(fWorkspaceStyleField));
        }

        fEyeballsCheckbox = new BCheckBox(BRect(290.0f, 362.0f, 310.0f, 378.0f), "eyeballs_cb", nullptr,
            new BMessage(MSG_EYEBALLS_TOGGLED));
        fEyeballsCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fEyeballsCheckbox->SetValue(fShowEyeballs ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fEyeballsCheckbox);
        {
            BPopUpMenu* placePopup = new BPopUpMenu("Eyeballs Location");
            BMenuItem* inTray = new BMenuItem("System Tray", new BMessage(MSG_EYEBALLS_IN_TRAY));
            inTray->SetMarked(gEyeballsPlace == kEyeballsInTray);
            placePopup->AddItem(inTray);
            BMenuItem* besideClock = new BMenuItem("Beside Clock", new BMessage(MSG_EYEBALLS_BESIDE_CLOCK));
            besideClock->SetMarked(gEyeballsPlace == kEyeballsBesideClock);
            placePopup->AddItem(besideClock);
            fEyeballsPlaceField = new BMenuField(BRect(300.0f, 390.0f, frame.Width() - 35.0f, 415.0f),
                "eyeballs_place_field", nullptr, placePopup);
            fEyeballsPlaceField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fEyeballsPlaceField);
            AddChild(new PillMenuFieldOverlay(fEyeballsPlaceField));
        }

        // Rows 4-5, left column: Text Overlays -- two mutually exclusive
        // checkboxes, Haiku mode on row 4 and SDL mode directly under it on
        // row 5 (the right-hand column holds the dock widget toggles). See
        // fShowTitleOverlaysHaiku/SDL's own comment for what each mode is.
        BRect textOverlaysRect(35.0f, 182.0f, 55.0f, 198.0f);
        fTextOverlaysCheckbox = new BCheckBox(textOverlaysRect, "text_overlays_cb", nullptr,
            new BMessage(MSG_TEXTOVERLAYS_TOGGLED));
        fTextOverlaysCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fTextOverlaysCheckbox->SetValue(fShowTitleOverlaysHaiku ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fTextOverlaysCheckbox);

        BRect textOverlaysSDLRect(35.0f, 202.0f, 55.0f, 218.0f);
        fTextOverlaysSDLCheckbox = new BCheckBox(textOverlaysSDLRect, "text_overlays_sdl_cb", nullptr,
            new BMessage(MSG_TEXTOVERLAYS_SDL_TOGGLED));
        fTextOverlaysSDLCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fTextOverlaysSDLCheckbox->SetValue(fShowTitleOverlaysSDL ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fTextOverlaysSDLCheckbox);
        fTextOverlaysSDLCheckbox->Hide(); // SDL (label) mode retired -- see fShowTitleOverlaysSDL

        // Row 4, right-hand column: Workspace Switcher -- grouped with the
        // other dock widget toggles above it (Clock / Volume / CPU Graph).
        BRect workspaceSwitcherRect(290.0f, 182.0f, 310.0f, 198.0f);
        fWorkspaceSwitcherCheckbox = new BCheckBox(workspaceSwitcherRect, "workspace_switcher_cb", nullptr,
            new BMessage(MSG_WORKSPACESWITCHER_TOGGLED));
        fWorkspaceSwitcherCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fWorkspaceSwitcherCheckbox->SetValue(fShowWorkspaceSwitcher ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fWorkspaceSwitcherCheckbox);

        for (int which = 0; which < kDockIconCount; ++which) {   // Look: the leaf's, Tracker's and the Trash's icons
            BMessage* choose = new BMessage('icch');
            choose->AddInt32("which", which);
            static const char* const kLabels[kDockIconCount] = { "Leaf Icon" B_UTF8_ELLIPSIS, "Tracker Icon" B_UTF8_ELLIPSIS,
                "Empty Trash Icon" B_UTF8_ELLIPSIS, "Full Trash Icon" B_UTF8_ELLIPSIS };
            fIconChooseButton[which] = new BButton(BRect(76.0f, 300.0f, 200.0f, 324.0f), "icon_choose_btn", kLabels[which],
                choose);
            fIconChooseButton[which]->SetToolTip("Choose an HVIF icon, a PNG or SVG picture, or any file whose icon you want.");
            AddChild(fIconChooseButton[which]);
            BMessage* reset = new BMessage('icdf');
            reset->AddInt32("which", which);
            fIconDefaultButton[which] = new BButton(BRect(230.0f, 300.0f, 292.0f, 324.0f), "icon_default_btn",
                "Default", reset);
            fIconDefaultButton[which]->SetEnabled(BEntry(CustomIconPath(which).c_str()).Exists());
            AddChild(fIconDefaultButton[which]);
        }

        // "Rounded Edges": round corners on the popups and the dock's small tiles (off: square), in the row's free right half
        fRoundedEdgesCheckbox = new BCheckBox(BRect(35.0f, 222.0f, 55.0f, 238.0f), "rounded_edges_cb", nullptr,
            new BMessage(MSG_ROUNDED_EDGES_TOGGLED));
        fRoundedEdgesCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fRoundedEdgesCheckbox->SetValue(gNavRoundedEdges ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fRoundedEdgesCheckbox);
        // The two colours, a row each: a swatch that shows the colour in use (it follows the colour as it is chosen), the button
        // that opens the colour control, and Use System Colors (Haiku's own menu colours instead).
        fDrawerColorButton = new BButton(BRect(76.0f, 264.0f, 232.0f, 288.0f), "drawer_color_btn",
            "Drawer Color" B_UTF8_ELLIPSIS, new BMessage(MSG_DRAWER_COLOR_OPEN));
        fDrawerColorButton->SetEnabled(!gDrawerUseSystemColors && !gDrawerFollowWallpaper);
        AddChild(fDrawerColorButton);
        fDrawerSystemColorsCheckbox = new BCheckBox(BRect(230.0f, 268.0f, 250.0f, 284.0f), "drawer_system_cb", nullptr,
            new BMessage(MSG_DRAWER_SYSTEM_COLORS_TOGGLED));
        fDrawerSystemColorsCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fDrawerSystemColorsCheckbox->SetValue(gDrawerUseSystemColors ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fDrawerSystemColorsCheckbox);
        fDrawerWallpaperCheckbox = new BCheckBox(BRect(76.0f, 384.0f, 96.0f, 400.0f), "drawer_wallpaper_cb", nullptr,
            new BMessage('drwp'));
        fDrawerWallpaperCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fDrawerWallpaperCheckbox->SetValue(gDrawerFollowWallpaper ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fDrawerWallpaperCheckbox);
        {   // the drawer panel's transparency, on the drawer colour's row (on a composited desktop the panel is see-through; without one the Desktop's wallpaper shows through it)
            BString label;
            label.SetToFormat("Transparency: %d%%", static_cast<int>(gDrawerTransparency));
            fDrawerTransparencySlider = new CompactSlider(BRect(395.0f, 250.0f, frame.Width() - 35.0f, 294.0f),
                "drawer_alpha_slider", label.String(), new BMessage(MSG_DRAWER_TRANSPARENCY_CHANGED), 0, 80);
            fDrawerTransparencySlider->SetHighColor(rgb_color{220, 225, 235, 255});
            fDrawerTransparencySlider->SetValue(gDrawerTransparency);
            fDrawerTransparencySlider->SetToolTip("How much of the wallpaper shows through the drawer's panel (the icons and the text stay as they are).");
            AddChild(fDrawerTransparencySlider);
        }

        fSelectorColorButton = new BButton(BRect(76.0f, 300.0f, 232.0f, 324.0f), "selector_color_btn",
            "Selector/Deskbar Color" B_UTF8_ELLIPSIS, new BMessage(MSG_SELECTOR_COLOR_OPEN));
        fSelectorColorButton->SetEnabled(!gNavUseSystemColors && !gNavFollowWallpaper);
        AddChild(fSelectorColorButton);
        fNavSystemColorsCheckbox = new BCheckBox(BRect(230.0f, 304.0f, 250.0f, 320.0f), "nav_system_cb", nullptr,
            new BMessage(MSG_NAV_SYSTEM_COLORS_TOGGLED));
        fNavSystemColorsCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fNavSystemColorsCheckbox->SetValue(gNavUseSystemColors ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fNavSystemColorsCheckbox);

        fNavWallpaperCheckbox = new BCheckBox(BRect(76.0f, 336.0f, 96.0f, 352.0f), "nav_wallpaper_cb", nullptr,
            new BMessage('nvwp'));
        fNavWallpaperCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fNavWallpaperCheckbox->SetValue(gNavFollowWallpaper ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fNavWallpaperCheckbox);

        fDockWallpaperCheckbox = new BCheckBox(BRect(76.0f, 360.0f, 96.0f, 376.0f), "dock_wallpaper_cb", nullptr,
            new BMessage('dkwp'));
        fDockWallpaperCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fDockWallpaperCheckbox->SetValue(gDockFollowWallpaper ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fDockWallpaperCheckbox);

        {   // the dock's style: its panel upright, or a shelf the icons stand on
            BPopUpMenu* menu = new BPopUpMenu("dock_shelf_menu");
            for (int32 style = kShelfVertical; style <= kShelfHorizontal; ++style) {
                BMessage* choice = new BMessage('shlf');
                choice->AddInt32("style", style);
                BMenuItem* item = new BMenuItem(style == kShelfVertical ? "Vertical Shelf" : "Horizontal Shelf", choice);
                item->SetMarked(gDockShelf == style);
                menu->AddItem(item);
            }
            fDockShelfField = new BMenuField(BRect(150.0f, 880.0f, frame.Width() - 60.0f, 905.0f), "dock_shelf_field",
                nullptr, menu);
            fDockShelfField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fDockShelfField);
            AddChild(new PillMenuFieldOverlay(fDockShelfField));
        }

        // The [?] marks (their explanations show as tool tips)
        BFont plain12(be_plain_font);
        plain12.SetSize(12.0f);
        AddChild(new HelpMark(BPoint(62.0f + plain12.StringWidth("Rounded Edges") + 6.0f, 222.0f),
            "Round corners on the popups the dock opens (the title list, the tray and other menus) and on its small tiles\n"
            "(the CPU graph, the workspace switcher, the clock). Off, they are square."));
        AddChild(new HelpMark(BPoint(256.0f + plain12.StringWidth("Use System Colors") + 6.0f, 268.0f),
            "The drawer takes the colors of Haiku's Appearance preferences\n(the menu background and the menu selection) in place of "
            "Drawer Color."));
        AddChild(new HelpMark(BPoint(256.0f + plain12.StringWidth("Use System Colors") + 6.0f, 304.0f),
            "The dock's menus take the colors of Haiku's Appearance preferences\n(the menu background and the menu selection) in "
            "place of Selector/Deskbar Color."));
        AddChild(new HelpMark(BPoint(102.0f + plain12.StringWidth("Selector/Deskbar Follow Current Wallpaper") + 6.0f, 340.0f),
            "The selector takes a colour from the wallpaper, one that stands out in it. With SnakeTracker, the Deskbar\n"
            "takes the wallpaper behind it, softly blurred, while hDesktop runs. A wallpaper nearly without colour\n"
            "leaves Selector/Deskbar Color."));
        AddChild(new HelpMark(BPoint(102.0f + plain12.StringWidth("Dock Background Follows Current Wallpaper") + 6.0f, 364.0f),
            "The dock's panel takes the wallpaper behind it, softly blurred, in place of the color of Haiku's\n"
            "Appearance settings. The Dock Transparency slider still sets how solid it is."));
        AddChild(new HelpMark(BPoint(102.0f + plain12.StringWidth("Drawer Color Follows Current Wallpaper") + 6.0f, 388.0f),
            "The drawer's panel and its lit rows take a colour from the wallpaper, one that stands out in it. A wallpaper\n"
            "nearly without colour leaves Drawer Color."));

        // Row 6: Window Preview Thumbnails
        BRect thumbnailsCheckboxRect(35.0f, 637.0f, 55.0f, 653.0f);
        fThumbnailsCheckbox = new BCheckBox(thumbnailsCheckboxRect, "thumbnails_cb", nullptr,
            new BMessage(MSG_THUMBNAILS_TOGGLED));
        fThumbnailsCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fThumbnailsCheckbox->SetValue(fShowWindowThumbnails ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fThumbnailsCheckbox);

        // Row 7: Advanced Thumbnail Settings -- reveals the FPS slider below
        // for testing. Only meaningful, and only shown, while the thumbnails
        // feature itself (Row 6 above) is enabled. Reserves its row either
        // way (like every other conditional row here) so nothing below has
        // to reflow when it's toggled.
        BRect advancedCheckboxRect(35.0f, 745.0f, 55.0f, 761.0f);
        fAdvancedCheckbox = new BCheckBox(advancedCheckboxRect, "advanced_cb", nullptr,
            new BMessage(MSG_ADVANCED_TOGGLED));
        fAdvancedCheckbox->SetViewColor(rgb_color{24, 24, 28, 255});
        fAdvancedCheckbox->SetValue(fShowAdvancedOptions ? B_CONTROL_ON : B_CONTROL_OFF);
        AddChild(fAdvancedCheckbox);
        if (!fShowWindowThumbnails) {
            fAdvancedCheckbox->Hide();
        }

        // Row 7b: Thumbnail Preview FPS Slider -- only meaningful, and only
        // shown, while both Row 6 and Row 7 above are checked. Reserves its
        // row regardless, same as every other conditional row here.
        BRect thumbnailFpsSliderRect(35.0f, 765.0f, frame.Width() - 35.0f, 809.0f);
        BString thumbnailFpsLabel;
        thumbnailFpsLabel << "Thumbnail Preview FPS: " << fThumbnailCaptureFps;
        fThumbnailFpsSlider = new CompactSlider(thumbnailFpsSliderRect, "thumbnail_fps_slider", thumbnailFpsLabel.String(),
            new BMessage(MSG_THUMBNAIL_FPS_SLIDER_CHANGED), 1, 30);
        fThumbnailFpsSlider->SetHighColor(rgb_color{220, 225, 235, 255});
        // 30fps top end (was 20) -- the direct-framebuffer tile reads (see
        // "DIRECT FRAMEBUFFER ACCELERATION" above) are fast enough on
        // verified hardware to make that worth offering; unverified hardware
        // still just uses the plain BScreen path underneath, same as always.
        fThumbnailFpsSlider->SetLimitLabels("1 fps", "30 fps");
        fThumbnailFpsSlider->SetValue(fThumbnailCaptureFps);
        AddChild(fThumbnailFpsSlider);
        // No redundant Show() here (unlike this codebase's other, always-
        // visible sliders) -- BView::Show()/Hide() use a signed nesting
        // counter (fShowLevel) that starts at 0 (visible); an extra Show()
        // on an already-visible view drives it to -1, and a single later
        // Hide() then only cancels that back to 0 (still "visible" --
        // BView::IsHidden() is fShowLevel > 0) instead of actually hiding
        // it. That was exactly why toggling Advanced off, or re-enabling
        // Thumbnails, could leave this slider stuck showing (or stuck
        // hidden) regardless of the checkboxes' own state.
        if (!fShowWindowThumbnails || !fShowAdvancedOptions) {
            fThumbnailFpsSlider->Hide();
        }

        // Row 7c: Thumbnail Size Slider -- shown whenever the thumbnails
        // themselves are enabled (no Advanced needed). Same reserved-row and
        // IsHidden()-guarded Show()/Hide() convention as the FPS slider above.
        BRect thumbnailSizeSliderRect(35.0f, 673.0f, frame.Width() - 35.0f, 717.0f);
        BString thumbnailSizeLabel;
        thumbnailSizeLabel << "Thumbnail Size: " << fThumbnailSize << " px";
        fThumbnailSizeSlider = new CompactSlider(thumbnailSizeSliderRect, "thumbnail_size_slider", thumbnailSizeLabel.String(),
            new BMessage(MSG_THUMBNAIL_SIZE_SLIDER_CHANGED), 120, 360);
        fThumbnailSizeSlider->SetHighColor(rgb_color{220, 225, 235, 255});
        fThumbnailSizeSlider->SetLimitLabels("Small", "Large");
        fThumbnailSizeSlider->SetValue(fThumbnailSize);
        AddChild(fThumbnailSizeSlider);
        if (!fShowWindowThumbnails) {
            fThumbnailSizeSlider->Hide();
        }

        // Which windows get a thumbnail: minimized, restored, both (label drawn manually in Draw())
        {
            BPopUpMenu* modePopup = new BPopUpMenu("Thumbnails");
            static const char* const kModeNames[] = { "Minimized", "Restored", "Both" };
            for (int32 mode = 0; mode < 3; ++mode) {
                BMessage* modeMessage = new BMessage(MSG_THUMBNAIL_MODE_CHANGED);
                modeMessage->AddInt32("mode", mode);
                BMenuItem* modeItem = new BMenuItem(kModeNames[mode], modeMessage);
                modeItem->SetMarked(gThumbnailMode == mode);
                modePopup->AddItem(modeItem);
            }
            BRect modeRect(280.0f, 719.0f, frame.Width() - 35.0f, 743.0f);
            fThumbnailModeField = new BMenuField(modeRect, "thumbnail_mode_field", nullptr, modePopup);
            fThumbnailModeField->SetViewColor(B_TRANSPARENT_COLOR);
            AddChild(fThumbnailModeField);
            AddChild(new PillMenuFieldOverlay(fThumbnailModeField));
            if (!fShowWindowThumbnails) fThumbnailModeField->Hide();
        }

        // Row 8: Dock Location Dropdown
        BPopUpMenu* dockLocationPopup = new BPopUpMenu("Dock Location");

        BMenuItem* dockTopItem = new BMenuItem("Top", new BMessage(MSG_DOCKLOCATION_TOP_TOGGLED));
        dockTopItem->SetMarked(gDockLocation == kDockLocationTop);
        dockLocationPopup->AddItem(dockTopItem);

        BMenuItem* dockBottomItem = new BMenuItem("Bottom", new BMessage(MSG_DOCKLOCATION_BOTTOM_TOGGLED));
        dockBottomItem->SetMarked(gDockLocation == kDockLocationBottom);
        dockLocationPopup->AddItem(dockBottomItem);

        // Dock Location Dropdown (Label drawn manually in Draw())
        BRect dockLocationMenuRect(145.0f, 330.0f, frame.Width() - 35.0f, 355.0f);
        fDockLocationMenuField = new BMenuField(dockLocationMenuRect, "dock_location_menu_field", nullptr, dockLocationPopup);
        fDockLocationMenuField->SetViewColor(B_TRANSPARENT_COLOR);
        AddChild(fDockLocationMenuField);
        AddChild(new PillMenuFieldOverlay(fDockLocationMenuField));

        // Open App Effects Dropdown Menu
        BPopUpMenu* effectsPopup = new BPopUpMenu("Open Effects");
        bool openNone = !fEffectBounceEnabled && !fEffectSpinEnabled && !fEffectIllusionEnabled && !fEffectWobbleEnabled && !fEffectExplodeEnabled && !fEffectMeltEnabled && !fEffectTornadoEnabled && !fEffectBubblesEnabled;

        BMenuItem* openNoneItem = new BMenuItem("No Effects", new BMessage(MSG_EFFECT_OPEN_NONE_TOGGLED));
        openNoneItem->SetMarked(openNone);
        effectsPopup->AddItem(openNoneItem);

        BMenuItem* bounceItem = new BMenuItem("Bounce", new BMessage(MSG_EFFECT_BOUNCE_TOGGLED));
        bounceItem->SetMarked(fEffectBounceEnabled);
        effectsPopup->AddItem(bounceItem);

        BMenuItem* spinItem = new BMenuItem("Spin", new BMessage(MSG_EFFECT_SPIN_TOGGLED));
        spinItem->SetMarked(fEffectSpinEnabled);
        effectsPopup->AddItem(spinItem);

        BMenuItem* illusionItem = new BMenuItem("Illusion", new BMessage(MSG_EFFECT_ILLUSION_TOGGLED));
        illusionItem->SetMarked(fEffectIllusionEnabled);
        effectsPopup->AddItem(illusionItem);

        BMenuItem* wobbleItem = new BMenuItem("Wobble", new BMessage(MSG_EFFECT_WOBBLE_TOGGLED));
        wobbleItem->SetMarked(fEffectWobbleEnabled);
        effectsPopup->AddItem(wobbleItem);

        BMenuItem* explodeItem = new BMenuItem("Implode", new BMessage(MSG_EFFECT_EXPLODE_TOGGLED));   // (Explode, backwards)
        explodeItem->SetMarked(fEffectExplodeEnabled);
        effectsPopup->AddItem(explodeItem);

        BMenuItem* meltItem = new BMenuItem("Melt", new BMessage(MSG_EFFECT_MELT_TOGGLED));
        meltItem->SetMarked(fEffectMeltEnabled);
        effectsPopup->AddItem(meltItem);

        BMenuItem* tornadoItem = new BMenuItem("Tornado", new BMessage(MSG_EFFECT_TORNADO_TOGGLED));
        tornadoItem->SetMarked(fEffectTornadoEnabled);
        effectsPopup->AddItem(tornadoItem);

        BMenuItem* bubblesItem = new BMenuItem("Bubbles", new BMessage(MSG_EFFECT_BUBBLES_TOGGLED));
        bubblesItem->SetMarked(fEffectBubblesEnabled);
        effectsPopup->AddItem(bubblesItem);

		// Open App Effects Dropdown (Label drawn manually in Draw())
        BRect effectsMenuRect(145.0f, 362.0f, frame.Width() - 35.0f, 387.0f);
        fEffectsMenuField = new BMenuField(effectsMenuRect, "effects_menu_field", nullptr, effectsPopup);
        fEffectsMenuField->SetViewColor(B_TRANSPARENT_COLOR);
        AddChild(fEffectsMenuField);
        AddChild(new PillMenuFieldOverlay(fEffectsMenuField));

        // Close App Effects Dropdown Menu
        BPopUpMenu* closeEffectsPopup = new BPopUpMenu("Close Effects");
        bool closeNone = !fEffectCloseBounceEnabled && !fEffectCloseSpinEnabled && !fEffectCloseIllusionEnabled && !fEffectCloseWobbleEnabled && !fEffectCloseExplodeEnabled && !fEffectCloseMeltEnabled;

        BMenuItem* closeNoneItem = new BMenuItem("No Effects", new BMessage(MSG_EFFECT_CLOSE_NONE_TOGGLED));
        closeNoneItem->SetMarked(closeNone);
        closeEffectsPopup->AddItem(closeNoneItem);

        BMenuItem* closeBounceItem = new BMenuItem("Bounce", new BMessage(MSG_EFFECT_CLOSE_BOUNCE_TOGGLED));
        closeBounceItem->SetMarked(fEffectCloseBounceEnabled);
        closeEffectsPopup->AddItem(closeBounceItem);

        BMenuItem* closeSpinItem = new BMenuItem("Spin", new BMessage(MSG_EFFECT_CLOSE_SPIN_TOGGLED));
        closeSpinItem->SetMarked(fEffectCloseSpinEnabled);
        closeEffectsPopup->AddItem(closeSpinItem);

        BMenuItem* closeIllusionItem = new BMenuItem("Illusion", new BMessage(MSG_EFFECT_CLOSE_ILLUSION_TOGGLED));
        closeIllusionItem->SetMarked(fEffectCloseIllusionEnabled);
        closeEffectsPopup->AddItem(closeIllusionItem);

        BMenuItem* closeWobbleItem = new BMenuItem("Wobble", new BMessage(MSG_EFFECT_CLOSE_WOBBLE_TOGGLED));
        closeWobbleItem->SetMarked(fEffectCloseWobbleEnabled);
        closeEffectsPopup->AddItem(closeWobbleItem);

        BMenuItem* closeExplodeItem = new BMenuItem("Explode", new BMessage(MSG_EFFECT_CLOSE_EXPLODE_TOGGLED));
        closeExplodeItem->SetMarked(fEffectCloseExplodeEnabled);
        closeEffectsPopup->AddItem(closeExplodeItem);

        BMenuItem* closeMeltItem = new BMenuItem("Melt", new BMessage(MSG_EFFECT_CLOSE_MELT_TOGGLED));
        closeMeltItem->SetMarked(fEffectCloseMeltEnabled);
        closeEffectsPopup->AddItem(closeMeltItem);

        BMenuItem* closeTornadoItem = new BMenuItem("Tornado", new BMessage(MSG_EFFECT_CLOSE_TORNADO_TOGGLED));
        closeTornadoItem->SetMarked(fEffectCloseTornadoEnabled);
        closeEffectsPopup->AddItem(closeTornadoItem);

        BMenuItem* closeBubblesItem = new BMenuItem("Bubbles", new BMessage(MSG_EFFECT_CLOSE_BUBBLES_TOGGLED));
        closeBubblesItem->SetMarked(fEffectCloseBubblesEnabled);
        closeEffectsPopup->AddItem(closeBubblesItem);

		// Close App Effects Dropdown (Label drawn manually in Draw())
        BRect closeEffectsMenuRect(145.0f, 395.0f, frame.Width() - 35.0f, 420.0f);
        fCloseEffectsMenuField = new BMenuField(closeEffectsMenuRect, "close_effects_menu_field", nullptr, closeEffectsPopup);
        fCloseEffectsMenuField->SetViewColor(B_TRANSPARENT_COLOR);
        AddChild(fCloseEffectsMenuField);
        fCloseEffectsMenuField->Show();
        AddChild(new PillMenuFieldOverlay(fCloseEffectsMenuField));

		// Effect Speed Slider Row
        BRect speedSliderRect(35.0f, 428.0f, frame.Width() - 35.0f, 472.0f);
        fEffectSpeedSlider = new CompactSlider(speedSliderRect, "speed_slider", "Effect Speed",
            new BMessage(MSG_EFFECT_SPEED_SLIDER_CHANGED), 200, 1500);
        fEffectSpeedSlider->SetHighColor(rgb_color{220, 225, 235, 255});
        fEffectSpeedSlider->SetLimitLabels("Fast", "Slow");
        fEffectSpeedSlider->SetValue(static_cast<int32>(fSpinDurationMs));
        AddChild(fEffectSpeedSlider);
        fEffectSpeedSlider->Show();

        // Transparency Slider Row (Shifted down)
        BRect sliderRect(35.0f, 478.0f, frame.Width() - 35.0f, 522.0f);
        fAlphaSlider = new CompactSlider(sliderRect, "alpha_slider", "Dock Transparency",
            new BMessage(MSG_ALPHA_SLIDER_CHANGED), 0, 100);
        fAlphaSlider->SetHighColor(rgb_color{220, 225, 235, 255});
        fAlphaSlider->SetLimitLabels("Transparent", "Opaque");
        fAlphaSlider->SetValue(static_cast<int32>(fDockAlpha * 100.0f));
        AddChild(fAlphaSlider);
        fAlphaSlider->Show();

        // Icon Size Slider Row (Shifted down)
        BRect sizeSliderRect(35.0f, 528.0f, frame.Width() - 35.0f, 572.0f);
        fIconSizeSlider = new CompactSlider(sizeSliderRect, "size_slider", "Icon Size",
            new BMessage(MSG_ICON_SIZE_CHANGED), 32, 72);
        fIconSizeSlider->SetHighColor(rgb_color{220, 225, 235, 255});
        fIconSizeSlider->SetLimitLabels("Small", "Large");
        fIconSizeSlider->SetValue(static_cast<int32>(fIconSizeSetting));
        AddChild(fIconSizeSlider);
        fIconSizeSlider->Show();

        // Icon Zoom Size Slider Row -- peak hover magnification, in percent
        // (100 = no zoom, 180 = the original fixed zoom).
        BRect zoomSliderRect(35.0f, 578.0f, frame.Width() - 35.0f, 622.0f);
        fIconZoomSlider = new CompactSlider(zoomSliderRect, "zoom_slider", "Icon Zoom Size",
            new BMessage(MSG_ICON_ZOOM_CHANGED), 100, 250);
        fIconZoomSlider->SetHighColor(rgb_color{220, 225, 235, 255});
        fIconZoomSlider->SetLimitLabels("None", "Large");
        fIconZoomSlider->SetValue(static_cast<int32>(std::lround(fIconZoom * 100.0f)));
        AddChild(fIconZoomSlider);

        // The size of the system tray's items, in percent of the normal size.
        fTraySizeSlider = new CompactSlider(BRect(35.0f, 628.0f, frame.Width() - 35.0f, 672.0f), "tray_size_slider",
            "System Tray Icon Size", new BMessage(MSG_TRAY_SIZE_CHANGED), kTrayIconPercentMin, kTrayIconPercentMax);
        fTraySizeSlider->SetHighColor(rgb_color{220, 225, 235, 255});
        fTraySizeSlider->SetLimitLabels("Normal", "Large");
        fTraySizeSlider->SetValue(gTrayIconPercent);
        AddChild(fTraySizeSlider);

        BuildTabs(frame);
    }

    // The rows of the Look tab's colours: without SnakeTracker there is no Selector/Deskbar to colour, so its two rows are not
    // shown and the others close up.
    struct LookRows { float navWp, dockWp, drawerWp, drawerBtn, selBtn; };
    LookRows LookLayout() const {
        if (fIconThemeShown) return LookRows{ 146.0f, 170.0f, 194.0f, 224.0f, 260.0f };
        return LookRows{ 0.0f, 148.0f, 172.0f, 202.0f, 0.0f };
    }
    void ApplyLookLayout() {
        const LookRows r = LookLayout();
        const bool snake = fIconThemeShown;
        BFont plain12(be_plain_font);
        plain12.SetSize(12.0f);
        auto at = [](BView* v, float y) { if (v != nullptr) v->MoveTo(v->Frame().left, y); };
        at(fNavWallpaperCheckbox, r.navWp);
        at(fDockWallpaperCheckbox, r.dockWp);
        at(fDrawerWallpaperCheckbox, r.drawerWp);
        at(fDrawerColorButton, r.drawerBtn);
        at(fDrawerSystemColorsCheckbox, r.drawerBtn + 4.0f);
        at(fDrawerTransparencySlider, r.drawerBtn - 14.0f);
        at(fSelectorColorButton, r.selBtn);
        at(fNavSystemColorsCheckbox, r.selBtn + 4.0f);
        auto mark = [&](int i, BView*, float x, float y) {
            if (fLookMark[i] != nullptr) fLookMark[i]->MoveTo(x - 20.0f, y);
        };
        mark(0, nullptr, 62.0f + plain12.StringWidth("Rounded Edges") + 6.0f, 122.0f);
        mark(1, nullptr, 266.0f + plain12.StringWidth("Use System Colors") + 6.0f, r.drawerBtn + 4.0f);
        mark(2, nullptr, 266.0f + plain12.StringWidth("Use System Colors") + 6.0f, r.selBtn + 4.0f);
        mark(3, nullptr, 62.0f + plain12.StringWidth("Selector/Deskbar Follow Current Wallpaper") + 6.0f, r.navWp);
        mark(4, nullptr, 62.0f + plain12.StringWidth("Dock Background Follows Current Wallpaper") + 6.0f, r.dockWp);
        mark(5, nullptr, 62.0f + plain12.StringWidth("Drawer Color Follows Current Wallpaper") + 6.0f, r.drawerWp);
        if (fLookSnakeApplied == (snake ? 1 : 0)) return;     // (IsHidden() is true for all of them while the tab is not shown)
        fLookSnakeApplied = snake ? 1 : 0;
        for (BView* v : { (BView*)fNavWallpaperCheckbox, (BView*)fSelectorColorButton, (BView*)fNavSystemColorsCheckbox,
                (BView*)fLookMark[2], (BView*)fLookMark[3] }) {
            if (v == nullptr) continue;
            if (snake) v->Show();
            else v->Hide();
        }
    }

    // Moves every control into the pane of its tab, at its place there (a pane starts under the tab bar). The labels are drawn
    // by Draw() at the same places (the constants there). The panes are what is hidden and shown when the tab changes, so the
    // controls keep their own Show()/Hide() for what the settings need (the thumbnail sliders).
    void BuildTabs(BRect frame) {
        const float w = frame.Width();
        for (int t = 0; t < kConfigTabCount; ++t) {
            fPane[t] = new ConfigPane(BRect(20.0f, kConfigPaneTop, w - 20.0f, kConfigPaneTop + kConfigPaneHeight),
                [this, t](BView* pane) { DrawPaneLabels(pane, t); });
            AddChild(fPane[t]);
        }
        auto put = [this](BView* v, int tab, float x, float y) {
            if (v == nullptr) return;
            RemoveChild(v);
            v->MoveTo(x - 20.0f, y);       // (the pane starts 20 px in from the window's edge)
            fPane[tab]->AddChild(v);
        };
        // a dropdown: the field, then its overlay (on top of it)
        auto putField = [this, &put](BMenuField* field, int tab, float x, float y) {
            BView* overlay = nullptr;
            for (int32 i = 0; i < CountChildren(); ++i) {
                PillMenuFieldOverlay* candidate = dynamic_cast<PillMenuFieldOverlay*>(ChildAt(i));
                if (candidate != nullptr && candidate->Frame() == field->Frame()) { overlay = candidate; break; }
            }
            put(field, tab, x, y);
            put(overlay, tab, x, y);
        };
        const float right = w - 35.0f;
        (void)right;

        // Dock
        put(fAutoHideCheckbox, 0, 35.0f, 14.0f);
        put(fAutoRaiseCheckbox, 0, 290.0f, 14.0f);
        put(fMaxClearCheckbox, 0, 290.0f, 38.0f);
        put(fTextOverlaysCheckbox, 0, 35.0f, 38.0f);
        put(fTextOverlaysSDLCheckbox, 0, 35.0f, 58.0f);
        put(fStartAutoCheckbox, 0, 35.0f, 62.0f);
        putField(fDockLocationMenuField, 0, 145.0f, 88.0f);
        put(fAlphaSlider, 0, 35.0f, 122.0f);
        put(fIconSizeSlider, 0, 35.0f, 172.0f);
        put(fIconZoomSlider, 0, 35.0f, 222.0f);
        // Widgets
        put(fSystemTrayCheckbox, 1, 35.0f, 14.0f);
        put(fAppCpuCheckbox, 1, 290.0f, 14.0f);
        // a widget and, beside it, the choice that goes with it
        put(fVolumeCheckbox, 1, 35.0f, 48.0f);
        putField(fVolumeStyleField, 1, 300.0f, 43.0f);
        put(fCpuGraphCheckbox, 1, 35.0f, 82.0f);
        putField(fCpuMonitorField, 1, 300.0f, 77.0f);
        put(fWorkspaceSwitcherCheckbox, 1, 35.0f, 116.0f);
        putField(fWorkspaceStyleField, 1, 300.0f, 111.0f);
        put(fEyeballsCheckbox, 1, 35.0f, 150.0f);
        putField(fEyeballsPlaceField, 1, 300.0f, 145.0f);
        put(fClockCheckbox, 1, 35.0f, 184.0f);
        putField(fClockStyleField, 1, 300.0f, 179.0f);
        put(fTraySizeSlider, 1, 35.0f, 218.0f);
        // Look
        // (from the top: the icon theme, the four icons of one's own, edges and dock style, the wallpaper, the colors)
        putField(fIconThemeField, 2, 180.0f, 9.0f);
        put(fIconThemeHelp, 2, 150.0f, 14.0f);
        put(fGetThemesButton, 2, 394.0f, 10.0f);
        // (two to a row: the leaf and Tracker, then the Trash's two under them)
        for (int which = 0; which < kDockIconCount; ++which) {
            const float x = (which % 2) * 248.0f, y = 46.0f + (which / 2) * 34.0f;
            put(fIconChooseButton[which], 2, 70.0f + x, y);
            put(fIconDefaultButton[which], 2, 198.0f + x, y);
        }
        put(fRoundedEdgesCheckbox, 2, 35.0f, 122.0f);
        putField(fDockShelfField, 2, 360.0f, 117.0f);
        {   // the marks, in the order they were made (the places are set by ApplyLookLayout)
            std::vector<HelpMark*> marks;
            for (int32 i = 0; i < CountChildren(); ++i)
                if (HelpMark* mark = dynamic_cast<HelpMark*>(ChildAt(i))) marks.push_back(mark);
            for (size_t i = 0; i < marks.size() && i < 6; ++i) {
                fLookMark[i] = marks[i];
                put(marks[i], 2, 0.0f, 0.0f);
            }
        }
        put(fNavWallpaperCheckbox, 2, 35.0f, 0.0f);
        put(fDockWallpaperCheckbox, 2, 35.0f, 0.0f);
        put(fDrawerWallpaperCheckbox, 2, 35.0f, 0.0f);
        put(fDrawerColorButton, 2, 76.0f, 0.0f);
        put(fDrawerSystemColorsCheckbox, 2, 240.0f, 0.0f);
        put(fDrawerTransparencySlider, 2, 395.0f, 0.0f);
        put(fSelectorColorButton, 2, 76.0f, 0.0f);
        put(fNavSystemColorsCheckbox, 2, 240.0f, 0.0f);
        ApplyLookLayout();
        // Effects
        putField(fEffectsMenuField, 3, 145.0f, 12.0f);
        putField(fCloseEffectsMenuField, 3, 145.0f, 45.0f);
        put(fEffectSpeedSlider, 3, 35.0f, 80.0f);
        // Thumbnails
        put(fThumbnailsCheckbox, 4, 35.0f, 14.0f);
        put(fThumbnailSizeSlider, 4, 35.0f, 104.0f);
        putField(fThumbnailModeField, 4, 290.0f, 62.0f);
        put(fAdvancedCheckbox, 4, 35.0f, 162.0f);
        put(fThumbnailFpsSlider, 4, 35.0f, 184.0f);

        // Themes
        putField(fThemeField, 5, 145.0f, 12.0f);
        put(fThemeHelp, 5, 96.0f, 16.0f);
        put(fHideDeskbarCheckbox, 5, 342.0f, 16.0f);
        putField(fMediaField, 5, 145.0f, 48.0f);
        for (int i = 0; i < kWidgetCount; ++i)
            put(fThemeWidgetCheckbox[i], 5, i % 2 == 0 ? 145.0f : 342.0f, 51.0f + (i / 2) * 24.0f);
        for (int which = 0; which < 2; ++which)
            put(fThemeWallpaperCheckbox[which], 5, 145.0f, 171.0f + which * 24.0f);
        putField(fThemeStyleField[0], 5, 312.0f, 46.0f);
        putField(fThemeStyleField[1], 5, 312.0f, 78.0f);
        putField(fWorldViewField, 5, 145.0f, 134.0f);
        ShowQnxOptions(gTheme);

        for (int t = 1; t < kConfigTabCount; ++t) fPane[t]->Hide();
    }

    // The labels of a tab, drawn on its pane at the places of its controls (see BuildTabs(); x as in the window, 20 px from the pane's
    // own left edge).
    void DrawPaneLabels(BView* v, int tab) {
        v->SetFont(be_plain_font);
        v->SetFontSize(12.0f);
        v->SetHighColor(rgb_color{220, 225, 235, 255});
        const float dx = -20.0f;
        auto text = [&](const char* label, float x, float y) { v->DrawString(label, BPoint(x + dx, y)); };
        switch (tab) {
            case 0:
                text("Enable Auto-Hide", 62.0f, 26.0f);
                text("Enable Auto-Raise", 317.0f, 26.0f);
                text("Title Overlays: Haiku Mode", 62.0f, 50.0f);
                text("Maximize Up to the Dock", 317.0f, 50.0f);
                text("Start Automatically", 62.0f, 74.0f);
                text("Dock Location:", 35.0f, 106.0f);
                break;
            case 1:
                text("Enable System Tray", 62.0f, 26.0f);
                text("App CPU Overlays", 317.0f, 26.0f);
                text("Show Volume", 62.0f, 60.0f);
                text("Volume:", 183.0f, 60.0f);
                text("Show CPU Graph", 62.0f, 94.0f);
                text("CPU Monitor:", 183.0f, 94.0f);
                text("Show Workspaces", 62.0f, 128.0f);
                text("Workspace Switcher:", 183.0f, 128.0f);
                text("Show Eyeballs", 62.0f, 162.0f);
                text("Eyeballs Location:", 183.0f, 162.0f);
                text("Show Clock", 62.0f, 196.0f);
                text("Clock:", 183.0f, 196.0f);
                break;
            case 2: {
                text("Rounded Edges", 62.0f, 134.0f);
                text("Dock Style:", 280.0f, 134.0f);
                if (!fIconThemeShown) {   // (no icon theme without SnakeTracker: HVIF icons stay sharp in the stock Tracker)
                    text("Without SnakeTracker, choose HVIF icons for the Leaf, Tracker", 30.0f, 18.0f);
                    text("and Trash icons below. They stay sharp at every size.", 30.0f, 34.0f);
                }
                if (fIconThemeShown)
                if (BBitmap* appearance = AppearanceIconBitmap()) {   // beside "Icon Theme:"
                    v->SetDrawingMode(B_OP_ALPHA);
                    v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
                    v->DrawBitmap(appearance, BRect(30.0f + dx, 6.0f, 61.0f + dx, 37.0f));
                    v->SetDrawingMode(B_OP_OVER);
                }
                // the two colours in use, beside their buttons (they follow a colour as it is chosen)
                const rgb_color rim = rgb_color{110, 115, 130, 255};
                const LookRows rows = LookLayout();
                BRect drawerSwatch(30.0f + dx, rows.drawerBtn - 2.0f, 62.0f + dx, rows.drawerBtn + 26.0f),
                    selectorSwatch(30.0f + dx, rows.selBtn - 2.0f, 62.0f + dx, rows.selBtn + 26.0f);
                v->SetDrawingMode(B_OP_COPY);
                v->SetHighColor(DrawerFill());
                v->FillRoundRect(drawerSwatch, 5.0f, 5.0f);
                v->SetHighColor(rim);
                v->StrokeRoundRect(drawerSwatch, 5.0f, 5.0f);
                if (fIconThemeShown) {
                    v->SetHighColor(NavAccentColor());
                    v->FillRoundRect(selectorSwatch, 5.0f, 5.0f);
                    v->SetHighColor(rim);
                    v->StrokeRoundRect(selectorSwatch, 5.0f, 5.0f);
                }
                v->SetHighColor(rgb_color{220, 225, 235, 255});
                text("Use System Colors", 266.0f, rows.drawerBtn + 16.0f);
                if (fIconThemeShown) {
                    text("Use System Colors", 266.0f, rows.selBtn + 16.0f);
                    text("Selector/Deskbar Follow Current Wallpaper", 62.0f, rows.navWp + 12.0f);
                }
                text("Dock Background Follows Current Wallpaper", 62.0f, rows.dockWp + 12.0f);
                text("Drawer Color Follows Current Wallpaper", 62.0f, rows.drawerWp + 12.0f);
                if (fIconThemeShown) text("Icon Theme:", 70.0f, 26.0f);
                for (int which = 0; which < kDockIconCount; ++which) {   // the icons, as they are now
                    BBitmap* icon = DockIconBitmap(which, 32);
                    if (icon == nullptr) continue;
                    v->SetDrawingMode(B_OP_ALPHA);
                    v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
                    const float top = 44.0f + (which / 2) * 34.0f, left = 30.0f + (which % 2) * 248.0f;
                    v->DrawBitmap(icon, BRect(left + dx, top, left + 31.0f + dx, top + 31.0f));
                    delete icon;
                }
                break;
            }
            case 5:
                text("Theme:", 35.0f, 29.0f);
                text("Hide the Deskbar", 369.0f, 29.0f);
                if (IsQnxTheme(gTheme)) {
                    text("CD Player app:", 35.0f, 65.0f);
                    text("World View:", 35.0f, 151.0f);
                }
                if (IsShellTheme(gTheme)) {
                    static const char* const names[kWidgetCount] = { "CPU Indicator", "Eyeballs", "Workspace Switcher",
                        "App CPU Overlays", "Title Overlays" };
                    text("Widgets:", 35.0f, IsQnxTheme(gTheme) ? 95.0f : 63.0f);
                    for (int i = 0; i < kWidgetCount; ++i) {
                        float x = 0, line = 0;
                        if (ThemeWidgetPlace(gTheme, i, x, line)) text(names[i], x + 27.0f, line);
                    }
                    if (IsXpTheme(gTheme) || IsElevenTheme(gTheme)) {
                        text("Wallpaper:", 35.0f, 183.0f);
                        text("Taskbar Background Follows Current Wallpaper", 172.0f, 183.0f);
                        text("Selector Follows Current Wallpaper", 172.0f, 207.0f);
                    }
                }
                break;
            case 3:
                text("Open App Effects:", 35.0f, 29.0f);
                text("Close App Effects:", 35.0f, 62.0f);
                break;
            case 4: {
                text("Enable Window Preview Thumbnails", 62.0f, 26.0f);
                BFont expFont(be_plain_font);
                expFont.SetSize(10.0f);
                expFont.SetFace(B_ITALIC_FACE);
                v->SetFont(&expFont);
                v->SetHighColor(rgb_color{140, 150, 170, 255});
                text("(Experimental) app_server compositing not required but some features are limited.", 62.0f, 40.0f);
                v->SetFont(be_plain_font);
                v->SetFontSize(12.0f);
                v->SetHighColor(rgb_color{220, 225, 235, 255});
                if (fShowWindowThumbnails) {
                    text("Show thumbnails only when windows are:", 38.0f, 79.0f);
                    text("Advanced Thumbnail Settings", 62.0f, 174.0f);
                }
                break;
            }
        }
    }

    void SetTab(int32 tab) {
        if (tab < 0 || tab >= kConfigTabCount || tab == fTab) return;
        fPane[fTab]->Hide();
        fTab = tab;
        if (fPane[fTab]->IsHidden()) fPane[fTab]->Show();
        Invalidate();
    }





    virtual void Draw(BRect updateRect) {
        float canvasWidth = Bounds().Width();
		float canvasHeight = Bounds().Height();

        // 1. Render Window Header Context Title
        SetFont(be_bold_font);
        SetFontSize(14.0f);
        SetHighColor(rgb_color{220, 225, 235, 255});

        BString headerStr("hDesktop settings");
        float titleWidth = StringWidth(headerStr.String());
        DrawString(headerStr.String(), BPoint((canvasWidth - titleWidth) / 2.0f, 25.0f));

        // 2. Draw Decorative Header Separator line
        SetHighColor(rgb_color{50, 52, 60, 255});
        StrokeLine(BPoint(15.0f, 35.0f), BPoint(canvasWidth - 15.0f, 35.0f));

        // Get live mouse position for interactive buttons
        BPoint cursorPoint;
        uint32 transitButtons;
        GetMouse(&cursorPoint, &transitButtons, false);
        SetDrawingMode(B_OP_ALPHA);

        // 3. The two buttons of the header, side by side: Shutdown hDesktop and About hdesktop
        {
            const BRect shutdownBtnRect = ConfigShutdownRect(canvasWidth);
            if (shutdownBtnRect.Contains(cursorPoint)) {
                SetHighColor(rgb_color{220, 60, 60, 45});
                FillRect(shutdownBtnRect);
                SetHighColor(rgb_color{255, 90, 90, 255});
            } else {
                SetHighColor(rgb_color{35, 36, 42, 255});
                FillRect(shutdownBtnRect);
                SetHighColor(rgb_color{210, 100, 100, 255});
            }
            StrokeRect(shutdownBtnRect);
            SetFont(be_bold_font);
            SetFontSize(12.0f);
            BString shutdownText("Shutdown hDesktop");
            DrawString(shutdownText.String(), BPoint(shutdownBtnRect.left + (shutdownBtnRect.Width() - StringWidth(shutdownText.String())) / 2.0f,
                shutdownBtnRect.top + 16.0f));

            const BRect aboutBtnRect = ConfigAboutRect(canvasWidth);
            if (aboutBtnRect.Contains(cursorPoint)) {
                SetHighColor(rgb_color{60, 90, 220, 45});
                FillRect(aboutBtnRect);
                SetHighColor(rgb_color{120, 150, 255, 255});
            } else {
                SetHighColor(rgb_color{35, 36, 42, 255});
                FillRect(aboutBtnRect);
                SetHighColor(rgb_color{90, 110, 210, 255});
            }
            StrokeRect(aboutBtnRect);
            BString aboutText("About hDesktop");
            DrawString(aboutText.String(), BPoint(aboutBtnRect.left + (aboutBtnRect.Width() - StringWidth(aboutText.String())) / 2.0f,
                aboutBtnRect.top + 16.0f));
        }

        // 4. The tab bar
        {
            SetFont(be_plain_font);
            SetFontSize(12.0f);
            font_height tabFh;
            GetFontHeight(&tabFh);
            for (int t = 0; t < kConfigTabCount; ++t) {
                const BRect tabRect = ConfigTabRect(t, canvasWidth);
                const bool selected = (t == fTab);
                SetDrawingMode(B_OP_COPY);
                SetHighColor(selected ? rgb_color{36, 30, 62, 255} : rgb_color{30, 31, 37, 255});
                FillRoundRect(tabRect, 4.0f, 4.0f);
                SetHighColor(selected ? rgb_color{145, 30, 252, 255} : rgb_color{60, 62, 72, 255});
                StrokeRoundRect(tabRect, 4.0f, 4.0f);
                SetHighColor(selected ? rgb_color{235, 225, 255, 255} : rgb_color{170, 176, 190, 255});
                const char* name = kConfigTabNames[t];
                DrawString(name, BPoint(floorf(tabRect.left + (tabRect.Width() - StringWidth(name)) / 2.0f),
                    floorf(tabRect.top + (tabRect.Height() + tabFh.ascent - tabFh.descent) / 2.0f)));
            }
            SetDrawingMode(B_OP_ALPHA);
        }

        // 5. The backing container of the controls
        SetHighColor(rgb_color{24, 24, 28, 255});
        BRect checkboxTrayRect(20.0f, kConfigTabBarBottom + 6.0f, canvasWidth - 20.0f, ConfigContentBottom());
        FillRoundRect(checkboxTrayRect, 4.0f, 4.0f);
        SetHighColor(rgb_color{48, 50, 58, 255});
        StrokeRoundRect(checkboxTrayRect, 4.0f, 4.0f);

        // Reset font back to plain for buttons/other elements
        SetFont(be_plain_font);
        SetFontSize(12.0f);

        // The buttons at the bottom margin
        {
            font_height fh;
            GetFontHeight(&fh);
            const BRect rects[3] = { ConfigBackupRect(canvasWidth, canvasHeight), ConfigCloseRect(canvasWidth, canvasHeight),
                ConfigRestoreRect(canvasWidth, canvasHeight) };
            const char* const names[3] = { "Back up settings" B_UTF8_ELLIPSIS, "Close", "Restore settings" B_UTF8_ELLIPSIS };
            for (int i = 0; i < 3; ++i) {
                const BRect& rect = rects[i];
                if (rect.Contains(cursorPoint)) {
                    SetHighColor(rgb_color{100, 120, 160, 45});
                    FillRect(rect);
                    SetHighColor(rgb_color{140, 175, 230, 255});
                } else {
                    SetHighColor(rgb_color{40, 42, 48, 255});
                    FillRect(rect);
                    SetHighColor(rgb_color{150, 160, 175, 255});
                }
                StrokeRect(rect);
                DrawString(names[i], BPoint(floorf(rect.left + (rect.Width() - StringWidth(names[i])) / 2.0f),
                    rect.top + (rect.Height() + fh.ascent - fh.descent) / 2.0f));
            }
        }
    }


    // Only the three buttons look different with the pointer over them (see Draw()), so only a change of which one it is over is
    // drawn, and only those buttons: repainting the whole window at every movement made it flash on a composited desktop.
    virtual void MouseMoved(BPoint point, uint32 transit, const BMessage* message) {
        const float w = Bounds().Width(), h = Bounds().Height();
        const BRect buttons[5] = {
            ConfigShutdownRect(w),                                                   // Shutdown hDesktop
            ConfigAboutRect(w),                                                      // About hdesktop
            ConfigCloseRect(w, h), ConfigBackupRect(w, h), ConfigRestoreRect(w, h)
        };
        int32 now = -1;
        if (transit != B_EXITED_VIEW && transit != B_OUTSIDE_VIEW)
            for (int32 i = 0; i < 5; ++i)
                if (buttons[i].Contains(point)) { now = i; break; }
        if (now == fHoverButton) return;
        if (fHoverButton >= 0) Invalidate(buttons[fHoverButton].InsetByCopy(-3.0f, -3.0f));
        if (now >= 0) Invalidate(buttons[now].InsetByCopy(-3.0f, -3.0f));
        fHoverButton = now;
    }

    // Grow/shrink the settings window to fit the preview controls now showing
    // (see ConfigContentBottom()). The bottom-anchored Close button and the
    // backing tray both follow Bounds(), so only the window needs resizing.
    void FitWindowToContent() {
        if (Window() == nullptr) return;
        float h = ConfigWindowHeight();
        if (Window()->Bounds().Height() != h) {
            Window()->ResizeTo(Window()->Bounds().Width(), h);
        }
        Invalidate(); // repaint the tray and Close button at their new spots
    }

	virtual void MouseDown(BPoint point) {
        float canvasWidth = Bounds().Width();
        float canvasHeight = Bounds().Height();

        BRect shutdownBtnRect = ConfigShutdownRect(canvasWidth);
        BRect aboutBtnRect = ConfigAboutRect(canvasWidth);
        const BRect closeBtnRect = ConfigCloseRect(canvasWidth, canvasHeight);

        if (ConfigBackupRect(canvasWidth, canvasHeight).Contains(point)) {
            ChooseBackupFile(true);
            return;
        }
        if (ConfigRestoreRect(canvasWidth, canvasHeight).Contains(point)) {
            ChooseBackupFile(false);
            return;
        }

        // a tab of the tab bar
        for (int t = 0; t < kConfigTabCount; ++t) {
            if (ConfigTabRect(t, canvasWidth).Contains(point)) {
                SetTab(t);
                return;
            }
        }

        // Check if Shutdown button was clicked
        if (shutdownBtnRect.Contains(point)) {
            if (be_app) {
                be_app->PostMessage(B_QUIT_REQUESTED);
            }
            return;
        }

        // Check if About button was clicked
        if (aboutBtnRect.Contains(point)) {
            if (Window()) {
                Window()->PostMessage('abou', this);
            }
            return;
        }

        // Check if Close button was clicked
        if (closeBtnRect.Contains(point)) {
            if (Window()) {
                Window()->Quit();
            }
            return;
        }

        BView::MouseDown(point);
    }




	virtual void AttachedToWindow() {
        BView::AttachedToWindow();
        fAutoHideCheckbox->SetTarget(this);
        fSystemTrayCheckbox->SetTarget(this);
        fAutoRaiseCheckbox->SetTarget(this);
        fMaxClearCheckbox->SetTarget(this);
        fGetThemesButton->SetTarget(this);
        fStartAutoCheckbox->SetTarget(this);
        fHideDeskbarCheckbox->SetTarget(this);
        for (BCheckBox* box : fThemeWidgetCheckbox) box->SetTarget(this);
        for (BCheckBox* box : fThemeWallpaperCheckbox) box->SetTarget(this);
        fThemeField->Menu()->SetTargetForItems(this);
        FillIconThemes();
        ShowIconThemeChoice();
        fMediaField->Menu()->SetTargetForItems(this);
        for (BMenuField* field : fThemeStyleField) field->Menu()->SetTargetForItems(this);
        fWorldViewField->Menu()->SetTargetForItems(this);
        fTextOverlaysCheckbox->SetTarget(this);
        fTextOverlaysSDLCheckbox->SetTarget(this);
        fThumbnailsCheckbox->SetTarget(this);
        fAdvancedCheckbox->SetTarget(this);
        fThumbnailFpsSlider->SetTarget(this);
        fThumbnailSizeSlider->SetTarget(this);
        fThumbnailModeField->Menu()->SetTargetForItems(this);
        fWorkspaceSwitcherCheckbox->SetTarget(this);
        fRoundedEdgesCheckbox->SetTarget(this);
        fSelectorColorButton->SetTarget(this);
        fDrawerColorButton->SetTarget(this);
        fNavSystemColorsCheckbox->SetTarget(this);
        fNavWallpaperCheckbox->SetTarget(this);
        fDockWallpaperCheckbox->SetTarget(this);
        fDrawerWallpaperCheckbox->SetTarget(this);
        fDockShelfField->Menu()->SetTargetForItems(this);
        fDrawerSystemColorsCheckbox->SetTarget(this);
        fDrawerTransparencySlider->SetTarget(this);
        fClockCheckbox->SetTarget(this);
        fVolumeCheckbox->SetTarget(this);
        fCpuGraphCheckbox->SetTarget(this);
        fEyeballsCheckbox->SetTarget(this);
        fEyeballsPlaceField->Menu()->SetTargetForItems(this);
        fCpuMonitorField->Menu()->SetTargetForItems(this);
        fWorkspaceStyleField->Menu()->SetTargetForItems(this);
        fClockStyleField->Menu()->SetTargetForItems(this);
        fVolumeStyleField->Menu()->SetTargetForItems(this);
        fAppCpuCheckbox->SetTarget(this);
        gConfigViewMessenger = BMessenger(this);
        fDockLocationMenuField->Menu()->SetTargetForItems(this);
        fEffectsMenuField->Menu()->SetTargetForItems(this);
        fCloseEffectsMenuField->Menu()->SetTargetForItems(this);
        fEffectSpeedSlider->SetTarget(this);
        fAlphaSlider->SetTarget(this);
        fIconSizeSlider->SetTarget(this);
        fIconZoomSlider->SetTarget(this);
        fTraySizeSlider->SetTarget(this);
        for (int which = 0; which < kDockIconCount; ++which) {
            fIconChooseButton[which]->SetTarget(this);
            fIconDefaultButton[which]->SetTarget(this);
        }
    }

    // Tornado and Bubbles: switched off when another effect is chosen
    void SwitchOffNewEffects(bool closing) {
        (closing ? fEffectCloseTornadoEnabled : fEffectTornadoEnabled) = false;
        (closing ? fEffectCloseBubblesEnabled : fEffectBubblesEnabled) = false;
        BMenu* menu = (closing ? fCloseEffectsMenuField : fEffectsMenuField)->Menu();
        const uint32 own[2] = { closing ? MSG_EFFECT_CLOSE_TORNADO_TOGGLED : MSG_EFFECT_TORNADO_TOGGLED,
            closing ? MSG_EFFECT_CLOSE_BUBBLES_TOGGLED : MSG_EFFECT_BUBBLES_TOGGLED };
        for (const uint32 what : own)
            if (BMenuItem* item = menu->FindItem(what)) item->SetMarked(false);
    }

    // Tornado or Bubbles chosen (or, chosen again, switched off): the only effect of its menu that is on
    void ChooseNewEffect(bool closing, bool& chosen, uint32 what) {
        const bool on = !chosen;
        if (closing) {
            fEffectCloseBounceEnabled = fEffectCloseSpinEnabled = fEffectCloseIllusionEnabled = fEffectCloseWobbleEnabled
                = fEffectCloseExplodeEnabled = fEffectCloseMeltEnabled = fEffectCloseTornadoEnabled = fEffectCloseBubblesEnabled = false;
        } else {
            fEffectBounceEnabled = fEffectSpinEnabled = fEffectIllusionEnabled = fEffectWobbleEnabled = fEffectExplodeEnabled
                = fEffectMeltEnabled = fEffectTornadoEnabled = fEffectBubblesEnabled = false;
        }
        chosen = on;
        BMenu* menu = (closing ? fCloseEffectsMenuField : fEffectsMenuField)->Menu();
        const uint32 none = closing ? MSG_EFFECT_CLOSE_NONE_TOGGLED : MSG_EFFECT_OPEN_NONE_TOGGLED;
        for (int32 i = 0; i < menu->CountItems(); ++i) {
            BMenuItem* item = menu->ItemAt(i);
            if (item->Message() != nullptr) item->SetMarked(item->Message()->what == (on ? what : none));
        }
        SaveConfiguration();
    }

    virtual void MessageReceived(BMessage* message) {
        switch (message->what) {
            case MSG_AUTOHIDE_TOGGLED: {
                autoHideEnabled = (fAutoHideCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                break;
            }

            case MSG_SYSTEMTRAY_TOGGLED: {
                showSystemTray = (fSystemTrayCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                break;
            }

            case MSG_AUTORAISE_TOGGLED: {
                dockAlwaysOnTop = (fAutoRaiseCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_TEXTOVERLAYS_TOGGLED: {
                fShowTitleOverlaysHaiku = (fTextOverlaysCheckbox->Value() == B_CONTROL_ON);
                // Mutually exclusive with SDL mode -- checking this one
                // turns the other off; unchecking it just leaves both off,
                // rather than forcing SDL mode on.
                if (fShowTitleOverlaysHaiku && fShowTitleOverlaysSDL) {
                    fShowTitleOverlaysSDL = false;
                    fTextOverlaysSDLCheckbox->SetValue(B_CONTROL_OFF);
                }
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_TEXTOVERLAYS_SDL_TOGGLED: {
                fShowTitleOverlaysSDL = (fTextOverlaysSDLCheckbox->Value() == B_CONTROL_ON);
                if (fShowTitleOverlaysSDL && fShowTitleOverlaysHaiku) {
                    fShowTitleOverlaysHaiku = false;
                    fTextOverlaysCheckbox->SetValue(B_CONTROL_OFF);
                }
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_THUMBNAILS_TOGGLED: {
                fShowWindowThumbnails = (fThumbnailsCheckbox->Value() == B_CONTROL_ON);
                SetDirectCaptureWindowVisible(fShowWindowThumbnails);
                if (fShowWindowThumbnails) {
                    fAdvancedCheckbox->Show();
                } else {
                    fAdvancedCheckbox->Hide();
                }
                // The FPS slider needs both this and Advanced checked -- if
                // thumbnails just got turned off, hide it regardless of the
                // Advanced checkbox's own state; if they just got turned on,
                // only reveal it when Advanced is already checked too.
                //
                // Guarded by IsHidden() rather than calling Show()/Hide()
                // unconditionally: BView's Show()/Hide() are a *nesting*
                // pair (an internal counter, not a plain "set visible"
                // flag), so calling the same one twice in a row without an
                // opposite call in between leaves it stuck relative to what
                // this code intends -- exactly what made the slider get
                // wedged shown or hidden regardless of the checkboxes.
                bool shouldShowFpsSlider = fShowWindowThumbnails && fShowAdvancedOptions;
                if (shouldShowFpsSlider && fThumbnailFpsSlider->IsHidden()) {
                    fThumbnailFpsSlider->Show();
                } else if (!shouldShowFpsSlider && !fThumbnailFpsSlider->IsHidden()) {
                    fThumbnailFpsSlider->Hide();
                }
                if (fShowWindowThumbnails && fThumbnailSizeSlider->IsHidden()) {
                    fThumbnailSizeSlider->Show();
                } else if (!fShowWindowThumbnails && !fThumbnailSizeSlider->IsHidden()) {
                    fThumbnailSizeSlider->Hide();
                }
                if (fShowWindowThumbnails && fThumbnailModeField->IsHidden()) {
                    fThumbnailModeField->Show();
                } else if (!fShowWindowThumbnails && !fThumbnailModeField->IsHidden()) {
                    fThumbnailModeField->Hide();
                }
#ifdef HD_VITRUVIAN
                // (the view over the field that takes its clicks goes with it: left there, the field's picture stays)
                if (BView* parent = fThumbnailModeField->Parent()) {
                    for (BView* view = parent->ChildAt(0); view != nullptr; view = view->NextSibling()) {
                        if (std::strcmp(view->Name(), "pill_menu_overlay") != 0
                            || view->Frame().LeftTop() != fThumbnailModeField->Frame().LeftTop())
                            continue;
                        if (fShowWindowThumbnails && view->IsHidden()) view->Show();
                        else if (!fShowWindowThumbnails && !view->IsHidden()) view->Hide();
                    }
                }
#endif
                FitWindowToContent();
                SaveConfiguration();
                Invalidate();
#ifdef HD_VITRUVIAN
                // (the labels are drawn by the tab's own view, which the line above does not redraw here)
                for (int32 i = 0; i < CountChildren(); ++i) ChildAt(i)->Invalidate();
#endif
                break;
            }

            case MSG_ADVANCED_TOGGLED: {
                fShowAdvancedOptions = (fAdvancedCheckbox->Value() == B_CONTROL_ON);
                // fAdvancedCheckbox is only ever visible/clickable while
                // fShowWindowThumbnails is true (see MSG_THUMBNAILS_TOGGLED
                // above), so this message can't fire with thumbnails off --
                // the FPS slider's desired state here is just this checkbox's
                // own. Same IsHidden() guard as above and for the same reason.
                if (fShowAdvancedOptions && fThumbnailFpsSlider->IsHidden()) {
                    fThumbnailFpsSlider->Show();
                } else if (!fShowAdvancedOptions && !fThumbnailFpsSlider->IsHidden()) {
                    fThumbnailFpsSlider->Hide();
                }
                FitWindowToContent();
                SaveConfiguration();
                break;
            }

            case MSG_THUMBNAIL_FPS_SLIDER_CHANGED: {
                fThumbnailCaptureFps = fThumbnailFpsSlider->Value();
                BString thumbnailFpsLabel;
                thumbnailFpsLabel << "Thumbnail Preview FPS: " << fThumbnailCaptureFps;
                fThumbnailFpsSlider->SetLabel(thumbnailFpsLabel.String());
                SaveConfiguration();
                break;
            }

            case MSG_THUMBNAIL_MODE_CHANGED: {
                int32 mode = kThumbsMinimized;
                if (message->FindInt32("mode", &mode) == B_OK) gThumbnailMode = std::max<int32>(0, std::min<int32>(2, mode));
                SaveConfiguration();
                break;
            }

            case MSG_THUMBNAIL_SIZE_SLIDER_CHANGED: {
                fThumbnailSize = fThumbnailSizeSlider->Value();
                BString thumbnailSizeLabel;
                thumbnailSizeLabel << "Thumbnail Size: " << fThumbnailSize << " px";
                fThumbnailSizeSlider->SetLabel(thumbnailSizeLabel.String());
                SaveConfiguration();
                break;
            }

            case MSG_ROUNDED_EDGES_TOGGLED: {
                gNavRoundedEdges = (fRoundedEdgesCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                break;
            }

            case MSG_SELECTOR_COLOR_OPEN: {
                if (gSelectorColorWindow != nullptr) {
                    if (gSelectorColorWindow->Lock()) {
                        gSelectorColorWindow->Activate();
                        gSelectorColorWindow->Unlock();
                    }
                } else {
                    BPoint where = ConvertToScreen(BPoint(Bounds().Width() + 12.0f, 200.0f));
                    gSelectorColorWindow = new SelectorColorWindow(where, BMessenger(this));
                    gSelectorColorWindow->Show();
                }
                break;
            }

            case MSG_DRAWER_COLOR_OPEN: {
                if (gDrawerColorWindow != nullptr) {
                    if (gDrawerColorWindow->Lock()) {
                        gDrawerColorWindow->Activate();
                        gDrawerColorWindow->Unlock();
                    }
                } else {
                    BPoint where = ConvertToScreen(BPoint(Bounds().Width() + 12.0f, 260.0f));
                    gDrawerColorWindow = new SelectorColorWindow(where, BMessenger(this), true);
                    gDrawerColorWindow->Show();
                }
                break;
            }

            case MSG_SELECTOR_COLOR_UPDATED:
            case MSG_DRAWER_COLOR_UPDATED: {
                fDrawerWallpaperCheckbox->SetValue(gDrawerFollowWallpaper ? B_CONTROL_ON : B_CONTROL_OFF);
                fDrawerColorButton->SetEnabled(!gDrawerUseSystemColors && !gDrawerFollowWallpaper);
                Invalidate();   // repaint the swatches (the drawer's follows the Selector Color until it is chosen)
                break;
            }

            case 'nvwp': {   // follow the wallpaper's colour (not Haiku's own colours then)
                gNavFollowWallpaper = (fNavWallpaperCheckbox->Value() == B_CONTROL_ON);
                if (gNavFollowWallpaper) {
                    gNavUseSystemColors = false;
                    fNavSystemColorsCheckbox->SetValue(B_CONTROL_OFF);
                }
                fSelectorColorButton->SetEnabled(!gNavUseSystemColors && !gNavFollowWallpaper);
                SaveConfiguration();
                Invalidate();
                break;
            }

            case 'shlf': {   // the dock's style
                int32 style = 0;
                if (message->FindInt32("style", &style) != B_OK) break;
                gDockShelf = style == kShelfHorizontal ? kShelfHorizontal : kShelfVertical;
                SaveConfiguration();
                SDL_Event event;
                SDL_zero(event);
                event.type = SDL_EVENT_WALLPAPER_CHANGED;
                event.user.code = 7;      // (drawn again)
                SDL_PushEvent(&event);
                break;
            }

            case 'dkwp': {   // the dock's panel from the wallpaper
                gDockFollowWallpaper = (fDockWallpaperCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                SDL_Event event;
                SDL_zero(event);
                event.type = SDL_EVENT_WALLPAPER_CHANGED;
                event.user.code = 7;
                SDL_PushEvent(&event);
                break;
            }

            case MSG_NAV_SYSTEM_COLORS_TOGGLED: {
                gNavUseSystemColors = (fNavSystemColorsCheckbox->Value() == B_CONTROL_ON);
                if (gNavUseSystemColors) {
                    gNavFollowWallpaper = false;
                    fNavWallpaperCheckbox->SetValue(B_CONTROL_OFF);
                }
                fSelectorColorButton->SetEnabled(!gNavUseSystemColors && !gNavFollowWallpaper);
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_DRAWER_TRANSPARENCY_CHANGED: {
                gDrawerTransparency = std::min(80, std::max(0, static_cast<int>(fDrawerTransparencySlider->Value())));
                BString label;
                label.SetToFormat("Transparency: %d%%", static_cast<int>(gDrawerTransparency));
                fDrawerTransparencySlider->SetLabel(label.String());
                fDrawerTransparencySlider->Invalidate();
                SaveConfiguration();
                break;
            }

            case 'drwp': {   // the drawer's colour from the wallpaper (not Haiku's own colours then)
                gDrawerFollowWallpaper = (fDrawerWallpaperCheckbox->Value() == B_CONTROL_ON);
                if (gDrawerFollowWallpaper) {
                    gDrawerUseSystemColors = false;
                    fDrawerSystemColorsCheckbox->SetValue(B_CONTROL_OFF);
                }
                fDrawerColorButton->SetEnabled(!gDrawerUseSystemColors && !gDrawerFollowWallpaper);
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_DRAWER_SYSTEM_COLORS_TOGGLED: {
                gDrawerUseSystemColors = (fDrawerSystemColorsCheckbox->Value() == B_CONTROL_ON);
                if (gDrawerUseSystemColors) {
                    gDrawerFollowWallpaper = false;
                    fDrawerWallpaperCheckbox->SetValue(B_CONTROL_OFF);
                }
                fDrawerColorButton->SetEnabled(!gDrawerUseSystemColors && !gDrawerFollowWallpaper);
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_WORKSPACESWITCHER_TOGGLED: {
                fShowWorkspaceSwitcher = (fWorkspaceSwitcherCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_CLOCK_TOGGLED: {
                fShowClock = (fClockCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_VOLUME_TOGGLED: {
                fShowVolume = (fVolumeCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_CPUGRAPH_TOGGLED: {
                fShowCpuGraph = (fCpuGraphCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_CPUMONITOR_GRAPH:
            case MSG_CPUMONITOR_PROCESSCONTROLLER: {
                gCpuMonitorStyle = message->what == MSG_CPUMONITOR_GRAPH ? kCpuMonitorGraph : kCpuMonitorProcessController;
                gProcessControllerMissing = false;   // (chosen again: try again)
                SaveConfiguration();
                break;
            }

            case MSG_CLOCKSTYLE_OWN:
            case MSG_CLOCKSTYLE_DESKBAR: {
                gClockStyle = message->what == MSG_CLOCKSTYLE_OWN ? kClockStyleOwn : kClockStyleDeskbar;
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_THEME_DEFAULT:
            case MSG_THEME_QNX:
            case MSG_THEME_QNX_DARK:
            case MSG_THEME_XP:
            case MSG_THEME_XP_DARK:
            case MSG_THEME_ELEVEN:
            case MSG_THEME_ELEVEN_DARK: {
                gTheme = message->what == MSG_THEME_QNX ? kThemeQnx
                    : message->what == MSG_THEME_QNX_DARK ? kThemeQnxDark
                    : message->what == MSG_THEME_XP ? kThemeXp
                    : message->what == MSG_THEME_XP_DARK ? kThemeXpDark
                    : message->what == MSG_THEME_ELEVEN ? kThemeEleven
                    : message->what == MSG_THEME_ELEVEN_DARK ? kThemeElevenDark : kThemeDefault;   // (the main loop changes over)
                SwitchWindowDecorator(gTheme);
                fThemeHelp->SetToolTip(ThemeDescription(gTheme));
                fHideDeskbarCheckbox->SetValue(gHideDeskbar[gTheme] ? B_CONTROL_ON : B_CONTROL_OFF);
                ShowQnxOptions(gTheme);
                SaveConfiguration();
                // the window frames that go with the theme: offered when they are not there
                if (IsShellTheme(gTheme) && !ThemeDecoratorsInstalled(gTheme)) {
                    if (be_roster->IsRunning(HDESKTOP_DECOR_HELPER_SIGNATURE)) {
                        ShowQnxDecorWindow();
                        break;
                    }
                    BString text;
                    text.SetToFormat("This theme has window frames to match, in the xfwm_decorators package (%s or newer), which "
                        "is not installed.\n\nDownload it from the releases on GitHub? Its checksum is checked, and it is "
                        "installed only when you say so.", IsQnxTheme(gTheme) ? "1.0.17" : "1.0.18");
                    BAlert* alert = new BAlert("window frames", text.String(), "Not now", "Download", nullptr, B_WIDTH_AS_USUAL,
                        B_INFO_ALERT);
                    alert->SetShortcut(0, B_ESCAPE);
                    alert->Go(new BInvoker(new BMessage('qxda'), this));
                }
                break;
            }

            case 'qxda': {   // the answer to that offer
                int32 which = 0;
                if (message->FindInt32("which", &which) == B_OK && which == 1) ShowQnxDecorWindow();
                break;
            }

            case 'qxma': {   // the CD Player's program, from the menu
                const char* signature = nullptr;
                if (message->FindString("signature", &signature) != B_OK) break;
                {
                    BAutolock lock(gDockedLock);
                    gQnxMediaApp = signature;
                }
                SaveConfiguration();
                break;
            }

            case 'qxms': {   // "Select…": any program
                FillMediaAppMenu(fMediaField->Menu());     // (the menu keeps showing the one in use)
                fMediaField->Menu()->SetTargetForItems(this);
                delete fMediaPanel;
                BMessage chosen('qxmf');
                BMessenger self(this);
                fMediaPanel = new BFilePanel(B_OPEN_PANEL, &self, nullptr, B_FILE_NODE, false, &chosen);
                BEntry apps(HdPath("/boot/system/apps"));
                fMediaPanel->SetPanelDirectory(&apps);
                if (fMediaPanel->Window()->Lock()) {
                    fMediaPanel->Window()->SetTitle("Choose the CD Player's program");
                    fMediaPanel->Window()->Unlock();
                }
                fMediaPanel->Show();
                break;
            }

            case 'qxmf': {
                entry_ref ref;
                if (message->FindRef("refs", &ref) != B_OK) break;
                BEntry entry(&ref, true);     // (a link, as in the Deskbar menu, stands for its program)
                BPath path;
                char signature[B_MIME_TYPE_LENGTH] = "";
                BFile file(&entry, B_READ_ONLY);
                BAppFileInfo info(&file);
                entry_ref found;
                if (entry.GetPath(&path) == B_OK && info.InitCheck() == B_OK && info.GetSignature(signature) == B_OK
                    && be_roster->FindApp(signature, &found) != B_OK) create_app_meta_mime(path.Path(), false, 1, false);
                if (signature[0] == '\0' || be_roster->FindApp(signature, &found) != B_OK) {
                    BAlert* alert = new BAlert("hDesktop", "That is not a program the CD Player can use. Choose an "
                        "application that has a signature.", "OK", nullptr, nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
                    alert->Go(nullptr);
                    break;
                }
                {
                    BAutolock lock(gDockedLock);
                    gQnxMediaApp = signature;
                }
                SaveConfiguration();
                FillMediaAppMenu(fMediaField->Menu());
                fMediaField->Menu()->SetTargetForItems(this);
                break;
            }

            case MSG_THEME_WIDGET_TOGGLED: {
                int32 widget = -1;
                if (message->FindInt32("widget", &widget) != B_OK || widget < 0 || widget >= kWidgetCount) break;
                // (the title overlays' bit means "off")
                if ((fThemeWidgetCheckbox[widget]->Value() == B_CONTROL_ON) != ((1 << widget) == kWidgetTitles))
                    gThemeWidgets[gTheme] |= 1 << widget;
                else gThemeWidgets[gTheme] &= ~(1 << widget);
                SaveConfiguration();       // (the taskbar draws what is switched on, at its next turn)
                break;
            }

            case 'twwp': {   // a taskbar theme's wallpaper choices (the watcher thread and the taskbar pick them up)
                int32 which = -1;
                if (message->FindInt32("which", &which) != B_OK || which < 0 || which > 1) break;
                const int32 bit = which == 0 ? kThemeBarPlain : kThemeSelectorPlain;
                if (fThemeWallpaperCheckbox[which]->Value() != B_CONTROL_ON) gThemeWidgets[gTheme] |= bit;
                else gThemeWidgets[gTheme] &= ~bit;
                SaveConfiguration();
                break;
            }

            case 'twds': {   // whose CPU indicator or workspace switcher the theme has
                int32 which = -1;
                bool own = false;
                if (message->FindInt32("which", &which) != B_OK || which < 0 || which > 1
                    || message->FindBool("own", &own) != B_OK) break;
                const int32 bit = which == 0 ? kWidgetCpuOwn : kWidgetWorkspacesOwn;
                if (own) gThemeWidgets[gTheme] |= bit;
                else {
                    gThemeWidgets[gTheme] &= ~bit;
                    if (which == 0) gProcessControllerMissing = false;   // (chosen again: try again)
                }
                SaveConfiguration();
                break;
            }

            case MSG_HIDEDESKBAR_TOGGLED: {
                gHideDeskbar[gTheme] = (fHideDeskbarCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                break;
            }

            case 'stau': {
                const status_t result = SetStartAutomatically(fStartAutoCheckbox->Value() == B_CONTROL_ON);
                if (result != B_OK) {
                    BString text("Start Automatically could not be changed: ");
                    text << strerror(result);
                    (new BAlert("hDesktop", text.String(), "OK", nullptr, nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go(nullptr);
                }
                fStartAutoCheckbox->SetValue(StartupLinks().empty() ? B_CONTROL_OFF : B_CONTROL_ON);
                break;
            }

            case MSG_MAXCLEAR_TOGGLED: {
                gKeepMaximizedClear = (fMaxClearCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                break;
            }

            case MSG_VOLSTYLE_OWN:
            case MSG_VOLSTYLE_SYSTEM: {
                gVolumeStyle = message->what == MSG_VOLSTYLE_OWN ? kVolumeStyleOwn : kVolumeStyleSystem;
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_APPCPU_TOGGLED: {
                fShowAppCpu = (fAppCpuCheckbox->Value() == B_CONTROL_ON);
                SaveConfiguration();
                break;
            }

            case MSG_WSSTYLE_OWN:
            case MSG_WSSTYLE_SYSTEM: {
                gWorkspaceStyle = message->what == MSG_WSSTYLE_OWN ? kWorkspaceStyleOwn : kWorkspaceStyleSystem;
                SaveConfiguration();
                break;
            }

            case MSG_EYEBALLS_TOGGLED: {
                const bool on = (fEyeballsCheckbox->Value() == B_CONTROL_ON);
                gEyeballsOverOther = false;
                if (on && DeskbarHasEyes()) {
                    fShowEyeballs = true;     // (until the answer says otherwise)
                    AskWhichEyes();
                } else {
                    fShowEyeballs = on;
                    SaveConfiguration();
                }
                Invalidate();
                break;
            }

            case MSG_EYEBALLS_CHANGED: {
                fEyeballsCheckbox->SetValue(fShowEyeballs ? B_CONTROL_ON : B_CONTROL_OFF);
                break;
            }

            case MSG_EYEBALLS_IN_TRAY:
            case MSG_EYEBALLS_BESIDE_CLOCK: {
                gEyeballsPlace = message->what == MSG_EYEBALLS_IN_TRAY ? kEyeballsInTray : kEyeballsBesideClock;
                SaveConfiguration();
                break;
            }

            case MSG_DOCKLOCATION_BOTTOM_TOGGLED: {
                gDockLocation = kDockLocationBottom;
                SaveConfiguration();
                break;
            }

            case MSG_DOCKLOCATION_TOP_TOGGLED: {
                gDockLocation = kDockLocationTop;
                SaveConfiguration();
                break;
            }

			case MSG_EFFECT_CLOSE_NONE_TOGGLED: {
                fEffectCloseBounceEnabled = false;
                fEffectCloseSpinEnabled = false;
                fEffectCloseIllusionEnabled = false;
                fEffectCloseWobbleEnabled = false;
                fEffectCloseExplodeEnabled = false;
                fEffectCloseMeltEnabled = false;

                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_NONE_TOGGLED))
                    item->SetMarked(true);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_BOUNCE_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_SPIN_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_ILLUSION_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_WOBBLE_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_EXPLODE_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_MELT_TOGGLED))
                    item->SetMarked(false);
                SwitchOffNewEffects(true);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_CLOSE_BOUNCE_TOGGLED: {
                fEffectCloseBounceEnabled = !fEffectCloseBounceEnabled;
                if (fEffectCloseBounceEnabled) {
                    fEffectCloseSpinEnabled = false;
                    fEffectCloseIllusionEnabled = false;
                    fEffectCloseWobbleEnabled = false;
                    fEffectCloseExplodeEnabled = false;
                    fEffectCloseMeltEnabled = false;
                }
                bool anyActive = fEffectCloseBounceEnabled || fEffectCloseSpinEnabled || fEffectCloseIllusionEnabled || fEffectCloseWobbleEnabled || fEffectCloseExplodeEnabled || fEffectCloseMeltEnabled || fEffectCloseTornadoEnabled || fEffectCloseBubblesEnabled;

                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_NONE_TOGGLED))
                    item->SetMarked(!anyActive);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectCloseBounceEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_SPIN_TOGGLED))
                    item->SetMarked(fEffectCloseSpinEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectCloseIllusionEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectCloseWobbleEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectCloseExplodeEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_MELT_TOGGLED))
                    item->SetMarked(fEffectCloseMeltEnabled);
                SwitchOffNewEffects(true);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_CLOSE_SPIN_TOGGLED: {
                fEffectCloseSpinEnabled = !fEffectCloseSpinEnabled;
                if (fEffectCloseSpinEnabled) {
                    fEffectCloseBounceEnabled = false;
                    fEffectCloseIllusionEnabled = false;
                    fEffectCloseWobbleEnabled = false;
                    fEffectCloseExplodeEnabled = false;
                    fEffectCloseMeltEnabled = false;
                }
                bool anyActive = fEffectCloseBounceEnabled || fEffectCloseSpinEnabled || fEffectCloseIllusionEnabled || fEffectCloseWobbleEnabled || fEffectCloseExplodeEnabled || fEffectCloseMeltEnabled || fEffectCloseTornadoEnabled || fEffectCloseBubblesEnabled;

                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_NONE_TOGGLED))
                    item->SetMarked(!anyActive);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_SPIN_TOGGLED))
                    item->SetMarked(fEffectCloseSpinEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectCloseBounceEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectCloseIllusionEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectCloseWobbleEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectCloseExplodeEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_MELT_TOGGLED))
                    item->SetMarked(fEffectCloseMeltEnabled);
                SwitchOffNewEffects(true);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_CLOSE_ILLUSION_TOGGLED: {
                fEffectCloseIllusionEnabled = !fEffectCloseIllusionEnabled;
                if (fEffectCloseIllusionEnabled) {
                    fEffectCloseBounceEnabled = false;
                    fEffectCloseSpinEnabled = false;
                    fEffectCloseWobbleEnabled = false;
                    fEffectCloseExplodeEnabled = false;
                    fEffectCloseMeltEnabled = false;
                }
                bool anyActive = fEffectCloseBounceEnabled || fEffectCloseSpinEnabled || fEffectCloseIllusionEnabled || fEffectCloseWobbleEnabled || fEffectCloseExplodeEnabled || fEffectCloseMeltEnabled || fEffectCloseTornadoEnabled || fEffectCloseBubblesEnabled;

                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_NONE_TOGGLED))
                    item->SetMarked(!anyActive);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectCloseIllusionEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectCloseBounceEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_SPIN_TOGGLED))
                    item->SetMarked(fEffectCloseSpinEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectCloseWobbleEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectCloseExplodeEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_MELT_TOGGLED))
                    item->SetMarked(fEffectCloseMeltEnabled);
                SwitchOffNewEffects(true);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_CLOSE_WOBBLE_TOGGLED: {
                fEffectCloseWobbleEnabled = !fEffectCloseWobbleEnabled;
                if (fEffectCloseWobbleEnabled) {
                    fEffectCloseBounceEnabled = false;
                    fEffectCloseSpinEnabled = false;
                    fEffectCloseIllusionEnabled = false;
                    fEffectCloseExplodeEnabled = false;
                    fEffectCloseMeltEnabled = false;
                }
                bool anyActive = fEffectCloseBounceEnabled || fEffectCloseSpinEnabled || fEffectCloseIllusionEnabled || fEffectCloseWobbleEnabled || fEffectCloseExplodeEnabled || fEffectCloseMeltEnabled || fEffectCloseTornadoEnabled || fEffectCloseBubblesEnabled;

                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_NONE_TOGGLED))
                    item->SetMarked(!anyActive);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectCloseWobbleEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectCloseBounceEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_SPIN_TOGGLED))
                    item->SetMarked(fEffectCloseSpinEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectCloseIllusionEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectCloseExplodeEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_MELT_TOGGLED))
                    item->SetMarked(fEffectCloseMeltEnabled);
                SwitchOffNewEffects(true);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_CLOSE_EXPLODE_TOGGLED: {
                fEffectCloseExplodeEnabled = !fEffectCloseExplodeEnabled;
                if (fEffectCloseExplodeEnabled) {
                    fEffectCloseMeltEnabled = false;
                    fEffectCloseBounceEnabled = false;
                    fEffectCloseSpinEnabled = false;
                    fEffectCloseIllusionEnabled = false;
                    fEffectCloseWobbleEnabled = false;
                }
                bool anyActive = fEffectCloseBounceEnabled || fEffectCloseSpinEnabled || fEffectCloseIllusionEnabled || fEffectCloseWobbleEnabled || fEffectCloseExplodeEnabled || fEffectCloseMeltEnabled || fEffectCloseTornadoEnabled || fEffectCloseBubblesEnabled;

                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_NONE_TOGGLED))
                    item->SetMarked(!anyActive);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectCloseExplodeEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_MELT_TOGGLED))
                    item->SetMarked(fEffectCloseMeltEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectCloseBounceEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_SPIN_TOGGLED))
                    item->SetMarked(fEffectCloseSpinEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectCloseIllusionEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectCloseWobbleEnabled);
                SwitchOffNewEffects(true);
                SaveConfiguration();
                break;
            }

			case MSG_EFFECT_OPEN_NONE_TOGGLED: {
                fEffectBounceEnabled = false;
                fEffectSpinEnabled = false;
                fEffectIllusionEnabled = false;
                fEffectWobbleEnabled = false;
                fEffectExplodeEnabled = false;
                fEffectMeltEnabled = false;

                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_OPEN_NONE_TOGGLED))
                    item->SetMarked(true);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_BOUNCE_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_SPIN_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_ILLUSION_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_WOBBLE_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_EXPLODE_TOGGLED))
                    item->SetMarked(false);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_MELT_TOGGLED))
                    item->SetMarked(false);
                SwitchOffNewEffects(false);
                SaveConfiguration();
                break;
            }

			case MSG_EFFECT_BOUNCE_TOGGLED: {
                fEffectBounceEnabled = !fEffectBounceEnabled;
                if (fEffectBounceEnabled) {
                    fEffectSpinEnabled = false;
                    fEffectIllusionEnabled = false;
                    fEffectWobbleEnabled = false;
                    fEffectExplodeEnabled = false;
                    fEffectMeltEnabled = false;
                }
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectBounceEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_SPIN_TOGGLED))
                    item->SetMarked(fEffectSpinEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectIllusionEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectWobbleEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectExplodeEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_MELT_TOGGLED))
                    item->SetMarked(fEffectMeltEnabled);
                SwitchOffNewEffects(false);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_SPIN_TOGGLED: {
                fEffectSpinEnabled = !fEffectSpinEnabled;
                if (fEffectSpinEnabled) {
                    fEffectBounceEnabled = false;
                    fEffectIllusionEnabled = false;
                    fEffectWobbleEnabled = false;
                    fEffectExplodeEnabled = false;
                    fEffectMeltEnabled = false;
                }
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_SPIN_TOGGLED))
                    item->SetMarked(fEffectSpinEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectBounceEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectIllusionEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectWobbleEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectExplodeEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_MELT_TOGGLED))
                    item->SetMarked(fEffectMeltEnabled);
                SwitchOffNewEffects(false);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_ILLUSION_TOGGLED: {
                fEffectIllusionEnabled = !fEffectIllusionEnabled;
                if (fEffectIllusionEnabled) {
                    fEffectBounceEnabled = false;
                    fEffectSpinEnabled = false;
                    fEffectWobbleEnabled = false;
                    fEffectExplodeEnabled = false;
                    fEffectMeltEnabled = false;
                }
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectIllusionEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectBounceEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_SPIN_TOGGLED))
                    item->SetMarked(fEffectSpinEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectWobbleEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectExplodeEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_MELT_TOGGLED))
                    item->SetMarked(fEffectMeltEnabled);
                SwitchOffNewEffects(false);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_WOBBLE_TOGGLED: {
                fEffectWobbleEnabled = !fEffectWobbleEnabled;
                if (fEffectWobbleEnabled) {
                    fEffectBounceEnabled = false;
                    fEffectSpinEnabled = false;
                    fEffectIllusionEnabled = false;
                    fEffectExplodeEnabled = false;
                    fEffectMeltEnabled = false;
                }
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectWobbleEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectBounceEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_SPIN_TOGGLED))
                    item->SetMarked(fEffectSpinEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectIllusionEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectExplodeEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_MELT_TOGGLED))
                    item->SetMarked(fEffectMeltEnabled);
                SwitchOffNewEffects(false);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_EXPLODE_TOGGLED: {
                fEffectExplodeEnabled = !fEffectExplodeEnabled;
                if (fEffectExplodeEnabled) {
                    fEffectMeltEnabled = false;
                    fEffectBounceEnabled = false;
                    fEffectSpinEnabled = false;
                    fEffectIllusionEnabled = false;
                    fEffectWobbleEnabled = false;
                }
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectExplodeEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_MELT_TOGGLED))
                    item->SetMarked(fEffectMeltEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectBounceEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_SPIN_TOGGLED))
                    item->SetMarked(fEffectSpinEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectIllusionEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectWobbleEnabled);
                SwitchOffNewEffects(false);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_MELT_TOGGLED: {
                const bool melt = !fEffectMeltEnabled;
                fEffectBounceEnabled = false;
                fEffectSpinEnabled = false;
                fEffectIllusionEnabled = false;
                fEffectWobbleEnabled = false;
                fEffectExplodeEnabled = false;
                fEffectMeltEnabled = melt;
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_OPEN_NONE_TOGGLED))
                    item->SetMarked(!melt);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectBounceEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_SPIN_TOGGLED))
                    item->SetMarked(fEffectSpinEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectIllusionEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectWobbleEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectExplodeEnabled);
                if (BMenuItem* item = fEffectsMenuField->Menu()->FindItem(MSG_EFFECT_MELT_TOGGLED))
                    item->SetMarked(fEffectMeltEnabled);
                SwitchOffNewEffects(false);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_CLOSE_MELT_TOGGLED: {
                const bool melt = !fEffectCloseMeltEnabled;
                fEffectCloseBounceEnabled = false;
                fEffectCloseSpinEnabled = false;
                fEffectCloseIllusionEnabled = false;
                fEffectCloseWobbleEnabled = false;
                fEffectCloseExplodeEnabled = false;
                fEffectCloseMeltEnabled = melt;
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_NONE_TOGGLED))
                    item->SetMarked(!melt);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_BOUNCE_TOGGLED))
                    item->SetMarked(fEffectCloseBounceEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_SPIN_TOGGLED))
                    item->SetMarked(fEffectCloseSpinEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_ILLUSION_TOGGLED))
                    item->SetMarked(fEffectCloseIllusionEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_WOBBLE_TOGGLED))
                    item->SetMarked(fEffectCloseWobbleEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_EXPLODE_TOGGLED))
                    item->SetMarked(fEffectCloseExplodeEnabled);
                if (BMenuItem* item = fCloseEffectsMenuField->Menu()->FindItem(MSG_EFFECT_CLOSE_MELT_TOGGLED))
                    item->SetMarked(fEffectCloseMeltEnabled);
                SwitchOffNewEffects(true);
                SaveConfiguration();
                break;
            }

            case MSG_EFFECT_TORNADO_TOGGLED:
                ChooseNewEffect(false, fEffectTornadoEnabled, message->what);
                break;

            case MSG_EFFECT_BUBBLES_TOGGLED:
                ChooseNewEffect(false, fEffectBubblesEnabled, message->what);
                break;

            case MSG_EFFECT_CLOSE_TORNADO_TOGGLED:
                ChooseNewEffect(true, fEffectCloseTornadoEnabled, message->what);
                break;

            case MSG_EFFECT_CLOSE_BUBBLES_TOGGLED:
                ChooseNewEffect(true, fEffectCloseBubblesEnabled, message->what);
                break;

            case MSG_EFFECT_SPEED_SLIDER_CHANGED: {
                fSpinDurationMs = static_cast<uint32>(fEffectSpeedSlider->Value());
                SaveConfiguration();
                break;
            }

             case MSG_ALPHA_SLIDER_CHANGED: {
                fDockAlpha = fAlphaSlider->Value() / 100.0f;
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_ICON_SIZE_CHANGED: {
                fBaseIconSize = fIconSizeSetting = static_cast<float>(fIconSizeSlider->Value());
                SaveConfiguration();
                Invalidate();
                break;
            }

            case 'bkto': {   // save a backup of the settings
                entry_ref folder;
                const char* name = nullptr;
                if (message->FindRef("directory", &folder) != B_OK || message->FindString("name", &name) != B_OK) break;
                SaveConfiguration();
                BPath path(&folder);
                status_t result = path.InitCheck();
                if (result == B_OK) result = path.Append(name);
                if (result == B_OK) result = SettingsBackup::Save(path.Path());
                BString text;
                if (result == B_OK) text.SetToFormat("hDesktop's settings and chosen icons were saved in \"%s\".", path.Path());
                else text.SetToFormat("The backup could not be saved: %s", strerror(result));
                BackupAlert(text.String(), "OK")->Go(nullptr);
                break;
            }

            case 'rsfr': {   // a backup was chosen: ask before it is put back
                entry_ref ref;
                if (message->FindRef("refs", &ref) != B_OK) break;
                BPath path(&ref);
                BMessage backup;
                if (path.InitCheck() != B_OK || SettingsBackup::Load(path.Path(), backup) != B_OK) {
                    BackupAlert("That file is not a backup of hDesktop's settings.", "OK")->Go(nullptr);
                    break;
                }
                BMessage* answer = new BMessage('rsok');
                answer->AddString("path", path.Path());
                BAlert* alert = BackupAlert("Replace hDesktop's settings and chosen icons with those of this backup?\n\n"
                    "The present ones are kept first, in config/settings/hdesktop_before_restore.hdbackup. hDesktop "
                    "restarts.", "Cancel", "Restore");
                alert->SetShortcut(0, B_ESCAPE);
                alert->Go(new BInvoker(answer, BMessenger(this)));
                break;
            }

            case 'rsok': {
                const char* path = nullptr;
                if (message->GetInt32("which", 0) != 1 || message->FindString("path", &path) != B_OK) break;
                BMessage backup;
                status_t result = SettingsBackup::Load(path, backup);
                if (result == B_OK) {
                    SaveConfiguration();
                    result = SettingsBackup::LeaveWaiting(backup);
                }
                if (result != B_OK) {
                    BString text;
                    text.SetToFormat("The backup could not be restored: %s", strerror(result));
                    BackupAlert(text.String(), "OK")->Go(nullptr);
                } else if (!RestartHDesktop()) {
                    BackupAlert("Quit hDesktop and start it again to finish restoring the backup.", "OK")->Go(nullptr);
                }
                break;
            }

            case 'icch': {   // choose the leaf's or Tracker's icon
                int32 which = 0;
                if (message->FindInt32("which", &which) != B_OK) break;
                delete fIconPanel;
                BMessage chosen('icfp');
                chosen.AddInt32("which", which);
                BMessenger self(this);
                fIconPanel = new BFilePanel(B_OPEN_PANEL, &self, nullptr, B_FILE_NODE, false, &chosen);
                if (fIconPanel->Window()->Lock()) {
                    fIconPanel->Window()->SetTitle(which == kDockIconLeaf ? "Choose the leaf icon"
                        : which == kDockIconTracker ? "Choose the Tracker icon"
                        : which == kDockIconTrashEmpty ? "Choose the empty Trash's icon" : "Choose the full Trash's icon");
                    fIconPanel->Window()->Unlock();
                }
                fIconPanel->Show();
                break;
            }

            case 'icfp': {
                int32 which = 0;
                entry_ref ref;
                if (message->FindInt32("which", &which) != B_OK || which < 0 || which >= kDockIconCount
                    || message->FindRef("refs", &ref) != B_OK) break;
                if (SetCustomIcon(which, ref) != B_OK) {
                    BAlert* alert = new BAlert("hDesktop", NoIconText(ref), "OK", nullptr, nullptr,
                        B_WIDTH_AS_USUAL, B_WARNING_ALERT);
                    alert->Go(nullptr);
                    break;
                }
                fIconDefaultButton[which]->SetEnabled(true);
                AnnounceDockIcon(which);
                fPane[2]->Invalidate();
                break;
            }

            case 'icgt': {
                // the helper that also brings updates: here for the theme package
                if (!StartThemeDownload()) {
                    (new BAlert("hDesktop", "The download program (hDesktopUpdateHelper) was not found.", "OK", nullptr,
                        nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go(nullptr);
                }
                break;
            }

            case 'icts': {
                const char* name = nullptr;
                if (message->FindString("name", &name) == B_OK) ChooseIconTheme(name);
                break;
            }

            case 'ictr':
                IconThemeChanged();
                break;

            case 'ictd': {
                fApplyingIcons = false;
                fIconThemeField->SetEnabled(true);
                IconThemeChanged();
                const status_t result = message->GetInt32("result", B_OK);
                const int32 failed = message->GetInt32("failed", 0);
                if (result != B_OK || failed > 0) {
                    BString text;
                    if (result != B_OK) text << "The icons could not be changed: " << strerror(result);
                    else text << failed << " icons could not be written.";
                    (new BAlert("hDesktop", text.String(), "OK", nullptr, nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go(nullptr);
                }
                break;
            }

            case 'icdf': {
                int32 which = 0;
                if (message->FindInt32("which", &which) != B_OK || which < 0 || which >= kDockIconCount) break;
                BEntry(CustomIconPath(which).c_str()).Remove();
                fIconDefaultButton[which]->SetEnabled(false);
                AnnounceDockIcon(which);
                fPane[2]->Invalidate();
                break;
            }

            case MSG_TRAY_SIZE_CHANGED: {
                gTrayIconPercent = std::max(kTrayIconPercentMin, std::min(kTrayIconPercentMax, fTraySizeSlider->Value()));
                SaveConfiguration();
                Invalidate();
                break;
            }

            case MSG_ICON_ZOOM_CHANGED: {
                fIconZoom = static_cast<float>(fIconZoomSlider->Value()) / 100.0f;
                SaveConfiguration();
                Invalidate();
                break;
            }

           case 'abou': {
			    BAlert* aboutAlert = new BAlert("About hDesktop",
			        "hDesktop SDL Dock\n"
			        "MIT License\n"
			        "Version " APP_LOCAL_VERSION "\n"
			        "(c) 2026 ablyss\n\n"
			        "Enjoy!\n\n",
			        "Awesome!", nullptr, nullptr, B_WIDTH_AS_USUAL, B_INFO_ALERT);
			    aboutAlert->Go();
			    break;
			}

            default:
                BView::MessageReceived(message);
                break;
        }
    }


};



// =========================================================================
// NATIVE CONFIGURATION MANAGEMENT BWINDOW OVERLAY
// =========================================================================
class HaikuConfigWindow : public BWindow {
public:
    HaikuConfigWindow(BRect centralAnchor)
        : BWindow(BRect(0, 0, 560, 814), "hDesktop Configuration",
                B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
                B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_CLOSE_ON_ESCAPE) {

        ResizeTo(560.0f, ConfigWindowHeight());
        float targetX = centralAnchor.left + (centralAnchor.Width() - 560.0f) / 2.0f;
        float targetY = centralAnchor.top + (centralAnchor.Height() - ConfigWindowHeight()) / 2.0f;
        MoveTo(targetX, targetY);

        ConfigView* configView = new ConfigView(Bounds());
        AddChild(configView);
    }

};

// =========================================================================
// NATIVE BVIEW CARD GRID HOLDER (FULL WIDTH PROFILE)
// =========================================================================

// The drawer's see-through panel without a compositor (old Haiku): the Desktop's wallpaper, in its place on the screen behind the
// drawer, shows through the panel's fill, as in Cricket's "Capture desktop wallpaper". Made by DrawerFrameView (which owns it,
// window sized); DrawerView draws its background from it too, so that the two meet without a seam.
static BBitmap* gDrawerWallBitmap = nullptr;
// With a compositor: the see-through panel's picture (the fill with its own alpha), for the drawer's scroll bar to draw under
// its thumb. Made and owned by DrawerFrameView too.
static BBitmap* gDrawerPanelBitmap = nullptr;

// The part of the Desktop as it is now that lies under `region` (screen coordinates): the colour of the workspace, the picture over
// it as Tracker's Backgrounds placed it. The caller does not delete it (the last one is kept: the drawer opens often).
static const BBitmap* DesktopWallpaperRegion(BRect region) {
    static BBitmap* sCache = nullptr;
    static std::string sKey;
    const HaikuWallpaperInfo info = GetActiveHaikuWallpaperInfo();
    BScreen screen(B_MAIN_SCREEN_ID);
    const rgb_color ground = screen.DesktopColor(current_workspace());
    time_t changed = 0;
    if (info.path.Length() > 0) BEntry(info.path.String()).GetModificationTime(&changed);
    const BRect frame = screen.Frame();
    char text[200];
    snprintf(text, sizeof(text), "|%ld|%d|%g,%g|%d|%02x%02x%02x|%dx%d|%g,%g,%g,%g", static_cast<long>(changed),
        static_cast<int>(info.mode), info.offset.x, info.offset.y, static_cast<int>(current_workspace()), ground.red, ground.green,
        ground.blue, static_cast<int>(frame.Width()), static_cast<int>(frame.Height()), region.left, region.top, region.right,
        region.bottom);
    const std::string key = std::string(info.path.String()) + text;
    if (sCache != nullptr && key == sKey) return sCache;
    const int32 w = static_cast<int32>(region.Width()) + 1, h = static_cast<int32>(region.Height()) + 1;
    if (w < 2 || h < 2) return nullptr;
    BBitmap* picture = info.path.Length() > 0 ? BTranslationUtils::GetBitmap(info.path.String()) : nullptr;
    BBitmap* out = new BBitmap(BRect(0, 0, w - 1, h - 1), B_RGB32, true);
    if (out->InitCheck() != B_OK || !out->Lock()) { delete out; delete picture; return nullptr; }
    BView* view = new BView(out->Bounds(), "desktop", B_FOLLOW_NONE, 0);
    out->AddChild(view);
    view->SetOrigin(-region.left, -region.top);          // (drawn in the screen's coordinates, as the Desktop has it)
    const BRect all(0, 0, frame.Width(), frame.Height());
    view->SetHighColor(ground);
    view->FillRect(all);
    if (picture != nullptr && picture->IsValid()) {
        const float sw = frame.Width() + 1.0f, sh = frame.Height() + 1.0f;
        const float iw = picture->Bounds().Width() + 1.0f, ih = picture->Bounds().Height() + 1.0f;
        view->SetDrawingMode(B_OP_ALPHA);
        view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        if (info.mode == kWallpaperCentered) {
            view->DrawBitmap(picture, BPoint(floorf((sw - iw) / 2.0f), floorf((sh - ih) / 2.0f)));
        } else if (info.mode == kWallpaperAtOffset) {
            view->DrawBitmap(picture, info.offset);
        } else if (info.mode == kWallpaperTiled) {
            float x0 = fmodf(floorf((sw - iw) / 2.0f), iw), y0 = fmodf(floorf((sh - ih) / 2.0f), ih);
            if (x0 > 0) x0 -= iw;
            if (y0 > 0) y0 -= ih;
            for (float y = y0; y < sh; y += ih)
                for (float x = x0; x < sw; x += iw)
                    view->DrawBitmap(picture, BPoint(x, y));
        } else {
            const float scale = std::max(sw / iw, sh / ih);
            const float dw = iw * scale, dh = ih * scale;
            const float x = (sw - dw) / 2.0f, y = (sh - dh) / 2.0f;
            view->DrawBitmap(picture, picture->Bounds(), BRect(x, y, x + dw - 1.0f, y + dh - 1.0f), B_FILTER_BITMAP_BILINEAR);
        }
        view->SetDrawingMode(B_OP_COPY);
    }
    view->Sync();
    out->Unlock();
    delete picture;
    delete sCache;
    sCache = out;
    sKey = key;
    return out;
}

// The menu of a folder in the drawer (defined with the Tracker icon's menu, further down). While it is up the drawer stays.
static void OpenDrawerFolderMenu(const entry_ref& folder, BPoint where, const BMessenger& drawer);
static int32 gDrawerFolderMenuOpen = 0;
static bool CloseDrawerFolderMenuUnlessAt(BPoint screen);     // false: the pointer is in that menu, or there is none

class DrawerView : public BView {
public:
    struct DrawerItem {
        BString    name;
        entry_ref  ref;
        BBitmap*   icon;
        bool       folder;      // resting the pointer on it opens a menu of what is in it
    };

    BList fItemsList;
    const DrawerItem* fRestsOn = nullptr;   // the folder the pointer is on (its menu opens once, after a moment)
    BMessageRunner* fRestTimer = nullptr;
    const DrawerItem* fMenuOf = nullptr;    // the folder whose menu was last opened
    int32 fAwayTicks = 0;

    // The Snake look (Snake Tracker's pill look, when its preference is on): a lavender panel in the Selector Color's light
    // tint, with raised pills for the buttons, the title, the section tabs and the hovered app.
    bool fSnake;
    BScrollBar* fOwnBar = nullptr;     // the scroll bar that WallScrollBar gives, when the view is not in a BScrollView
    BScrollBar* VBar() { return fOwnBar != nullptr ? fOwnBar : ScrollBar(B_VERTICAL); }
    std::map<uint64_t, BBitmap*> fPillCache;
    std::vector<BRect> fHitRects;    // the buttons and cells as the last drawing placed them (see MouseMoved())
    int32 fHoverIdx = -1;            // the one of them that drawing showed lit

    DrawerView(BRect frame) : BView(frame, "DrawerView", B_FOLLOW_ALL, B_WILL_DRAW), fSnake(NavUI::SnakeLookPreference()) {
        if (fSnake && DrawerIsTranslucent()) {
            // a see-through panel: the background is the panel's own see-through colour (see DrawerPanelColor())
            SetViewColor(DrawerPanelColor());
        } else if (fSnake)
            SetViewColor(DrawerFill());
        else
            // Set a sleek matte background color that coordinates with your dark desktop setup
            SetViewColor(rgb_color{24, 24, 28, 255});
        ScanSystemDirectories();
    }

    // The header's two buttons (their places are the same for drawing and for clicks)
    BRect ShutdownRect() const { return fSnake ? BRect(30.0f, 14.0f, 140.0f, 46.0f) : BRect(30.0f, 45.0f, 110.0f, 76.0f); }
    BRect RebootRect() const { return fSnake ? BRect(152.0f, 14.0f, 292.0f, 46.0f) : BRect(120.0f, 45.0f, 215.0f, 76.0f); }

    // A raised pill (or rounded square), lit from the top left, in `color`; made once for each size and colour.
    BBitmap* RaisedPill(int w, int h, int radius, rgb_color color) {
        const uint64_t key = (static_cast<uint64_t>(w & 0xFFF) << 44) | (static_cast<uint64_t>(h & 0xFFF) << 32)
            | (static_cast<uint64_t>(radius & 0xFF) << 24) | (static_cast<uint64_t>(color.red) << 16)
            | (static_cast<uint64_t>(color.green) << 8) | color.blue;
        std::map<uint64_t, BBitmap*>::iterator it = fPillCache.find(key);
        if (it != fPillCache.end()) return it->second;
        BBitmap* bitmap = BuildRaisedPillBitmap(w, h, radius, color);
        fPillCache[key] = bitmap;
        return bitmap;
    }

    void DrawRaisedPill(BRect rect, int radius, rgb_color color) {
        const int w = static_cast<int>(rect.Width()) + 1, h = static_cast<int>(rect.Height()) + 1;
        if (w < 2 || h < 2) return;
        BBitmap* bitmap = RaisedPill(w, h, std::min(radius, std::min(w, h) / 2), color);
        SetDrawingMode(B_OP_ALPHA);
        SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        DrawBitmap(bitmap, rect.LeftTop());
    }

    // Text with a dark shadow behind it, centred in `rect`, in `face`.
    void DrawShadowed(const char* text, BRect rect, rgb_color face) {
        font_height fh;
        GetFontHeight(&fh);
        // (whole pixels: text at a fraction of one is smeared)
        const float x = floorf(rect.left + (rect.Width() - StringWidth(text)) / 2.0f);
        const float y = floorf(rect.top + (rect.Height() + fh.ascent - fh.descent) / 2.0f);
        SetDrawingMode(B_OP_ALPHA);
        SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        SetHighColor(rgb_color{10, 8, 30, 190});
        DrawString(text, BPoint(x + 1.0f, y + 1.0f));
        SetHighColor(face);
        DrawString(text, BPoint(x, y));
    }

    // A groove across the panel: a darker line over a lighter one.
    void DrawGroove(float x0, float x1, float y) {
        const rgb_color fill = DrawerFill();
        SetDrawingMode(B_OP_COPY);
        SetHighColor(NavUI::MixColor(fill, rgb_color{0, 0, 0, 255}, 0.22f));
        StrokeLine(BPoint(x0, y), BPoint(x1, y));
        SetHighColor(NavUI::MixColor(fill, rgb_color{255, 255, 255, 255}, 0.55f));
        StrokeLine(BPoint(x0, y + 1.0f), BPoint(x1, y + 1.0f));
    }

    // A dark tab with the section's name.
    void DrawSectionTab(const char* text, float x, float top) {
        const rgb_color tab = NavUI::MixColor(DrawerHot(), rgb_color{0, 0, 0, 255}, 0.42f);
        SetFont(be_bold_font);
        SetFontSize(12.0f);
        font_height fh;
        GetFontHeight(&fh);
        const float w = floorf(StringWidth(text)) + 24.0f;
        BRect rect(floorf(x), floorf(top), floorf(x) + w, floorf(top) + 22.0f);
        DrawRaisedPill(rect, 8, tab);
        SetDrawingMode(B_OP_COPY);
        SetHighColor(NavUI::PillText(tab));
        DrawString(text, BPoint(rect.left + 12.0f, floorf(rect.top + (rect.Height() + fh.ascent - fh.descent) / 2.0f)));
    }

    // An app's name under its icon: dark on the panel, with a faint light edge, light on a lit card.
    void DrawAppLabel(const BString& name, float x, float y, float itemW, bool lit) {
        BString truncated = name;
        TruncateString(&truncated, B_TRUNCATE_END, itemW - 10.0f);
        const float textW = StringWidth(truncated.String());
        const BPoint at(floorf(x + (itemW / 2.0f) - (textW / 2.0f)), floorf(y + 90.0f));
        const rgb_color fill = DrawerFill();
        SetDrawingMode(B_OP_ALPHA);
        SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        if (!lit) {
            SetHighColor(rgb_color{255, 255, 255, 110});
            DrawString(truncated.String(), at + BPoint(1.0f, 1.0f));
        }
        SetHighColor(lit ? rgb_color{15, 12, 40, 255} : NavUI::PillText(fill));
        DrawString(truncated.String(), at);
    }

    // The scroll bar's range follows the grid: BScrollView gives a plain view's bar a fixed range of 0 to 1000, which let the
    // drawer scroll on past the last row (or stop short of it, with enough apps), so it is set to what is not in view.
    void UpdateScrollRange(float virtualHeight) {
        BScrollBar* bar = VBar();
        if (bar == nullptr || Parent() == nullptr) return;
        const float visible = Parent()->Bounds().Height() + 1.0f;
        const float total = virtualHeight + 1.0f;
        const float range = std::max(0.0f, total - visible);
        float oldMin, oldMax;
        bar->GetRange(&oldMin, &oldMax);
        if (std::fabs(oldMax - range) < 0.5f) return;
        bar->SetRange(0.0f, range);
        bar->SetProportion(std::min(1.0f, visible / std::max(1.0f, total)));
        bar->SetSteps(30.0f, std::max(30.0f, visible - 30.0f));
        bar->Invalidate();
    }

    void DrawSnake(BRect updateRect) {
        const float canvasWidth = Bounds().Width();
        const rgb_color fill = DrawerFill();
        const rgb_color hot = DrawerHot();
        const rgb_color raised = NavUI::MixColor(fill, hot, 0.38f);    // the title and the buttons
        const rgb_color lit = NavUI::MixColor(fill, hot, 0.55f);       // a hovered app, and a hovered button

        BPoint cursorPoint;
        uint32 transitButtons;
        GetMouse(&cursorPoint, &transitButtons, false);

        if (gDrawerWallBitmap != nullptr && Window() != nullptr) {
            // the panel over the wallpaper, as the frame view draws it: the part of it under this view
            SetDrawingMode(B_OP_COPY);
            const BPoint at = ConvertToScreen(BPoint(0, 0)) - Window()->Frame().LeftTop();
            const BRect source = Bounds().OffsetByCopy(at) & gDrawerWallBitmap->Bounds();
            if (source.IsValid()) DrawBitmap(gDrawerWallBitmap, source, source.OffsetByCopy(-at));
        } else if (!DrawerIsTranslucent()) {       // (a see-through panel's background is filled in by the app_server)
            SetDrawingMode(B_OP_COPY);
            SetHighColor(fill);
            FillRect(Bounds());
        }

        // the title, in the middle of the header
        SetFont(be_bold_font);
        SetFontSize(20.0f);
        const BString title("hDesktop");
        const float titleW = StringWidth(title.String()) + 44.0f;
        BRect titleRect((canvasWidth - titleW) / 2.0f, 10.0f, (canvasWidth + titleW) / 2.0f, 50.0f);
        DrawRaisedPill(titleRect, 20, raised);
        DrawShadowed(title.String(), titleRect, rgb_color{18, 38, 130, 255});

        // the power buttons
        SetFont(be_bold_font);
        SetFontSize(12.0f);
        const BRect shutdown = ShutdownRect(), reboot = RebootRect();
        fHitRects.clear();                      // (what the pointer can be over, as laid out now: see MouseMoved())
        fHitRects.push_back(shutdown);
        fHitRects.push_back(reboot);
        // fHoverIdx is the button or cell that is painted lit in the window now. Only what this drawing reaches (the update
        // rectangle) changes it: the rest of the picture is the one already there, scrolled or not.
        auto noteLit = [&](int32 idx, const BRect& r, bool hovered) {
            if (!updateRect.Intersects(r)) return;
            if (hovered) fHoverIdx = idx;
            else if (fHoverIdx == idx) fHoverIdx = -1;
        };
        noteLit(0, shutdown, shutdown.Contains(cursorPoint));
        noteLit(1, reboot, reboot.Contains(cursorPoint));
        DrawRaisedPill(shutdown, 16, shutdown.Contains(cursorPoint) ? lit : raised);
        DrawShadowed("Power off", shutdown, rgb_color{200, 28, 28, 255});
        DrawRaisedPill(reboot, 16, reboot.Contains(cursorPoint) ? lit : raised);
        DrawShadowed("Restart system", reboot, rgb_color{28, 60, 200, 255});

        DrawGroove(20.0f, canvasWidth - 20.0f, 90.0f);

        float itemW = 100.0f;
        float itemH = 110.0f;
        float startX = 30.0f;
        float currentY = 115.0f;
        float spacingX = 24.0f;
        float spacingY = 20.0f;

        int32 cols = static_cast<int32>((Bounds().Width() - (startX * 2.0f)) / (itemW + spacingX));
        if (cols < 1) cols = 1;

        std::vector<DrawerItem*> favoriteItems;
        std::vector<DrawerItem*> standardItems;
        for (int32 i = 0; i < fItemsList.CountItems(); i++) {
            DrawerItem* item = (DrawerItem*)fItemsList.ItemAt(i);
            BPath itemPath(&item->ref);
            std::string pathKey(itemPath.Path());
            if (gFavoritePaths.find(pathKey) != gFavoritePaths.end())
                favoriteItems.push_back(item);
            else
                standardItems.push_back(item);
        }

        // (the same grid, in the same places, as the plain drawer: the clicks are worked out from those)
        for (int pass = 0; pass < 2; ++pass) {
            std::vector<DrawerItem*>& list = pass == 0 ? favoriteItems : standardItems;
            if (pass == 0 && list.empty()) continue;
            SetDrawingMode(B_OP_COPY);
            // (each tab hangs from the groove above it: the header's, or the one after the favorites)
            DrawSectionTab(pass == 0 ? "Favorites" : "Applications", startX,
                (pass == 1 && !favoriteItems.empty()) ? currentY - 1.0f : 93.0f);
            currentY += 25.0f;

            SetFont(be_plain_font);
            SetFontSize(11.0f);
            for (size_t i = 0; i < list.size(); i++) {
                const int32 c = i % cols;
                const int32 r = i / cols;
                const float x = startX + (c * (itemW + spacingX));
                const float y = currentY + (r * (itemH + spacingY));
                const BRect itemBounds(x, y, x + itemW, y + itemH);
                fHitRects.push_back(itemBounds);
                if (y + itemH < updateRect.top - 4.0f || y > updateRect.bottom + 4.0f) continue;   // (not in view)

                const bool hovered = itemBounds.Contains(cursorPoint);
                noteLit(static_cast<int32>(fHitRects.size()) - 1, itemBounds, hovered);
                if (hovered) DrawRaisedPill(itemBounds, 16, lit);
                DrawerItem* item = list[i];
                if (item->icon) {
                    SetDrawingMode(B_OP_ALPHA);
                    SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
                    DrawBitmap(item->icon, BPoint(x + (itemW / 2.0f) - 24.0f, y + 15.0f));
                }
                DrawAppLabel(item->name, x, y, itemW, hovered);
            }

            const int32 rows = (list.size() + cols - 1) / cols;
            if (pass == 0) {
                currentY += (rows * (itemH + spacingY)) + 15.0f;
                DrawGroove(startX, canvasWidth - startX, currentY - 5.0f);
            } else {
                const float targetVirtualHeight = currentY + (rows * (itemH + spacingY)) + 40.0f;
                if (std::fabs(Bounds().Height() - targetVirtualHeight) > 0.5f)
                    ResizeTo(Bounds().Width(), targetVirtualHeight);
                UpdateScrollRange(targetVirtualHeight);
            }
        }
    }

    // Scrolling carries the painted picture (the lit cell with it) to a new place under the pointer, which has not moved: the
    // cell the pointer is over now has to light, and the one that was lit, unlight.
    virtual void ScrollTo(BPoint where) {
        BView::ScrollTo(where);
        // (over the wallpaper the carried picture is wrong: the wallpaper stays where it is, so everything is drawn again)
        if (gDrawerWallBitmap != nullptr) Invalidate();
        if (!fSnake || fHitRects.empty()) return;
        BPoint at; uint32 buttons = 0;
        GetMouse(&at, &buttons, false);
        const int32 now = HitIndexAt(at);
        if (now == fHoverIdx) return;
        if (fHoverIdx >= 0 && fHoverIdx < (int32)fHitRects.size()) Invalidate(fHitRects[fHoverIdx].InsetByCopy(-3.0f, -3.0f));
        if (now >= 0) Invalidate(fHitRects[now].InsetByCopy(-3.0f, -3.0f));
    }

    // Which button or cell of the last picture a point is over (-1: none).
    int32 HitIndexAt(BPoint point) const {
        for (size_t i = 0; i < fHitRects.size(); ++i)
            if (fHitRects[i].Contains(point)) return static_cast<int32>(i);
        return -1;
    }

    ~DrawerView() {
        delete fRestTimer;
        for (std::map<uint64_t, BBitmap*>::iterator it = fPillCache.begin(); it != fPillCache.end(); ++it)
            delete it->second;
        for (int32 i = 0; i < fItemsList.CountItems(); i++) {
            DrawerItem* item = (DrawerItem*)fItemsList.ItemAt(i);
            if (item) {
                delete item->icon;
                delete item;
            }
        }
    }

    // The item whose cell a point is in, and that cell (the same grid as the drawing and the clicks).
    DrawerItem* ItemUnder(BPoint point, BRect* cell = nullptr) {
        const float itemW = 100.0f, itemH = 110.0f, startX = 30.0f, spacingX = 24.0f, spacingY = 20.0f;
        float currentY = 115.0f;
        int32 cols = static_cast<int32>((Bounds().Width() - (startX * 2.0f)) / (itemW + spacingX));
        if (cols < 1) cols = 1;
        std::vector<DrawerItem*> lists[2];
        for (int32 i = 0; i < fItemsList.CountItems(); i++) {
            DrawerItem* item = (DrawerItem*)fItemsList.ItemAt(i);
            BPath path(&item->ref);
            lists[gFavoritePaths.count(path.Path() != nullptr ? path.Path() : "") != 0 ? 0 : 1].push_back(item);
        }
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 0 && lists[0].empty()) continue;
            currentY += 25.0f;
            for (size_t i = 0; i < lists[pass].size(); i++) {
                const float x = startX + (i % cols) * (itemW + spacingX);
                const float y = currentY + (i / cols) * (itemH + spacingY);
                const BRect bounds(x, y, x + itemW, y + itemH);
                if (bounds.Contains(point)) {
                    if (cell != nullptr) *cell = bounds;
                    return lists[pass][i];
                }
            }
            currentY += ((lists[pass].size() + cols - 1) / cols) * (itemH + spacingY) + 15.0f;
        }
        return nullptr;
    }

    // The pointer moved: resting on a folder for a moment opens its menu.
    void WatchForFolder(BPoint point, uint32 transit) {
        DrawerItem* item = (transit == B_EXITED_VIEW || transit == B_OUTSIDE_VIEW) ? nullptr : ItemUnder(point);
        if (item != nullptr && !item->folder) item = nullptr;
        if (item == fRestsOn) return;
        fRestsOn = item;
        delete fRestTimer;
        fRestTimer = nullptr;
        if (item == nullptr) return;
        BMessage rested('fhov');
        fRestTimer = new BMessageRunner(BMessenger(this), &rested, 400000, 1);
    }

    // While a folder's menu is up (asked by the window, ten times a second): the pointer on another item, outside the menu,
    // closes it, and resting there on a folder opens that one's.
    void CheckFolderMenu() {
        BPoint at;
        uint32 buttons = 0;
        GetMouse(&at, &buttons, false);
        const BPoint screen = ConvertToScreen(at);
        const DrawerItem* item = Window()->Frame().Contains(screen) ? ItemUnder(at) : nullptr;
        if (item == nullptr || item == fMenuOf) { fAwayTicks = 0; return; }
        if (++fAwayTicks < 2 || !CloseDrawerFolderMenuUnlessAt(screen)) return;
        fAwayTicks = 0;
        fMenuOf = nullptr;
        fRestsOn = nullptr;
        WatchForFolder(at, B_INSIDE_VIEW);
    }

    virtual void MouseMoved(BPoint point, uint32 transit, const BMessage* message) {
        WatchForFolder(point, transit);
        // Leaving the window no longer closes it here: HaikuAppDrawerWindow's own
        // 100ms poll does that after a short grace period, so a brief slip past
        // the edge doesn't lose the drawer.
        // The picture only changes when another button or cell becomes the lit one: drawing the whole grid at every
        // movement of the pointer made the drawer flash on a composited desktop (it repainted about fifty times a second).
        if (!fSnake || fHitRects.empty()) { Invalidate(); return; }
        const int32 now = (transit == B_EXITED_VIEW || transit == B_OUTSIDE_VIEW) ? -1 : HitIndexAt(point);
        if (now == fHoverIdx) return;
        if (fHoverIdx >= 0 && fHoverIdx < (int32)fHitRects.size()) Invalidate(fHitRects[fHoverIdx].InsetByCopy(-3.0f, -3.0f));
        if (now >= 0) Invalidate(fHitRects[now].InsetByCopy(-3.0f, -3.0f));
        // (fHoverIdx changes when the drawing happens, see DrawSnake())
    }


    static bool CompareDrawerItems(const DrawerItem* a, const DrawerItem* b) {
        BString nameA(a->name);
        BString nameB(b->name);
        return nameA.ICompare(nameB) < 0;
    }

    void KeyDown(const char* bytes, int32 numBytes)
	{
	    if (numBytes == 1) {
	        // Intercept standard ascii / character byte maps
	        switch (bytes[0]) {
	            case B_ESCAPE:
	            case B_SPACE:
	            {
	                if (Window()) {
	                    Window()->Quit();
	                }
	                return;
	            }
	        }
	    }

	    // Pass any other keystrokes up to the base class handler loop safely
	    BView::KeyDown(bytes, numBytes);
	}



	void ProcessAndAddItem(BEntry& entry, const char* overrideName, std::vector<DrawerItem*>& targetVector, BEntry* parentEntry = nullptr) {
	    char name[B_FILE_NAME_LENGTH];
	    if (overrideName != nullptr) {
	        strncpy(name, overrideName, B_FILE_NAME_LENGTH);
	    } else {
	        if (entry.GetName(name) != B_OK) return;
	    }

	    DrawerItem* item = new DrawerItem();
	    item->name = name;
	    entry.GetRef(&item->ref);
	    item->folder = entry.IsDirectory();

	    item->icon = new BBitmap(BRect(0, 0, 47, 47), B_RGBA32);
	    bool iconLoaded = false;

	    // 0. The icon the user gave this app in the dock ("Edit Icon"), found by the program's signature or its path
	    // (the keys the dock keeps it under)
	    {
	        const std::string key = ChosenIconKeyOfProgram(entry, parentEntry);
	        if (!key.empty()) {
	            BBitmap* chosen = BitmapFromIconData(AppIconData(key), 48);
	            if (chosen != nullptr) {
	                delete item->icon;
	                item->icon = chosen;
	                iconLoaded = true;
	            }
	        }
	    }

	    // (a folder without an icon of its own: the system's folder icon. BNodeInfo::GetTrackerIcon() refuses this size.)
	    if (!iconLoaded && item->folder) {
	        BNode folderNode(&entry);
	        BNodeInfo folderInfo(&folderNode);
	        iconLoaded = folderInfo.GetIcon(item->icon, B_LARGE_ICON) == B_OK
	            || BMimeType("application/x-vnd.Be-directory").GetIcon(item->icon, B_LARGE_ICON) == B_OK;
	    }

	    // 1. Try to read the native icon from the executable binary itself
	    BNodeInfo nodeInfo;
	    BNode node(&entry);
	    if (!iconLoaded && nodeInfo.SetTo(&node) == B_OK) {
	        if (nodeInfo.GetIcon(item->icon, B_LARGE_ICON) == B_OK) {
	            iconLoaded = true;
	        }
	    }

	    // --- NEW FALLBACK BLOCK: Fall back to the parent folder's icon if the binary has none ---
	    if (!iconLoaded && parentEntry != nullptr) {
	        BNode parentNode(parentEntry);
	        BNodeInfo parentNodeInfo(&parentNode);
	        if (parentNodeInfo.InitCheck() == B_OK) {
	            if (parentNodeInfo.GetIcon(item->icon, B_LARGE_ICON) == B_OK) {
	                iconLoaded = true;
	            }
	        }
	    }

	    // 2. Generic System Asset Fallback
	    if (!iconLoaded) {
	        BMimeType genericMime("application/octet-stream");
	        if (genericMime.InitCheck() != B_OK || genericMime.GetIcon(item->icon, B_LARGE_ICON) != B_OK) {
	            delete item->icon;
	            item->icon = nullptr;
	        }
	    }

	    targetVector.push_back(item);
	}



	void ScanSystemDirectories() {
	    std::vector<DrawerItem*> temporarySortedVector;
	    ForEachProgram([&](BEntry& entry, const char* name, BEntry* parent) {
	        ProcessAndAddItem(entry, name, temporarySortedVector, parent);
	    });

	    // 2. Perform Case-Insensitive Alphabetical Sorting across the entire combined list
	    std::sort(temporarySortedVector.begin(), temporarySortedVector.end(), CompareDrawerItems);

	    // 3. Move perfectly organized pointers into native BList architecture
	    for (size_t i = 0; i < temporarySortedVector.size(); ++i) {
	        fItemsList.AddItem(temporarySortedVector[i]);
	    }
	}


    virtual void Draw(BRect updateRect) {
        if (getenv("HDESKTOP_DEBUG_DRAW") != nullptr) {      // how often the drawer redraws (and which part)
            static bigtime_t lastDraw = 0; const bigtime_t now = system_time();
            fprintf(stderr, "[drawer draw] +%lld ms rect %.0f,%.0f-%.0f,%.0f\n", (long long)((now - lastDraw) / 1000), updateRect.left, updateRect.top, updateRect.right, updateRect.bottom);
            lastDraw = now;
        }
        if (fSnake) {
            DrawSnake(updateRect);
            return;
        }
        // =========================================================================
        // NEW STRUCTURAL HEADER SECTION
        // =========================================================================
        float canvasWidth = Bounds().Width();

        // 1. Draw Centered Title Text
        SetFont(be_bold_font);
        SetFontSize(20.0f);
        SetHighColor(rgb_color{220, 225, 235, 255}); // Clean crisp white/silver

        BString titleStr("hDesktop");
        float titleWidth = StringWidth(titleStr.String());
        BPoint titlePos((canvasWidth - titleWidth) / 2.0f, 30.0f);
        DrawString(titleStr.String(), titlePos);

        // Power buttons stay safely on the far left side
        BRect shutdownSysRect(30.0f, 45.0f, 110.0f, 76.0f); // Shifted over to start at X=30
        BRect rebootSysRect(120.0f, 45.0f, 215.0f, 76.0f);

        // Fetch active cursor coordinates for interface tracking
        BPoint cursorPoint;
        uint32 transitButtons;
        GetMouse(&cursorPoint, &transitButtons, false);
        SetDrawingMode(B_OP_ALPHA);

        // --- DRAW SHUTDOWN BUTTON ---
        if (shutdownSysRect.Contains(cursorPoint)) {
            SetHighColor(rgb_color{220, 60, 60, 45}); // Soft red hover glow
            FillRect(shutdownSysRect);
            SetHighColor(rgb_color{255, 90, 90, 255});
        } else {
            SetHighColor(rgb_color{35, 36, 42, 255}); // Dark matte base
            FillRect(shutdownSysRect);
            SetHighColor(rgb_color{210, 100, 100, 255});
        }
        StrokeRect(shutdownSysRect);

        SetFont(be_plain_font);
        SetFontSize(11.0f);
        BString shutText("Power off");
        float shutTextW = StringWidth(shutText.String());
        DrawString(shutText.String(), BPoint(shutdownSysRect.left + (shutdownSysRect.Width() - shutTextW) / 2.0f, 64.0f));

        // --- DRAW REBOOT BUTTON ---
        if (rebootSysRect.Contains(cursorPoint)) {
            SetHighColor(rgb_color{60, 140, 220, 45}); // Soft blue hover glow
            FillRect(rebootSysRect);
            SetHighColor(rgb_color{90, 175, 255, 255});
        } else {
            SetHighColor(rgb_color{35, 36, 42, 255});
            FillRect(rebootSysRect);
            SetHighColor(rgb_color{100, 160, 220, 255});
        }
        StrokeRect(rebootSysRect);

        BString rebootText("Restart system");
        float rebootTextW = StringWidth(rebootText.String());
        DrawString(rebootText.String(), BPoint(rebootSysRect.left + (rebootSysRect.Width() - rebootTextW) / 2.0f, 64.0f));

        // 5. Draw Separator Line Accent
        SetHighColor(rgb_color{50, 52, 60, 255}); // Sleek dark baseline border
        StrokeLine(BPoint(20.0f, 90.0f), BPoint(canvasWidth - 20.0f, 90.0f));
        SetHighColor(rgb_color{120, 130, 150, 20}); // Soft ambient highlight
        StrokeLine(BPoint(20.0f, 91.0f), BPoint(canvasWidth - 20.0f, 91.0f));

        // =========================================================================
        // ADJUSTED MULTI-SECTION APPLICATION GRID PIPELINE
        // =========================================================================
        float itemW = 100.0f;
        float itemH = 110.0f;
        float startX = 30.0f;
        float currentY = 115.0f; // Track active height positions dynamically
        float spacingX = 24.0f;
        float spacingY = 20.0f;

        int32 cols = static_cast<int32>((Bounds().Width() - (startX * 2.0f)) / (itemW + spacingX));
        if (cols < 1) cols = 1;

        // Reset tracking modes for icon card hover metrics
        SetFont(be_plain_font);
        SetFontSize(11.0f);

        // 1. Separate your source lists dynamically
        std::vector<DrawerItem*> favoriteItems;
        std::vector<DrawerItem*> standardItems;

        for (int32 i = 0; i < fItemsList.CountItems(); i++) {
            DrawerItem* item = (DrawerItem*)fItemsList.ItemAt(i);
            BPath itemPath(&item->ref);
            std::string pathKey(itemPath.Path());

            if (gFavoritePaths.find(pathKey) != gFavoritePaths.end()) {
                favoriteItems.push_back(item);
            } else {
                standardItems.push_back(item);
            }
        }

        // =========================================================================
        // PASS A: RENDER PINNED FAVORITES GRID
        // =========================================================================
        if (!favoriteItems.empty()) {
            SetFont(be_bold_font);
            SetFontSize(12.0f);
            SetHighColor(rgb_color{130, 145, 180, 200}); // Dim slate text
            DrawString("Favorites", BPoint(startX, currentY + 10.0f));
            currentY += 25.0f;

            SetFont(be_plain_font);
            SetFontSize(11.0f);

            for (size_t i = 0; i < favoriteItems.size(); i++) {
                int32 c = i % cols;
                int32 r = i / cols;

                float x = startX + (c * (itemW + spacingX));
                float y = currentY + (r * (itemH + spacingY));
                BRect itemBounds(x, y, x + itemW, y + itemH);

                // Highlight Hover
                if (itemBounds.Contains(cursorPoint)) {
                    SetDrawingMode(B_OP_ALPHA);
                    SetHighColor(rgb_color{100, 140, 220, 30}); // Soft blue highlight glow
                    FillRect(itemBounds);
                    SetHighColor(rgb_color{130, 160, 220, 70});
                    StrokeRect(itemBounds);
                }

                DrawerItem* item = favoriteItems[i];
                if (item->icon) {
                    SetDrawingMode(B_OP_ALPHA);
                    DrawBitmap(item->icon, BPoint(x + (itemW / 2.0f) - 24.0f, y + 15.0f));
                }

                SetHighColor(rgb_color{240, 240, 245, 255});
                BString truncatedName = item->name;
                TruncateString(&truncatedName, B_TRUNCATE_END, itemW - 10.0f);
                float textW = StringWidth(truncatedName.String());
                DrawString(truncatedName.String(), BPoint(x + (itemW / 2.0f) - (textW / 2.0f), y + 90.0f));
            }

            int32 favRows = (favoriteItems.size() + cols - 1) / cols;
            currentY += (favRows * (itemH + spacingY)) + 15.0f;

            // Draw clean secondary dividing line separating lists
            SetHighColor(rgb_color{50, 52, 60, 120});
            StrokeLine(BPoint(startX, currentY - 5.0f), BPoint(canvasWidth - startX, currentY - 5.0f));
        }

        // =========================================================================
        // PASS B: RENDER REMAINING STANDARD APPLICATIONS GRID
        // =========================================================================
        SetFont(be_bold_font);
        SetFontSize(12.0f);
        SetHighColor(rgb_color{120, 125, 135, 180});
        DrawString("Applications", BPoint(startX, currentY + 10.0f));
        currentY += 25.0f;

        SetFont(be_plain_font);
        SetFontSize(11.0f);

        for (size_t i = 0; i < standardItems.size(); i++) {
            int32 c = i % cols;
            int32 r = i / cols;

            float x = startX + (c * (itemW + spacingX));
            float y = currentY + (r * (itemH + spacingY));
            BRect itemBounds(x, y, x + itemW, y + itemH);

            if (itemBounds.Contains(cursorPoint)) {
                SetDrawingMode(B_OP_ALPHA);
                SetHighColor(rgb_color{100, 110, 140, 30});
                FillRect(itemBounds);
                SetHighColor(rgb_color{130, 145, 180, 70});
                StrokeRect(itemBounds);
            }

            DrawerItem* item = standardItems[i];
            if (item->icon) {
                SetDrawingMode(B_OP_ALPHA);
                DrawBitmap(item->icon, BPoint(x + (itemW / 2.0f) - 24.0f, y + 15.0f));
            }

            SetHighColor(rgb_color{240, 240, 245, 255});
            BString truncatedName = item->name;
            TruncateString(&truncatedName, B_TRUNCATE_END, itemW - 10.0f);
            float textW = StringWidth(truncatedName.String());
            DrawString(truncatedName.String(), BPoint(x + (itemW / 2.0f) - (textW / 2.0f), y + 90.0f));
        }

        // Recalculate virtual container height correctly to scale scrolling properties
        int32 stdRows = (standardItems.size() + cols - 1) / cols;
        float targetVirtualHeight = currentY + (stdRows * (itemH + spacingY)) + 40.0f;

        if (Bounds().Height() != targetVirtualHeight) {
            ResizeTo(Bounds().Width(), targetVirtualHeight);
        }
        UpdateScrollRange(targetVirtualHeight);

    }


		virtual void MessageReceived(BMessage* message) {
		    switch (message->what) {

		        case 'tfav': {
		            const char* pathStr = nullptr;
		            if (message->FindString("path", &pathStr) == B_OK && pathStr != nullptr) {
		                std::string targetKey(pathStr);

		                std::set<std::string>::iterator it = gFavoritePaths.find(targetKey);
		                if (it != gFavoritePaths.end()) {
		                    gFavoritePaths.erase(it);
		                } else {
		                    gFavoritePaths.insert(targetKey);
		                }

		                // Write the message flattening block safely back down to disk
		                SaveConfiguration();

		                // Signal an internal redrawing pass
		                Invalidate();
		            }
		            break;
		        }


		        case 'fhov': {
		            BPoint at;
		            uint32 buttons = 0;
		            GetMouse(&at, &buttons, false);
		            BRect cell;
		            DrawerItem* item = ItemUnder(at, &cell);
		            if (item != nullptr && item == fRestsOn && buttons == 0 && atomic_get(&gDrawerFolderMenuOpen) == 0) {
		                fMenuOf = item;
		                fAwayTicks = 0;
		                // beside the icon, so that it stays in view
		                OpenDrawerFolderMenu(item->ref, ConvertToScreen(BPoint(cell.left + cell.Width() / 2.0f + 30.0f,
		                    cell.top + 15.0f)), BMessenger(Window()));
		            }
		            break;
		        }

		        case B_MOUSE_WHEEL_CHANGED: {
		            float deltaY = 0.0f;

		            // Extract the vertical wheel movement delta
		            if (message->FindFloat("be:wheel_delta_y", &deltaY) == B_OK && deltaY != 0.0f) {
		                // Multiplier to increase scrolling speed (adjust 30.0f to taste)
		                float scrollSpeedMultiplier = 30.0f;
		                float scrollAmount = deltaY * scrollSpeedMultiplier;

		                // Option A: If your view is hosted directly in a standard BScrollView
		                if (VBar()) {
		                    float currentVal = VBar()->Value();
		                    VBar()->SetValue(currentVal + scrollAmount);
		                }
		                // Option B: If your view handles its own internal drawing offset bounds
		                else {
		                    ScrollBy(0.0f, scrollAmount);
		                }
		            }
		            break;
		        }
		        default:
		            // Pass unhandled messages up to the base class
		            BView::MessageReceived(message);
		            break;
		    }
		}

    virtual void MouseDown(BPoint point) {
        float canvasWidth = Bounds().Width();

        // Define Action Header Click Target Boundaries
        // --- Coordinates mirrored to match Draw view layout modifications ---
        BRect configIconRect(canvasWidth - 62.0f, 45.0f, canvasWidth - 31.0f, 76.0f);
        BRect exitIconRect(canvasWidth - 103.0f, 45.0f, canvasWidth - 72.0f, 76.0f);

        BRect shutdownSysRect = ShutdownRect();
        BRect rebootSysRect = RebootRect();


        // --- INTERCEPT SHUTDOWN SYSTEM TRACKER ---
        if (shutdownSysRect.Contains(point)) {

            
#ifdef HD_VITRUVIAN
            HdShutDown(false);
#else
            std::system("shutdown &");
#endif

            if (Window()) {
                Window()->Quit();
            }

            return;
        }

        // --- INTERCEPT REBOOT SYSTEM TRACKER ---
        if (rebootSysRect.Contains(point)) {
            
#ifdef HD_VITRUVIAN
            HdShutDown(true);
#else
            std::system("shutdown -r &");
#endif

            if (Window()) {
                Window()->Quit();
            }

            return;
        }


        // =========================================================================
        // 3. Process Standard Grid Icon Coordinates
        // =========================================================================
        float itemW = 100.0f;
        float itemH = 110.0f;
        float startX = 30.0f;
        float currentY = 115.0f;
        float spacingX = 24.0f;
        float spacingY = 20.0f;

        int32 cols = static_cast<int32>((Bounds().Width() - (startX * 2.0f)) / (itemW + spacingX));
        if (cols < 1) cols = 1;

        uint32 buttons = 0;
        if (Window() && Window()->CurrentMessage()) {
            Window()->CurrentMessage()->FindInt32("buttons", (int32*)&buttons);
        }

        // Split tracking groups to match Draw locations identically
        std::vector<DrawerItem*> favoriteItems;
        std::vector<DrawerItem*> standardItems;

        for (int32 i = 0; i < fItemsList.CountItems(); i++) {
            DrawerItem* item = (DrawerItem*)fItemsList.ItemAt(i);
            BPath itemPath(&item->ref);
            std::string pathKey(itemPath.Path());

            if (gFavoritePaths.find(pathKey) != gFavoritePaths.end()) {
                favoriteItems.push_back(item);
            } else {
                standardItems.push_back(item);
            }
        }

        // --- CHECK TARGETS A: EVAPORATE FAVORITES SECTOR CLICK ACTION ---
        if (!favoriteItems.empty()) {
            currentY += 25.0f; // Header Text Padding
            for (size_t i = 0; i < favoriteItems.size(); i++) {
                int32 c = i % cols;
                int32 r = i / cols;

                float x = startX + (c * (itemW + spacingX));
                float y = currentY + (r * (itemH + spacingY));
                BRect itemBounds(x, y, x + itemW, y + itemH);

                if (itemBounds.Contains(point)) {
                    DrawerItem* item = favoriteItems[i];
                    BPath itemPath(&item->ref);
                    std::string pathKey(itemPath.Path());

                    if (buttons & B_SECONDARY_MOUSE_BUTTON) {
                        PillPopupMenu* contextMenu = new PillPopupMenu("Context", false, false);
                        BMessage* toggleMsg = new BMessage('tfav');
                        toggleMsg->AddString("path", pathKey.c_str());
                        contextMenu->AddItem(new BMenuItem("Remove Favorite", toggleMsg));
                        contextMenu->SetTargetForItems(this);
                        contextMenu->Go(ConvertToScreen(point), true, true, true);
                        return;
                    }
                    if (buttons & B_PRIMARY_MOUSE_BUTTON) {
                        be_roster->Launch(&item->ref);
                        if (Window()) Window()->Quit();
                        return;
                    }
                }
            }
            int32 favRows = (favoriteItems.size() + cols - 1) / cols;
            currentY += (favRows * (itemH + spacingY)) + 15.0f;
        }

        // --- CHECK TARGETS B: EVAPORATE STANDARD SECTOR CLICK ACTION ---
        currentY += 25.0f; // Header Text Padding
        for (size_t i = 0; i < standardItems.size(); i++) {
            int32 c = i % cols;
            int32 r = i / cols;

            float x = startX + (c * (itemW + spacingX));
            float y = currentY + (r * (itemH + spacingY));
            BRect itemBounds(x, y, x + itemW, y + itemH);

            if (itemBounds.Contains(point)) {
                DrawerItem* item = standardItems[i];
                BPath itemPath(&item->ref);
                std::string pathKey(itemPath.Path());

                if (buttons & B_SECONDARY_MOUSE_BUTTON) {
                    PillPopupMenu* contextMenu = new PillPopupMenu("Context", false, false);
                    BMessage* toggleMsg = new BMessage('tfav');
                    toggleMsg->AddString("path", pathKey.c_str());
                    contextMenu->AddItem(new BMenuItem("Add Favorite", toggleMsg));
                    contextMenu->SetTargetForItems(this);
                    contextMenu->Go(ConvertToScreen(point), true, true, true);
                    return;
                }

                if (buttons & B_PRIMARY_MOUSE_BUTTON) {
                    be_roster->Launch(&item->ref);
                    if (Window()) Window()->Quit();
                    return;
                }
            }
        }
    }
};

// =========================================================================
// NATIVE BWINDOW BORDERLESS COMPONENT LAYOUT (DYNAMIC WIDTH MATRIX MANAGER)
// =========================================================================
// The drawer's panel in the Snake look: the lavender fill, with its four corners rounded. The drawer has a fixed size and
// place, so the screen behind it is read only at the four corners (a small square each, before the window is shown), and
// each is drawn over the fill with the panel's own curve cut out of it. The scrolling grid sits inside, clear of the edge.
class DrawerFrameView : public BView {
public:
    static const int kCorner = 22;      // the corners' radius

    DrawerFrameView(BRect frame, BRect screenFrame)
        : BView(frame, "DrawerFrame", B_FOLLOW_ALL, B_WILL_DRAW), fPanel(nullptr), fWall(nullptr) {
        SetViewColor(DrawerFill());
        for (int i = 0; i < 4; ++i) fCorner[i] = nullptr;
        if (DrawerIsTranslucent()) {
            // On a composited desktop the window is see-through: the whole panel is one picture, the fill with its own alpha
            // (not premultiplied) and the four corners cut out of it, so nothing of the screen behind has to be read.
            SetViewColor(B_TRANSPARENT_COLOR);
            const int w = static_cast<int>(frame.Width()) + 1, h = static_cast<int>(frame.Height()) + 1;
            fPanel = new BBitmap(BRect(0, 0, w - 1, h - 1), B_RGBA32);
            const rgb_color fillColor = DrawerFill();
            const float opacity = 1.0f - gDrawerTransparency / 100.0f;
            for (int py = 0; py < h; ++py) {
                uint8* row = static_cast<uint8*>(fPanel->Bits()) + py * fPanel->BytesPerRow();
                const float fy = std::min(py, h - 1 - py) + 0.5f;
                for (int px = 0; px < w; ++px) {
                    const float fx = std::min(px, w - 1 - px) + 0.5f;
                    float cover = 1.0f;
                    if (fx < kCorner && fy < kCorner)
                        cover = NavUI::Clamp01(0.5f + kCorner - std::sqrt((kCorner - fx) * (kCorner - fx) + (kCorner - fy) * (kCorner - fy)));
                    row[px * 4 + 0] = fillColor.blue; row[px * 4 + 1] = fillColor.green; row[px * 4 + 2] = fillColor.red;
                    row[px * 4 + 3] = static_cast<uint8>(std::lround(255.0f * opacity * cover));
                }
            }
            gDrawerPanelBitmap = fPanel;
            return;
        }
        if (!gCompositor && gDrawerTransparency > 0) {
            // no compositor: the Desktop's wallpaper behind the panel, shown through the fill by the transparency set
            const BBitmap* wall = DesktopWallpaperRegion(screenFrame);
            if (wall != nullptr) {
                fWall = new BBitmap(wall->Bounds(), B_RGB32);
                const rgb_color fillColor = DrawerFill();
                const float keep = gDrawerTransparency / 100.0f;      // how much of the wallpaper shows
                const int w = static_cast<int>(wall->Bounds().Width()) + 1, h = static_cast<int>(wall->Bounds().Height()) + 1;
                for (int py = 0; py < h; ++py) {
                    const uint8* from = static_cast<const uint8*>(wall->Bits()) + py * wall->BytesPerRow();
                    uint8* to = static_cast<uint8*>(fWall->Bits()) + py * fWall->BytesPerRow();
                    for (int px = 0; px < w; ++px) {
                        to[px * 4 + 0] = static_cast<uint8>(fillColor.blue + (from[px * 4 + 0] - fillColor.blue) * keep + 0.5f);
                        to[px * 4 + 1] = static_cast<uint8>(fillColor.green + (from[px * 4 + 1] - fillColor.green) * keep + 0.5f);
                        to[px * 4 + 2] = static_cast<uint8>(fillColor.red + (from[px * 4 + 2] - fillColor.red) * keep + 0.5f);
                        to[px * 4 + 3] = 255;
                    }
                }
                gDrawerWallBitmap = fWall;
            }
        }
        for (int i = 0; i < 4; ++i) {
            const bool right = (i & 1) != 0, bottom = (i & 2) != 0;
            const float x = right ? screenFrame.right - (kCorner - 1) : screenFrame.left;
            const float y = bottom ? screenFrame.bottom - (kCorner - 1) : screenFrame.top;
            BBitmap* shot = CaptureScreenBehind(BRect(x, y, x + kCorner - 1, y + kCorner - 1));
            if (shot == nullptr || !shot->IsValid()) { delete shot; continue; }
            BBitmap* corner = new BBitmap(BRect(0, 0, kCorner - 1, kCorner - 1), B_RGBA32);
            const BRect shotBounds = shot->Bounds();
            for (int py = 0; py < kCorner; ++py) {
                for (int px = 0; px < kCorner; ++px) {
                    // how far the pixel is from the corner's point, as if the corner were the top left one
                    const float fx = (right ? kCorner - 1 - px : px) + 0.5f, fy = (bottom ? kCorner - 1 - py : py) + 0.5f;
                    const float inside = NavUI::Clamp01(0.5f + kCorner - std::sqrt((kCorner - fx) * (kCorner - fx)
                        + (kCorner - fy) * (kCorner - fy)));
                    uint8* dst = static_cast<uint8*>(corner->Bits()) + py * corner->BytesPerRow() + px * 4;
                    const int sx = std::min(px, static_cast<int>(shotBounds.Width())), sy = std::min(py, static_cast<int>(shotBounds.Height()));
                    const uint8* src = static_cast<const uint8*>(shot->Bits()) + sy * shot->BytesPerRow() + sx * 4;
                    dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2];
                    dst[3] = static_cast<uint8>(std::lround((1.0f - inside) * 255.0f));
                }
            }
            delete shot;
            fCorner[i] = corner;
        }
    }

    ~DrawerFrameView() {
        if (gDrawerWallBitmap == fWall) gDrawerWallBitmap = nullptr;
        if (gDrawerPanelBitmap == fPanel) gDrawerPanelBitmap = nullptr;
        for (int i = 0; i < 4; ++i) delete fCorner[i];
        delete fPanel;
        delete fWall;
    }


    virtual void Draw(BRect updateRect) {
        if (fPanel != nullptr) {
            SetDrawingMode(B_OP_COPY);
            const BRect r = updateRect & fPanel->Bounds();
            if (r.IsValid()) DrawBitmap(fPanel, r, r);
            return;
        }
        SetDrawingMode(B_OP_COPY);
        if (fWall != nullptr) {
            const BRect r = updateRect & fWall->Bounds();
            if (r.IsValid()) DrawBitmap(fWall, r, r);
        } else {
            SetHighColor(DrawerFill());
            FillRect(Bounds());
        }
        SetDrawingMode(B_OP_ALPHA);
        SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        for (int i = 0; i < 4; ++i) {
            if (fCorner[i] == nullptr) continue;
            const BRect b = Bounds();
            DrawBitmap(fCorner[i], BPoint((i & 1) ? b.right - (kCorner - 1) : b.left, (i & 2) ? b.bottom - (kCorner - 1) : b.top));
        }
    }

private:
    BBitmap* fCorner[4];
    BBitmap* fPanel;      // the see-through panel's picture (composited desktop), or nullptr
    BBitmap* fWall;       // without a compositor: the fill over the Desktop's wallpaper, or nullptr
};


// The drawer's scroll bar in the Snake look: the system's scroll bar paints a dark trough of its own, which shows as a black box
// in the panel. This one draws what the panel has under it (the see-through picture, the wallpaper, or the plain fill) and only
// the thumb, a rounded pill.
class WallScrollBar : public BScrollBar {
public:
    WallScrollBar(BRect frame, BView* target)
        : BScrollBar(frame, "DashboardScrollBar", target, 0.0f, 0.0f, B_VERTICAL), fGrab(-1.0f) {
        SetViewColor(DrawerIsTranslucent() ? DrawerPanelColor() : B_TRANSPARENT_COLOR);
    }

    virtual void Draw(BRect updateRect) {
        if (Window() == nullptr) return;
        SetDrawingMode(B_OP_COPY);                   // (copies the panel's alpha too)
        const BBitmap* under = gDrawerPanelBitmap != nullptr ? gDrawerPanelBitmap : gDrawerWallBitmap;
        if (under != nullptr) {
            const BPoint at = ConvertToScreen(BPoint(0, 0)) - Window()->Frame().LeftTop();
            const BRect source = Bounds().OffsetByCopy(at) & under->Bounds();
            if (source.IsValid()) DrawBitmap(under, source, source.OffsetByCopy(-at));
        } else {
            SetHighColor(DrawerFill());
            FillRect(Bounds());
        }
        const BRect thumb = ThumbRect();
        if (!thumb.IsValid()) return;
        rgb_color color = DrawerHot();
        SetDrawingMode(B_OP_ALPHA);
        SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        color.alpha = 210;
        SetHighColor(color);
        FillRoundRect(thumb, 5.0f, 5.0f);
        SetHighColor(255, 255, 255, 120);
        StrokeRoundRect(thumb, 5.0f, 5.0f);
    }

    virtual void ValueChanged(float value) {
        BScrollBar::ValueChanged(value);
        Invalidate();
    }

    virtual void MouseDown(BPoint where) {
        const BRect thumb = ThumbRect();
        if (!thumb.IsValid()) return;
        if (thumb.Contains(where)) {
            fGrab = where.y - thumb.top;
            SetMouseEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
        } else {
            float small, large;
            GetSteps(&small, &large);
            SetValue(Value() + (where.y < thumb.top ? -large : large));
        }
    }

    virtual void MouseMoved(BPoint where, uint32, const BMessage*) {
        if (fGrab < 0.0f) return;
        const BRect thumb = ThumbRect();
        float low, high;
        GetRange(&low, &high);
        const float track = Bounds().Height() + 1.0f - 4.0f - thumb.Height();
        if (track <= 0.0f || high <= low) return;
        SetValue(low + (where.y - fGrab - 2.0f) / track * (high - low));
    }

    virtual void MouseUp(BPoint) { fGrab = -1.0f; }

private:
    BRect ThumbRect() const {
        float low, high;
        GetRange(&low, &high);
        if (high <= low) return BRect();
        const float track = Bounds().Height() + 1.0f - 4.0f;
        const float length = std::max(28.0f, std::min(1.0f, Proportion()) * track);
        const float top = 2.0f + (Value() - low) / (high - low) * (track - length);
        return BRect(Bounds().left + 3.0f, top, Bounds().right - 3.0f, top + length);
    }

    float fGrab;      // where in the thumb it was taken (while dragging), else -1
};


class HaikuAppDrawerWindow : public BWindow {
private:
    BMessageRunner* fHoverTicker;
    bool            fMouseHasEntered; // Safety check flag
    bigtime_t       fLeftTime;        // when the pointer last left the drawer (0 = it's inside / near the dock)
    // How long the pointer may stay off the drawer before it closes -- a
    // brief slip past the edge shouldn't lose it (the Linux build waits the same).
    static constexpr bigtime_t kCloseDelayUs = 250000;

public:
    HaikuAppDrawerWindow(float screenH)
        : BWindow(BRect(0, 0, 100, 100), "App Dashboard Menu",
                  B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
                  B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_CLOSE_ON_ESCAPE
                  | (NavUI::SnakeLookPreference() && DrawerIsTranslucent() ? (uint32)B_TRANSPARENT_WINDOW : 0u)),
          fHoverTicker(nullptr),
          fMouseHasEntered(false), // Initially false so it won't instant-close
          fLeftTime(0) {

        BScreen activeScreen(this);
        BRect screenFrame = PrimaryFrame();

        float horizontalMarginGap = 40.0f;
        float targetPanelWidth = screenFrame.Width() - (horizontalMarginGap * 2.0f);
        float targetPanelHeight = screenH - 200.0f;

        // Leave room for the dock on whichever edge it's pinned to: a small
        // 30px gap on the free edge, a larger 170px gap on the dock's edge.
        float topY = (gDockLocation == kDockLocationTop) ? 170.0f : 30.0f;
        MoveTo(screenFrame.left + horizontalMarginGap, topY);
        ResizeTo(targetPanelWidth, targetPanelHeight);

        if (NavUI::SnakeLookPreference()) {
            // the Snake look: a lavender panel with round corners, and the scrolling grid set in from its edge
            DrawerFrameView* panel = new DrawerFrameView(Bounds(), Frame());
            AddChild(panel);
            const float inset = 12.0f;
            BRect inner = Bounds().InsetByCopy(inset, inset);
            inner.right -= B_V_SCROLL_BAR_WIDTH;
            // the view and its own scroll bar, which draws no dark trough. The view makes itself as tall as its contents, so it
            // lies in a plain view of the visible size, which clips it (as a scroll view would).
            BView* clip = new BView(inner, "DrawerClip", B_FOLLOW_ALL, 0);
            clip->SetViewColor(DrawerIsTranslucent() ? DrawerPanelColor()
                : gDrawerWallBitmap != nullptr ? B_TRANSPARENT_COLOR : DrawerFill());
            panel->AddChild(clip);
            DrawerView* drawerView = new DrawerView(BRect(0, 0, inner.Width(), inner.Height()));
            clip->AddChild(drawerView);
            WallScrollBar* bar = new WallScrollBar(BRect(inner.right + 1.0f, inner.top, inner.right + B_V_SCROLL_BAR_WIDTH,
                inner.bottom), drawerView);
            panel->AddChild(bar);
            bar->SetTarget(drawerView);
            drawerView->fOwnBar = bar;
        } else {
            BRect bounds = Bounds();
            bounds.right -= B_V_SCROLL_BAR_WIDTH;

            DrawerView* drawerView = new DrawerView(bounds);
            BScrollView* scrollView = new BScrollView("DashboardScroll", drawerView,
                B_FOLLOW_ALL, 0, false, true, B_NO_BORDER);

            AddChild(scrollView);
        }

        // Run the position checker 10 times a second
        BMessage tickMessage('tick');
        fHoverTicker = new BMessageRunner(BMessenger(this), &tickMessage, 100000);
    }


    virtual ~HaikuAppDrawerWindow() {
        delete fHoverTicker;
        gActiveDrawerInstance = nullptr;
    }

    virtual void MessageReceived(BMessage* message) {
        switch (message->what) {
            case 'tick': {
                if (IsHidden()) return;

                if (atomic_get(&gDrawerFolderMenuOpen) != 0) {     // (a folder's menu is up: the drawer stays)
                    fLeftTime = 0;
                    if (DrawerView* view = dynamic_cast<DrawerView*>(FindView("DrawerView"))) view->CheckFolderMenu();
                    break;
                }

                BPoint screenMousePos;
                uint32 buttons;

                if (ChildAt(0)) {
                    ChildAt(0)->GetMouse(&screenMousePos, &buttons, false);
                    ChildAt(0)->ConvertToScreen(&screenMousePos);

                    bool isInsideFrame = Frame().Contains(screenMousePos);

                    if (!fMouseHasEntered && isInsideFrame) {
                        fMouseHasEntered = true;
                    }

                    if (isInsideFrame) {
                        fLeftTime = 0;
                    } else {
                        BScreen screen(this);
                        BRect screenFrame = screen.Frame();

                        // Protects the dock area from triggering an auto-close
                        bool mouseNearDock = (gDockLocation == kDockLocationTop)
                            ? (screenMousePos.y <= (screenFrame.top + 100.0f))
                            : (screenMousePos.y >= (screenFrame.bottom - 100.0f));
                        if (mouseNearDock) {
                            fLeftTime = 0;
                            break;
                        }

                        if (fMouseHasEntered) {
                            // Wait out a short grace period before closing; coming
                            // back inside (or onto the dock) in time cancels it.
                            bigtime_t now = system_time();
                            if (fLeftTime == 0) {
                                fLeftTime = now;
                            } else if (now - fLeftTime >= kCloseDelayUs) {
                                PostMessage(B_QUIT_REQUESTED);
                            }
                        }
                    }
                }
                break;
            }
            default:
                BWindow::MessageReceived(message);
                break;
        }
    }


};

// =========================================================================
// WORKSPACE PREVIEW / DRAG-TO-MOVE POPUP
// =========================================================================
// LIVE WINDOW PREVIEW THUMBNAIL POPUP (taskbar hover)
// =========================================================================
// A separate, native BWindow -- the same pattern as WorkspacePreviewWindow
// below, just hover-triggered instead of click-triggered. Deliberately NOT
// drawn inside the dock's own SDL/GL surface: that surface is a small window
// sized tightly to the dock's own content, and growing it to fit a thumbnail
// caused a visible full-screen flash on show/hide. A small independent popup
// avoids that entirely, the same way the workspace preview already does.
class ThumbnailPreviewWindow;
ThumbnailPreviewWindow* gActiveThumbnailPreview = nullptr;

// See TitleListPreviewWindow's own comment, right after ThumbnailPreviewWindow
// below, for what this is.
class TitleListPreviewWindow;
TitleListPreviewWindow* gActiveTitleListPreview = nullptr;

// Last-known-good captured frame per app team, kept independent of any
// single popup instance's own lifetime. Without this, the occluded
// fallback almost never had anything to freeze on in practice: covering a
// window normally means clicking or raising some *other* window to do it,
// which moves the mouse off the dock -- and ThumbnailPreviewWindow's own
// 'thtk' relevance check (see MessageReceived below) closes the popup the
// moment the mouse isn't near it or the icon anymore, discarding whatever
// it had captured. So by the time the user re-hovers the now-covered icon,
// a brand new popup gets created with nothing captured yet, and the
// occluded view had nothing to show but its "no frame yet" placeholder
// text -- never the dimmed last-good image. This map survives across that
// close/reopen. Guarded by gThumbnailCacheLock since a popup's own message-
// loop thread writes to it (see the 'thbm' handler) and a *different*
// popup's constructor, on a different thread, can read it soon after.
// Time-bounded (kMaxCachedFrameAgeUs) since Haiku can reuse a team_id for
// a later, unrelated process once the original one exits.
struct CachedThumbnailFrame {
    std::vector<uint8> bits;
    int32 width = 0;
    int32 height = 0;
    bigtime_t capturedAt = 0;
};
std::map<team_id, CachedThumbnailFrame> gLastGoodThumbnailByTeam;
BLocker gThumbnailCacheLock("hdesktop thumbnail cache");
const bigtime_t kMaxCachedFrameAgeUs = 15000000; // 15s

// Tile size used when reading a preview window's content -- borrowed
// directly from hrecord's own "--tiled-capture" (its real-hardware-
// confirmed default screen-capture mode) and from RemoteControl's RCServer,
// which both settled on the same figure. Many small BScreen::ReadBitmap()
// calls take a bit longer in total than one big call covering the whole
// region, but each individual call is short enough that app_server can
// interleave other work (mouse handling, the dock's own drawing) between
// them instead of being stuck inside one long blocking read -- confirmed,
// in hrecord's own real-world testing, to be what actually matters for a
// system feeling responsive while a capture is happening, which is the
// "slowness in general" this targets, more than raw capture throughput.
const float kThumbnailCaptureTileSize = 100.0f;

// =========================================================================
// DIRECT FRAMEBUFFER ACCELERATION FOR THUMBNAIL CAPTURE (BDirectWindow)
// =========================================================================
// Ported from hrecord (https://github.com/ablyssx74/hrecord)'s own
// --direct-tiled-capture, confirmed on real hardware to cut its own tile
// reads roughly 10x (~640-760ms/frame down to ~43-63ms/frame) over plain
// BScreen::ReadBitmap() calls, by reading straight through a BDirectWindow's
// raw framebuffer pointer instead of an app_server IPC round trip per tile.
// hDesktop's own thumbnail capture (ThumbnailCaptureThreadFunc below) does
// the exact same shape of work -- a grid of small BScreen::ReadBitmap()
// tiles -- so the same acceleration applies directly.
//
// **Not trusted on a capability check alone.** hrecord's own prior research
// (see its research/directwindow_probe.cpp) found BDirectWindow::
// SupportsWindowMode() reporting true does NOT guarantee a safe
// out-of-window-bounds read -- one real, experimental accelerant crashed
// doing exactly that despite the capability check passing. So this is never
// trusted by itself. SetupDirectCaptureIfNeeded() below only ever leaves
// gDirectCaptureHardwareSafe true after: SupportsWindowMode(), a successful
// connection, a matching 32-bit pixel format, AND a real out-of-window-
// bounds probe read -- signal-guarded (SIGSEGV/SIGBUS) the same way
// hrecord's own research proved necessary -- checked byte-for-byte against
// a real BScreen::ReadBitmap() at the same point. Any failure at any step
// leaves gDirectCaptureVerified false and every tile read keeps going
// through BScreen exactly as this file already did before this section
// existed -- the fallback this feature promises.
//
// **Live geometry, not just a one-time check.** A real crash hrecord hit on
// real hardware (after this same code had already been ported and shipped
// there) taught this project a second lesson: a BDirectWindow's
// DirectConnected() callback fires again whenever app_server tears down and
// recreates the underlying buffer -- a workspace switch being the most
// common real-world trigger -- and a buffer captured once at startup can
// point at memory that's simply gone by the time a later frame tries to
// read it. hDesktop runs continuously (unlike hrecord, which only needs
// this for the length of one recording), so this exposure is if anything
// larger here. gDirectCaptureHardwareSafe (checked once, a property of the
// driver/accelerant) and gDirectCaptureVerified (live, updated on every
// DirectConnected() event, paused immediately on B_DIRECT_STOP) are kept
// separate for exactly that reason -- see UpdateDirectCaptureGeometry()'s
// own comment below.
//
// All shared state is std::atomic: DirectConnected() runs on app_server's
// own dedicated callback thread, while the actual tile reads happen on
// ThumbnailCaptureThreadFunc's own one-shot capture thread (a third thread
// again) -- plain globals written from one thread and read from another
// with no synchronization at all would be a real data race, not a
// theoretical one.
std::atomic<bool> gDirectCaptureHardwareSafe(false);
std::atomic<bool> gDirectCaptureVerified(false);
std::atomic<const uint8*> gDirectDesktopOrigin(nullptr);
std::atomic<uint32> gDirectBytesPerRow(0);
std::atomic<int> gDirectBytesPerPixel(0);

// Recomputes the desktop-space origin pointer/stride/bytes-per-pixel from a
// fresh direct_buffer_info and publishes it -- called from
// DirectCaptureWindow::DirectConnected() on *every* connection event once
// the hardware is known safe, not just the first. mode == B_DIRECT_STOP
// means the buffer is going away right now (workspace switch, mode change,
// connection torn down) -- stops trusting the pointer immediately rather
// than risk reading it again before a fresh B_DIRECT_START/MODIFY arrives
// with new, valid geometry. The capture code's own gDirectCaptureVerified
// check just falls back to a BScreen tile read for however many tiles this
// takes, never a crash.
static void UpdateDirectCaptureGeometry(const direct_buffer_info& info, int mode) {
    if (mode == B_DIRECT_STOP) {
        gDirectCaptureVerified.store(false, std::memory_order_relaxed);
        return;
    }

    if (!gDirectCaptureHardwareSafe.load(std::memory_order_relaxed)) {
        // SetupDirectCaptureIfNeeded()'s own one-time verification hasn't
        // passed (or hasn't run) yet -- never trust geometry before that.
        return;
    }

    if (info.bits == nullptr || info.bytes_per_row == 0
            || (info.pixel_format != B_RGB32 && info.pixel_format != B_RGBA32)) {
        gDirectCaptureVerified.store(false, std::memory_order_relaxed);
        return;
    }
    int bytesPerPixel = info.bits_per_pixel / 8;
    if (bytesPerPixel != 4) {
        gDirectCaptureVerified.store(false, std::memory_order_relaxed);
        return;
    }

    // `bits` is the frame buffer itself, the screen's origin, wherever the window
    // is (DirectWindowInfo::SetState()); the window is off the screen.
    const uint8* desktopOrigin = (const uint8*)info.bits;

    gDirectDesktopOrigin.store(desktopOrigin, std::memory_order_relaxed);
    gDirectBytesPerRow.store(info.bytes_per_row, std::memory_order_relaxed);
    gDirectBytesPerPixel.store(bytesPerPixel, std::memory_order_relaxed);
    gDirectCaptureVerified.store(true, std::memory_order_release);
}

#ifdef __x86_64__
#include <smmintrin.h> // _mm_stream_load_si128 (MOVNTDQA) -- SSE4.1

// The bulk-copy half of FastFramebufferCopy() below, split into its own
// function so only *this* function is compiled for SSE4.1 -- the rest of
// this file stays on whatever baseline the Makefile targets, and
// __builtin_cpu_supports() at the one call site below gates whether this
// ever actually runs, so a CPU that predates SSE4.1 (2008+, never assumed)
// simply never reaches it. Guarded to __x86_64__ only: a 32-bit build using
// an older gcc2-era compiler (BeOS ABI compatibility) wouldn't support this
// attribute or __builtin_cpu_supports() at all, and never defines
// __x86_64__, so this whole block compiles out cleanly for that toolchain.
__attribute__((target("sse4.1")))
static void FastFramebufferCopySSE41(void* dst, const void* src, size_t bytes) {
    uint8* d = (uint8*)dst;
    const uint8* s = (const uint8*)src;
    size_t chunks = bytes / 16;
    for (size_t i = 0; i < chunks; i++) {
        __m128i v = _mm_stream_load_si128((__m128i*)(const_cast<uint8*>(s)));
        _mm_storeu_si128((__m128i*)d, v);
        s += 16;
        d += 16;
    }
    size_t remainder = bytes - chunks * 16;
    if (remainder > 0) {
        memcpy(d, s, remainder);
    }
}
#endif

// Copies `bytes` bytes from src (framebuffer memory) to dst. Real
// GPU-mapped framebuffer memory is typically write-combined -- a memory
// type ordinary MOV-based reads (what a plain memcpy uses) are known to
// handle poorly, since write-combining is optimized for writes, not reads.
// SSE4.1's MOVNTDQA streaming-load instruction exists specifically for fast
// reads from that memory type, so this uses it for the bulk of the copy
// whenever the CPU actually supports it (checked once, via
// __builtin_cpu_supports(), never assumed) and src happens to be 16-byte
// aligned -- true by construction for a tile whose screen-space left edge
// is a multiple of 4px (every kThumbnailCaptureTileSize-aligned tile is,
// since 100 * 4 bytes/pixel = 400, itself a multiple of 16) -- and falls
// back to plain memcpy otherwise. Always safe to call regardless of
// caller, hardware, or alignment. Confirmed in hrecord's own real-world
// testing to be the difference between a modest ~10-15% win and a genuine
// ~10x one for this exact kind of framebuffer read.
static inline void FastFramebufferCopy(void* dst, const void* src, size_t bytes) {
#ifdef __x86_64__
    static int sHasSse41 = -1;
    if (sHasSse41 < 0) {
        sHasSse41 = __builtin_cpu_supports("sse4.1") ? 1 : 0;
    }
    if (sHasSse41 && ((uintptr_t)src & 15) == 0 && bytes >= 16) {
        FastFramebufferCopySSE41(dst, src, bytes);
        return;
    }
#endif
    memcpy(dst, src, bytes);
}

// The out-of-window-bounds probe read in SetupDirectCaptureIfNeeded() below
// is wrapped in this the same way hrecord's own research/
// directwindow_probe.cpp's --desktop-read-test already validated on real
// hardware: reading outside a connected window's own clip region is
// outside what the DirectWindow API contract promises is safe, so on some
// driver/hardware combination it can raise SIGSEGV/SIGBUS instead of just
// returning wrong bytes. sigsetjmp/siglongjmp turns that into a clean "not
// safe here" instead of taking the whole dock down.
static sigjmp_buf gDirectCaptureSegvJmpBuf;
static volatile sig_atomic_t gInDirectCaptureRiskyRead = 0;

static void DirectCaptureSegvHandler(int sig) {
    if (gInDirectCaptureRiskyRead) {
        siglongjmp(gDirectCaptureSegvJmpBuf, sig);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

// A small, otherwise-unused, borderless BDirectWindow purely to get a raw
// framebuffer pointer -- B_FLOATING_ALL_WINDOW_FEEL so it stays connected
// (and keeps receiving DirectConnected() callbacks) across workspace
// switches, since that's exactly the event UpdateDirectCaptureGeometry()
// needs to hear about. B_DIRECT_START/STOP/MODIFY are mutually-exclusive
// *values* packed into buffer_state's low 4 bits (B_DIRECT_MODE_MASK), not
// independent flags -- must be extracted and compared, never tested with a
// bare "&" (confirmed the hard way in hrecord's own research).
class DirectCaptureWindow : public BDirectWindow {
public:
    DirectCaptureWindow(BRect frame)
        : BDirectWindow(frame, "hdesktop direct capture",
              B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
              B_NOT_ZOOMABLE | B_NOT_RESIZABLE | B_NOT_MOVABLE
                  | B_NOT_CLOSABLE | B_NOT_MINIMIZABLE | B_AVOID_FOCUS),
          fConnected(false),
          fConnectSem(create_sem(0, "hdesktop_direct_connect")) {
        memset(&fInfo, 0, sizeof(fInfo));
    }

    ~DirectCaptureWindow() {
        delete_sem(fConnectSem);
    }

    // Called by app_server on its own dedicated thread, not this window's
    // usual message-handling thread -- including again later, e.g. on a
    // workspace switch, not just once at startup.
    virtual void DirectConnected(direct_buffer_info* info) {
        fLock.Lock();
        fInfo = *info;
        int mode = info->buffer_state & B_DIRECT_MODE_MASK;
        if (mode == B_DIRECT_START) {
            fConnected = true;
            release_sem(fConnectSem);
        } else if (mode == B_DIRECT_STOP) {
            fConnected = false;
        }
        fLock.Unlock();

        UpdateDirectCaptureGeometry(*info, mode);
    }

    bool WaitForConnect(bigtime_t timeoutUs) {
        status_t err = acquire_sem_etc(fConnectSem, 1, B_RELATIVE_TIMEOUT, timeoutUs);
        return err == B_OK;
    }

    bool IsConnected() {
        BAutolock lock(fLock);
        return fConnected;
    }

    direct_buffer_info Snapshot() {
        fLock.Lock();
        direct_buffer_info copy = fInfo;
        fLock.Unlock();
        return copy;
    }

private:
    BLocker fLock;
    bool fConnected;
    sem_id fConnectSem;
    direct_buffer_info fInfo;
};

DirectCaptureWindow* gDirectCaptureWindow = nullptr;

// Sets up gDirectCaptureWindow and runs the full four-step verification
// exactly once, the first time a thumbnail is actually about to be shown
// (called from the popup-creation site below, guarded by an "attempted"
// flag) -- not unconditionally at startup, so a user who leaves thumbnails
// disabled never pays for a window they don't use. Safe to call from
// hDesktop's own main thread: by the time any thumbnail popup can exist,
// SDL_CreateWindow() has already succeeded, which on Haiku's SDL2 backend
// means a BApplication is already running its own Run() loop -- the same
// precondition hrecord's own SetupDirectCapture() relies on, just
// satisfied differently there (it constructs its own BApplication first).
// Constructed and Show()n on this same thread, so there's no cross-thread
// BWindow-lock hazard to work around either.
static bool SetupDirectCaptureVerify() {
    // tiny, borderless, and far off the screen: it is only there for the pointer. (On the screen it showed as a white
    // dot in the corner, and just off it as one in the corner of the Workspaces replicant, which draws windows shrunk.)
    BRect frame(-4000, -4000, -3997, -3997);
    gDirectCaptureWindow = new DirectCaptureWindow(frame);

    if (!gDirectCaptureWindow->SupportsWindowMode()) {
        std::cout << "[i] hDesktop: this video driver doesn't support BDirectWindow's "
            "windowed mode; window thumbnails will use BScreen tile reads." << std::endl;
        return false;
    }

    gDirectCaptureWindow->Show();

    if (!gDirectCaptureWindow->WaitForConnect(5000000)) {
        std::cout << "[i] hDesktop: never got a DirectWindow connection within 5s; "
            "window thumbnails will use BScreen tile reads." << std::endl;
        return false;
    }

    direct_buffer_info info = gDirectCaptureWindow->Snapshot();
    if (info.bits == nullptr || info.bytes_per_row == 0) {
        std::cout << "[i] hDesktop: connected, but got no usable buffer pointer; "
            "window thumbnails will use BScreen tile reads." << std::endl;
        return false;
    }
    if (info.pixel_format != B_RGB32 && info.pixel_format != B_RGBA32) {
        std::cout << "[i] hDesktop: screen isn't in a 32-bit-per-pixel color mode; "
            "window thumbnails will use BScreen tile reads." << std::endl;
        return false;
    }
    int bytesPerPixel = info.bits_per_pixel / 8;
    if (bytesPerPixel != 4) {
        std::cout << "[i] hDesktop: unexpected bits_per_pixel (" << info.bits_per_pixel
            << "); window thumbnails will use BScreen tile reads." << std::endl;
        return false;
    }

    const uint8* desktopOrigin = (const uint8*)info.bits;

    // The actual safety test: read one pixel well outside this window's
    // own tiny (4x4, off the screen) bounds -- the screen's own center --
    // and compare it against a BScreen::ReadBitmap() of that same point.
    BScreen screen;
    BRect screenFrame = screen.Frame();
    int probeX = (int)(screenFrame.Width() / 2.0f);
    int probeY = (int)(screenFrame.Height() / 2.0f);
    BRect probeRect(probeX, probeY, probeX, probeY);
    BBitmap refBitmap(probeRect, B_RGB32);
    if (screen.ReadBitmap(&refBitmap, false, &probeRect) != B_OK) {
        std::cout << "[i] hDesktop: couldn't get a reference read for the safety check; "
            "window thumbnails will use BScreen tile reads." << std::endl;
        return false;
    }

    const uint8* probePtr = desktopOrigin
        + (size_t)probeY * info.bytes_per_row + (size_t)probeX * bytesPerPixel;

    struct sigaction sa, oldSegv, oldBus;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = DirectCaptureSegvHandler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &oldSegv);
    sigaction(SIGBUS, &sa, &oldBus);

    bool safe = false;
    uint8 probeBytes[4] = {0, 0, 0, 0};
    int caughtSignal = sigsetjmp(gDirectCaptureSegvJmpBuf, 1);
    if (caughtSignal == 0) {
        gInDirectCaptureRiskyRead = 1;
        memcpy(probeBytes, probePtr, 4);
        gInDirectCaptureRiskyRead = 0;
        safe = true;
    } else {
        gInDirectCaptureRiskyRead = 0;
    }

    sigaction(SIGSEGV, &oldSegv, nullptr);
    sigaction(SIGBUS, &oldBus, nullptr);

    if (!safe) {
        std::cout << "[i] hDesktop: reading outside this window's own region crashed "
            "(caught safely) on this video driver; window thumbnails will use BScreen "
            "tile reads." << std::endl;
        return false;
    }

    uint8* refBytes = (uint8*)refBitmap.Bits();
    if (memcmp(probeBytes, refBytes, 4) != 0) {
        std::cout << "[i] hDesktop: the direct-pointer read didn't match a real screen "
            "read at the same point; window thumbnails will use BScreen tile reads." << std::endl;
        return false;
    }

    gDirectCaptureHardwareSafe.store(true, std::memory_order_relaxed);
    UpdateDirectCaptureGeometry(info, info.buffer_state & B_DIRECT_MODE_MASK);
    std::cout << "[i] hDesktop: BDirectWindow verified safe on this video driver -- "
        "window thumbnails will read the framebuffer directly." << std::endl;
    return true;
}

// The window shows only while thumbnails are on: it is a tiny square off the screen, and is hidden when the
// thumbnails are turned off, and when the setup found no use for it. (Show() and Hide() of a window nest: the state is
// checked, not just set. A program that records, like hrecord, ends the process that has its window; this one keeps running.)
void SetDirectCaptureWindowVisible(bool visible) {
    if (gDirectCaptureWindow == nullptr) return;
    // (before the setup has verified the driver the window is shown by the setup itself, and when it failed there is no use for it)
    if (visible && !gDirectCaptureHardwareSafe.load(std::memory_order_relaxed)) return;
    if (!gDirectCaptureWindow->Lock()) return;
    if (visible && gDirectCaptureWindow->IsHidden())
        gDirectCaptureWindow->Show();
    else if (!visible && !gDirectCaptureWindow->IsHidden())
        gDirectCaptureWindow->Hide();
    gDirectCaptureWindow->Unlock();
}

// On the way out: the capture window is never destroyed. BDirectWindow's destructor waits for app_server to disconnect it,
// for good: should that already have gone wrong (app_server gives up on a program that does not answer in time, and the
// thread that would hear of it ends), hDesktop stayed there instead of quitting. So the window is hidden, which
// disconnects it in the ordinary case, and the program is then ended with it still there: the system takes it away with
// the rest. False: there is no such window, and the program can end in the ordinary way.
static bool LeaveDirectCaptureWindow() {
    if (gDirectCaptureWindow == nullptr) return false;
    SetDirectCaptureWindowVisible(false);
    for (int i = 0; gDirectCaptureWindow->IsConnected() && i < 100; i++) snooze(10000);
    return true;
}

static void SetupDirectCaptureIfNeeded() {
#ifdef HD_VITRUVIAN
    // No BDirectWindow here: hiding one (thumbnails switched off) never returns, and hdesktop stood still. The pictures are
    // read with BScreen, the way they are when a driver has no direct access.
    return;
#endif
    if (!SetupDirectCaptureVerify())
        SetDirectCaptureWindowVisible(false);
}

// Args for the one-shot background thread that captures a single preview
// pass. Heap allocated by ThumbnailPreviewWindow::RequestCapture(), freed by
// the capture thread once it's posted its result (or failed to). Captured
// by value, not by a pointer back into the popup window, specifically so
// this thread never has to know or care whether that window is still alive
// by the time it finishes -- BMessenger::SendMessage() simply drops the
// message if the target is gone, unlike a stale raw pointer, and there is
// deliberately nothing here for a destructor to wait on or synchronize
// with. An earlier version used one persistent thread per popup instead
// (to skip spawn_thread()'s own overhead) with a stop-flag the destructor
// waited on to shut it down -- that's what caused the "only works for the
// first icon hovered" bug: closing that popup blocked its own message
// thread inside BLooper::Quit() (which is genuinely synchronous when called
// cross-thread) waiting for the capture thread to notice the stop flag,
// while the very next hover was already trying to open a *new* popup on the
// same render frame, and the two waits could tangle. Spawning fresh per
// pass sidesteps that whole class of problem.
struct ThumbnailCaptureArgs {
    BMessenger targetMessenger;
    BRect windowFrame;
    int32 windowToken = -1;    // the window's app_server token, for ReadWindowPixelsFromServer(); -1: none
    int32 boxWidth = 0;        // the box the picture is scaled to fit (0: the thumbnail setting's)
    int32 boxHeight = 0;
    bool offscreen = false;    // the window is on another workspace: its place on the screen shows other windows (never read the screen)
};

// (gServerWindowRead and ThumbnailCardsOn() are declared at the top of the file, by ThumbnailMaxWidth().)

// Fills `out` with width * height BGRA pixels. B_NOT_SUPPORTED when there is no such way (not composited, an app_server without
// the request) or the window has no buffer (it is hidden: nothing to show); other errors are a window that is gone.
static status_t ReadWindowPixelsFromServer(int32 token, int32 maxWidth, int32 maxHeight, std::vector<uint8_t>& out,
    int32* _width, int32* _height) {
    if (!gCompositor || token < 0 || maxWidth < 1 || maxHeight < 1 || gServerWindowRead.load() == 0)
        return B_NOT_SUPPORTED;

    const int32 bytesPerRow = maxWidth * 4;
    const size_t size = ((size_t)bytesPerRow * maxHeight + B_PAGE_SIZE - 1) & ~((size_t)B_PAGE_SIZE - 1);
    uint8* bits = nullptr;
    area_id area = create_area("window pixels", (void**)&bits, B_ANY_ADDRESS, size, B_NO_LOCK,
        B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
    if (area < B_OK)
        return area;

    status_t status = B_ERROR;
    int32 width = 0, height = 0;
    {
        BPrivate::AppServerLink link;
        link.StartMessage('RWpx');
        link.Attach<int32>(token);
        link.Attach<area_id>(area);
        link.Attach<int32>(bytesPerRow);
        link.Attach<int32>(maxWidth);
        link.Attach<int32>(maxHeight);
        if (link.FlushWithReply(status) == B_OK && status == B_OK) {
            link.Read<int32>(&width);
            link.Read<int32>(&height);
        }
    }

    if (status == B_ERROR) {                  // the answer of an app_server that does not know the request
        gServerWindowRead.store(0);
        delete_area(area);
        return B_NOT_SUPPORTED;
    }
    if (status == B_OK && width > 0 && height > 0 && width <= maxWidth && height <= maxHeight) {
        out.resize((size_t)width * height * 4);
        for (int32 y = 0; y < height; ++y)
            memcpy(out.data() + (size_t)y * width * 4, bits + (size_t)y * bytesPerRow, (size_t)width * 4);
        gServerWindowRead.store(1);
        *_width = width;
        *_height = height;
    } else if (status == B_OK) {
        status = B_BAD_VALUE;
    }
    delete_area(area);
    return status;
}

// Defined after ThumbnailPreviewWindow's own class body further down (kept
// there alongside the rest of the capture machinery); forward-declared here
// so the class's own RequestCapture() method, which spawns it via
// spawn_thread(), can reference it by name.
static int32 ThumbnailCaptureThreadFunc(void* data);

class ThumbnailPreviewView : public BView {
private:
    BBitmap* fBitmap = nullptr;
    bool fOccluded = false;
    int32 fTargetToken = -1; // the previewed window's app_server token (-1: not clickable)
    bool fHovered = false;

public:
    ThumbnailPreviewView(BRect frame)
        : BView(frame, "ThumbnailPreviewView", B_FOLLOW_ALL, B_WILL_DRAW) {
        SetViewColor(rgb_color{24, 24, 28, 255});
    }

    virtual ~ThumbnailPreviewView() {
        delete fBitmap;
    }

    void SetTargetToken(int32 token) { fTargetToken = token; }

    // Clicking the preview raises and focuses the window it shows -- same
    // do_window_action(B_BRING_TO_FRONT) call the title list uses -- and
    // closes the popup. The outline below tells the user it's clickable.
    virtual void MouseMoved(BPoint point, uint32 transit, const BMessage* dragMessage) {
        bool hovered = (transit != B_EXITED_VIEW) && fTargetToken >= 0;
        if (hovered != fHovered) {
            fHovered = hovered;
            Invalidate();
        }
    }

    virtual void MouseDown(BPoint point) {
        if (fTargetToken < 0) return;
        do_window_action(fTargetToken, B_BRING_TO_FRONT, BRect(), false);
        if (Window()) Window()->PostMessage(B_QUIT_REQUESTED);
    }

    // Always called on this view's own window thread (from MessageReceived).
    // Reuses the existing bitmap when the size hasn't changed -- the normal
    // case, since the captured window's size doesn't change for the popup's
    // lifetime -- only reallocating if it has.
    void UpdateFromRawBits(const void* bits, size_t byteSize, int32 width, int32 height) {
        if (fBitmap == nullptr ||
            fBitmap->Bounds().IntegerWidth() + 1 != width ||
            fBitmap->Bounds().IntegerHeight() + 1 != height) {
            delete fBitmap;
            fBitmap = new BBitmap(BRect(0.0f, 0.0f, width - 1.0f, height - 1.0f), B_RGB32);
        }

        if (fBitmap->InitCheck() == B_OK && (size_t)fBitmap->BitsLength() == byteSize) {
            memcpy(fBitmap->Bits(), bits, byteSize);
        }

        Invalidate();
    }

    // Freezes the view on whatever it last captured (or, if nothing was ever
    // captured, shows a plain placeholder) instead of going blank -- see
    // ThumbnailPreviewWindow's own 'tocc' handling for why capturing itself
    // is paused while occluded, not just the display.
    void SetOccluded(bool occluded) {
        if (fOccluded == occluded) return;
        fOccluded = occluded;
        Invalidate();
    }

    virtual void Draw(BRect updateRect) {
        BRect bounds = Bounds();
        SetHighColor(rgb_color{24, 24, 28, 255});
        FillRect(bounds);

        BRect destRect = bounds;
        bool haveDestRect = false;
        if (fBitmap != nullptr) {
            BRect srcBounds = fBitmap->Bounds();
            float srcW = srcBounds.Width() + 1.0f;
            float srcH = srcBounds.Height() + 1.0f;
            float scale = std::min(bounds.Width() / srcW, bounds.Height() / srcH);
            float destW = srcW * scale;
            float destH = srcH * scale;
            float destLeft = (bounds.Width() - destW) / 2.0f;
            float destTop  = (bounds.Height() - destH) / 2.0f;
            destRect.Set(destLeft, destTop, destLeft + destW, destTop + destH);
            haveDestRect = true;
            DrawBitmap(fBitmap, srcBounds, destRect);
        }

        if (fOccluded) {
            SetDrawingMode(B_OP_ALPHA);
            SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            SetHighColor(rgb_color{0, 0, 0, 150});
            FillRect(haveDestRect ? destRect : bounds);
            SetDrawingMode(B_OP_COPY);

            BFont font(be_plain_font);
            font.SetSize(10.0f);
            SetFont(&font);
            SetHighColor(rgb_color{225, 225, 225, 255});

            const char* label = haveDestRect ? "window covered" : "covered by another window";
            float textW = StringWidth(label);
            BPoint textPos(bounds.left + (bounds.Width() - textW) / 2.0f, bounds.bottom - 8.0f);
            if (!haveDestRect) {
                font_height fh;
                font.GetHeight(&fh);
                textPos.y = bounds.top + (bounds.Height() + fh.ascent) / 2.0f;
            }
            DrawString(label, textPos);
        }

        SetHighColor(fHovered ? NavAccentColor() : rgb_color{48, 50, 58, 255});
        StrokeRect(bounds);
        if (fHovered) StrokeRect(bounds.InsetByCopy(1.0f, 1.0f));
    }
};

class ThumbnailPreviewWindow : public BWindow {
private:
    BMessageRunner* fTicker;
    ThumbnailPreviewView* fView;
    HaikuRect fAnchorIconRect; // the hovered taskbar icon's own screen-space bounds
    BRect fWindowFrame;        // the target window's on-screen frame to capture (screen coords) -- write-once
    team_id fTeam;
    int32 fServerToken;        // the window's app_server token (-1: none), for the RenkuOS read of its pixels
    bool fOffscreen;           // the window is on another workspace
    bool fCaptureInFlight;
    bigtime_t fLastCaptureTime;
    // True while some other app's window covers the target (see
    // IsThumbnailCandidateOccluded) -- capturing is paused entirely rather
    // than just hidden, since a read while covered would show the covering
    // window's content, not this one's. The view keeps showing whatever it
    // last captured (dimmed) instead of going blank.
    bool fOccluded;

public:
    ThumbnailPreviewWindow(BPoint anchorScreenPoint, HaikuRect anchorIconRect,
        team_id team, BRect windowFrame, bool initiallyOccluded, int32 serverToken = -1, bool offscreen = false)
        : BWindow(BRect(0, 0, 10, 10), "Window Preview",
                  B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
                  B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AVOID_FOCUS),
          fTicker(nullptr), fView(nullptr), fAnchorIconRect(anchorIconRect),
          fWindowFrame(windowFrame), fTeam(team), fServerToken(serverToken), fOffscreen(offscreen),
          fCaptureInFlight(false), fLastCaptureTime(0), fOccluded(initiallyOccluded) {

        float panelW = ThumbnailMaxWidth() + 8.0f;
        float panelH = ThumbnailMaxHeight() + 8.0f;

        BScreen screen(this);
        BRect screenFrame = screen.Frame();

        const BRect place = PrimaryFrame();
        float targetX = anchorScreenPoint.x - (panelW / 2.0f);
        if (targetX < place.left + 10.0f) targetX = place.left + 10.0f;
        if (targetX + panelW > place.right - 10.0f) targetX = place.right - 10.0f - panelW;

        // Bottom dock: open upward above the icon. Top dock: open downward below it.
        float targetY;
        if (gDockLocation == kDockLocationTop) {
            targetY = anchorIconRect.bottom + 20.0f;
        } else {
            targetY = anchorIconRect.top - panelH - 20.0f;
        }
        if (targetY < 10.0f) targetY = 10.0f;
        if (targetY + panelH > place.bottom - 10.0f) targetY = place.bottom - 10.0f - panelH;

        MoveTo(targetX, targetY);
        ResizeTo(panelW, panelH);

        fView = new ThumbnailPreviewView(Bounds());
        fView->SetTargetToken(serverToken);
        AddChild(fView);

        // Seed from the last frame this team's own popup actually captured,
        // if any -- see gLastGoodThumbnailByTeam's own comment for why a
        // brand new popup otherwise starts with nothing to show even when
        // this exact app was captured successfully moments ago.
        {
            BAutolock cacheLock(gThumbnailCacheLock);
            auto it = gLastGoodThumbnailByTeam.find(fTeam);
            if (it != gLastGoodThumbnailByTeam.end() &&
                (system_time() - it->second.capturedAt) < kMaxCachedFrameAgeUs) {
                fView->UpdateFromRawBits(it->second.bits.data(), it->second.bits.size(),
                    it->second.width, it->second.height);
            }
        }

        fView->SetOccluded(fOccluded);

        if (!fOccluded) {
            RequestCapture();
        }

        // Cheap poll (mouse-position check, occasional recapture) -- mirrors
        // WorkspacePreviewWindow's own self-closing 'tick' pattern, but at
        // ~33ms (30Hz) rather than that one's 100ms: RequestCapture() below
        // can only ever run when this tick fires, so a slower tick would
        // silently cap the FPS slider below whatever it's actually set to.
        // 33ms matches the slider's own top end (1-30 fps); the per-tick
        // throttle a few lines down still paces slower settings correctly.
        BMessage tickMessage('thtk');
        fTicker = new BMessageRunner(BMessenger(this), &tickMessage, 33000);
    }

    virtual ~ThumbnailPreviewWindow() {
        delete fTicker;
        gActiveThumbnailPreview = nullptr;
    }

    team_id Team() const { return fTeam; }

    // Thread-safe from any thread -- just posts a message, same as any other
    // cross-thread interaction with this window (see ThumbnailCaptureArgs's
    // own comment on why nothing here needs a lock/wait).
    void SetOccluded(bool occluded) {
        BMessage msg('tocc');
        msg.AddBool("occluded", occluded);
        PostMessage(&msg);
    }

    void RequestCapture() {
        if (fCaptureInFlight) return;
        fCaptureInFlight = true;
        fLastCaptureTime = system_time();

        ThumbnailCaptureArgs* args = new ThumbnailCaptureArgs();
        args->targetMessenger = BMessenger(this);
        args->windowFrame = fWindowFrame;
        args->windowToken = fServerToken;
        args->offscreen = fOffscreen;

        thread_id captureThread = spawn_thread(ThumbnailCaptureThreadFunc,
            "hdesktop_thumb_capture", B_LOW_PRIORITY, args);
        if (captureThread >= B_OK) {
            resume_thread(captureThread);
        } else {
            fCaptureInFlight = false;
            delete args;
        }
    }

    virtual void MessageReceived(BMessage* message) {
        switch (message->what) {
            case 'thbm': {
                fCaptureInFlight = false;
                const void* bits = nullptr;
                ssize_t byteSize = 0;
                int32 width = 0, height = 0;
                if (message->FindData("pixels", B_RAW_TYPE, &bits, &byteSize) == B_OK &&
                    message->FindInt32("width", &width) == B_OK &&
                    message->FindInt32("height", &height) == B_OK &&
                    fView != nullptr) {
                    fView->UpdateFromRawBits(bits, (size_t)byteSize, width, height);

                    // Remember this frame past this popup's own lifetime --
                    // see gLastGoodThumbnailByTeam's own comment for why.
                    BAutolock cacheLock(gThumbnailCacheLock);
                    CachedThumbnailFrame& cached = gLastGoodThumbnailByTeam[fTeam];
                    cached.bits.assign((const uint8*)bits, (const uint8*)bits + byteSize);
                    cached.width = width;
                    cached.height = height;
                    cached.capturedAt = system_time();
                }
                break;
            }
            case 'tocc': {
                bool occluded = false;
                if (message->FindBool("occluded", &occluded) == B_OK) {
                    fOccluded = occluded;
                    if (fView != nullptr) {
                        fView->SetOccluded(fOccluded);
                    }
                }
                break;
            }
            case 'thtk': {
                if (IsHidden()) return;

                BPoint screenMousePos;
                uint32 buttons;
                if (ChildAt(0)) {
                    ChildAt(0)->GetMouse(&screenMousePos, &buttons, false);
                    ChildAt(0)->ConvertToScreen(&screenMousePos);

                    bool stillRelevant = Frame().Contains(screenMousePos) ||
                        (screenMousePos.x >= fAnchorIconRect.left && screenMousePos.x <= fAnchorIconRect.right &&
                         screenMousePos.y >= fAnchorIconRect.top - 40.0f && screenMousePos.y <= fAnchorIconRect.bottom + 40.0f);

                    if (!stillRelevant) {
                        PostMessage(B_QUIT_REQUESTED);
                        return;
                    }
                }

                int32 fps = fThumbnailCaptureFps > 0 ? fThumbnailCaptureFps : 1;
                bigtime_t captureInterval = 1000000 / fps;
                if (!fOccluded && !fCaptureInFlight && (system_time() - fLastCaptureTime) >= captureInterval) {
                    RequestCapture();
                }
                break;
            }
            default:
                BWindow::MessageReceived(message);
                break;
        }
    }
};


// =========================================================================
// Replaces the old single-line, SDL/GL-drawn hover title and its 750ms
// auto-focus (which brought the *whole* team, every window at once, to
// front just from lingering the mouse over the text -- awkward for an app
// with several windows spread across workspaces, Tracker being the obvious
// case, since there was no way to pick *which* one without already having
// it in front). A real BWindow instead, same native-popup pattern as
// ThumbnailPreviewWindow and WorkspacePreviewWindow: lists every one of the
// hovered icon's windows as its own clickable row (GetTrackedWindowsFromTeam
// now gives Tracker's own folders individual entries too, not one combined
// summary line), and only ever activates the *specific* window clicked --
// via do_window_action(server_token, B_BRING_TO_FRONT, ...), the same
// mechanism Deskbar's own per-window expander menu uses (confirmed from
// Haiku's actual source), not BMessage "Window"-by-index scripting -- see
// TitleListPreviewView::MouseDown()'s own comment for why that first
// attempt picked the wrong window. Nothing opens on its own by just
// hovering; the user decides.
// Whether two lists show the same: same windows (by token), titles and minimized state. (Not compared: hit boxes.)
static bool SameWindowEntries(const std::vector<TrackedWindowInfo>& a, const std::vector<TrackedWindowInfo>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].serverToken != b[i].serverToken || a[i].minimized != b[i].minimized || a[i].title != b[i].title) return false;
    }
    return true;
}

// After a window is restored from the dock (a click on an icon, or on a card) the list does not open again for a moment: the windows
// are still being unminimized, and it would show cards for them, and for some other window that is next in the restore.
// Without a compositor: the last picture taken of each window while it could be seen, by the window's server token.
struct WindowPicture {
    std::vector<uint8_t> bits;     // BGRA
    int32 width = 0, height = 0;
    bigtime_t at = 0;
};
static std::map<int32, WindowPicture> gWindowPictures;
static BLocker gWindowPicturesLock("hdesktop window pictures");

static bigtime_t gTitleListHoldOffUntil = 0;
static inline void HoldOffTitleList() { gTitleListHoldOffUntil = system_time() + 1500000; }

// How tall an entry of the list is: its title pill, and for a minimized window (on a composited desktop) a card with its picture below.
static const float kCardPad = 4.0f;
static float TitleEntryHeight(const TrackedWindowInfo& entry, float rowHeight) {
    if (ThumbnailCardsOn() && entry.minimized) return rowHeight + kCardPad + ThumbnailMaxHeight() + kCardPad + 2.0f;
    return rowHeight;
}

// Reads the pictures of the minimized windows of a list from app_server, one after the other, on a thread of its own (the pictures
// are small and app_server has them ready, but it is a round trip each); every one is posted to the popup as 'tlth', and 'tlfd'
// when all are done.
struct TitleCardFetchArgs {
    BMessenger target;
    std::vector<int32> tokens;
};

static int32 TitleCardFetchThread(void* data) {
    TitleCardFetchArgs* args = static_cast<TitleCardFetchArgs*>(data);
    for (size_t i = 0; i < args->tokens.size(); ++i) {
        std::vector<uint8_t> pixels;
        int32 width = 0, height = 0;
        BMessage message('tlth');
        message.AddInt32("token", args->tokens[i]);
        bool got = false;
        if (gCompositor) {
            got = ReadWindowPixelsFromServer(args->tokens[i], (int32)ThumbnailMaxWidth() - 4, (int32)ThumbnailMaxHeight() - 4, pixels,
                &width, &height) == B_OK;
        } else {            // the last picture taken while the window could be seen
            BAutolock lock(gWindowPicturesLock);
            std::map<int32, WindowPicture>::iterator it = gWindowPictures.find(args->tokens[i]);
            if (it != gWindowPictures.end() && !it->second.bits.empty()) {
                pixels = it->second.bits;
                width = it->second.width;
                height = it->second.height;
                got = true;
            }
        }
        if (got) {
            message.AddInt32("width", width);
            message.AddInt32("height", height);
            message.AddData("pixels", B_RAW_TYPE, pixels.data(), pixels.size());
        }
        args->target.SendMessage(&message);
    }
    args->target.SendMessage('tlfd');
    delete args;
    return B_OK;
}

class TitleListPreviewView : public BView {
private:
    std::vector<TrackedWindowInfo> fEntries; // title/serverToken from the caller; hitBox recomputed every Draw()
    team_id fTeam;
    int32 fHoveredRow;
    float fRowHeight;
    BBitmap* fBackdrop; // the screen behind the popup, see CaptureScreenBehind()

    // The picture of each minimized window shown as a card (by server token). `requested`: its fetch was started; `failed`: the
    // window has no picture (nothing is shown but a note).
    struct CardPicture {
        BBitmap* bitmap = nullptr;
        bool requested = false;
        bool failed = false;
    };
    std::map<int32, CardPicture> fPictures;

public:
    TitleListPreviewView(BRect frame, team_id team, const std::vector<TrackedWindowInfo>& entries, float rowHeight)
        : BView(frame, "TitleListPreviewView", B_FOLLOW_ALL, B_WILL_DRAW),
          fEntries(entries), fTeam(team), fHoveredRow(-1), fRowHeight(rowHeight), fBackdrop(nullptr) {
        // Draw() paints every pixel itself (backdrop, then the pills), so there is nothing to erase first.
        SetViewColor(B_TRANSPARENT_COLOR);
    }

    virtual ~TitleListPreviewView() {
        delete fBackdrop;
        for (std::map<int32, CardPicture>::iterator it = fPictures.begin(); it != fPictures.end(); ++it) delete it->second.bitmap;
    }

    // The minimized windows whose picture has not been asked for yet; they count as asked for from now on.
    std::vector<int32> TakePendingTokens() {
        std::vector<int32> tokens;
        for (size_t i = 0; i < fEntries.size(); ++i) {
            if (!ThumbnailCardsOn() || !fEntries[i].minimized || fEntries[i].serverToken < 0) continue;
            CardPicture& picture = fPictures[fEntries[i].serverToken];
            if (picture.requested) continue;
            picture.requested = true;
            tokens.push_back(fEntries[i].serverToken);
        }
        return tokens;
    }

    // `bits` are BGRA pixels; none (width 0): the window has no picture. Window must be locked.
    void SetPicture(int32 token, const uint8* bits, int32 width, int32 height) {
        CardPicture& picture = fPictures[token];
        delete picture.bitmap;
        picture.bitmap = nullptr;
        picture.failed = true;
        if (bits != nullptr && width > 0 && height > 0) {
            BBitmap* bitmap = new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGBA32);
            if (bitmap->IsValid()) {
                for (int32 y = 0; y < height; ++y)
                    memcpy(static_cast<uint8*>(bitmap->Bits()) + (size_t)y * bitmap->BytesPerRow(), bits + (size_t)y * width * 4, (size_t)width * 4);
                picture.bitmap = bitmap;
                picture.failed = false;
            } else {
                delete bitmap;
            }
        }
        Invalidate();
    }

    // Takes ownership. Window must be locked (or not yet shown).
    void SetBackdrop(BBitmap* bitmap) {
        delete fBackdrop;
        fBackdrop = bitmap;
        Invalidate();
    }

    team_id Team() const { return fTeam; }

    // Called by TitleListPreviewWindow when the same team is still hovered
    // but its window list may have changed (a window opened/closed/moved
    // workspace) -- keeps the same popup instance and its hover state
    // instead of tearing it down and rebuilding it every refresh.
    void UpdateEntries(const std::vector<TrackedWindowInfo>& entries) {
        const bool same = SameWindowEntries(entries, fEntries);
        if (same) return;
        fEntries = entries;
        if (fHoveredRow >= static_cast<int32>(fEntries.size())) fHoveredRow = -1;
        // a window that is not minimized any more (or gone) has no picture here: asked again if it is minimized later
        for (std::map<int32, CardPicture>::iterator it = fPictures.begin(); it != fPictures.end();) {
            bool still = false;
            for (size_t i = 0; i < fEntries.size(); ++i)
                if (fEntries[i].serverToken == it->first && fEntries[i].minimized) still = true;
            if (still) {
                ++it;
            } else {
                delete it->second.bitmap;
                it = fPictures.erase(it);
            }
        }
        Invalidate();
    }

    virtual void Draw(BRect updateRect) {
        BRect bounds = Bounds();
        const NavUI::Palette pal = NavUI::CurrentPalette();

        // Background: the screen as it was behind the popup, so the corners beside the pills' round ends look
        // transparent. Without a capture fall back to the menu colour (square corners, as before).
        SetDrawingMode(B_OP_COPY);
        if (gCompositor && gNavRoundedEdges) {
            // a transparent window: only the pills are drawn, what is around them shows the screen
        } else if (fBackdrop != nullptr && fBackdrop->IsValid()) {
            DrawBitmap(fBackdrop, fBackdrop->Bounds(), bounds);
        } else {
            SetHighColor(pal.bg);
            FillRect(bounds);
        }

        SetFont(be_plain_font);
        SetFontSize(11.0f);
        BFont font;
        GetFont(&font);
        font_height fh;
        font.GetHeight(&fh);

        // The colours of Tracker's selected labels: a very light tint of the Selector Color on a dark theme, a
        // little deeper on a light one; the hovered row gets the Selector Color itself.
        const bool darkTheme = TitleColorLuminance(pal.bg) < 128.0f;
        const rgb_color white = rgb_color{255, 255, 255, 255};
        (void)darkTheme; (void)white;
        const rgb_color pillColor = NavUI::PillFill();
        const rgb_color hotColor = NavUI::PillHot();
        const rgb_color dark = rgb_color{20, 22, 28, 255};

        float top = 0.0f;
        for (size_t i = 0; i < fEntries.size(); ++i) {
            const float entryHeight = TitleEntryHeight(fEntries[i], fRowHeight);
            BRect rowRect(0.0f, top, bounds.Width(), top + fRowHeight - 1.0f);
            fEntries[i].hitBox = BRect(0.0f, top, bounds.Width(), top + entryHeight - 1.0f);   // the whole card is the click target

            bool hovered = (static_cast<int32>(i) == fHoveredRow);
            rgb_color fill = hovered ? hotColor : pillColor;

            SetDrawingMode(B_OP_ALPHA);
            SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            SetHighColor(fill);
            // (square edges: the rows are plain rectangles, so the window has no corners of the backdrop's color left over)
            const float rowR = gNavRoundedEdges ? rowRect.Height() / 2.0f : 0.0f;
            FillRoundRect(rowRect, rowR, rowR);
            SetDrawingMode(B_OP_COPY);

            SetHighColor(TitleColorLuminance(fill) > 140.0f ? dark : white);
            BString truncTitle = fEntries[i].title;
            // keep the text clear of the round ends
            font.TruncateString(&truncTitle, B_TRUNCATE_END, bounds.Width() - fRowHeight);
            float textWidth = font.StringWidth(truncTitle.String());
            float textLeft = (bounds.Width() - textWidth) / 2.0f;
            if (textLeft < 4.0f) textLeft = 4.0f;
            DrawString(truncTitle.String(),
                BPoint(textLeft, rowRect.top + fh.ascent + ((rowRect.Height() + 1.0f - (fh.ascent + fh.descent)) / 2.0f)));

            if (entryHeight > fRowHeight) {
                // a minimized window: its picture on a card under the title
                // a box of the size the setting gives (as the Linux build's card), centered under the title: not as wide as the popup,
                // which a long title makes wide
                const float cardW = ThumbnailMaxWidth(), cardH = ThumbnailMaxHeight();
                const float cardLeft = floorf((bounds.Width() + 1.0f - cardW) / 2.0f);
                BRect card(cardLeft, rowRect.bottom + kCardPad + 1.0f, cardLeft + cardW - 1.0f, rowRect.bottom + kCardPad + cardH);
                const float cardR = gNavRoundedEdges ? 6.0f : 0.0f;
                SetDrawingMode(B_OP_ALPHA);
                SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
                SetHighColor(rgb_color{14, 14, 18, 255});
                FillRoundRect(card, cardR, cardR);
                SetHighColor(hovered ? hotColor : rgb_color{60, 62, 72, 255});     // the rim, as the Linux build's card
                if (hovered) SetPenSize(2.0f);
                StrokeRoundRect(card.InsetByCopy(hovered ? 1.0f : 0.5f, hovered ? 1.0f : 0.5f), cardR, cardR);
                SetPenSize(1.0f);
                SetDrawingMode(B_OP_COPY);
                std::map<int32, CardPicture>::iterator picture = fPictures.find(fEntries[i].serverToken);
                if (picture != fPictures.end() && picture->second.bitmap != nullptr) {
                    BBitmap* bitmap = picture->second.bitmap;
                    const BRect inner = card.InsetByCopy(2.0f, 2.0f);
                    const float bw = bitmap->Bounds().Width() + 1.0f, bh = bitmap->Bounds().Height() + 1.0f;
                    const float left = floorf(inner.left + (inner.Width() + 1.0f - bw) / 2.0f);
                    const float topPicture = floorf(inner.top + (inner.Height() + 1.0f - bh) / 2.0f);
                    DrawBitmap(bitmap, BPoint(left, topPicture));
                } else if (picture != fPictures.end() && picture->second.failed) {
                    SetHighColor(rgb_color{150, 156, 172, 255});
                    const char* note = "No preview";
                    DrawString(note, BPoint(floorf((bounds.Width() - font.StringWidth(note)) / 2.0f),
                        floorf(card.top + (card.Height() + fh.ascent - fh.descent) / 2.0f)));
                }
            }
            top += entryHeight + kTitlePillGap;
        }
    }

    virtual void MouseMoved(BPoint point, uint32 transit, const BMessage* dragMessage) {
        int32 newHover = -1;
        for (size_t i = 0; i < fEntries.size(); ++i) {
            if (fEntries[i].hitBox.Contains(point)) {
                newHover = static_cast<int32>(i);
                break;
            }
        }
        if (newHover != fHoveredRow) {
            const int32 old = fHoveredRow;
            fHoveredRow = newHover;
            // only the two cards that change (the pill and the card's frame): the rest is not drawn again
            if (old >= 0 && old < (int32)fEntries.size()) Invalidate(fEntries[old].hitBox);
            if (newHover >= 0) Invalidate(fEntries[newHover].hitBox);
        }
    }

    // A click activates and unminimizes *that one* window and closes this
    // popup -- this is the entire point of the feature: the user picks,
    // nothing happens automatically just from hovering.
    //
    // Uses do_window_action(server_token, B_BRING_TO_FRONT, ...) -- the
    // exact mechanism Deskbar's own per-window expander menu uses
    // (src/apps/deskbar/WindowMenuItem.cpp's Invoke(), confirmed from the
    // real Haiku source) -- not BMessage "Window"-by-index scripting like
    // this codebase's other window-targeting code (MoveWindowToWorkspace(),
    // SendWindowFrame()) uses. Those two are different, incompatible
    // numbering schemes: our windowIndex was a position computed by walking
    // get_window_order()'s global, workspace-filtered z-order stack, but
    // the "Window" scripting specifier resolves by index into the *target
    // app's own* internal window list (BApplication::WindowAt(), ordered by
    // creation, not z-order, not workspace-filtered, and including that
    // app's windows on every workspace). The two only ever happened to
    // agree with exactly one window open -- confirmed to be exactly why
    // clicking any Tracker title but one opened the wrong window. server_token
    // (client_window_info's own field, already captured in
    // GetTrackedWindowsFromTeam()) is unambiguous: it's this one window's
    // own app_server-assigned identity, not a position in either list.
    virtual void MouseDown(BPoint point) {
        for (size_t i = 0; i < fEntries.size(); ++i) {
            if (fEntries[i].hitBox.Contains(point)) {
                HoldOffTitleList();
                if (fEntries[i].serverToken >= 0) {
                    do_window_action(fEntries[i].serverToken, B_BRING_TO_FRONT, BRect(), false);
                } else {
                    // No real, individually addressable window for this
                    // entry (the Rakarrack guard, or the no-windows-found
                    // fallback) -- just bring the app forward generally.
                    be_roster->ActivateApp(fTeam);
                }
                if (Window()) Window()->PostMessage(B_QUIT_REQUESTED);
                return;
            }
        }
    }
};

class TitleListPreviewWindow : public BWindow {
private:
    BMessageRunner* fTicker;
    TitleListPreviewView* fView;
    HaikuRect fAnchorIconRect; // the hovered taskbar icon's own screen-space bounds
    BPoint fAnchorScreenPoint; // for horizontal centering -- see ResizeAndReposition()
    team_id fTeam;
    float fRowHeight;
    // How far to lift (bottom dock) or push down (top dock) the whole popup
    // so it clears the thumbnail popup that sits between it and the icon.
    // Zero when no thumbnail is showing.
    float fStackOffset;
    float fRequestedStackOffset = 0.0f; // render thread's own copy, to skip redundant posts
    std::vector<TrackedWindowInfo> fLastEntries;
    bool fFetchingPictures = false;   // the thread that reads the pictures of the cards is running
    std::vector<TrackedWindowInfo> fPostedEntries;   // what UpdateEntries() last posted (render thread only)
    bool fPostedEntriesValid = false;
    BRect fBackdropFrame; // where the view's backdrop was captured
    bool fBackdropTried = false;
    // Width auto-sizes to the widest title (see ResizeAndReposition()),
    // clamped to this range -- small for a short one-word title, but capped
    // well before it could grow into an unwieldy banner for a long path or
    // sentence-length title; Draw()'s own TruncateString() takes over past
    // the cap instead of growing the panel further.
    static constexpr float kMinPanelWidth = 100.0f;
    static constexpr float kMaxPanelWidth = 320.0f;

public:
    TitleListPreviewWindow(BPoint anchorScreenPoint, HaikuRect anchorIconRect,
        team_id team, const std::vector<TrackedWindowInfo>& entries, float stackOffset = 0.0f)
        : BWindow(BRect(0, 0, 10, 10), "Window Titles",
                  B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
                  B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AVOID_FOCUS | (gNavRoundedEdges ? hdTransparentPopupFlag() : 0u)),
          fTicker(nullptr), fView(nullptr), fAnchorIconRect(anchorIconRect),
          fAnchorScreenPoint(anchorScreenPoint), fTeam(team), fRowHeight(0.0f),
          fStackOffset(stackOffset) {

        fRequestedStackOffset = stackOffset;

        BFont font(be_plain_font);
        font.SetSize(11.0f);
        font_height fh;
        font.GetHeight(&fh);
        fRowHeight = fh.ascent + fh.descent + fh.leading + 8.0f;

        ResizeAndReposition(entries);

        fView = new TitleListPreviewView(Bounds(), team, entries, fRowHeight);
        AddChild(fView);
        UpdateBackdrop();
        RequestPictures();

        // Self-closing poll, same 100ms cadence and relevance check as
        // WorkspacePreviewWindow's own 'tick' -- no reason for this one to
        // run any faster, since nothing here needs to redraw on a timer,
        // only to notice when the mouse has left.
        BMessage tickMessage('tltk');
        fTicker = new BMessageRunner(BMessenger(this), &tickMessage, 100000);
    }

    virtual ~TitleListPreviewWindow() {
        delete fTicker;
        gActiveTitleListPreview = nullptr;
    }

    team_id Team() const { return fTeam; }

    // Starts reading the pictures of the minimized windows that have none yet (one thread for all of them at a time).
    void RequestPictures() {
        if (fFetchingPictures || fView == nullptr) return;
        std::vector<int32> tokens = fView->TakePendingTokens();
        if (tokens.empty()) return;
        TitleCardFetchArgs* args = new TitleCardFetchArgs();
        args->target = BMessenger(this);
        args->tokens = tokens;
        thread_id thread = spawn_thread(TitleCardFetchThread, "hdesktop_card_pictures", B_LOW_PRIORITY, args);
        if (thread >= B_OK) {
            fFetchingPictures = true;
            resume_thread(thread);
        } else {
            delete args;
        }
    }

    // Sizes and positions this window for a given set of entries, anchored
    // the same way the constructor originally placed it (horizontally
    // centered on fAnchorScreenPoint, opened above/below fAnchorIconRect
    // depending on dock location). Pulled out of the constructor so a later
    // refresh with a *different* row count or different titles (see
    // MessageReceived's 'tlup' case) can call it again -- without this, a
    // popup first built while Tracker still had only one window enumerated
    // would stay sized for one row forever, and a second row added by a
    // later refresh would be drawn (and hit-tested) entirely outside the
    // window's own actual bounds: invisible, or visible but unclickable
    // depending on exactly where it falls. That's confirmed to be exactly
    // what "the top title flickers off before I can click it, but the
    // bottom one works" looks like -- the bottom row was there from the
    // start and fits; a row added afterward doesn't.
    //
    // Width auto-sizes to the widest title actually present, measured with
    // the exact same font Draw() renders with, then clamped to
    // [kMinPanelWidth, kMaxPanelWidth] -- a short single-word title gets a
    // small, tightly-fit box instead of the old fixed 240px regardless of
    // content, while a long path or sentence-length title stops growing the
    // panel at the cap and lets Draw()'s own TruncateString() take over.
    void ResizeAndReposition(const std::vector<TrackedWindowInfo>& entries) {
        fLastEntries = entries;
        size_t rowCount = entries.empty() ? 1 : entries.size();
        float panelH = 0.0f;                      // one pill per row, and a card under the pill of a minimized window
        for (size_t i = 0; i < entries.size(); ++i) panelH += TitleEntryHeight(entries[i], fRowHeight);
        if (entries.empty()) panelH = fRowHeight;
        panelH += kTitlePillGap * (float)(rowCount - 1);
        bool anyCard = false;
        for (size_t i = 0; i < entries.size(); ++i)
            if (TitleEntryHeight(entries[i], fRowHeight) > fRowHeight) anyCard = true;

        BFont font(be_plain_font);
        font.SetSize(11.0f);
        float widestTitle = 0.0f;
        for (size_t i = 0; i < entries.size(); ++i) {
            float w = font.StringWidth(entries[i].title.String());
            if (w > widestTitle) widestTitle = w;
        }
        float panelW = widestTitle + fRowHeight + 4.0f; // room for the pills' round ends, as Draw() truncates
        if (panelW < kMinPanelWidth) panelW = kMinPanelWidth;
        if (panelW > kMaxPanelWidth) panelW = kMaxPanelWidth;
        if (anyCard) panelW = std::max(panelW, ThumbnailMaxWidth() + 2.0f * kCardPad + 2.0f);   // wide enough for the pictures

        BScreen screen(this);
        BRect screenFrame = screen.Frame();

        const BRect place = PrimaryFrame();
        float targetX = fAnchorScreenPoint.x - (panelW / 2.0f);
        if (targetX < place.left + 10.0f) targetX = place.left + 10.0f;
        if (targetX + panelW > place.right - 10.0f) targetX = place.right - 10.0f - panelW;

        // Bottom dock: open upward above the icon. Top dock: open downward below it.
        // Clear of the icon at its full hover size: it may still be growing now, and this popup's corners show the
        // screen as captured at this moment.
        float iconCenter = (fAnchorIconRect.top + fAnchorIconRect.bottom) / 2.0f;
        float peakHalf = fBaseIconSize * fIconZoom / 2.0f;
        float targetY;
        if (gDockLocation == kDockLocationTop) {
            targetY = std::max(fAnchorIconRect.bottom, iconCenter + peakHalf) + 12.0f + fStackOffset;
        } else {
            targetY = std::min(fAnchorIconRect.top, iconCenter - peakHalf) - panelH - 12.0f - fStackOffset;
        }
        if (targetY < 10.0f) targetY = 10.0f;
        if (targetY + panelH > place.bottom - 10.0f) targetY = place.bottom - 10.0f - panelH;

        // (not when it is already there: a move or a resize makes app_server draw the window again)
        const BRect now = Frame();
        if (fabsf(now.left - targetX) > 0.5f || fabsf(now.top - targetY) > 0.5f) MoveTo(targetX, targetY);
        if (fabsf(now.Width() - panelW) > 0.5f || fabsf(now.Height() - panelH) > 0.5f) ResizeTo(panelW, panelH);
        UpdateBackdrop();
    }

    // Captures the screen behind the popup for the view's background (see CaptureScreenBehind()). Only when the
    // popup's frame changed; an already shown popup is hidden for the capture, which is rare (a window opened or
    // closed, or the thumbnail popup appeared) and short.
    void UpdateBackdrop() {
        if (fView == nullptr) return;
        if (!gNavRoundedEdges || gCompositor) {          // square corners, or a transparent window: no picture of the screen is needed
            fBackdropTried = false;
            fView->SetBackdrop(nullptr);
            return;
        }
        BRect frame = Frame();
        if (fBackdropTried && frame == fBackdropFrame) return; // already captured (or tried) for this frame
        bool wasShown = !IsHidden();
        if (wasShown) {
            Hide();
            snooze(40000); // let the screen repaint what was under the popup
        }
        BBitmap* bitmap = CaptureScreenBehind(frame);
        if (wasShown) Show();
        fBackdropTried = true;
        fBackdropFrame = frame;
        fView->SetBackdrop(bitmap);
    }

    // Called from RenderFrame()'s thread every hover pass with where the
    // thumbnail popup currently is (0 = none). Posts rather than moving the
    // window directly, same reason as UpdateEntries(); only posts on a change.
    void SetStackOffset(float offset) {
        if (offset == fRequestedStackOffset) return;
        fRequestedStackOffset = offset;
        BMessage msg('tlso');
        msg.AddFloat("offset", offset);
        PostMessage(&msg);
    }

    // Thread-safe from any thread -- unlike the constructor's own direct
    // fView setup (safe only because it runs before Show(), while this
    // window has no message-loop thread of its own yet to race with), this
    // can be called on an *already-shown* popup from RenderFrame()'s own
    // thread on every hover refresh. fView->UpdateEntries() calls
    // Invalidate(), which asserts this window is locked -- calling it
    // directly from another thread without that lock is exactly what
    // crashed here (BView::Invalidate() -> "Looper must be locked").
    // Posting a message instead defers the actual call to MessageReceived()
    // below, which BLooper's own dispatch already runs with the lock held,
    // the same reason ThumbnailPreviewWindow::SetOccluded() posts rather
    // than calling through directly. The heap-allocated copy crosses only
    // within this same process/team (a local PostMessage, not scripting IPC
    // to another app), so a raw pointer hand-off is fine -- MessageReceived
    // takes ownership and deletes it.
    void UpdateEntries(const std::vector<TrackedWindowInfo>& entries) {
        // (called on every frame the pointer is on the icon: nothing is posted, resized or repainted when nothing changed)
        if (fPostedEntriesValid && SameWindowEntries(entries, fPostedEntries)) return;
        fPostedEntries = entries;
        fPostedEntriesValid = true;
        BMessage msg('tlup');
        msg.AddPointer("entries", new std::vector<TrackedWindowInfo>(entries));
        PostMessage(&msg);
    }

    virtual void MessageReceived(BMessage* message) {
        if (message->what == 'tlso') {
            float offset = 0.0f;
            if (message->FindFloat("offset", &offset) == B_OK && offset != fStackOffset) {
                fStackOffset = offset;
                ResizeAndReposition(fLastEntries);
            }
            return;
        }
        if (message->what == 'tlup') {
            void* ptr = nullptr;
            if (message->FindPointer("entries", &ptr) == B_OK && ptr != nullptr) {
                std::vector<TrackedWindowInfo>* entries = static_cast<std::vector<TrackedWindowInfo>*>(ptr);
                // Resize *before* handing the new entries to the view --
                // see ResizeAndReposition's own comment for why a changed
                // row count or title set needs this every refresh, not just
                // at construction. B_FOLLOW_ALL on fView means ResizeTo()
                // here already resizes it to match; no separate call needed.
                ResizeAndReposition(*entries);
                if (fView != nullptr) {
                    fView->UpdateEntries(*entries);
                }
                delete entries;
                RequestPictures();
            }
            return;
        }
        if (message->what == 'tlth') {         // the picture of one minimized window (none: it has no picture)
            int32 token = -1;
            if (message->FindInt32("token", &token) == B_OK && fView != nullptr) {
                const void* bits = nullptr;
                ssize_t size = 0;
                int32 width = 0, height = 0;
                if (message->FindData("pixels", B_RAW_TYPE, &bits, &size) == B_OK && message->FindInt32("width", &width) == B_OK
                        && message->FindInt32("height", &height) == B_OK && size >= (ssize_t)width * height * 4)
                    fView->SetPicture(token, static_cast<const uint8*>(bits), width, height);
                else
                    fView->SetPicture(token, nullptr, 0, 0);
            }
            return;
        }
        if (message->what == 'tlfd') {         // all the pictures asked for are in
            fFetchingPictures = false;
            RequestPictures();
            return;
        }
        if (message->what == 'tltk') {
            if (IsHidden()) return;

            BPoint screenMousePos;
            uint32 buttons;
            if (ChildAt(0)) {
                ChildAt(0)->GetMouse(&screenMousePos, &buttons, false);
                ChildAt(0)->ConvertToScreen(&screenMousePos);

                // The popup, the icon (and 40 px above and below it), and the strip between them as wide as both together: going from
                // the icon to the popup on a slant, or to a card at the far end of a wide popup, must not close it on the way.
                const BRect popup = Frame();
                const float left = std::min(popup.left, fAnchorIconRect.left), right = std::max(popup.right, fAnchorIconRect.right);
                bool betweenIconAndPopup = false;
                if (popup.bottom <= fAnchorIconRect.top)          // a popup above the icon (bottom dock)
                    betweenIconAndPopup = screenMousePos.y >= popup.bottom - 4.0f && screenMousePos.y <= fAnchorIconRect.top + 4.0f;
                else if (popup.top >= fAnchorIconRect.bottom)     // a popup below the icon (top dock)
                    betweenIconAndPopup = screenMousePos.y >= fAnchorIconRect.bottom - 4.0f && screenMousePos.y <= popup.top + 4.0f;
                betweenIconAndPopup = betweenIconAndPopup && screenMousePos.x >= left && screenMousePos.x <= right;
                bool stillRelevant = popup.Contains(screenMousePos) || betweenIconAndPopup ||
                    (screenMousePos.x >= fAnchorIconRect.left && screenMousePos.x <= fAnchorIconRect.right &&
                     screenMousePos.y >= fAnchorIconRect.top - 40.0f && screenMousePos.y <= fAnchorIconRect.bottom + 40.0f);

                if (!stillRelevant) {
                    PostMessage(B_QUIT_REQUESTED);
                }
            }
            return;
        }
        BWindow::MessageReceived(message);
    }
};


// Runs on its own one-shot thread, spawned fresh for each capture pass by
// ThumbnailPreviewWindow::RequestCapture() (see ThumbnailCaptureArgs's own
// comment for why this isn't one persistent thread instead). Reads the
// target window through a grid of small tiles rather than one big call --
// borrowed directly from hrecord's own "--tiled-capture" (its real-
// hardware-confirmed default screen-capture mode) and from RemoteControl's
// RCServer, which both settled on the same tile size. Many small
// BScreen::ReadBitmap() calls take a bit longer in total than one big call
// covering the whole region, but each individual call is short enough that
// app_server can interleave other work (mouse handling, the dock's own
// drawing) between them instead of being stuck inside one long blocking
// read -- confirmed, in hrecord's own real-world testing, to be what
// actually matters for a system feeling responsive while a capture is
// happening, more than raw capture throughput.
//
// Each tile read below checks gDirectCaptureVerified and, when true, reads
// straight through a BDirectWindow's raw framebuffer pointer instead of
// going through BScreen at all -- see the "DIRECT FRAMEBUFFER ACCELERATION"
// section above ThumbnailCaptureArgs for the full design, the safety
// verification behind it, and why it's never trusted without that. Falls
// back to the exact BScreen tile read this function always used otherwise,
// so this never behaves worse than before that section existed, only
// potentially faster.
//
// Only ever captures the currently active workspace's framebuffer -- an
// earlier version also supported switching to a different workspace first
// for an "all workspaces" preview option, but that never reliably worked
// (Haiku's activate_workspace() only requests the switch; app_server's
// actual redraw is asynchronous, so timing the capture against it proved
// fragile) and wasn't worth the complexity, so that option was dropped.
//
// Before any of the above: if the target window is bigger than the popup's
// own small display box (ThumbnailMaxWidth() x ThumbnailMaxHeight()) --
// notably a large or near-fullscreen video player -- and direct capture is
// verified and the whole window is on-screen, this skips the tile grid
// entirely and reads only the dstWidth x dstHeight pixels the popup will
// actually show, straight out of the framebuffer by nearest-neighbor
// sampling. That keeps both the capture itself and the BMessage sent back
// to the popup proportional to the *display* size instead of the *window*
// size, which is what actually cuts the round-trip latency a large window
// would otherwise add on every single tick. Any window too big for that fast
// path (unverified hardware, or not fully on-screen) still gets the full
// tile-grid capture below, just shrunk to the same box before it's sent.
static int32 ThumbnailCaptureThreadFunc(void* data) {
    ThumbnailCaptureArgs* args = static_cast<ThumbnailCaptureArgs*>(data);
    if (args != nullptr) {
        BRect windowFrame = args->windowFrame;

        if (args->offscreen && !gCompositor) {
            // a window of another workspace, without a compositor: the last picture hdesktop took of it while it was shown there
            std::vector<uint8_t> cached;
            int32 cachedWidth = 0, cachedHeight = 0;
            {
                BAutolock lock(gWindowPicturesLock);
                std::map<int32, WindowPicture>::iterator it = gWindowPictures.find(args->windowToken);
                if (it != gWindowPictures.end() && !it->second.bits.empty()) {
                    cached = it->second.bits;
                    cachedWidth = it->second.width;
                    cachedHeight = it->second.height;
                }
            }
            if (!cached.empty()) {
                BMessage resultMsg('thbm');
                resultMsg.AddInt32("token", args->windowToken);
                resultMsg.AddInt32("width", cachedWidth);
                resultMsg.AddInt32("height", cachedHeight);
                resultMsg.AddData("pixels", B_RAW_TYPE, cached.data(), cached.size());
                args->targetMessenger.SendMessage(&resultMsg);
            }
            delete args;
            return B_OK;
        }

        {   // RenkuOS: the window's own pixels from app_server, scaled down there to the box the popup shows
            std::vector<uint8_t> pixels;
            int32 pixelsWidth = 0, pixelsHeight = 0;
            if (ReadWindowPixelsFromServer(args->windowToken, (int32)ThumbnailMaxWidth(), (int32)ThumbnailMaxHeight(), pixels,
                    &pixelsWidth, &pixelsHeight) == B_OK) {
                BMessage resultMsg('thbm');
                resultMsg.AddInt32("token", args->windowToken);
                resultMsg.AddInt32("width", pixelsWidth);
                resultMsg.AddInt32("height", pixelsHeight);
                resultMsg.AddData("pixels", B_RAW_TYPE, pixels.data(), pixels.size());
                args->targetMessenger.SendMessage(&resultMsg);
                delete args;
                return B_OK;
            }
        }

        if (args->offscreen) {          // (nothing of it to read: a read of the screen would show other windows)
            delete args;
            return B_OK;
        }

        if (windowFrame.IsValid() && windowFrame.Width() >= 2.0f && windowFrame.Height() >= 2.0f) {
            BScreen screen(B_MAIN_SCREEN_ID);
            if (screen.IsValid()) {
                // The direct-pointer path below has no clipping of its own --
                // unlike BScreen::ReadBitmap(), which fails/clips gracefully
                // on a rect outside the screen, a raw pointer offset computed
                // from an out-of-bounds tile is just wrong memory, and a
                // negative coordinate (a window dragged partway off the top
                // or left edge, or a secondary monitor with a negative
                // origin -- both real on Haiku, which doesn't clamp window
                // positions) turns into a huge offset once cast to size_t,
                // not a small one. So every tile is checked against the
                // *current* screen frame before taking that path; any tile
                // that isn't fully on-screen falls back to the BScreen read
                // below, exactly as it would if direct capture weren't
                // verified at all.
                BRect screenFrame = screen.Frame();
                int32 fullWidth  = (int32)windowFrame.Width() + 1;
                int32 fullHeight = (int32)windowFrame.Height() + 1;

                // The popup only ever displays a thumbnail inside a small,
                // fixed box (ThumbnailMaxWidth() x ThumbnailMaxHeight()) -- see
                // ThumbnailPreviewView::Draw()'s own scale-to-fit. Moving a
                // full window-resolution frame through a BMessage every tick
                // (this function's own composite -> AddData's copy into the
                // message -> the popup's memcpy back out of it) costs in
                // direct proportion to how much bigger the captured window is
                // than that box -- invisible for an ordinary small window,
                // but real, size-proportional, every-frame latency for a
                // large one (a near-fullscreen video player being the
                // obvious case). scale < 1 here means this window doesn't
                // fit the box natively; dstWidth/dstHeight is what it'll
                // actually be drawn at either way, so there's nothing lost
                // by only ever capturing and sending that many pixels.
                const float boxW = args->boxWidth > 0 ? (float)args->boxWidth : ThumbnailMaxWidth();
                const float boxH = args->boxHeight > 0 ? (float)args->boxHeight : ThumbnailMaxHeight();
                float scale = std::min(boxW / (float)fullWidth, boxH / (float)fullHeight);
                bool downscale = scale < 1.0f;
                int32 dstWidth  = downscale ? std::max((int32)1, (int32)(fullWidth * scale + 0.5f)) : fullWidth;
                int32 dstHeight = downscale ? std::max((int32)1, (int32)(fullHeight * scale + 0.5f)) : fullHeight;

                // Same out-of-bounds reasoning as the per-tile check below,
                // just applied to the whole window frame at once -- the fast
                // path right below reads every source pixel itself rather
                // than going tile by tile, so it needs the same guarantee
                // before it can trust the direct pointer at all.
                bool wholeWindowOnScreen = screenFrame.Contains(windowFrame.LeftTop())
                    && screenFrame.Contains(windowFrame.RightBottom());

                if (downscale && wholeWindowOnScreen && !gCompositor
                        && gDirectCaptureVerified.load(std::memory_order_acquire)) {
                    // Fast path: read exactly the dstWidth x dstHeight pixels
                    // this thumbnail will actually show, straight out of the
                    // framebuffer via nearest-neighbor sampling. Never builds,
                    // copies, or sends the other, larger fullWidth x
                    // fullHeight image at all -- for a big window this is the
                    // difference between moving a few hundred KB a second
                    // through a cross-thread BMessage and moving tens of MB/s.
                    const uint8* origin = gDirectDesktopOrigin.load(std::memory_order_relaxed);
                    uint32 bytesPerRow = gDirectBytesPerRow.load(std::memory_order_relaxed);
                    int bytesPerPixel = gDirectBytesPerPixel.load(std::memory_order_relaxed);
                    int32 winLeft = (int32)windowFrame.left;
                    int32 winTop = (int32)windowFrame.top;

                    std::vector<uint8_t> smallPixels((size_t)dstWidth * dstHeight * 4);
                    for (int32 dy = 0; dy < dstHeight; ++dy) {
                        int32 sy = winTop + (dy * fullHeight) / dstHeight;
                        uint8* dstRow = smallPixels.data() + (size_t)dy * dstWidth * 4;
                        for (int32 dx = 0; dx < dstWidth; ++dx) {
                            int32 sx = winLeft + (dx * fullWidth) / dstWidth;
                            const uint8* srcPixel = origin
                                + (size_t)sy * bytesPerRow + (size_t)sx * bytesPerPixel;
                            memcpy(dstRow + dx * 4, srcPixel, 4);
                        }
                    }

                    BMessage resultMsg('thbm');
                resultMsg.AddInt32("token", args->windowToken);
                    resultMsg.AddInt32("width", dstWidth);
                    resultMsg.AddInt32("height", dstHeight);
                    resultMsg.AddData("pixels", B_RAW_TYPE, smallPixels.data(), smallPixels.size());
                    args->targetMessenger.SendMessage(&resultMsg);

                    delete args;
                    return B_OK;
                }

                BBitmap composite(BRect(0.0f, 0.0f, fullWidth - 1.0f, fullHeight - 1.0f), B_RGB32);
                if (composite.InitCheck() == B_OK) {
                    uint8* compositeBits = (uint8*)composite.Bits();
                    int32 compositeBPR = composite.BytesPerRow();

                    for (float tileTop = 0.0f; tileTop < (float)fullHeight; tileTop += kThumbnailCaptureTileSize) {
                        float tileH = std::min(kThumbnailCaptureTileSize, (float)fullHeight - tileTop);

                        for (float tileLeft = 0.0f; tileLeft < (float)fullWidth; tileLeft += kThumbnailCaptureTileSize) {
                            float tileW = std::min(kThumbnailCaptureTileSize, (float)fullWidth - tileLeft);

                            BRect tileScreenRect(
                                windowFrame.left + tileLeft,
                                windowFrame.top + tileTop,
                                windowFrame.left + tileLeft + tileW - 1.0f,
                                windowFrame.top + tileTop + tileH - 1.0f);

                            int32 rowBytes = (int32)tileW * 4; // B_RGB32 == 4 bytes/pixel
                            int32 destColOffset = (int32)tileLeft * 4;
                            int32 destRowBase = (int32)tileTop;

                            // Acquire ordering pairs with UpdateDirectCaptureGeometry()'s
                            // own release store -- if this load sees true, the three
                            // loads right below it are guaranteed to see the geometry
                            // that goes with it, not a stale mix from before the most
                            // recent DirectConnected() event (which can land on a
                            // different thread at any time, including mid-capture).
                            // screenFrame.Contains() is the out-of-bounds guard described
                            // above -- only taken when the whole tile is on-screen.
                            bool tileOnScreen = screenFrame.Contains(tileScreenRect.LeftTop())
                                && screenFrame.Contains(tileScreenRect.RightBottom());
                            if (gDirectCaptureVerified.load(std::memory_order_acquire) && tileOnScreen) {
                                // Same tile grid, read straight through the framebuffer
                                // pointer instead of a BScreen::ReadBitmap() IPC call --
                                // no per-tile BBitmap allocation needed either, straight
                                // into the composite. See FastFramebufferCopy()'s own
                                // comment for the SSE4.1 fast path underneath this.
                                const uint8* origin = gDirectDesktopOrigin.load(std::memory_order_relaxed);
                                uint32 bytesPerRow = gDirectBytesPerRow.load(std::memory_order_relaxed);
                                int bytesPerPixel = gDirectBytesPerPixel.load(std::memory_order_relaxed);
                                int32 tileScreenLeft = (int32)tileScreenRect.left;
                                int32 tileScreenTop = (int32)tileScreenRect.top;
                                const uint8* srcRow = origin
                                    + (size_t)tileScreenTop * bytesPerRow
                                    + (size_t)tileScreenLeft * bytesPerPixel;
                                uint8* dstRow = compositeBits + destRowBase * compositeBPR + destColOffset;
                                for (int32 row = 0; row < (int32)tileH; ++row) {
                                    FastFramebufferCopy(dstRow, srcRow, rowBytes);
                                    srcRow += bytesPerRow;
                                    dstRow += compositeBPR;
                                }
                            } else {
                                BBitmap tileBitmap(BRect(0.0f, 0.0f, tileW - 1.0f, tileH - 1.0f), B_RGB32);
                                if (tileBitmap.InitCheck() == B_OK &&
                                    screen.ReadBitmap(&tileBitmap, false, &tileScreenRect) == B_OK) {
                                    // Paste this tile into the composite one row at a
                                    // time -- the tile's own bytes-per-row and the
                                    // composite's don't match, so a single memcpy of
                                    // the whole thing won't work.
                                    const uint8* tileBits = (const uint8*)tileBitmap.Bits();
                                    int32 tileBPR = tileBitmap.BytesPerRow();
                                    for (int32 row = 0; row < (int32)tileH; ++row) {
                                        memcpy(compositeBits + (destRowBase + row) * compositeBPR + destColOffset,
                                            tileBits + row * tileBPR, rowBytes);
                                    }
                                }
                            }
                        }
                    }

                    BMessage resultMsg('thbm');
                resultMsg.AddInt32("token", args->windowToken);
                    if (downscale) {
                        // Reached here because either the fast path above
                        // wasn't safe to take (window not fully on-screen, or
                        // direct capture isn't verified on this hardware) --
                        // the capture itself already cost full resolution,
                        // but shrinking before the BMessage crosses threads
                        // still saves the copy-into-message and copy-back-out
                        // cost on the transmit side.
                        std::vector<uint8_t> smallPixels((size_t)dstWidth * dstHeight * 4);
                        for (int32 dy = 0; dy < dstHeight; ++dy) {
                            int32 sy = (dy * fullHeight) / dstHeight;
                            const uint8* srcRow = compositeBits + (size_t)sy * compositeBPR;
                            uint8* dstRow = smallPixels.data() + (size_t)dy * dstWidth * 4;
                            for (int32 dx = 0; dx < dstWidth; ++dx) {
                                int32 sx = (dx * fullWidth) / dstWidth;
                                memcpy(dstRow + dx * 4, srcRow + (size_t)sx * 4, 4);
                            }
                        }
                        resultMsg.AddInt32("width", dstWidth);
                        resultMsg.AddInt32("height", dstHeight);
                        resultMsg.AddData("pixels", B_RAW_TYPE, smallPixels.data(), smallPixels.size());
                    } else {
                        resultMsg.AddInt32("width", fullWidth);
                        resultMsg.AddInt32("height", fullHeight);
                        resultMsg.AddData("pixels", B_RAW_TYPE, compositeBits, (size_t)composite.BitsLength());
                    }
                    args->targetMessenger.SendMessage(&resultMsg);
                }
            }
        }
    }
    delete args;
    return B_OK;
}


// Without a compositor (Haiku) nothing can give the picture of a window that is minimized: its pixels are on no screen. So hdesktop
// takes a picture of the windows that can be seen, one window a second in turn (each at most every few seconds), with the capture
// above, and keeps the last one of each; the hover list shows it on the card of the window once that is minimized (a frozen last
// frame). Does nothing while the thumbnails are off or on a composited desktop (app_server gives the pictures there).
class WindowPictureKeeper : public BLooper {
public:
    WindowPictureKeeper() : BLooper("hdesktop window pictures"), fRunner(nullptr), fInFlight(false), fInFlightSince(0), fNext(0), fTicks(0) {
        Run();
        BMessage tick('pktk');
        fRunner = new BMessageRunner(BMessenger(this), &tick, 1000000);
    }
    virtual ~WindowPictureKeeper() { delete fRunner; }

    virtual void MessageReceived(BMessage* message) {
        switch (message->what) {
            case 'pktk':
                Tick();
                break;
            case 'thbm': {          // a capture is done
                fInFlight = false;
                int32 token = -1, width = 0, height = 0;
                const void* bits = nullptr;
                ssize_t size = 0;
                if (message->FindInt32("token", &token) == B_OK && message->FindInt32("width", &width) == B_OK
                        && message->FindInt32("height", &height) == B_OK
                        && message->FindData("pixels", B_RAW_TYPE, &bits, &size) == B_OK && token >= 0 && size >= (ssize_t)width * height * 4) {
                    BAutolock lock(gWindowPicturesLock);
                    WindowPicture& picture = gWindowPictures[token];
                    picture.bits.assign(static_cast<const uint8_t*>(bits), static_cast<const uint8_t*>(bits) + (size_t)width * height * 4);
                    picture.width = width;
                    picture.height = height;
                    picture.at = system_time();
                }
                break;
            }
            default:
                BLooper::MessageReceived(message);
                break;
        }
    }

private:
    void Tick() {
        if (!fShowWindowThumbnails || gCompositor || be_app == nullptr) return;
        const bigtime_t now = system_time();
        if (fInFlight && now - fInFlightSince > 5000000) fInFlight = false;     // (a capture that gave no answer)
        if (fInFlight) return;

        const int32 workspace = current_workspace();
        int32* tokens = nullptr;
        int32 count = 0;
        BPrivate::get_window_order(workspace, &tokens, &count);
        if (tokens != nullptr && count > 0) {
            const team_id own = be_app->Team();
            for (int32 n = 0; n < count; ++n) {
                const int32 i = (fNext + n) % count;
                client_window_info* info = get_window_info(tokens[i]);
                if (info == nullptr) continue;
                const bool candidate = info->team != own && info->feel == B_NORMAL_WINDOW_FEEL && !info->is_mini
                    && info->show_hide_level == 0 && (info->workspaces & (1 << workspace)) != 0 && info->layer > 0
                    && (info->window_right - info->window_left) >= 80 && (info->window_bottom - info->window_top) >= 60;
                const BRect frame(info->window_left, info->window_top, info->window_right, info->window_bottom);
                const int32 token = info->server_token;
                free(info);
                if (!candidate) continue;
                {
                    BAutolock lock(gWindowPicturesLock);
                    std::map<int32, WindowPicture>::iterator it = gWindowPictures.find(token);
                    if (it != gWindowPictures.end() && now - it->second.at < 6000000) continue;      // a picture of it, not old
                }
                if (IsThumbnailCandidateOccluded(tokens, i, frame, workspace, own)) continue;       // (another window is on it)

                ThumbnailCaptureArgs* args = new ThumbnailCaptureArgs();
                args->targetMessenger = BMessenger(this);
                args->windowFrame = frame;
                args->windowToken = token;
                args->boxWidth = (int32)ThumbnailMaxWidth() - 4;      // (what fits inside the card)
                args->boxHeight = (int32)ThumbnailMaxHeight() - 4;
                thread_id thread = spawn_thread(ThumbnailCaptureThreadFunc, "hdesktop_picture_keeper", B_LOW_PRIORITY, args);
                if (thread >= B_OK) {
                    fInFlight = true;
                    fInFlightSince = now;
                    fNext = i + 1;
                    resume_thread(thread);
                } else {
                    delete args;
                }
                break;
            }
        }
        if (tokens != nullptr) free(tokens);

        if (++fTicks % 10 == 0) {          // pictures of windows that are gone
            BAutolock lock(gWindowPicturesLock);
            for (std::map<int32, WindowPicture>::iterator it = gWindowPictures.begin(); it != gWindowPictures.end();) {
                client_window_info* info = get_window_info(it->first);
                if (info == nullptr) {
                    it = gWindowPictures.erase(it);
                } else {
                    free(info);
                    ++it;
                }
            }
        }
    }

    BMessageRunner* fRunner;
    bool fInFlight;
    bigtime_t fInFlightSince;
    int32 fNext;
    int32 fTicks;
};
static WindowPictureKeeper* gPictureKeeper = nullptr;


// =========================================================================
// Opened by right-clicking the dock's workspace switcher widget. Shows a
// grid of workspace cells, each a scaled-down "mini desktop" with every
// window drawn at its own real on-screen position and size -- matching
// Haiku's own Workspaces app, not a fixed-size flow-grid layout of boxes.
// Dragging a box moves the real window live, in real screen coordinates, as
// the drag crosses the mini desktop -- including across cells, where it also
// reassigns the window's workspace once the drag is released. Still no live
// thumbnail image per window (that's ThumbnailPreviewWindow's own job); each
// box is just a plain rect (with an icon/title where there's room for them).
// =========================================================================
class WorkspacePreviewWindow;
WorkspacePreviewWindow* gActiveWorkspacePreview = nullptr;

// Every workspace spans all the monitors: the switcher shows, and maps windows over, the whole desktop (the first screen's
// frame is the first monitor only). Screens are walked as the Workspaces app does.
static BRect WholeDesktopFrame() {
    BScreen screen(B_MAIN_SCREEN_ID);
    BRect frame = screen.Frame();
    for (int32 i = 0; i < 16 && screen.SetToNext() == B_OK; ++i) frame = frame | screen.Frame();
    return frame;
}

class WorkspacePreviewView : public BView {
private:
    struct WindowBox {
        team_id teamId;
        BString title;
        // Which cell this box is currently drawn in. Normally the window's
        // real assigned workspace, but temporarily overridden to track
        // whichever cell the cursor is over while this box is being dragged
        // across cells -- see MouseMoved. The real workspace membership only
        // actually changes once, on MouseUp.
        int32 workspaceIndex;
        // The window's real, on-screen CLIENT frame (screen coordinates,
        // same convention client_window_info and the "Frame" scripting
        // property both use) -- what a live drag repositions, and what
        // actually gets sent to reposition the real window. Kept here
        // (rather than re-querying app_server every Draw()) so a drag can
        // update it optimistically as soon as this view commands a move,
        // without waiting on a round trip through the target app's own
        // message loop.
        BRect windowFrame;
        // How much the window's decorator (tab/title bar above, border
        // around) extends beyond windowFrame -- from client_window_info's
        // own tab_height/border_size. windowFrame alone understates how
        // much screen space this window actually occupies; see
        // DecoratedFrame()'s own comment for why that matters.
        float tabHeight;
        float borderSize;
        BRect frame; // last-drawn box rect (cell-local), cached for hit-testing
    };

    std::vector<WindowBox> fBoxes;
    std::vector<BRect> fCellRects;
    // Paired 1:1 with fCellRects -- the aspect-preserving, centered sub-rect
    // within each cell that actually represents the screen (see
    // ComputeMiniDesktopRect's own comment). Window boxes and drag math both
    // map through this, not the raw cell rect, so a non-screen-shaped cell
    // never distorts real window proportions.
    std::vector<BRect> fMiniDesktopRects;
    int fGridCols;
    int fGridRows;
    int fWorkspaceCount;

    bool fDragging;
    int32 fDragBoxIndex;
    BPoint fDragCurrentPoint;
    int32 fDropTargetWorkspace;
    bigtime_t fLastDragUpdate = 0;
    // The box's real frame and workspace at the moment the drag started --
    // needed both to restore it exactly if the drag is released outside
    // every cell, and to know whether MouseUp's final workspace differs from
    // where it actually started (fBoxes[].workspaceIndex may already have
    // been overwritten several times by then, per-cell, during the drag).
    BRect fDragOriginalFrame;
    int32 fDragOriginalWorkspace;
    // Offset, in real screen pixels, between where the box was actually
    // grabbed and its own top-left -- keeps the window moving relative to
    // the cursor instead of snapping a corner under it on the first move.
    BPoint fDragGrabOffsetReal;
    // Resolved once at MouseDown (see ResolveWindowByTitle's own comment)
    // and reused for every live move during the drag; -1 means resolution
    // failed, so the drag stays visual-only -- no live window movement, no
    // workspace reassignment on drop.
    BMessenger fDragAppMessenger;
    int32 fDragWindowIndex;

    BMessageRunner* fRefreshTicker;
    // The screen behind the popup, taken just before it is shown: with Rounded Edges the panel's corners are round, and a window
    // is a rectangle, so what lies behind is drawn in the corners (see CaptureScreenBehind()).
    BBitmap* fBackdrop = nullptr;

    // Icons load once per team and are reused across the twice-a-second window
    // list refresh; a cached nullptr means "looked it up, nothing found" so we
    // don't keep retrying a team with no extractable icon.
    std::map<team_id, BBitmap*> fIconCache;

public:
    WorkspacePreviewView(BRect frame)
        : BView(frame, "WorkspacePreviewView", B_FOLLOW_ALL, B_WILL_DRAW),
          fGridCols(1), fGridRows(1), fWorkspaceCount(1),
          fDragging(false), fDragBoxIndex(-1), fDropTargetWorkspace(-1),
          fDragOriginalWorkspace(-1), fDragWindowIndex(-1),
          fRefreshTicker(nullptr) {
        SetViewColor(B_TRANSPARENT_COLOR);   // (Draw paints every pixel: the screen behind, or the panel's color)
        RefreshWindowList();
    }

    // Takes ownership of the picture (nullptr: none).
    void SetBackdrop(BBitmap* bitmap) {
        delete fBackdrop;
        fBackdrop = bitmap;
        Invalidate();
    }

    virtual ~WorkspacePreviewView() {
        delete fBackdrop;
        delete fRefreshTicker;
        for (auto& entry : fIconCache) {
            delete entry.second;
        }
    }

    BBitmap* GetIconForTeam(team_id team) {
        auto found = fIconCache.find(team);
        if (found != fIconCache.end()) {
            return found->second;
        }

        BBitmap* icon = nullptr;
        image_info imgInfo;
        int32 imgCookie = 0;
        if (get_next_image_info(team, &imgCookie, &imgInfo) == B_OK) {
            BEntry appEntry(imgInfo.name);
            if (appEntry.Exists()) {
                entry_ref ref;
                if (appEntry.GetRef(&ref) == B_OK) {
                    BBitmap* tempIcon = new BBitmap(BRect(0, 0, 15, 15), B_RGBA32);
                    if (BNodeInfo::GetTrackerIcon(&ref, tempIcon, B_MINI_ICON) == B_OK) {
                        icon = tempIcon;
                    } else {
                        delete tempIcon;
                    }
                }
            }
        }

        fIconCache[team] = icon; // cache even a miss (nullptr) to avoid retrying every refresh
        return icon;
    }

    bool IsDragging() const { return fDragging; }

    virtual void AttachedToWindow() {
        BView::AttachedToWindow();
        BMessage tickMsg('wtik');
        // 150ms (~6.6Hz), not the 500ms this used to be -- this popup is
        // meant to reflect the real, current window layout, including
        // moves/closes/new windows that happen outside of dragging a box in
        // here (someone else's window being dragged by its own title bar
        // while this is open, an app opening a new window, etc.). 500ms was
        // visibly stale for that; RefreshWindowList()'s own cost (a handful
        // of get_window_info() calls) stays trivial at this rate.
        fRefreshTicker = new BMessageRunner(BMessenger(this), &tickMsg, 150000);
    }

    virtual void MessageReceived(BMessage* message) {
        if (message->what == 'wtik') {
            if (!fDragging) {
                RefreshWindowList();
                Invalidate();
            }
            return;
        }
        BView::MessageReceived(message);
    }

    void RefreshWindowList() {
        fBoxes.clear();

        int32 count = static_cast<int32>(count_workspaces());
        if (count < 1) count = 1;
        fWorkspaceCount = count;
        fGridCols = static_cast<int>(std::ceil(std::sqrt(static_cast<float>(count))));
        if (fGridCols < 1) fGridCols = 1;
        fGridRows = static_cast<int>(std::ceil(static_cast<float>(count) / fGridCols));
        if (fGridRows < 1) fGridRows = 1;

        team_id ownTeam = be_app ? be_app->Team() : -1;

        for (int32 ws = 0; ws < count; ++ws) {
            int32* tokens = nullptr;
            int32 totalWindows = 0;
            if (BPrivate::get_window_order(ws, &tokens, &totalWindows) == B_OK && tokens != nullptr) {
                for (int32 i = 0; i < totalWindows; ++i) {
                    client_window_info* info = get_window_info(tokens[i]);
                    if (info == nullptr) continue;

                    if (info->team != ownTeam && info->feel == B_NORMAL_WINDOW_FEEL && info->layer > 0) {
                        BString title(info->name);
                        if (title.Length() > 0 && title != "Desktop" && title != "Tracker status") {
                            WindowBox box;
                            box.teamId = info->team;
                            box.title = title;
                            box.workspaceIndex = ws;
                            box.windowFrame.Set(info->window_left, info->window_top,
                                info->window_right, info->window_bottom);
                            box.tabHeight = info->tab_height;
                            box.borderSize = info->border_size;
                            fBoxes.push_back(box);
                        }
                    }
                    free(info);
                }
                free(tokens);
            }
        }
    }

    virtual void Draw(BRect updateRect) {
        BRect bounds = Bounds();
        if (gNavRoundedEdges && (gCompositor || (fBackdrop != nullptr && fBackdrop->IsValid()))) {
            // round corners: the screen as it was behind the popup, and the panel over it (a transparent window needs no capture)
            SetDrawingMode(B_OP_COPY);
            if (!gCompositor) DrawBitmap(fBackdrop, fBackdrop->Bounds(), bounds);
            SetDrawingMode(B_OP_ALPHA);
            SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            SetHighColor(rgb_color{24, 24, 28, 255});
            FillRoundRect(bounds, 12.0f, 12.0f);
            SetDrawingMode(B_OP_COPY);
        } else {
            SetHighColor(rgb_color{24, 24, 28, 255});
            FillRect(bounds);
        }

        float gap = 10.0f;
        float cellW = (bounds.Width()  - gap * (fGridCols + 1)) / fGridCols;
        float cellH = (bounds.Height() - gap * (fGridRows + 1)) / fGridRows;

        BRect screenFrame = WholeDesktopFrame();

        fCellRects.clear();
        fMiniDesktopRects.clear();
        int32 activeWs = current_workspace();

        for (int ws = 0; ws < fWorkspaceCount; ++ws) {
            int col = ws % fGridCols;
            int row = ws / fGridCols;
            float left = gap + col * (cellW + gap);
            float top  = gap + row * (cellH + gap);
            BRect cellRect(left, top, left + cellW, top + cellH);
            fCellRects.push_back(cellRect);
            BRect miniRect = ComputeMiniDesktopRect(cellRect, screenFrame);
            fMiniDesktopRects.push_back(miniRect);

            bool isActive = (ws == activeWs);
            bool isDropTarget = (fDragging && fDropTargetWorkspace == ws);

            // Drawn (and, per MouseDown/MouseMoved below, hit-tested) at
            // miniRect -- the aspect-correct, letterboxed sub-rect within
            // this grid slot -- never the full cellRect. A screen whose own
            // aspect ratio doesn't match the grid slot's leaves a real gap
            // between them (e.g. a 1920x1080 screen in an ~220x140 slot),
            // and coloring/hit-testing that whole slot as if it were the
            // screen used to make dragging into that gap look like it was
            // still safely "on screen" when it geometrically wasn't --
            // confirmed the hard way (a drag landing the real window well
            // past the actual screen edge) even with the position math
            // itself clamped. Tightening what's drawn and interactive to
            // miniRect removes the illusion at its source: what's visibly a
            // workspace now IS, pixel for pixel, all of and only the
            // screen it represents.
            if (isDropTarget) {
                SetHighColor(rgb_color{80, 140, 255, 255});
            } else if (isActive) {
                SetHighColor(rgb_color{145, 30, 250, 255});
            } else {
                SetHighColor(rgb_color{60, 60, 68, 255});
            }
            FillRoundRect(miniRect, 6.0f, 6.0f);

            SetHighColor(rgb_color{15, 15, 18, 255});
            StrokeRoundRect(miniRect, 6.0f, 6.0f);

            SetFont(be_bold_font);
            SetFontSize(10.0f);
            SetHighColor(rgb_color{230, 230, 235, 255});
            BString wsLabel;
            wsLabel << (ws + 1);
            DrawString(wsLabel.String(), BPoint(miniRect.right - 14.0f, miniRect.bottom - 6.0f));
        }

        SetFont(be_plain_font);
        SetFontSize(9.0f);
        BFont font;
        GetFont(&font);

        // Each box is drawn at its window's real on-screen position and size,
        // scaled down into whichever cell it currently belongs to (normally
        // its real workspace, but see WindowBox::workspaceIndex's own comment
        // for the mid-drag exception) -- matching Haiku's own Workspaces app,
        // rather than the fixed-size flow-grid layout this used before.
        //
        // Drawn back-to-front (highest index first), the opposite of
        // fBoxes' own order: RefreshWindowList() appends each workspace's
        // windows in get_window_order()'s own frontmost-first order (the
        // same fact IsThumbnailCandidateOccluded's own comment already
        // relies on), so index 0 within a workspace is whatever's actually
        // on top on the real screen. Painting in that same forward order
        // would draw it *first*, only for every window behind it to then
        // get painted over it -- inverting the real stacking so a buried,
        // inactive window's box visually covers the active one's. Painting
        // back-to-front makes the frontmost box land on top here too, same
        // as it is for real.
        for (size_t ri = fBoxes.size(); ri > 0; --ri) {
            size_t i = ri - 1;
            int ws = fBoxes[i].workspaceIndex;
            if (ws < 0 || ws >= static_cast<int>(fMiniDesktopRects.size())) continue;

            BRect miniRect = fMiniDesktopRects[ws];
            BRect boxRect = ScreenFrameToMini(DecoratedFrame(fBoxes[i]), miniRect, screenFrame);
            fBoxes[i].frame = boxRect;

            bool isBeingDragged = (fDragging && static_cast<int32>(i) == fDragBoxIndex);

            SetHighColor(isBeingDragged ? rgb_color{255, 255, 255, 255} : rgb_color{235, 235, 240, 255});
            FillRect(boxRect);
            SetHighColor(isBeingDragged ? rgb_color{80, 140, 255, 255} : rgb_color{120, 120, 130, 255});
            StrokeRect(boxRect);

            // Real proportional sizing means a box can end up too small for
            // an icon, or for any text at all -- both are skipped rather
            // than overflowing a tiny rect or drawing over a neighbor.
            if (boxRect.Width() >= 20.0f && boxRect.Height() >= 14.0f) {
                float textLeft = boxRect.left + 3.0f;
                if (boxRect.Width() >= 32.0f) {
                    BBitmap* icon = GetIconForTeam(fBoxes[i].teamId);
                    if (icon != nullptr) {
                        // Respect the icon's own per-pixel alpha instead of
                        // copying its background in solid, which otherwise
                        // shows as an opaque box.
                        SetDrawingMode(B_OP_ALPHA);
                        SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
                        DrawBitmap(icon, BPoint(boxRect.left + 2.0f,
                            boxRect.top + (boxRect.Height() / 2.0f) - 8.0f));
                        SetDrawingMode(B_OP_COPY);
                        textLeft += 18.0f;
                    }
                }

                if (textLeft < boxRect.right - 4.0f) {
                    SetHighColor(rgb_color{20, 20, 24, 255});
                    BString truncTitle = fBoxes[i].title;
                    font.TruncateString(&truncTitle, B_TRUNCATE_END, (boxRect.right - 3.0f) - textLeft);
                    DrawString(truncTitle.String(),
                        BPoint(textLeft, boxRect.top + (boxRect.Height() / 2.0f) + 3.0f));
                }
            }
        }
    }

    virtual void MouseDown(BPoint point) {
        for (size_t i = 0; i < fBoxes.size(); ++i) {
            if (fBoxes[i].frame.Contains(point)) {
                fDragging = true;
                fDragBoxIndex = static_cast<int32>(i);
                fDragCurrentPoint = point;
                fDropTargetWorkspace = fBoxes[i].workspaceIndex;
                fDragOriginalFrame = fBoxes[i].windowFrame;
                fDragOriginalWorkspace = fBoxes[i].workspaceIndex;

                // Resolved once up front rather than by title on every move
                // -- see ResolveWindowByTitle's own comment. A failed
                // resolve just means this drag stays visual-only: no live
                // window movement, no workspace reassignment on drop.
                fDragWindowIndex = ResolveWindowByTitle(fBoxes[i].teamId, fBoxes[i].title, fDragAppMessenger);

                // Offset, in real screen pixels, between where the box was
                // actually grabbed and its own top-left -- keeps the window
                // moving relative to the cursor instead of snapping a corner
                // under it on the very first move.
                int ws = fBoxes[i].workspaceIndex;
                if (ws >= 0 && ws < static_cast<int32>(fMiniDesktopRects.size())) {
                    BPoint realGrabPoint = MiniPointToScreen(point, fMiniDesktopRects[ws], WholeDesktopFrame());
                    fDragGrabOffsetReal = realGrabPoint - fDragOriginalFrame.LeftTop();
                } else {
                    fDragGrabOffsetReal = BPoint(0.0f, 0.0f);
                }

                SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
                Invalidate();
                return;
            }
        }

        // Not on a box -- clicking empty mini-desktop space just switches to
        // that workspace. fMiniDesktopRects, not fCellRects -- see its own
        // comment in Draw() for why only the tightened rect counts.
        for (size_t ws = 0; ws < fMiniDesktopRects.size(); ++ws) {
            if (fMiniDesktopRects[ws].Contains(point)) {
                activate_workspace(static_cast<int32>(ws));
                if (Window()) Window()->PostMessage(B_QUIT_REQUESTED);
                return;
            }
        }
    }

    virtual void MouseMoved(BPoint point, uint32 transit, const BMessage* dragMessage) {
        if (!fDragging) return;

        // About 40 updates a second are plenty for a drag (the pointer reports far more, each one a message to the window's
        // program and a repaint that the compositor puts on the screen); MouseUp works from the point where the button is let go.
        const bigtime_t now = system_time();
        if (now - fLastDragUpdate < 25000) return;
        fLastDragUpdate = now;

        // (what was shown before, to repaint only what changes: the whole popup is a transparent window, and painting all of it at
        // every pointer move flickers on a composited desktop)
        const int32 previousTarget = fDropTargetWorkspace;
        BRect previousFrame(0, 0, -1, -1);
        int32 previousBoxWorkspace = -1;
        if (fDragBoxIndex >= 0 && fDragBoxIndex < static_cast<int32>(fBoxes.size())) {
            previousFrame = fBoxes[fDragBoxIndex].windowFrame;
            previousBoxWorkspace = fBoxes[fDragBoxIndex].workspaceIndex;
        }

        fDragCurrentPoint = point;
        fDropTargetWorkspace = -1;
        for (size_t ws = 0; ws < fMiniDesktopRects.size(); ++ws) {
            if (fMiniDesktopRects[ws].Contains(point)) {
                fDropTargetWorkspace = static_cast<int32>(ws);
                break;
            }
        }

        // Only actually move the real window (and this box's own drawn
        // position) while the cursor is over a valid mini desktop -- outside
        // that, there's no well-defined real-screen point to map to, so the
        // box just stays wherever it last was rather than extrapolating
        // somewhere arbitrary.
        if (fDropTargetWorkspace >= 0 && fDragBoxIndex >= 0 &&
                fDragBoxIndex < static_cast<int32>(fBoxes.size())) {
            BRect screenFrame = WholeDesktopFrame();
            BRect miniRect = fMiniDesktopRects[fDropTargetWorkspace];

            BPoint realPoint = MiniPointToScreen(point, miniRect, screenFrame);
            float newLeft = realPoint.x - fDragGrabOffsetReal.x;
            float newTop  = realPoint.y - fDragGrabOffsetReal.y;
            BRect newFrame(newLeft, newTop,
                newLeft + fDragOriginalFrame.Width(), newTop + fDragOriginalFrame.Height());
            newFrame = ClampToScreen(newFrame, fBoxes[fDragBoxIndex].tabHeight,
                fBoxes[fDragBoxIndex].borderSize, screenFrame);

            // Live-move the real window only while still inside its own
            // origin cell -- the window is still only a member of its
            // original workspace throughout the whole drag (see MouseUp's
            // own comment for why that reassignment is deferred), so as
            // long as the cursor is in a *different* cell, honestly
            // repositioning the real window would mean physically dragging
            // it across whichever workspace it's still actually on -- your
            // current desktop, if that happens to be it. Haiku's own
            // Workspaces app never hits this at all: it's a thin client
            // over app_server's own privileged, server-side window
            // dragging, not IPC scripting against another app's window, so
            // it has no equivalent trade-off to make. This is the closest
            // an ordinary app can get without that access: genuinely live
            // while repositioning in place, silent (no real move sent at
            // all) while only previewing a *different* workspace, with the
            // real move and the workspace reassignment applied together,
            // once, on drop.
            if (fDragWindowIndex >= 0 && fDropTargetWorkspace == fDragOriginalWorkspace) {
                SendWindowFrame(fDragAppMessenger, fDragWindowIndex, newFrame);
            }

            // Client-side prediction: trust the position we just commanded
            // rather than reading it back, so the box tracks the cursor
            // immediately instead of waiting on a round trip through the
            // target app's own message loop. Also temporarily reassigns
            // which cell this box draws in -- purely local bookkeeping for
            // where to draw it; the real window position/workspace are only
            // ever actually touched above (in place) or on MouseUp (across
            // cells).
            fBoxes[fDragBoxIndex].windowFrame = newFrame;
            fBoxes[fDragBoxIndex].workspaceIndex = fDropTargetWorkspace;
        }

        // Only the cells that changed are painted again: the one the box was in and the one it is in now (and the one that
        // was the drop target and the one that is). Nothing, when nothing changed.
        BRect dirty(0, 0, -1, -1);
        bool changed = (previousTarget != fDropTargetWorkspace);
        if (fDragBoxIndex >= 0 && fDragBoxIndex < static_cast<int32>(fBoxes.size())) {
            if (previousFrame != fBoxes[fDragBoxIndex].windowFrame
                    || previousBoxWorkspace != fBoxes[fDragBoxIndex].workspaceIndex)
                changed = true;
        }
        if (changed) {
            const int32 cells[3] = { previousTarget, fDropTargetWorkspace, previousBoxWorkspace };
            for (int i = 0; i < 3; ++i) {
                const int32 ws = cells[i];
                if (ws >= 0 && ws < static_cast<int32>(fCellRects.size())) {
                    if (dirty.IsValid()) dirty = dirty | fCellRects[ws];
                    else dirty = fCellRects[ws];
                }
            }
            if (fDragBoxIndex >= 0 && fDragBoxIndex < static_cast<int32>(fBoxes.size())) {
                const int32 ws = fBoxes[fDragBoxIndex].workspaceIndex;
                if (ws >= 0 && ws < static_cast<int32>(fCellRects.size())) {
                    if (dirty.IsValid()) dirty = dirty | fCellRects[ws];
                    else dirty = fCellRects[ws];
                }
            }
            if (dirty.IsValid()) Invalidate(dirty.InsetByCopy(-2.0f, -2.0f));
            else Invalidate();
        }
    }

    virtual void MouseUp(BPoint point) {
        if (!fDragging) return;
        fDragging = false;

        // (the last pointer moves may have been skipped, see MouseMoved: the cell is the one under the pointer now)
        fDropTargetWorkspace = -1;
        for (size_t ws = 0; ws < fMiniDesktopRects.size(); ++ws) {
            if (fMiniDesktopRects[ws].Contains(point)) {
                fDropTargetWorkspace = static_cast<int32>(ws);
                break;
            }
        }

        if (fDragBoxIndex >= 0 && fDragBoxIndex < static_cast<int32>(fBoxes.size())) {
            if (fDropTargetWorkspace >= 0) {
                // One final, authoritative position at the actual release
                // point -- MouseMoved's last update may not exactly coincide
                // with it.
                BRect screenFrame = WholeDesktopFrame();
                BRect miniRect = fMiniDesktopRects[fDropTargetWorkspace];
                BPoint realPoint = MiniPointToScreen(point, miniRect, screenFrame);
                float newLeft = realPoint.x - fDragGrabOffsetReal.x;
                float newTop  = realPoint.y - fDragGrabOffsetReal.y;
                BRect newFrame(newLeft, newTop,
                    newLeft + fDragOriginalFrame.Width(), newTop + fDragOriginalFrame.Height());
                newFrame = ClampToScreen(newFrame, fBoxes[fDragBoxIndex].tabHeight,
                    fBoxes[fDragBoxIndex].borderSize, screenFrame);

                // Position first, workspace reassignment last -- confirmed
                // correct in testing; a since-reverted attempt at reordering
                // these (on an untested theory that Haiku tracks a distinct
                // position per workspace) sent the window's final position
                // way off, so don't reorder this again without solid
                // evidence it's actually needed.
                if (fDragWindowIndex >= 0) {
                    SendWindowFrame(fDragAppMessenger, fDragWindowIndex, newFrame);
                }

                if (fDropTargetWorkspace != fDragOriginalWorkspace) {
                    MoveWindowToWorkspace(fBoxes[fDragBoxIndex].teamId, fBoxes[fDragBoxIndex].title,
                        fDropTargetWorkspace);
                }
            } else if (fDragWindowIndex >= 0) {
                // Released outside every cell -- rather than leaving the
                // real window wherever the last valid drag position put it,
                // put it back exactly where it started and leave its
                // workspace alone, same as if the drag had never happened.
                SendWindowFrame(fDragAppMessenger, fDragWindowIndex, fDragOriginalFrame);
            }
        }

        fDragBoxIndex = -1;
        fDropTargetWorkspace = -1;
        fDragWindowIndex = -1;
        RefreshWindowList();
        Invalidate();
    }

private:
    // windowFrame alone is just the window's *client* area -- the same
    // convention client_window_info and the "Frame" scripting property both
    // use, and what actually gets sent to reposition the real window (see
    // WindowBox::windowFrame's own comment). But the title bar is drawn
    // *above* that frame, and the border drawn *around* it, so the window's
    // true on-screen footprint is bigger than windowFrame reports. Drawing
    // the box at windowFrame alone understates that, which is exactly what
    // made the mini desktop's edges misleading: a box with visible room
    // above it could still mean the window's actual title bar has no room
    // left and would go off-screen. Confirmed against real client_window_info
    // values (tab_height/border_size genuinely non-zero, e.g. 24/5) rather
    // than assumed.
    static BRect DecoratedFrame(BRect clientFrame, float tabHeight, float borderSize) {
        return BRect(clientFrame.left - borderSize, clientFrame.top - tabHeight,
            clientFrame.right + borderSize, clientFrame.bottom + borderSize);
    }

    BRect DecoratedFrame(const WindowBox& box) const {
        return DecoratedFrame(box.windowFrame, box.tabHeight, box.borderSize);
    }

    // Shifts (never resizes) a candidate client frame by the minimum amount
    // needed to keep its *decorated* footprint -- title bar and border
    // included -- within screenFrame. Confirmed necessary from real
    // client_window_info data: the mini desktop inside a cell is a
    // letterboxed sub-rect (ComputeMiniDesktopRect), smaller than the cell
    // itself whenever the screen's own aspect ratio doesn't exactly match
    // the cell's, and MiniPointToScreen() has no reason to know that --
    // it's a plain affine mapping, so a cursor position in that leftover
    // cell padding (still comfortably "inside the cell" to the user) maps
    // to a real point *outside* the actual screen, extrapolated straight
    // through the valid range. Without this, a drag that looks like it
    // lines up with a mini desktop's own edge can still send the real
    // window well past the real screen's edge -- confirmed exactly this way
    // (window ending up at y=-43, decorated y=-67, against a screen
    // starting at y=0) before this clamp existed.
    BRect ClampToScreen(BRect candidateClientFrame, float tabHeight, float borderSize,
            BRect screenFrame) const {
        BRect decorated = DecoratedFrame(candidateClientFrame, tabHeight, borderSize);
        float dx = 0.0f, dy = 0.0f;
        if (decorated.left < screenFrame.left) {
            dx = screenFrame.left - decorated.left;
        } else if (decorated.right > screenFrame.right) {
            dx = screenFrame.right - decorated.right;
        }
        if (decorated.top < screenFrame.top) {
            dy = screenFrame.top - decorated.top;
        } else if (decorated.bottom > screenFrame.bottom) {
            dy = screenFrame.bottom - decorated.bottom;
        }
        candidateClientFrame.OffsetBy(dx, dy);
        return candidateClientFrame;
    }

    // Uniform, aspect-preserving scale + centered inset placement of the
    // mini desktop drawn inside one grid cell -- the same scale-to-fit-then-
    // center approach ThumbnailPreviewView::Draw() already uses for a single
    // window's own capture, just applied to the whole screen here so real
    // window positions map back onto it without distortion.
    BRect ComputeMiniDesktopRect(BRect cellRect, BRect screenFrame) const {
        float inset = 4.0f;
        BRect inner = cellRect.InsetByCopy(inset, inset);
        if (screenFrame.Width() <= 0.0f || screenFrame.Height() <= 0.0f) return inner;
        float scale = std::min(inner.Width() / screenFrame.Width(), inner.Height() / screenFrame.Height());
        float miniW = screenFrame.Width() * scale;
        float miniH = screenFrame.Height() * scale;
        float left = inner.left + (inner.Width() - miniW) / 2.0f;
        float top  = inner.top  + (inner.Height() - miniH) / 2.0f;
        return BRect(left, top, left + miniW, top + miniH);
    }

    // Real screen-space window frame -> its scaled rect inside a cell's mini
    // desktop.
    BRect ScreenFrameToMini(BRect windowFrame, BRect miniRect, BRect screenFrame) const {
        if (screenFrame.Width() <= 0.0f || screenFrame.Height() <= 0.0f) return BRect();
        float scaleX = miniRect.Width() / screenFrame.Width();
        float scaleY = miniRect.Height() / screenFrame.Height();
        float left   = miniRect.left + (windowFrame.left   - screenFrame.left) * scaleX;
        float top    = miniRect.top  + (windowFrame.top    - screenFrame.top)  * scaleY;
        float right  = miniRect.left + (windowFrame.right  - screenFrame.left) * scaleX;
        float bottom = miniRect.top  + (windowFrame.bottom - screenFrame.top)  * scaleY;
        return BRect(left, top, right, bottom);
    }

    // The inverse -- a point inside a cell's mini desktop -> the real screen
    // point it represents. This relationship is what makes dragging inside a
    // cell move the actual window to the matching real position, the same
    // way Haiku's own Workspaces app behaves.
    BPoint MiniPointToScreen(BPoint miniPoint, BRect miniRect, BRect screenFrame) const {
        if (miniRect.Width() <= 0.0f || miniRect.Height() <= 0.0f) {
            return BPoint(screenFrame.left, screenFrame.top);
        }
        float scaleX = miniRect.Width() / screenFrame.Width();
        float scaleY = miniRect.Height() / screenFrame.Height();
        float x = screenFrame.left + (miniPoint.x - miniRect.left) / scaleX;
        float y = screenFrame.top  + (miniPoint.y - miniRect.top)  / scaleY;
        return BPoint(x, y);
    }

    // Resolves a window's scripting index within its own team by matching
    // Title -- the same lookup MoveWindowToWorkspace() used to do inline,
    // pulled out here so a drag can resolve it once at MouseDown and reuse
    // the same index for every live move, instead of re-matching titles on
    // every single MouseMoved.
    int32 ResolveWindowByTitle(team_id teamId, const BString& title, BMessenger& outMessenger) {
        outMessenger = BMessenger(NULL, teamId);
        if (!outMessenger.IsValid()) return -1;

        BMessage countRequest(B_COUNT_PROPERTIES);
        countRequest.AddSpecifier("Window");
        BMessage countReply;
        if (outMessenger.SendMessage(&countRequest, &countReply) != B_OK) return -1;

        int32 totalWindows = 0;
        if (countReply.FindInt32("result", &totalWindows) != B_OK) return -1;

        for (int32 idx = 0; idx < totalWindows; ++idx) {
            BMessage titleRequest(B_GET_PROPERTY);
            titleRequest.AddSpecifier("Title");
            titleRequest.AddSpecifier("Window", idx);

            BMessage titleReply;
            if (outMessenger.SendMessage(&titleRequest, &titleReply) != B_OK) continue;

            const char* windowTitle = nullptr;
            if (titleReply.FindString("result", &windowTitle) == B_OK && windowTitle != nullptr
                    && title == windowTitle) {
                return idx;
            }
        }
        return -1;
    }

    // Repositions an already-resolved window in place via Haiku's public
    // window scripting suite -- the same "Frame" property `hey` and other
    // scripting clients use to move a window, set through the identical
    // "Window"-by-index specifier chain this file already uses for
    // "Workspaces" and "Title" below. Fire-and-forget (no reply requested),
    // so a drag's per-move updates never block this view waiting on the
    // target app's own message loop.
    void SendWindowFrame(BMessenger& messenger, int32 windowIndex, BRect newFrame) {
        BMessage setFrameMsg(B_SET_PROPERTY);
        setFrameMsg.AddSpecifier("Frame");
        setFrameMsg.AddSpecifier("Window", windowIndex);
        setFrameMsg.AddRect("data", newFrame);
        messenger.SendMessage(&setFrameMsg);
    }

    // Moves a window to a different workspace via Haiku's public scripting
    // suite (the same "Window"-by-index specifier this codebase already uses
    // to close a specific Tracker window), rather than any private app_server
    // protocol message -- safer, since a bad index here just fails the
    // request instead of risking a malformed low-level message.
    void MoveWindowToWorkspace(team_id teamId, const BString& title, int32 destWorkspace) {
        BMessenger appMessenger;
        int32 idx = ResolveWindowByTitle(teamId, title, appMessenger);
        if (idx < 0) return;

        BMessage setWorkspaceMsg(B_SET_PROPERTY);
        setWorkspaceMsg.AddSpecifier("Workspaces");
        setWorkspaceMsg.AddSpecifier("Window", idx);
        setWorkspaceMsg.AddInt32("data", 1 << destWorkspace);
        appMessenger.SendMessage(&setWorkspaceMsg);
    }
};

class WorkspacePreviewWindow : public BWindow {
private:
    BMessageRunner* fHoverTicker;
    bool fMouseHasEntered;
    WorkspacePreviewView* fView;

public:
    WorkspacePreviewWindow(BPoint anchorScreenPoint)
        : BWindow(BRect(0, 0, 100, 100), "Workspace Preview",
                  B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
                  B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_CLOSE_ON_ESCAPE | (gNavRoundedEdges ? hdTransparentPopupFlag() : 0u)),
          fHoverTicker(nullptr), fMouseHasEntered(false), fView(nullptr) {

        int32 wsCount = static_cast<int32>(count_workspaces());
        if (wsCount < 1) wsCount = 1;
        int gridCols = static_cast<int>(std::ceil(std::sqrt(static_cast<float>(wsCount))));
        if (gridCols < 1) gridCols = 1;
        int gridRows = static_cast<int>(std::ceil(static_cast<float>(wsCount) / gridCols));
        if (gridRows < 1) gridRows = 1;

        BRect screenFrame = WholeDesktopFrame();

        // Each cell's own aspect ratio matches the real screen's, not a
        // fixed 220x140 -- ComputeMiniDesktopRect() (WorkspacePreviewView's
        // own) fits the screen into a cell by scale-to-fit-then-center, and
        // any mismatch between the cell's shape and the screen's leaves a
        // visible letterbox gap on two sides. Matching them here means
        // there's essentially nothing left to letterbox: the mini desktop
        // fills its cell edge to edge instead of floating in a black
        // border, without changing the underlying screen mapping at all.
        // (as wide as the monitors it shows: a cell for two monitors side by side is twice as wide)
        const float monitors = std::max(1.0f, std::min(3.0f, screenFrame.Width() / std::max(1.0f, PrimaryFrame().Width())));
        float cellW = 220.0f * monitors, gap = 10.0f;
        float cellH = (screenFrame.Width() > 0.0f)
            ? cellW * (screenFrame.Height() / screenFrame.Width()) : 140.0f;
        float panelWidth  = gridCols * cellW + gap * (gridCols + 1);
        float panelHeight = gridRows * cellH + gap * (gridRows + 1);

        const BRect place = PrimaryFrame();
        float targetX = anchorScreenPoint.x - (panelWidth / 2.0f);
        if (targetX < place.left + 10.0f) targetX = place.left + 10.0f;
        if (targetX + panelWidth > place.right - 10.0f) targetX = place.right - 10.0f - panelWidth;

        // Bottom dock: open upward above the widget. Top dock: open downward below it.
        float targetY;
        if (gDockLocation == kDockLocationTop) {
            targetY = anchorScreenPoint.y + 20.0f;
        } else {
            targetY = anchorScreenPoint.y - panelHeight - 20.0f;
        }
        if (targetY < 10.0f) targetY = 10.0f;
        if (targetY + panelHeight > place.bottom - 10.0f) targetY = place.bottom - 10.0f - panelHeight;

        MoveTo(targetX, targetY);
        ResizeTo(panelWidth, panelHeight);

        fView = new WorkspacePreviewView(Bounds());
        AddChild(fView);
        // (the picture of the screen behind it, for the round corners: taken now, before the popup is shown)
        if (gNavRoundedEdges && !gCompositor) fView->SetBackdrop(CaptureScreenBehind(Frame()));

        BMessage tickMessage('tick');
        fHoverTicker = new BMessageRunner(BMessenger(this), &tickMessage, 100000);
    }

    virtual ~WorkspacePreviewWindow() {
        delete fHoverTicker;
        gActiveWorkspacePreview = nullptr;
    }

    virtual void MessageReceived(BMessage* message) {
        switch (message->what) {
            case 'tick': {
                if (IsHidden()) return;
                if (fView != nullptr && fView->IsDragging()) return; // don't auto-close mid-drag

                BPoint screenMousePos;
                uint32 buttons;
                if (ChildAt(0)) {
                    ChildAt(0)->GetMouse(&screenMousePos, &buttons, false);
                    ChildAt(0)->ConvertToScreen(&screenMousePos);

                    bool isInsideFrame = Frame().Contains(screenMousePos);
                    if (!fMouseHasEntered && isInsideFrame) {
                        fMouseHasEntered = true;
                    }
                    if (!isInsideFrame && fMouseHasEntered) {
                        PostMessage(B_QUIT_REQUESTED);
                    }
                }
                break;
            }
            default:
                BWindow::MessageReceived(message);
                break;
        }
    }
};








// Follows the wallpaper of the workspace shown: when another one is there, takes the selector's colour from it, and makes
// the picture for the dock's panel (each while its setting is on).
static int32 WallpaperColorThread(void*) {
    BString seen;
    for (;; snooze(500000)) {
        const bool selector = gNavFollowWallpaper || gDrawerFollowWallpaper || TaskbarThemeHas(kThemeSelectorPlain);
        const bool panel = gDockFollowWallpaper || TaskbarThemeHas(kThemeBarPlain);
        if (!selector && !panel) {
            seen = "";
            continue;
        }
        const int done = ShellFollowWallpaper(selector, panel, seen);
        if ((done & kWallpaperBackdropMade) != 0) {
            SDL_Event event;     // (the dock is to be drawn again)
            SDL_zero(event);
            event.type = SDL_EVENT_WALLPAPER_CHANGED;
            event.user.code = 7;
            SDL_PushEvent(&event);
        }
        if ((done & kWallpaperAccentChanged) != 0) {
            SaveConfiguration();       // (SnakeTracker reads the colour there)
            gConfigViewMessenger.SendMessage(MSG_SELECTOR_COLOR_UPDATED);
        }
    }
    return 0;
}

// =========================================================================
// THE HAIKU DESKTOP DRAW ENGINE RENDERING INTERFACE CLASS
// =========================================================================
// ---------------------------------------------------------------------------------------------------------
// The dock's native window on a composited desktop. It shows the picture the engine draws offscreen, and hands the
// pointer to the existing SDL event handling (the hidden SDL window gets none).
// ---------------------------------------------------------------------------------------------------------
static volatile int32 gCompMouseX = 0, gCompMouseY = 0;
static volatile uint32 gCompButtons = 0;      // SDL_BUTTON_LMASK / MMASK / RMASK

static uint32 HdSdlButtonMask(uint32 haikuButtons) {
    uint32 mask = 0;
    if (haikuButtons & B_PRIMARY_MOUSE_BUTTON) mask |= SDL_BUTTON_LMASK;
    if (haikuButtons & B_SECONDARY_MOUSE_BUTTON) mask |= SDL_BUTTON_RMASK;
    if (haikuButtons & B_TERTIARY_MOUSE_BUTTON) mask |= SDL_BUTTON_MMASK;
    return mask;
}

static void HdPushMouseMotion(int x, int y) {
    SDL_Event e; SDL_zero(e);
    e.type = SDL_MOUSEMOTION; e.motion.x = x; e.motion.y = y; e.motion.state = gCompButtons;
    SDL_PushEvent(&e);
}

static void HdPushMouseButton(bool down, uint32 sdlMask, int x, int y) {
    SDL_Event e; SDL_zero(e);
    e.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
    e.button.button = (sdlMask == SDL_BUTTON_LMASK) ? SDL_BUTTON_LEFT : (sdlMask == SDL_BUTTON_RMASK) ? SDL_BUTTON_RIGHT : SDL_BUTTON_MIDDLE;
    e.button.state = down ? SDL_PRESSED : SDL_RELEASED; e.button.x = x; e.button.y = y; e.button.clicks = 1;
    SDL_PushEvent(&e);
}

class DockBitmapView : public BView {
public:
    DockBitmapView(BRect frame) : BView(frame, "hdesktop_dock_view", B_FOLLOW_ALL, B_WILL_DRAW), fBitmap(nullptr) {
        SetViewColor(B_TRANSPARENT_COLOR);
    }
    ~DockBitmapView() { delete fBitmap; }

    // bgra: width * height pixels, top row first, NOT premultiplied (what the compositor expects). Call with the window locked.
    void SetPixels(int width, int height, const uint8* bgra) {
        if (fBitmap == nullptr || fBitmap->Bounds().IntegerWidth() + 1 != width || fBitmap->Bounds().IntegerHeight() + 1 != height) {
            delete fBitmap;
            fBitmap = new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGBA32);
        }
        if (fBitmap == nullptr || !fBitmap->IsValid()) return;
        const int32 bpr = fBitmap->BytesPerRow();
        uint8* dst = static_cast<uint8*>(fBitmap->Bits());
        for (int y = 0; y < height; ++y)
            memcpy(dst + (size_t)y * bpr, bgra + (size_t)y * width * 4, (size_t)width * 4);
        // Drawn straight away, not by asking for an update: app_server clears a see-through window's area before an update,
        // and the compositor can show it cleared, which was the whole dock blinking (while the pointer moved over it fast
        // and its popups came and went, most of all). One drawing replaces the whole picture.
        if (Window() != nullptr && !Window()->IsHidden()) {
            Draw(Bounds());
            Sync();     // (the bitmap is written again for the next frame: app_server has to have read this one)
        } else {
            Invalidate();
        }
    }

    void Draw(BRect) override {
        if (fBitmap == nullptr) return;
        SetDrawingMode(B_OP_COPY);
        DrawBitmap(fBitmap, BPoint(0, 0));
    }

    void MouseMoved(BPoint where, uint32, const BMessage*) override {
        gCompMouseX = (int32)where.x; gCompMouseY = (int32)where.y;
        HdPushMouseMotion((int)where.x, (int)where.y);
    }

    void MouseDown(BPoint where) override {
        int32 buttons = 0;
        if (Window() != nullptr && Window()->CurrentMessage() != nullptr) Window()->CurrentMessage()->FindInt32("buttons", &buttons);
        const uint32 now = HdSdlButtonMask((uint32)buttons);
        uint32 added = now & ~gCompButtons;
        gCompMouseX = (int32)where.x; gCompMouseY = (int32)where.y;
        // A press with nothing new in it is one whose release was never seen: after a window is brought to the front or
        // restored the release goes elsewhere for a while. The dock took its next click for a held button and let it
        // go by, which was the wait. A MouseDown is always a press: the missed release is made up for.
        if (added == 0) {
            for (uint32 bit : { (uint32)SDL_BUTTON_LMASK, (uint32)SDL_BUTTON_MMASK, (uint32)SDL_BUTTON_RMASK })
                if (gCompButtons & bit) HdPushMouseButton(false, bit, (int)where.x, (int)where.y);
            added = now;
        }
        gCompButtons = now;
        for (uint32 bit : { (uint32)SDL_BUTTON_LMASK, (uint32)SDL_BUTTON_MMASK, (uint32)SDL_BUTTON_RMASK })
            if (added & bit) HdPushMouseButton(true, bit, (int)where.x, (int)where.y);
    }

    void MouseUp(BPoint where) override {
        BPoint at; uint32 buttons = 0;
        GetMouse(&at, &buttons, false);
        const uint32 now = HdSdlButtonMask(buttons);
        const uint32 removed = gCompButtons & ~now;
        gCompMouseX = (int32)where.x; gCompMouseY = (int32)where.y;
        gCompButtons = now;
        for (uint32 bit : { (uint32)SDL_BUTTON_LMASK, (uint32)SDL_BUTTON_MMASK, (uint32)SDL_BUTTON_RMASK })
            if (removed & bit) HdPushMouseButton(false, bit, (int)where.x, (int)where.y);
    }

    void MessageReceived(BMessage* message) override {
        if (message->what == B_MOUSE_WHEEL_CHANGED) {
            float dy = 0;
            if (message->FindFloat("be:wheel_delta_y", &dy) == B_OK && dy != 0) {
                SDL_Event e; SDL_zero(e);
                e.type = SDL_MOUSEWHEEL; e.wheel.y = (dy < 0) ? 1 : -1;     // SDL: positive is away from the user, Haiku: negative
                SDL_PushEvent(&e);
            }
            return;
        }
        BView::MessageReceived(message);
    }

private:
    BBitmap* fBitmap;
};

class DockNativeWindow : public BWindow {
public:
    DockNativeWindow(BRect frame)
        : BWindow(frame, "hdesktop dock", B_NO_BORDER_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,
                  B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_CLOSABLE | B_NOT_MINIMIZABLE | B_AVOID_FRONT | B_AVOID_FOCUS
                  | (gCompositor ? (uint32)B_TRANSPARENT_WINDOW : 0u)
#ifdef HD_VITRUVIAN
                  // app_server brings a window to the front when it is clicked, unless it takes its first click. The dock's
                  // window is a whole strip of the screen, most of it a picture of the wallpaper: raised, it cut off the
                  // program windows reaching into that strip. (Haiku sends it back again on the focus it gains there, which
                  // nothing reports here.)
                  | B_WILL_ACCEPT_FIRST_CLICK
#endif
                  , B_ALL_WORKSPACES) {
        fView = new DockBitmapView(Bounds());
        AddChild(fView);
    }
    bool QuitRequested() override { return false; }
    DockBitmapView* DockView() { return fView; }
private:
    DockBitmapView* fView;
};

static DockNativeWindow* gDockNativeWindow = nullptr;

#ifdef HD_VITRUVIAN
// SDL's offscreen driver cannot sleep until an event comes: it looks every millisecond. A semaphore that every pushed event
// releases does the sleeping instead.
static sem_id gEventArrived = -1;

static int EventArrived(void*, SDL_Event* event) {
    if (event->type != SDL_POLLSENTINEL)    // (SDL pushes one of its own at every look)
        release_sem_etc(gEventArrived, 1, B_DO_NOT_RESCHEDULE);
    return 1;
}

static int HdWaitEvent(SDL_Event* event, int milliseconds) {
    if (gEventArrived < 0) {
        gEventArrived = create_sem(0, "hdesktop events");
        SDL_AddEventWatch(EventArrived, nullptr);
    }
    if (SDL_PollEvent(event)) return 1;
    acquire_sem_etc(gEventArrived, 1, B_RELATIVE_TIMEOUT, milliseconds * 1000LL);
    while (acquire_sem_etc(gEventArrived, 1, B_RELATIVE_TIMEOUT, 0) == B_OK) {}
    return SDL_PollEvent(event);
}
#else
#define HdWaitEvent SDL_WaitEventTimeout
#endif

#ifdef HD_VITRUVIAN
class VitruvianApplication : public BApplication {
public:
    VitruvianApplication() : BApplication("application/x-vnd.hdesktop") {}
    bool QuitRequested() override {
        SDL_Event e; SDL_zero(e);
        e.type = SDL_QUIT;
        SDL_PushEvent(&e);
        return false;     // the main loop ends the program
    }
};

static int32 VitruvianApplicationThread(void* ready) {
    BApplication* app = new VitruvianApplication();
    release_sem((sem_id)(addr_t)ready);
    app->Run();
    return 0;
}

static bool StartVitruvianApplication() {
    const sem_id ready = create_sem(0, "hdesktop application ready");
    const thread_id thread = spawn_thread(VitruvianApplicationThread, "hdesktop application", B_NORMAL_PRIORITY,
        (void*)(addr_t)ready);
    if (ready < 0 || thread < 0 || resume_thread(thread) != B_OK || acquire_sem(ready) != B_OK) return false;
    delete_sem(ready);
    return be_app != nullptr;
}
#endif

// The view's menu has "Remove replicant", which in the Deskbar takes the item out of its tray ('tgDb' is its message; it
// would take out the Deskbar's own). Here it goes back to hdesktop's switcher, as removing it from this tray.
static filter_result SystemWorkspacesRemoveFilter(BMessage*, BHandler**, BMessageFilter*) {
    gWorkspaceStyle = kWorkspaceStyleOwn;
    SaveConfiguration();
    return B_SKIP_MESSAGE;
}


// Without a compositor, app_server paints what a window newly shows in the views' colours, white by default, until the
// window draws there. For the dock's window and those over it, which move and change their size as the dock zooms, that was
// a white edge flickering round the tray items: their views are told not to be painted over (what was there stays until
// drawn). Views with a colour of their own below the top one keep it.
static void LeaveUnerased(BWindow* window, bool wholeTree) {
    if (window == nullptr) return;
    std::vector<BView*> views;
    BView* top = window->FindView("fTopView");
    if (top != nullptr) views.push_back(top);
    for (int32 i = 0; wholeTree && i < window->CountChildren(); ++i) views.push_back(window->ChildAt(i));
    for (size_t i = 0; i < views.size(); ++i) {
        views[i]->SetViewColor(B_TRANSPARENT_COLOR);
        for (int32 k = 0; wholeTree && views[i] != top && k < views[i]->CountChildren(); ++k)
            views.push_back(views[i]->ChildAt(k));
    }
}

// A window of hdesktop's that holds such a view over its place in the dock's tray.
class HostedTrayWindow : public BWindow {
public:
    HostedTrayWindow(BRect frame, const char* title)
        : BWindow(frame, title, B_NO_BORDER_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,
                  B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_CLOSABLE | B_NOT_MINIMIZABLE | B_NOT_MOVABLE | B_AVOID_FRONT
                  | B_AVOID_FOCUS | B_WILL_ACCEPT_FIRST_CLICK, B_ALL_WORKSPACES) {}
    bool QuitRequested() override { return false; }
};

static HostedTrayWindow* gWorkspacesWindow = nullptr;
static HostedTrayWindow* gProcessControllerWindow = nullptr;
static bool gHostedTrayReorder = false;   // set when something may have put the dock's window in front of them

// =========================================================================
// THE DOCK AND THE DESKBAR, KEPT OUT OF THE TRAY'S WORKSPACE SWITCHER

// Keeps the patches as the dock and the windows are now: a few times a second, and at once when the dock's window changes.
static bool ThemeTaskbarThere();      // (qnx_theme.h: its thread looks after the switcher it carries)

static void UpdateWorkspacesPatches(BWindow* dock) {
    static bigtime_t last = 0;
    if (gWorkspacesWindow == nullptr || dock == nullptr || ThemeTaskbarThere()) return;
    BRect dockFrame;
    if (!dock->Lock()) return;
    if (!dock->IsHidden()) dockFrame = dock->Frame();
    dock->Unlock();
    if (dockFrame == gWorkspaceDockFrame && system_time() - last < 100000) return;
    last = system_time();
    // (asked with the switcher's window unlocked: app_server is asked about every window)
    ReadWorkspaceContents(dockFrame);
    if (!gWorkspacesWindow->Lock()) return;
    BView* switcher = gWorkspacesWindow->ChildAt(0);
    if (switcher != nullptr && !gWorkspacesWindow->IsHidden())
        ApplyWorkspacePatches(switcher, switcher->Bounds().OffsetToCopy(B_ORIGIN));
    gWorkspacesWindow->Unlock();
}

// Puts such a window over "place" (screen coordinates), or hides it (an invalid place), at the dock window's level. True
// when it came to the screen or changed its level: the windows then have to be put in order.
static uint32 gDockMouseButtons = 0;   // the mouse buttons held down now, wherever the pointer is (the main loop sets it)

static bool PlaceHostedTrayWindow(HostedTrayWindow*& window, bool workspaces, BRect place, window_feel feel) {
    if (!place.IsValid()) {
        if (window != nullptr && window->Lock()) {
            if (!window->IsHidden()) window->Hide();
            window->Unlock();
        }
        return false;
    }
    bool changed = false;
    // With a compositor (without one it is drawn whole as it is), once the switcher's size has come to rest it gets a new
    // window, which draws all of it. app_server draws only a newly
    // uncovered edge of a workspaces view at a new size (nothing when it shrinks), which left the grid and the workspaces of
    // earlier sizes across it, and asking the view or the window to draw again did not make it whole.
    static bigtime_t resized = 0;   // when the switcher last got another size (0: its window is drawn whole)
    HostedTrayWindow* outgrown = nullptr;
    // (never while a mouse button is held: a window being dragged from workspace to workspace in the switcher would be let
    // go, the view that is dragging it gone with the old window)
    if (workspaces && resized != 0 && gDockMouseButtons != 0) resized = system_time();
    if (gCompositor && workspaces && window != nullptr && resized != 0 && system_time() - resized > 150000) {
        resized = 0;
        outgrown = window;
        window = nullptr;
    }
    if (window == nullptr) {
        const BRect bounds = place.OffsetToCopy(B_ORIGIN);
        BView* view = workspaces ? MakeSystemWorkspacesView(bounds) : MakeProcessControllerView(bounds);
        if (view == nullptr) {
            gProcessControllerMissing = true;
            return false;
        }
        window = new HostedTrayWindow(place, workspaces ? "hdesktop workspaces" : "hdesktop processcontroller");
        if (workspaces) window->AddCommonFilter(new BMessageFilter('tgDb', SystemWorkspacesRemoveFilter));
        window->AddChild(view);
        if (!gCompositor) LeaveUnerased(window, false);
        if (workspaces) ApplyWorkspacePatches(view, bounds);
        if (outgrown != nullptr) {
            // (the new one in the old one's place in the stack of windows, over it, before the old one goes)
            if (outgrown->Lock()) {
                window->SetFeel(outgrown->Feel());
                outgrown->Unlock();
            }
        }
        window->Show();
        changed = true;
    }
    if (outgrown != nullptr && outgrown->Lock()) outgrown->Quit();
    if (!window->Lock()) return false;
    if (workspaces && (window->Frame().Width() != place.Width() || window->Frame().Height() != place.Height()))
        resized = system_time();
    if (window->Frame() != place) {
        // (all at once, the patches in their new places before the window has its new size: else the dock's strip shows
        // for a moment while the switcher grows or shrinks)
        window->DisableUpdates();
        if (workspaces) ApplyWorkspacePatches(window->ChildAt(0), place.OffsetToCopy(B_ORIGIN));
        window->MoveTo(place.LeftTop());
        window->ResizeTo(place.Width(), place.Height());
        window->EnableUpdates();
    }
    if (window->IsHidden()) { window->Show(); changed = true; }
    if (window->Feel() != feel) {
        window->SetFeel(feel);
        if (feel == B_NORMAL_WINDOW_FEEL) window->SendBehind(nullptr);
        changed = true;
    }
    window->Unlock();
    return changed;
}

// =========================================================================
// MAXIMIZED WINDOWS STOP AT THE DOCK
// =========================================================================
// A maximized window stops at the Deskbar because the program asks where the Deskbar is; there is nothing it asks about the
// dock. So hDesktop looks at the windows, and one that has just been made as tall as the screen, over the dock, is given a
// height that ends at the dock (through the window's own scripting). Zoomed once more, which would take it to the full
// height again, it goes back to the size it had before, as it would have.
struct ClearedWindow {
    BRect seen;        // as last looked at
    BRect normal;      // as it was before it was last maximized
    BRect full;        // the maximized frame that was shortened ...
    BRect cleared;     // ... and what it was given instead
    bigtime_t changed = 0;   // when it got the frame last seen
    bool settled = false;    // it has held that frame, and it is noted
};

struct ClearRequest {
    team_id team;
    BRect from, to;
};

#ifdef HD_VITRUVIAN
// An X program's windows (Firefox) are not there to the scripting asked for below: its team has none. The X server takes
// a new size from any of its clients, so the window is found by its place and given it there. (libX11 is loaded when first
// needed: nothing else here wants it.)
struct XWindowPlace {      // the first fields of Xlib's XWindowAttributes, and room for the rest of them
    int x, y, width, height, border_width, depth;
    void* visual;
    unsigned long root;
    int window_class, bit_gravity, win_gravity, backing_store;
    unsigned long backing_planes, backing_pixel;
    int save_under;
    unsigned long colormap;
    int map_installed, map_state;
    char rest[64];
};

static int IgnoreXError(void*, void*) { return 0; }

static void ResizeXWindow(team_id team, BRect from, BRect to) {
    static void* x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (x11 == nullptr) return;
    auto open = reinterpret_cast<void* (*)(const char*)>(dlsym(x11, "XOpenDisplay"));
    auto close = reinterpret_cast<int (*)(void*)>(dlsym(x11, "XCloseDisplay"));
    auto root = reinterpret_cast<unsigned long (*)(void*)>(dlsym(x11, "XDefaultRootWindow"));
    auto tree = reinterpret_cast<int (*)(void*, unsigned long, unsigned long*, unsigned long*, unsigned long**, unsigned*)>(
        dlsym(x11, "XQueryTree"));
    auto attributes = reinterpret_cast<int (*)(void*, unsigned long, XWindowPlace*)>(dlsym(x11, "XGetWindowAttributes"));
    auto atom = reinterpret_cast<unsigned long (*)(void*, const char*, int)>(dlsym(x11, "XInternAtom"));
    auto property = reinterpret_cast<int (*)(void*, unsigned long, unsigned long, long, long, int, unsigned long,
        unsigned long*, int*, unsigned long*, unsigned long*, unsigned char**)>(dlsym(x11, "XGetWindowProperty"));
    auto moveResize = reinterpret_cast<int (*)(void*, unsigned long, int, int, unsigned, unsigned)>(
        dlsym(x11, "XMoveResizeWindow"));
    auto resize = reinterpret_cast<int (*)(void*, unsigned long, unsigned, unsigned)>(dlsym(x11, "XResizeWindow"));
    auto sync = reinterpret_cast<int (*)(void*, int)>(dlsym(x11, "XSync"));
    auto release = reinterpret_cast<int (*)(void*)>(dlsym(x11, "XFree"));
    typedef int (*ErrorHandler)(void*, void*);
    auto onError = reinterpret_cast<ErrorHandler (*)(ErrorHandler)>(dlsym(x11, "XSetErrorHandler"));
    if (!open || !close || !root || !tree || !attributes || !atom || !property || !moveResize || !resize || !sync
        || !release || !onError)
        return;
    void* display = open(nullptr);
    if (display == nullptr) return;
    // (a window may be gone by the time it is asked about, and Xlib's own handler ends the program on that)
    const ErrorHandler before = onError(IgnoreXError);
    unsigned long rootReturn = 0, parent = 0, *children = nullptr;
    unsigned count = 0;
    if (tree(display, root(display), &rootReturn, &parent, &children, &count) != 0 && children != nullptr) {
        const unsigned long pidAtom = atom(display, "_NET_WM_PID", 0);
        for (unsigned i = count; i-- > 0;) {      // the frontmost first
            XWindowPlace place;
            if (attributes(display, children[i], &place) == 0 || place.map_state != 2 /* viewable */) continue;
            if (std::abs(place.x - (int)from.left) > 1 || std::abs(place.y - (int)from.top) > 1
                || std::abs(place.width - (from.IntegerWidth() + 1)) > 1
                || std::abs(place.height - (from.IntegerHeight() + 1)) > 1)
                continue;
            // (a window that tells its program has to be the right one)
            unsigned long type = 0, items = 0, left = 0;
            int format = 0;
            unsigned char* value = nullptr;
            if (property(display, children[i], pidAtom, 0, 1, 0, 6 /* XA_CARDINAL */, &type, &format, &items, &left,
                    &value) == 0 && value != nullptr) {
                const bool other = items == 1 && format == 32 && (team_id)*reinterpret_cast<unsigned long*>(value) != team;
                release(value);
                if (other) continue;
            }
            const unsigned width = to.IntegerWidth() + 1, height = to.IntegerHeight() + 1;
            if (to.LeftTop() == from.LeftTop()) resize(display, children[i], width, height);
            else moveResize(display, children[i], (int)to.left, (int)to.top, width, height);
            break;
        }
        release(children);
    }
    sync(display, 0);
    onError(before);
    close(display);
}
#endif

static int32 ClearWindowThread(void* data) {
    ClearRequest* request = static_cast<ClearRequest*>(data);
    BMessenger program(nullptr, request->team);
    BMessage count(B_COUNT_PROPERTIES), counted;
    count.AddSpecifier("Window");
    int32 windows = 0;
    if (program.SendMessage(&count, &counted, 1000000, 1000000) == B_OK && counted.FindInt32("result", &windows) == B_OK) {
        for (int32 i = 0; i < windows; ++i) {
            BMessage ask(B_GET_PROPERTY), answer;
            ask.AddSpecifier("Frame");
            ask.AddSpecifier("Window", i);
            BRect frame;
            if (program.SendMessage(&ask, &answer, 500000, 500000) != B_OK || answer.FindRect("result", &frame) != B_OK)
                continue;
            if (fabsf(frame.left - request->from.left) > 1.0f || fabsf(frame.top - request->from.top) > 1.0f
                || fabsf(frame.right - request->from.right) > 1.0f || fabsf(frame.bottom - request->from.bottom) > 1.0f)
                continue;
            BMessage set(B_SET_PROPERTY), done;
            set.AddSpecifier("Frame");
            set.AddSpecifier("Window", i);
            set.AddRect("data", request->to);
            program.SendMessage(&set, &done, 500000, 500000);
            break;
        }
    }
#ifdef HD_VITRUVIAN
    if (windows == 0) ResizeXWindow(request->team, request->from, request->to);
#endif
    delete request;
    return 0;
}

// The part of the screen hDesktop's own bars leave free for a maximized window: all of it, but for a theme's taskbar (and
// the QNX themes' shelf), or the dock while maximized windows are to stop at it.
static BRect FreeScreenArea() {
    BRect area = PrimaryFrame();
    if (IsQnxTheme(gTheme)) {
        area.bottom -= kQnxBarHeight;
        area.right -= kQnxShelfWidth;
    } else if (IsXpTheme(gTheme) || IsElevenTheme(gTheme)) {
        area.bottom -= IsXpTheme(gTheme) ? kXpBarHeight : kElevenBarHeight;
    } else if (gKeepMaximizedClear && !autoHideEnabled) {
        const float taken = std::ceil(15.0f + fIconSizeSetting + 20.0f + 4.0f);
        if (gDockLocation == kDockLocationTop) area.top += taken;
        else area.bottom -= taken;
    }
    return area;
}

// Another program asks for that part ('hdwa', answered with its "area"): Wine does, before it maximizes a Windows program's
// window, which cannot be made smaller from outside afterwards.
static filter_result FreeScreenAreaFilter(BMessage* message, BHandler**, BMessageFilter*) {
    BMessage reply(B_REPLY);
    reply.AddRect("area", FreeScreenArea());
    message->SendReply(&reply);
    return B_SKIP_MESSAGE;
}

// How far the decorator in use draws round a window of that look: its title and borders, from the window's own frame. (Taken
// from a window of hDesktop's own that is never shown: what the system tells about other programs' windows is not exact.)
static bool DecoratorMargins(window_look look, float tabHeight, float& left, float& top, float& right, float& bottom) {
    BWindow* probe = new BWindow(BRect(100, 100, 400, 300), "decorator probe", look, B_NORMAL_WINDOW_FEEL,
        B_ASYNCHRONOUS_CONTROLS);
    const BRect frame = probe->Frame(), all = probe->DecoratorFrame();
    if (probe->Lock()) probe->Quit();
    left = frame.left - all.left;
    top = frame.top - all.top;
    right = all.right - frame.right;
    bottom = all.bottom - frame.bottom;
    // An xfwm theme's title bar is all there is above the window, a pixel more than the tab the system tells of; the
    // system counts a border above that tab as well, which is not there and left a gap at the top.
    BString decorator;
    if (BPrivate::get_decorator(decorator) && decorator.FindFirst("Xfwm") >= 0 && tabHeight > 0) top = tabHeight + 1.0f;
    // (nothing sensible told: the old way then)
    return all.IsValid() && left >= 0 && right >= 0 && bottom >= 0 && top > 0 && top < 100 && left < 40 && bottom < 40;
}

static void KeepMaximizedWindowsClear(uint32 mouseButtons) {
    static std::map<int32, ClearedWindow> known;
    static bigtime_t last = 0;
    const bool neutrino = IsQnxTheme(gTheme), bottomBar = IsXpTheme(gTheme) || IsElevenTheme(gTheme);
    if (!neutrino && !bottomBar && (!gKeepMaximizedClear || autoHideEnabled)) {
        known.clear();
        return;
    }
    // (never while a button is held: the window may be being dragged or resized)
    // (often, so that a maximized window shows at its full height for as short a moment as can be)
    if (mouseButtons != 0 || system_time() - last < 30000) return;
    last = system_time();
    const BRect screen = BScreen(B_MAIN_SCREEN_ID).Frame();
    // the dock at rest, with its margin, and a little room; the QNX theme: its taskbar, and its shelf on the right
    const float taken = neutrino ? kQnxBarHeight + 2.0f
        : bottomBar ? (IsXpTheme(gTheme) ? kXpBarHeight : kElevenBarHeight) + 2.0f : 15.0f + fIconSizeSetting + 20.0f + 4.0f;
    const float rightEdge = neutrino ? PrimaryFrame().right - kQnxShelfWidth - 1.0f : screen.right;
    const bool atTop = !neutrino && !bottomBar && gDockLocation == kDockLocationTop;
    const int32 workspace = current_workspace();
    int32* tokens = nullptr;
    int32 count = 0;
    BPrivate::get_window_order(workspace, &tokens, &count);
    const team_id own = be_app->Team();
    for (int32 i = 0; tokens != nullptr && i < count; ++i) {
        client_window_info* info = get_window_info(tokens[i]);
        if (info == nullptr) continue;
        if (info->team != own && info->feel == B_NORMAL_WINDOW_FEEL && !info->is_mini && info->show_hide_level <= 0
            && (info->flags & (B_NOT_RESIZABLE | B_NOT_V_RESIZABLE)) == 0
            && info->window_right >= PrimaryFrame().left && info->window_left <= PrimaryFrame().right) {
            const BRect frame(info->window_left, info->window_top, info->window_right, info->window_bottom);
            ClearedWindow& window = known[tokens[i]];
            const bool moved = frame != window.seen;
            if (moved) {
                window.seen = frame;
                window.changed = system_time();
                window.settled = false;
            }
            // A maximized window is seen to at once. Any other frame counts as the window's own only once it has held it a
            // moment: a program may move and resize itself in two steps on the way to its full size.
            if (moved || (!window.settled && system_time() - window.changed > 200000)) {
                const float border = std::max(0.0f, info->border_size);
                const float above = info->tab_height + border;
                // as tall as the screen allows, and over the dock (but not a full-screen window, which has no border or tab
                // and covers all of it)
                const bool fullScreen = frame.left <= 0.0f && frame.top <= 0.0f && frame.right >= screen.right
                    && frame.bottom >= screen.bottom;
                const bool overDock = atTop
                    ? frame.top - above < taken : frame.bottom + border > screen.bottom - taken;
                // (at the other end it reaches the edge of the screen, or the Deskbar there)
                const bool reaches = atTop
                    ? frame.bottom + border > screen.bottom * 0.9f : frame.top - above < screen.Height() * 0.1f;
                const bool tall = frame.Height() >= screen.Height() * 0.75f;
                if (!fullScreen && overDock && tall && reaches) {
                    if (!moved) { free(info); continue; }
                    window.settled = true;
                    if (window.cleared.IsValid() && window.full == frame && window.normal.IsValid()) {
                        // maximized again from the shortened size: that was the way back
                        ClearRequest* request = new ClearRequest{ info->team, frame, window.normal };
                        window.cleared = BRect();
                        const thread_id thread = spawn_thread(ClearWindowThread, "restore window", B_NORMAL_PRIORITY, request);
                        if (thread < 0 || resume_thread(thread) != B_OK) delete request;
                    } else {
                        BRect to = frame;
                        float left = 0, top = 0, right = 0, bottom = 0;
                        // a maximized window beside a theme's bars fills the room they leave, without a gap round it
                        // (a window with a title: titled and document windows are framed alike)
                        if ((neutrino || bottomBar) && frame.Width() >= screen.Width() * 0.8f && info->tab_height > 0
                            && DecoratorMargins(B_TITLED_WINDOW_LOOK, info->tab_height, left, top, right, bottom)) {
                            const BRect area = FreeScreenArea();
                            to.Set(area.left + left, area.top + top, area.right - right, area.bottom - bottom);
                        } else {
                            if (atTop) to.top = std::ceil(taken + above);
                            else to.bottom = std::floor(std::min(to.bottom, screen.bottom - taken - border));
                            to.right = std::min(to.right, std::floor(rightEdge - border));
                        }
                        if (to.Height() > 100.0f && to != frame) {
                            window.full = frame;
                            window.cleared = to;
                            ClearRequest* request = new ClearRequest{ info->team, frame, to };
                            const thread_id thread = spawn_thread(ClearWindowThread, "clear window", B_NORMAL_PRIORITY, request);
                            if (thread < 0 || resume_thread(thread) != B_OK) delete request;
                        }
                    }
                } else if (!moved) {
                    window.settled = true;
                    if (frame != window.cleared) {
                        window.normal = frame;
                        window.cleared = BRect();
                    }
                }
            }
        }
        free(info);
    }
    free(tokens);
}

// The hosted windows over their places, just in front of the dock's window.
static void PlaceHostedTrayWindows(BRect workspaces, BRect processController, BWindow* dock) {
    // (ProcessController's window takes the middle of its place, just as wide as its bars fill: the rest of the place would
    // be a dark border on each side of them)
    if (processController.IsValid()) {
        const float fitted = FittedProcessControllerWidth(processController.Width(), processController.Height());
        processController.left += std::floor((processController.Width() - fitted) / 2.0f);
        processController.right = processController.left + fitted;
    }
    window_feel feel = B_NORMAL_WINDOW_FEEL;
    if (dock != nullptr && dock->Lock()) {
        feel = dock->Feel();
        dock->Unlock();
    }
    bool reorder = PlaceHostedTrayWindow(gWorkspacesWindow, true, workspaces, feel);
    reorder |= PlaceHostedTrayWindow(gProcessControllerWindow, false, processController, feel);
    // Only when something changed: putting windows in order makes app_server compose them again, which showed as a flicker
    // in the widgets when it was done at intervals.
    if (dock == nullptr || (!reorder && !gHostedTrayReorder)) return;
    gHostedTrayReorder = false;
    BWindow* front = nullptr;     // each one goes behind the one before it, and the dock behind the last
    BWindow* const windows[] = { workspaces.IsValid() ? gWorkspacesWindow : nullptr,
        processController.IsValid() ? gProcessControllerWindow : nullptr };
    for (BWindow* window : windows) {
        if (window == nullptr) continue;
        if (front != nullptr && window->Lock()) {
            window->SendBehind(front);
            window->Unlock();
        }
        front = window;
    }
    if (front != nullptr && dock->Lock()) {
        dock->SendBehind(front);
        dock->Unlock();
    }
}

// The window the dock lives in: its own native window on a composited desktop, SDL's otherwise (the first one).
static BWindow* DockNativeWindowHandle() {
    if (gDockNativeWindow != nullptr) return gDockNativeWindow;
    return (be_app != nullptr) ? be_app->WindowAt(0) : nullptr;
}

// The offscreen buffer the engine draws into on a composited desktop (an RGBA texture, with a stencil for the reveal effect).
struct DockOffscreen {
    GLuint fbo = 0, tex = 0, rbo = 0;
    int width = 0, height = 0;
    bool ok = false;
    PFNGLGENFRAMEBUFFERSPROC genFramebuffers = nullptr;
    PFNGLBINDFRAMEBUFFERPROC bindFramebuffer = nullptr;
    PFNGLFRAMEBUFFERTEXTURE2DPROC framebufferTexture2D = nullptr;
    PFNGLGENRENDERBUFFERSPROC genRenderbuffers = nullptr;
    PFNGLBINDRENDERBUFFERPROC bindRenderbuffer = nullptr;
    PFNGLRENDERBUFFERSTORAGEPROC renderbufferStorage = nullptr;
    PFNGLFRAMEBUFFERRENDERBUFFERPROC framebufferRenderbuffer = nullptr;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC checkFramebufferStatus = nullptr;
    std::vector<uint8> readBuffer, outBuffer;

    bool Create(int w, int h) {
        genFramebuffers = (PFNGLGENFRAMEBUFFERSPROC)SDL_GL_GetProcAddress("glGenFramebuffers");
        bindFramebuffer = (PFNGLBINDFRAMEBUFFERPROC)SDL_GL_GetProcAddress("glBindFramebuffer");
        framebufferTexture2D = (PFNGLFRAMEBUFFERTEXTURE2DPROC)SDL_GL_GetProcAddress("glFramebufferTexture2D");
        genRenderbuffers = (PFNGLGENRENDERBUFFERSPROC)SDL_GL_GetProcAddress("glGenRenderbuffers");
        bindRenderbuffer = (PFNGLBINDRENDERBUFFERPROC)SDL_GL_GetProcAddress("glBindRenderbuffer");
        renderbufferStorage = (PFNGLRENDERBUFFERSTORAGEPROC)SDL_GL_GetProcAddress("glRenderbufferStorage");
        framebufferRenderbuffer = (PFNGLFRAMEBUFFERRENDERBUFFERPROC)SDL_GL_GetProcAddress("glFramebufferRenderbuffer");
        checkFramebufferStatus = (PFNGLCHECKFRAMEBUFFERSTATUSPROC)SDL_GL_GetProcAddress("glCheckFramebufferStatus");
        gHdBlendFuncSeparate = (PFNGLBLENDFUNCSEPARATEPROC)SDL_GL_GetProcAddress("glBlendFuncSeparate");
        if (!genFramebuffers || !bindFramebuffer || !framebufferTexture2D || !genRenderbuffers || !bindRenderbuffer
            || !renderbufferStorage || !framebufferRenderbuffer || !checkFramebufferStatus || !gHdBlendFuncSeparate)
            return false;
        width = w; height = h;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, 0);
        genRenderbuffers(1, &rbo);
        bindRenderbuffer(GL_RENDERBUFFER, rbo);
        renderbufferStorage(GL_RENDERBUFFER, 0x88F0 /* GL_DEPTH24_STENCIL8 */, w, h);
        bindRenderbuffer(GL_RENDERBUFFER, 0);
        genFramebuffers(1, &fbo);
        bindFramebuffer(GL_FRAMEBUFFER, fbo);
        framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        framebufferRenderbuffer(GL_FRAMEBUFFER, 0x821A /* GL_DEPTH_STENCIL_ATTACHMENT */, GL_RENDERBUFFER, rbo);
        ok = (checkFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        bindFramebuffer(GL_FRAMEBUFFER, 0);
        return ok;
    }
    void Bind() { bindFramebuffer(GL_FRAMEBUFFER, fbo); }
    void Unbind() { bindFramebuffer(GL_FRAMEBUFFER, 0); }

    // Reads the w x h picture at the bottom left of the (bound) buffer and gives it to the dock window: top row first, colours
    // divided by alpha (the compositor expects them not premultiplied).
    void Present(int w, int h) {
        if (gDockNativeWindow == nullptr || w <= 0 || h <= 0) return;
        readBuffer.resize((size_t)w * h * 4);
        outBuffer.resize((size_t)w * h * 4);
        GLint oldAlign = 4;
        glGetIntegerv(GL_PACK_ALIGNMENT, &oldAlign);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, readBuffer.data());
        glPixelStorei(GL_PACK_ALIGNMENT, oldAlign);
        for (int y = 0; y < h; ++y) {
            const uint8* src = readBuffer.data() + (size_t)(h - 1 - y) * w * 4;
            uint8* dst = outBuffer.data() + (size_t)y * w * 4;
            for (int x = 0; x < w; ++x, src += 4, dst += 4) {
                const unsigned a = gCompositor ? src[3] : 255;   // (faked transparency: the picture is whole as it is)
                if (a == 255) { dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = 255; }
                else if (a == 0) { dst[0] = dst[1] = dst[2] = dst[3] = 0; }
                else {
                    dst[0] = (uint8)std::min(255u, (src[0] * 255u + a / 2) / a);
                    dst[1] = (uint8)std::min(255u, (src[1] * 255u + a / 2) / a);
                    dst[2] = (uint8)std::min(255u, (src[2] * 255u + a / 2) / a);
                    dst[3] = (uint8)a;
                }
            }
        }
        if (getenv("HDESKTOP_DEBUG_PIXEL") != nullptr) {     // what the first pixel of the strip looks like, before and after the conversion
            static int count = 0;
            if ((count++ % 120) == 0) {
                const uint8* r = readBuffer.data() + (size_t)(h - 1) * w * 4;      // top left of the picture, as read (BGRA)
                const uint8* o = outBuffer.data();                                // the same pixel as sent to the window
                fprintf(stderr, "[present] %dx%d top-left read B%d G%d R%d A%d -> sent B%d G%d R%d A%d\n", w, h, r[0], r[1], r[2], r[3], o[0], o[1], o[2], o[3]);
            }
        }
        if (gDockNativeWindow->LockWithTimeout(30000) == B_OK) {
            gDockNativeWindow->DockView()->SetPixels(w, h, outBuffer.data());
            gDockNativeWindow->Unlock();
        }
    }
};
static DockOffscreen gDockOffscreen;

// The settings window, from the QNX theme's Launch menu and the dock's leaf menu: one only. A second
// request brings the open one forward.
static BMessenger gSettingsWindowMessenger;
static void OpenSettingsWindow() {
    BLooper* looper = nullptr;
    BWindow* open = dynamic_cast<BWindow*>(gSettingsWindowMessenger.Target(&looper));
    if (open != nullptr && open->LockWithTimeout(500000) == B_OK) {
        if (open->IsHidden()) open->Show();
        open->Activate();
        open->Unlock();
        return;
    }
    const BRect screen = PrimaryFrame();
    const float width = 560.0f, height = ConfigWindowHeight();
    const float left = screen.left + (screen.Width() - width) / 2.0f, top = screen.top + (screen.Height() - height) / 2.0f;
    BWindow* window = new BWindow(BRect(left, top, left + width, top + height), "hDesktop settings", B_TITLED_WINDOW,
        B_NOT_ZOOMABLE | B_NOT_RESIZABLE);
    window->AddChild(new ConfigView(window->Bounds()));
    gSettingsWindowMessenger = BMessenger(window);
    window->Show();
}

#include "shell/shell_widgets.h"
#include "shell/qnx_theme.h"
#include "shell/xp_theme.h"
#include "shell/eleven_theme.h"
#include "shell/ocean_theme.h"
static bool ThemeTaskbarThere() { return qnx::gTaskbar != nullptr; }

class HaikuGlDesktopEngine {
private:
	bool fShouldDrawList = false;
	team_id fHoveredTeam = -1;
	std::vector<TrackedWindowInfo> fCurrentWindowsList;



public:
	// --- 3D Icon Effect Animation State ---
	team_id fEffectAppTeam = -1;      // Team ID or identifier of the launching app
	std::string fEffectAppName = ""; // Name/path backup for launchers
	uint32 fEffectAnimationStartTime = 0;

	// --- Close App Animation State ---
	team_id fClosingAppTeam = -1;
	std::string fClosingAppName = "";
	uint32 fCloseAnimationStartTime = 0;
    HaikuGlDesktopEngine(int width, int height) : fWidth(width), fHeight(height) {

        fBgColorR = 0.20f; fBgColorG = 0.42f; fBgColorB = 0.58f;
        fMouseX = 0;
        fMouseY = 0;

        // Fix for 32bit
        fCpuMenuIsActive = false;
        //


        fTrashTooltipTexId = 0;
		fTrashTextGenerated = false;
		fTrashTooltipW = 0;
		fTrashTooltipH = 0;
		fLastTrackerMenuCloseTime = 0;


        fHaikuMenuIcon = LoadLeafTexture();
        fHaikuTrashIcon = LoadTrashTexture();

        HaikuWallpaperInfo capturedWallpaper = GetActiveHaikuWallpaperInfo();
        fWallpaperTexture = WallpaperTextureFor(capturedWallpaper.path.String());
        fWallpaperMode = capturedWallpaper.mode;
        fWallpaperOffset = capturedWallpaper.offset;

        // =========================================================================
        // INITIALIZE SYSTEM MONITOR
        // =========================================================================

        fLastCpuPulseTime = SDL_GetTicks();
        for (int i = 0; i < 40; ++i) {
            fCpuHistory[i] = 0.0f;
        }
        system_info info;
        if (get_system_info(&info) == B_OK) {
            fPrevTotalTicks = 0;
            fPrevActiveTicks = 0;
            cpu_info* cpuInfos = new cpu_info[info.cpu_count];
            if (get_cpu_info(0, info.cpu_count, cpuInfos) == B_OK) {
                for (uint32_t c = 0; c < info.cpu_count; ++c) {
                    fPrevActiveTicks += cpuInfos[c].active_time;
                }
            }
            delete[] cpuInfos;
        }


    } // End of complete class constructor

    // Maps a distance inset from the dock's anchored screen edge into an
    // absolute world-space Y coordinate, so the same icon/tray layout math
    // works whether the dock is pinned to the bottom or the top of the screen.
    float DockEdgeY(float insetFromEdge) {
        return (gDockLocation == kDockLocationTop) ? insetFromEdge : (fHeight - insetFromEdge);
    }

    // The rule without a look at the picture: light text on a panel that is nearly see-through, or dark itself.
    bool PlateWantsLightText() const {
        auto linear = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
        const float luminance = 0.2126f * linear(fBgColorR) + 0.7152f * linear(fBgColorG) + 0.0722f * linear(fBgColorB);
        return fDockAlpha < 0.35f || luminance < 0.18f;
    }

    // Whether the text drawn over rect r (dock coordinates, which are the screen's) should be light, because what is behind it
    // is dark: the picture the dock has drawn there so far this frame is read back (a few pixels), so it follows the wallpaper
    // of the workspace shown now, a change of it, the plate and its transparency, and the clock's capsule, with nothing else to
    // keep up with. It is judged where the text rests: while the pointer is at the dock, whose zoom moves the text over other
    // parts of the picture, the answer stays as it was, so the colour does not change under the pointer (a dock that hides is
    // only seen with the pointer at it: there it is read once each time it comes back).
    // Read at most three times a second; the previous answer stands in between, and a small dead band keeps the
    // text from flickering on a backdrop of middling brightness. Until the first reading, the old rule (a plate that is
    // nearly transparent: light text) is used.
    bool BackdropWantsLightText(const HaikuRect& r, BackdropSample& sample) {
        const bigtime_t now = system_time();
        const bool cameBack = autoHideEnabled && now - sample.asked > 1000000;
        sample.asked = now;
        if (sample.valid && now - sample.when < 300000)
            return sample.lightText;
        if (!gCompositor && sample.valid && fCursorIsInsideHitbox && !cameBack)
            return sample.lightText;
        if (gCompositor) {     // the wallpaper is not in the dock's picture: the plate rule stands in
            sample.valid = true; sample.lightText = PlateWantsLightText(); sample.when = now;
            return sample.lightText;
        }

        GLdouble modelview[16], projection[16];
        GLint viewport[4];
        glGetDoublev(GL_MODELVIEW_MATRIX, modelview);
        glGetDoublev(GL_PROJECTION_MATRIX, projection);
        glGetIntegerv(GL_VIEWPORT, viewport);
        GLdouble ax, ay, az, bx, by, bz;
        if (gluProject(r.left, r.top, 0.0, modelview, projection, viewport, &ax, &ay, &az) != GL_TRUE
            || gluProject(r.right, r.bottom, 0.0, modelview, projection, viewport, &bx, &by, &bz) != GL_TRUE) {
            return sample.valid ? sample.lightText : PlateWantsLightText();
        }
        int left = (int)std::floor(std::min(ax, bx)), right = (int)std::ceil(std::max(ax, bx));
        int bottom = (int)std::floor(std::min(ay, by)), top = (int)std::ceil(std::max(ay, by));
        left = std::max(left, viewport[0]);
        bottom = std::max(bottom, viewport[1]);
        right = std::min(right, viewport[0] + viewport[2]);
        top = std::min(top, viewport[1] + viewport[3]);
        // (the middle of it, at most 64 x 32: a few thousand pixels are plenty for an average)
        if (right - left > 64) { const int mid = (left + right) / 2; left = mid - 32; right = mid + 32; }
        if (top - bottom > 32) { const int mid = (bottom + top) / 2; bottom = mid - 16; top = mid + 16; }
        const int w = right - left, h = top - bottom;
        if (w < 2 || h < 2)
            return sample.valid ? sample.lightText : PlateWantsLightText();

        std::vector<unsigned char> pixels((size_t)w * h * 3);
        GLint oldAlign = 4;
        glGetIntegerv(GL_PACK_ALIGNMENT, &oldAlign);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(left, bottom, w, h, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
        glPixelStorei(GL_PACK_ALIGNMENT, oldAlign);

        double sum[3] = { 0.0, 0.0, 0.0 };
        for (size_t i = 0; i < (size_t)w * h; ++i) {
            sum[0] += pixels[i * 3];
            sum[1] += pixels[i * 3 + 1];
            sum[2] += pixels[i * 3 + 2];
        }
        double linear[3];
        for (int c = 0; c < 3; ++c) {
            const double v = (sum[c] / ((double)w * h)) / 255.0;
            linear[c] = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        }
        // relative luminance (0 black, 1 white); dark text and light text read equally well at about 0.18
        const double luminance = 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2];
        bool light = sample.valid ? sample.lightText : (luminance < 0.18);
        if (sample.valid) {
            if (light && luminance > 0.24) light = false;
            else if (!light && luminance < 0.14) light = true;
        }
        sample.valid = true;
        sample.lightText = light;
        sample.when = now;
        return light;
    }

    // Whether a window of another program lies over the dock where the pointer is. Looked at ten times a second at most, and
    // only with the pointer in the strip of the screen the dock stands in (the popups above the icons are outside it, and a
    // window of this program, such as one of those, is never "another program").
    bool DockCoveredAtPointer() {
        const float band = DockWindowHeightFor(fIconSizeSetting) + 8.0f;
        const bool inStrip = (gDockLocation == kDockLocationTop)
            ? (fMouseY <= band) : (fMouseY >= fHeight - band);
        if (!inStrip) {
            fDockCovered = false;
            return false;
        }
        const bigtime_t now = system_time();
        if (now - fDockCoverCheckUs < 100000)
            return fDockCovered;
        fDockCoverCheckUs = now;
        fDockCovered = OtherProgramWindowInFrontAt(BPoint((float)fMouseX + PrimaryLeft(), (float)fMouseY));
        return fDockCovered;
    }

    // The old and the new wallpaper at this moment of a change, the same picture SnakeTracker draws on the desktop
    // (SnakeFade.cpp: its numbers are kept in step with these). Wipe and slide move with an easing, the soft edge of
    // the wipe is a tenth of the width and that of the circle 6%.
    void DrawWallpaperTransition(float linear) {
        const float eased = linear * linear * (3.0f - 2.0f * linear);
        const float W = WholeScreenWidth(), H = static_cast<float>(fHeight);
        const GLint dockLeft = static_cast<GLint>(PrimaryLeft());
        int32 effect = fWallpaperEffect;
        if (effect == 3 && !fHasStencil)
            effect = 0;   // (no stencil buffer: a fade instead of the circle)

        if (effect == 1) {
            DrawWallpaperLayer(fOldWallpaperTexture, fOldWallpaperMode, fOldWallpaperOffset, 1.0f);
            const float feather = W / 10.0f > 1.0f ? W / 10.0f : 1.0f;
            const float edge = eased * (W + feather);
            glEnable(GL_SCISSOR_TEST);
            if (edge - feather > 0.0f) {
                glScissor(-dockLeft, 0, static_cast<GLsizei>(edge - feather), 4096);
                DrawWallpaperLayer(fWallpaperTexture, fWallpaperMode, fWallpaperOffset, 1.0f);
            }
            const int bands = 24;
            const float bandWidth = feather / bands;
            for (int k = 0; k < bands; k++) {
                const float x0 = edge - feather + k * bandWidth;
                if (x0 + bandWidth <= 0.0f || x0 >= W)
                    continue;
                const float left = x0 < 0.0f ? 0.0f : x0;
                glScissor(static_cast<GLint>(left) - dockLeft, 0, static_cast<GLsizei>(x0 + bandWidth - left) + 1, 4096);
                DrawWallpaperLayer(fWallpaperTexture, fWallpaperMode, fWallpaperOffset, 1.0f - (k + 0.5f) / bands);
            }
            glDisable(GL_SCISSOR_TEST);
        } else if (effect == 2) {
            const float shift = static_cast<float>(static_cast<int>(eased * W));
            glPushMatrix();
            glTranslatef(-shift, 0.0f, 0.0f);
            DrawWallpaperLayer(fOldWallpaperTexture, fOldWallpaperMode, fOldWallpaperOffset, 1.0f);
            glPopMatrix();
            glPushMatrix();
            glTranslatef(W - shift, 0.0f, 0.0f);
            DrawWallpaperLayer(fWallpaperTexture, fWallpaperMode, fWallpaperOffset, 1.0f);
            glPopMatrix();
        } else if (effect == 3) {
            DrawWallpaperLayer(fOldWallpaperTexture, fOldWallpaperMode, fOldWallpaperOffset, 1.0f);
            const float feather = W * 0.06f > 2.0f ? W * 0.06f : 2.0f;
            const float cx = W / 2.0f, cy = H / 2.0f;
            const float maxRadius = std::sqrt(cx * cx + cy * cy) + feather;
            const float radius = eased * maxRadius;
            // Rings of a growing share of the new picture, each one inside the last: n pictures laid over each other with
            // opacity 1/n, 1/(n-1) ... 1 make the share of the new one step up 1/n at a time toward the middle.
            const int rings = 10;
            glEnable(GL_STENCIL_TEST);
            for (int k = 1; k <= rings; k++) {
                const float r = radius - feather * (k - 1) / rings;
                if (r <= 0.0f)
                    break;
                glClear(GL_STENCIL_BUFFER_BIT);
                glStencilFunc(GL_ALWAYS, 1, 0xff);
                glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE);
                glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                glBegin(GL_TRIANGLE_FAN);
                    glVertex2f(cx, cy);
                    for (int i = 0; i <= 96; i++) {
                        const float a = i * 6.28318531f / 96.0f;
                        glVertex2f(cx + r * std::cos(a), cy + r * std::sin(a));
                    }
                glEnd();
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                glStencilFunc(GL_EQUAL, 1, 0xff);
                glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
                DrawWallpaperLayer(fWallpaperTexture, fWallpaperMode, fWallpaperOffset, 1.0f / (rings - k + 1));
            }
            glDisable(GL_STENCIL_TEST);
        } else {
            DrawWallpaperLayer(fOldWallpaperTexture, fOldWallpaperMode, fOldWallpaperOffset, 1.0f);
            DrawWallpaperLayer(fWallpaperTexture, fWallpaperMode, fWallpaperOffset, linear);
        }
    }

    // One layer of the wallpaper pass: the picture (or the workspace color when there is none) drawn with the given
    // opacity. A fade from one wallpaper to the next draws the old one whole and the new one over it.
    void DrawWallpaperLayer(const HaikuTexture& tex, int32 mode, BPoint offset, float alpha) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (tex.id != 0) {
        float texW    = static_cast<float>(tex.width);
        float texH    = static_cast<float>(tex.height);
        float screenW = WholeScreenWidth();
        float screenH = static_cast<float>(fHeight);

        // Centered / Manual placement don't necessarily cover the whole screen --
        // fill with this workspace's real desktop background color first, same
        // as Haiku's own Desktop window does around an undersized or offset image.
        if (mode == kWallpaperCentered || mode == kWallpaperAtOffset) {
            rgb_color gapColor = GetHaikuWorkspaceDesktopColor(current_workspace());
            glColor4f(gapColor.red / 255.0f, gapColor.green / 255.0f, gapColor.blue / 255.0f, alpha);
            glBegin(GL_QUADS);
                glVertex2f(0.0f, 0.0f);
                glVertex2f(screenW, 0.0f);
                glVertex2f(screenW, screenH);
                glVertex2f(0.0f, screenH);
            glEnd();
        }

        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, tex.id);
        glColor4f(1.0f, 1.0f, 1.0f, alpha);

        switch (mode) {
            case kWallpaperCentered: {
                // Unscaled, centered on screen.
                float destX = (screenW - texW) / 2.0f;
                float destY = (screenH - texH) / 2.0f;
                glBegin(GL_QUADS);
                    glTexCoord2f(0.0f, 0.0f); glVertex2f(destX, destY);
                    glTexCoord2f(1.0f, 0.0f); glVertex2f(destX + texW, destY);
                    glTexCoord2f(1.0f, 1.0f); glVertex2f(destX + texW, destY + texH);
                    glTexCoord2f(0.0f, 1.0f); glVertex2f(destX, destY + texH);
                glEnd();
                break;
            }

            case kWallpaperAtOffset: {
                // Unscaled, placed at the "Manual" position saved by Backgrounds.
                float destX = offset.x;
                float destY = offset.y;
                glBegin(GL_QUADS);
                    glTexCoord2f(0.0f, 0.0f); glVertex2f(destX, destY);
                    glTexCoord2f(1.0f, 0.0f); glVertex2f(destX + texW, destY);
                    glTexCoord2f(1.0f, 1.0f); glVertex2f(destX + texW, destY + texH);
                    glTexCoord2f(0.0f, 1.0f); glVertex2f(destX, destY + texH);
                glEnd();
                break;
            }

            case kWallpaperTiled: {
                // Repeat the bitmap across the whole screen, phase-centered exactly
                // like BackgroundImage::Show()'s kTiled anchor calculation.
                if (texW > 0.0f && texH > 0.0f) {
                    float anchorX = (screenW - texW) / 2.0f;
                    float anchorY = (screenH - texH) / 2.0f;
                    float startX = anchorX - texW * std::floor(anchorX / texW) - texW;
                    float startY = anchorY - texH * std::floor(anchorY / texH) - texH;

                    // Safety cap: bail out to a single tile rather than looping
                    // thousands of times if a pathologically tiny image is set to Tile.
                    double estimatedTiles = (static_cast<double>(screenW) / texW + 2.0)
                        * (static_cast<double>(screenH) / texH + 2.0);
                    if (estimatedTiles > 20000.0) {
                        glBegin(GL_QUADS);
                            glTexCoord2f(0.0f, 0.0f); glVertex2f(startX, startY);
                            glTexCoord2f(1.0f, 0.0f); glVertex2f(startX + texW, startY);
                            glTexCoord2f(1.0f, 1.0f); glVertex2f(startX + texW, startY + texH);
                            glTexCoord2f(0.0f, 1.0f); glVertex2f(startX, startY + texH);
                        glEnd();
                    } else {
                        for (float y = startY; y < screenH; y += texH) {
                            for (float x = startX; x < screenW; x += texW) {
                                glBegin(GL_QUADS);
                                    glTexCoord2f(0.0f, 0.0f); glVertex2f(x, y);
                                    glTexCoord2f(1.0f, 0.0f); glVertex2f(x + texW, y);
                                    glTexCoord2f(1.0f, 1.0f); glVertex2f(x + texW, y + texH);
                                    glTexCoord2f(0.0f, 1.0f); glVertex2f(x, y + texH);
                                glEnd();
                            }
                        }
                    }
                }
                break;
            }

            case kWallpaperScaledToFit:
            default: {
                // Center-cropped scale-to-fill (Tracker's "Scale to fit" placement).
                float screenAspect = screenW / screenH;
                float imageAspect  = texW / texH;

                float uMin = 0.0f, uMax = 1.0f;
                float vMin = 0.0f, vMax = 1.0f;

                if (imageAspect > screenAspect) {
                    // Image is wider than your screen aspect: crop left/right sides
                    float cropWidth = texH * screenAspect;
                    float horizontalDiff = (texW - cropWidth) / texW;
                    uMin = horizontalDiff / 2.0f;
                    uMax = 1.0f - uMin;
                } else if (imageAspect < screenAspect) {
                    // Image is taller than your screen aspect: crop top/bottom sides
                    float cropHeight = texW / screenAspect;
                    float verticalDiff = (texH - cropHeight) / texH;
                    vMin = verticalDiff / 2.0f;
                    vMax = 1.0f - vMin;
                }

                glBegin(GL_QUADS);
                    glTexCoord2f(uMin, vMin); glVertex2f(0.0f, 0.0f);
                    glTexCoord2f(uMax, vMin); glVertex2f(screenW, 0.0f);
                    glTexCoord2f(uMax, vMax); glVertex2f(screenW, screenH);
                    glTexCoord2f(uMin, vMax); glVertex2f(0.0f, screenH);
                glEnd();
                break;
            }
        }

        glBindTexture(GL_TEXTURE_2D, 0);
        glDisable(GL_TEXTURE_2D);
    } else {
        // No image at all for this workspace ("Image: None" in Backgrounds) --
        // fill with this workspace's real desktop background color instead of
        // leaving the transparent clear showing through as flat black.
        rgb_color noImageColor = GetHaikuWorkspaceDesktopColor(current_workspace());
        glColor4f(noImageColor.red / 255.0f, noImageColor.green / 255.0f, noImageColor.blue / 255.0f, alpha);
        glBegin(GL_QUADS);
            glVertex2f(0.0f, 0.0f);
            glVertex2f(WholeScreenWidth(), 0.0f);
            glVertex2f(WholeScreenWidth(), static_cast<float>(fHeight));
            glVertex2f(0.0f, static_cast<float>(fHeight));
        glEnd();
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    }
    }

	// Seconds-free fade state: a fade runs when SnakeTracker's wallpaper settings ask for one and the wallpaper
	// changed (not when only the workspace changed, Tracker does not fade those).
	static int32 SnakeFadeMs(int32* effect) {
		*effect = 0;
		BPath path;
		if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("snaketracker_wallpaper") != B_OK)
			return 0;
		BFile file(path.Path(), B_READ_ONLY);
		BMessage settings;
		int32 ms = 0;
		if (file.InitCheck() == B_OK && settings.Unflatten(&file) == B_OK && settings.FindInt32("fadems", &ms) == B_OK && ms > 0) {
			int32 style = 0;
			if (settings.FindInt32("fadestyle", &style) == B_OK && style >= 0 && style <= 3)
				*effect = style;
			return ms;
		}
		return 0;
	}

	// SnakeTracker Workspaces: the transition when the workspace changes (its own settings file).
	static int32 WorkspaceFadeMs(int32* effect) {
		*effect = 0;
		BPath path;
		if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("snaketracker_workspaces") != B_OK)
			return 0;
		BFile file(path.Path(), B_READ_ONLY);
		BMessage settings;
		int32 ms = 0;
		if (file.InitCheck() == B_OK && settings.Unflatten(&file) == B_OK && settings.FindInt32("ms", &ms) == B_OK && ms > 0) {
			int32 style = 0;
			if (settings.FindInt32("effect", &style) == B_OK && style >= 0 && style <= 3)
				*effect = style;
			return ms;
		}
		return 0;
	}

	// 0..1 while the fade runs (linear time, as in Tracker), 1 otherwise; frees the old picture when it is done.
	float WallpaperFadeProgress() {
		if (fOldWallpaperTexture.id == 0 && !fWallpaperFading)
			return 1.0f;
		if (fWallpaperWaiting) {
			// the new picture is ready; SnakeTracker says when its own change begins (see TrackerFadeStarted). Without word
			// from it (it does not fade, or it is not running) this one begins by itself after a moment.
			if (SDL_GetTicks() < fWallpaperWaitDeadline)
				return 0.0f;
			fWallpaperWaiting = false;
			fWallpaperFadeStartUs = system_time();
		}
		const float t = float(system_time() - fWallpaperFadeStartUs) / float(fWallpaperFadeMs * 1000);
		if (t >= 1.0f) {
			if (fOldWallpaperTexture.id != 0) {
				fOldWallpaperTexture.id = 0;
			}
			fWallpaperFading = false;
			return 1.0f;
		}
		return t < 0.0f ? 0.0f : t;
	}

	bool WallpaperFadeActive() const { return fWallpaperFading; }

	// SnakeTracker began changing the picture on the desktop (start: its system_time()): this one starts the same moment
	// and goes the same way, so the dock and the desktop stay together. It can arrive before this one has loaded the new
	// picture, then it is kept for that.
	void TrackerFadeStarted(bigtime_t start, int32 ms, int32 effect) {
		if (ms < 1)
			return;
		if (fWallpaperFading && fWallpaperWaiting) {
			fWallpaperFadeStartUs = start;
			fWallpaperFadeMs = ms;
			fWallpaperEffect = effect;
			fWallpaperWaiting = false;
		} else {
			fHavePendingFade = true;
			fPendingFadeStart = start;
			fPendingFadeMs = ms;
			fPendingFadeEffect = effect;
		}
	}
	void SetHasStencil(bool has) { fHasStencil = has; }

	// fade: the wallpaper itself changed (rather than the workspace), so blend from the old one when Tracker does.
	// workspace: the workspace changed (SnakeTracker Workspaces' transition, and only when the two workspaces show different
	// pictures: Tracker does not blend a picture into itself).
	void ReloadWallpaperBackground(bool fade = false, bool workspace = false) {
	    if (fOldWallpaperTexture.id != 0) {
	        fOldWallpaperTexture.id = 0;
	    }
	    fWallpaperFading = false;
	    HaikuWallpaperInfo capturedWallpaper = GetActiveHaikuWallpaperInfo();
	    int32 effect = 0;
	    const bool samePicture = workspace && capturedWallpaper.path == fWallpaperLoadedPath;
	    const int32 fadeMs = !fade || samePicture ? 0 : (workspace ? WorkspaceFadeMs(&effect) : SnakeFadeMs(&effect));
	    fWallpaperEffect = effect;
	    if (fadeMs > 0 && fWallpaperTexture.id != 0) {
	        // keep the old picture to blend from
	        fOldWallpaperTexture = fWallpaperTexture;
	        fOldWallpaperMode = fWallpaperMode;
	        fOldWallpaperOffset = fWallpaperOffset;
	        fWallpaperTexture.id = 0;
	    }
	    // Use the inner integer identifier field for the OpenGL cleanup
	    if (fWallpaperTexture.id != 0) {
	        fWallpaperTexture.id = 0;
	    }

	    fWallpaperLoadedPath = capturedWallpaper.path;
	    fWallpaperTexture = WallpaperTextureFor(capturedWallpaper.path.String());
	    if (!workspace) fPreloadWallpapers = true;   // (a new picture on some workspace: fetched before it is switched to)
	    fWallpaperMode = capturedWallpaper.mode;
	    fWallpaperOffset = capturedWallpaper.offset;
	    if (fOldWallpaperTexture.id != 0) {
	        fWallpaperFadeMs = fadeMs;
	        fWallpaperFading = true;
	        if (fHavePendingFade && system_time() - fPendingFadeStart < 3000000) {
	            fWallpaperFadeStartUs = fPendingFadeStart;
	            fWallpaperFadeMs = fPendingFadeMs;
	            fWallpaperEffect = fPendingFadeEffect;
	            fWallpaperWaiting = false;
	        } else {
	            fWallpaperWaiting = true;
	            fWallpaperWaitDeadline = SDL_GetTicks() + 1500;
	        }
	    }
	    fHavePendingFade = false;
	}


    void HandleMouseWheel(int wheelStepY) {
        // Over an item of the system tray the wheel is the item's, as in the Deskbar (the volume item changes the volume).
        if (showSystemTray && wheelStepY != 0) {
            for (const auto& item : fLiveTrayItems) {
                if (item.currentRenderWidth <= 0.0f || item.name == kEyeballsItemName || IsHostedTrayItem(item.name)) continue;
                if (fMouseX < item.currentRenderX || fMouseX > item.currentRenderX + item.currentRenderWidth
                    || fMouseY < item.currentRenderTop || fMouseY > item.currentRenderTop + item.currentRenderHeight) continue;
                int windowX = 0;
                if (gDockNativeWindow != nullptr) {
                    windowX = static_cast<int>(gDockNativeWindow->Frame().left);
                } else {
                    SDL_Window* focus = SDL_GetMouseFocus();
                    int unusedY = 0;
                    if (focus) SDL_GetWindowPosition(focus, &windowX, &unusedY);
                }
                if (atomic_get(&gTrayWheelItem) != item.internalId) atomic_set(&gTrayWheelNotches, 0);
                atomic_set(&gTrayWheelItem, item.internalId);
                gTrayWheelX = windowX + item.currentRenderX + item.currentRenderWidth / 2.0f;
                gTrayWheelY = item.currentRenderTop + item.currentRenderHeight / 2.0f;
                atomic_add(&gTrayWheelNotches, wheelStepY);
                if (atomic_get_and_set(&gTrayWheelBusy, 1) == 0) {
                    const thread_id thread = spawn_thread(TrayWheelThread, "tray_item_wheel", B_NORMAL_PRIORITY, nullptr);
                    if (thread < 0 || resume_thread(thread) != B_OK) atomic_set(&gTrayWheelBusy, 0);
                }
                return;
            }
        }

        // 1. Check if the mouse cursor is physically hovering over the volume bar right now
        bool isMouseOverSlider = VolumeSliderShown() && (fMouseX >= fCachedVolLeft && fMouseX <= (fCachedVolLeft + fCachedVolWidth) &&
                                  fMouseY >= fCachedVolTop && fMouseY <= (fCachedVolTop + fCachedVolHeight));

        if (isMouseOverSlider) {
            // Adjust the system volume level cleanly by 2% increments per notch tick step
            float volumeStepIncrement = 0.02f;
            fCurrentVolumeLevel += static_cast<float>(wheelStepY) * volumeStepIncrement;

            // Hard clamp boundaries to protect the system mixer gain tables
            if (fCurrentVolumeLevel < 0.0f) fCurrentVolumeLevel = 0.0f;
            if (fCurrentVolumeLevel > 1.0f) fCurrentVolumeLevel = 1.0f;

            // Write updates directly down to Haiku's underlying media kit hardware nodes!
            SetHaikuMixerVolume(fCurrentVolumeLevel);
            return; // Skip desktop canvas scrolling adjustments completely
        }

        // =========================================================================
        // FALLBACK: ORIGINAL DESKTOP SHORTCUT WINDOW CANVAS SCROLLING LOGIC
        // =========================================================================
        float scrollSpeed = 30.0f;
        fScrollOffset -= static_cast<float>(wheelStepY) * scrollSpeed;

        if (fScrollOffset < 0.0f) fScrollOffset = 0.0f;
        if (fScrollOffset > fMaxScrollOffset) fScrollOffset = fMaxScrollOffset;

    }


void SyncDockWithRunningDeskbarApps() {
    // 1. Keep a local backup so we can preserve textures and states
    std::vector<TaskbarItem> oldTaskbarWindows = fTaskbarWindows;
    fTaskbarWindows.clear();

    std::vector<std::string> processedSignatures;

    app_info activeAppInfo;
    team_id activeTeamId = -1;
    if (be_roster->GetActiveAppInfo(&activeAppInfo) == B_OK) {
        activeTeamId = activeAppInfo.team;
    }

    // Remember which app was really in front, ignoring hDesktop itself --
    // clicking (or with Auto-Raise, just hovering) the dock can make the dock
    // the active app, so a taskbar click can't ask the roster at that moment.
    if (activeTeamId >= 0 && (be_app == nullptr || activeTeamId != be_app->Team())) {
        fLastForegroundTeam = activeTeamId;
    }

    BList teamList;
    be_roster->GetAppList(&teamList);

    int32 count = teamList.CountItems();
    for (int32 i = 0; i < count; ++i) {
        team_id id = (team_id)(addr_t)teamList.ItemAt(i);

        app_info info;
        if (be_roster->GetRunningAppInfo(id, &info) == B_OK) {
            if ((info.flags & B_BACKGROUND_APP) != 0) continue;
            if (strcmp(info.signature, "application/x-vnd.Be-SYS.SleepWalker") == 0) continue;

            std::string appSignature(info.signature);
            if (IsWineSignature(appSignature) && !TeamHasUserWindow(id)) continue;
#ifdef HD_VITRUVIAN
            // Wine's own helpers (explorer.exe /desktop holds the notification area) are X clients too, so the window server
            // lists them as programs; they have no window of their own and nothing to show
            if (appSignature == "application/x-vnd.vos-x-wine-preloader" && !TeamHasUserWindow(id)) continue;
#endif

            bool isDuplicate = false;
            if (appSignature == "application/x-vnd.iceweasel"    ||
                appSignature == "application/x-vnd.Mozilla-Firefox" ||
                appSignature == "application/x-vnd.waterfox"         ||
                appSignature == "application/x-vnd.floorp-browser") {
                for (const auto& sig : processedSignatures) {
                    if (sig == appSignature) {
                        isDuplicate = true;
                        break;
                    }
                }
            }
            if (isDuplicate) continue;

            BEntry entry(&info.ref);
            if (entry.InitCheck() != B_OK) continue;

            char nameBuf[B_FILE_NAME_LENGTH];
            entry.GetName(nameBuf);
            std::string appTitle(nameBuf);

            if (appTitle == "Deskbar") {
                continue;
            }

            BPath path;
            entry.GetPath(&path);

            // Detect brand new apps (or new windows of a grouped app) for launch animations
            bool isBrandNewApp = true;
            for (const auto& oldWin : oldTaskbarWindows) {
                if (oldWin.HasTeam(id)) {
                    isBrandNewApp = false;
                    break;
                }
            }

            // Grouped apps (Terminal): a further team joins the icon that is
            // already in the list instead of getting its own.
            bool isGroupedApp = IsGroupedAppSignature(appSignature);
            if (isGroupedApp) {
                TaskbarItem* group = nullptr;
                for (auto& existing : fTaskbarWindows) {
                    if (existing.isGroup && existing.signature == appSignature) {
                        group = &existing;
                        break;
                    }
                }
                if (group != nullptr) {
                    group->groupTeams.push_back(id);
                    if (activeTeamId == id) group->isMinimized = false;
                    if (isBrandNewApp && id != be_app->Team()) {
                        fEffectAppTeam = group->teamId;
                        fEffectAppName = "";
                        fEffectAnimationStartTime = SDL_GetTicks();
                    }
                    continue;
                }
            }

            if (isBrandNewApp && id != be_app->Team()) {
                fEffectAppTeam = id;
                fEffectAppName = "";
                fEffectAnimationStartTime = SDL_GetTicks();
            }

            TaskbarItem openApp;
            openApp.title = appTitle;
            openApp.teamId = id;
            openApp.signature = appSignature;
            openApp.isGroup = isGroupedApp;
            openApp.groupTeams.push_back(id);

            // Is this a docked app that is running?
            if (appSignature != "application/x-vnd.Be-TRAK") {
                DockedApp running;
                running.signature = appSignature;
                running.path = StableAppPath(path.Path());
                bool known = !IsWineSignature(appSignature) || ReadWineLaunch(id, running);
                if (known) openApp.iconKey = running.Key();
                BAutolock dockedLock(gDockedLock);
                for (const auto& docked : gDockedApps) {
                    if (!known) break;
                    const bool same = docked.wine == running.wine && (running.wine ? docked.Key() == running.Key()
                        : docked.signature.empty() || running.signature.empty() ? docked.path == running.path
                        : docked.signature == running.signature);
                    if (!same) continue;
                    bool taken = false;   // (a second copy of it gets an icon of its own)
                    for (const auto& other : fTaskbarWindows)
                        if (other.dockKey == docked.Key()) taken = true;
                    if (!taken) {
                        openApp.dockKey = docked.Key();
                        openApp.iconKey = openApp.dockKey;
                        if (docked.wine) openApp.title = docked.name;
                    }
                    break;
                }
            }

            // --- TEXTURE CACHING (REUSE INSTEAD OF RELOAD) ---
            openApp.iconStamp = openApp.iconKey.empty() ? 0 : AppIconStamp(openApp.iconKey);
            bool reusedTexture = false;
            for (const auto& oldWin : oldTaskbarWindows) {
                if (IsSameDockEntry(oldWin, openApp) && oldWin.icon.id > 0 && oldWin.iconStamp == openApp.iconStamp) {
                    openApp.icon = oldWin.icon;
                    reusedTexture = true;
                    break;
                }
            }
            if (openApp.iconStamp != 0 && !reusedTexture) {
                const HaikuTexture chosen = LoadAppIconTexture(openApp.iconKey);
                if (chosen.id != 0) {
                    openApp.icon = chosen;
                    reusedTexture = true;
                }
            }
            if (openApp.iconStamp == 0 && MayHaveSavedWineIcon(appSignature)) {
                // A Windows program's own icon, which Wine saves for its team; it may come, or change, after the entry
                struct stat saved;
                const std::string file = SavedWineIconPath(id);
                const time_t when = !file.empty() && stat(file.c_str(), &saved) == 0 ? saved.st_mtime : 0;
                time_t had = 0;
                for (const auto& oldWin : oldTaskbarWindows)
                    if (IsSameDockEntry(oldWin, openApp)) had = oldWin.savedIconTime;
                openApp.savedIconTime = when;
                if (when != 0 && (!reusedTexture || had != when)) {
                    const HaikuTexture own = LoadSavedWineIcon(file);
                    if (own.id != 0) {
                        if (reusedTexture) glDeleteTextures(1, &openApp.icon.id);
                        openApp.icon = own;
                        reusedTexture = true;
                    }
                }
            }
            if (!reusedTexture) {
                openApp.icon = LoadIconFromNode(path.Path(), 128);
            }
            // ------------------------------------------------

            bool foundOldInstance = false;
            for (const auto& oldWin : oldTaskbarWindows) {
                if (IsSameDockEntry(oldWin, openApp)) {
                    openApp.isMinimized = oldWin.isMinimized;
                    openApp.hasVisibleWindows = oldWin.hasVisibleWindows;
                    foundOldInstance = true;
                    break;
                }
            }

            if (!foundOldInstance || activeTeamId == id) {
                if (activeTeamId == id) {
                    openApp.isMinimized = false;
                } else if (activeTeamId == be_app->Team()) {
                    openApp.isMinimized = foundOldInstance ? openApp.isMinimized : true;
                } else {
                    openApp.isMinimized = true;
                }
            }

            static bool sAlwaysTrue = true;
            openApp.openStateFlag = &sAlwaysTrue;
            openApp.minimizeStateFlag = &openApp.isMinimized;

            processedSignatures.push_back(appSignature);
            fTaskbarWindows.push_back(openApp);
        }
    }

    PlaceDockedApps(oldTaskbarWindows);

    // --- DETECT NORMAL/EXTERNAL APP CLOSURES ---
    if (fClosingAppTeam == -1) {
        for (const auto& oldWin : oldTaskbarWindows) {
            if (oldWin.notRunning) continue;
            bool stillRunning = false;
            for (const auto& newWin : fTaskbarWindows) {
                if (IsSameDockEntry(newWin, oldWin)) {
                    stillRunning = true;
                    break;
                }
            }

            if (!stillRunning) {
                bool anyCloseEffectEnabled = fEffectCloseBounceEnabled || fEffectCloseSpinEnabled ||
                                             fEffectCloseIllusionEnabled || fEffectCloseWobbleEnabled ||
                                             fEffectCloseExplodeEnabled || fEffectCloseMeltEnabled || fEffectCloseTornadoEnabled || fEffectCloseBubblesEnabled;

                if (anyCloseEffectEnabled) {
                    fClosingAppTeam = oldWin.teamId;
                    fClosingAppName = oldWin.title;
                    fCloseAnimationStartTime = SDL_GetTicks();

                    fTaskbarWindows.push_back(oldWin);
                    break;
                }
            }
        }
    }

    // Retain closing app in dock during animation
    if (fClosingAppTeam != -1) {
        uint32 elapsedTicks = SDL_GetTicks() - fCloseAnimationStartTime;
        if (elapsedTicks < CloseEffectDurationMs()) {
            bool foundInNewList = false;
            for (const auto& win : fTaskbarWindows) {
                if (win.teamId == fClosingAppTeam) {
                    foundInNewList = true;
                    break;
                }
            }
            if (!foundInNewList) {
                for (const auto& oldWin : oldTaskbarWindows) {
                    if (oldWin.teamId == fClosingAppTeam) {
                        fTaskbarWindows.push_back(oldWin);
                        break;
                    }
                }
            }
        } else {
            fClosingAppTeam = -1;
            fClosingAppName = "";
            fCloseAnimationStartTime = 0;
        }
    }

    // Clean up the textures no entry has any more
    std::set<GLuint> kept;
    for (const auto& newWin : fTaskbarWindows) kept.insert(newWin.icon.id);
    for (const auto& oldWin : oldTaskbarWindows) {
        if (oldWin.teamId == fClosingAppTeam) continue;

        if (oldWin.icon.id > 0 && kept.insert(oldWin.icon.id).second) {
            glDeleteTextures(1, &oldWin.icon.id);
        }
    }
}

// App CPU overlays: how much processor time each dock icon's app used lately, as a share of one processor (full: one
// processor or more). Asked twice a second; true while the bars have something new to show.
bool UpdateAppCpu() {
    if (!fShowAppCpu) {
        if (fAppCpu.empty()) return false;
        fAppCpu.clear();
        fAppCpuTeamTime.clear();
        return true;
    }
    const bigtime_t now = system_time();
    if (now - fAppCpuSampled >= 500000) {
        const bigtime_t span = fAppCpuTeamTime.empty() ? 0 : now - fAppCpuSampled;
        fAppCpuSampled = now;
        std::map<team_id, std::string> programs;   // every team's program
        team_info team;
        int32 cookie = 0;
        while (get_next_team_info(&cookie, &team) == B_OK) {
            const char* end = strchr(team.args, ' ');
            programs[team.team] = end != nullptr ? std::string(team.args, end - team.args) : std::string(team.args);
        }
        std::set<team_id> listed;
        for (const auto& item : fTaskbarWindows)
            for (team_id id : item.Teams()) listed.insert(id);
        std::map<team_id, bigtime_t> times;
        std::map<std::string, AppCpuLevel> levels;
        for (const auto& item : fTaskbarWindows) {
            if (item.notRunning) continue;
            std::vector<team_id> teams = item.Teams();
            // (a program that runs helpers of itself, as a browser does: theirs counts too. Not Wine's one program.)
            if (!IsWineSignature(item.signature) && programs.count(item.teamId) != 0) {
                const std::string& program = programs[item.teamId];
                if (program.size() > 1 && program[0] == '/' && program.size() < 60)
                    for (const auto& other : programs)
                        if (other.second == program && listed.count(other.first) == 0) teams.push_back(other.first);
            }
            bigtime_t used = 0;
            for (team_id id : teams) {
                team_usage_info usage;
                if (get_team_usage_info(id, B_TEAM_USAGE_SELF, &usage) != B_OK) continue;
                const bigtime_t total = usage.user_time + usage.kernel_time;
                times[id] = total;
                const auto before = fAppCpuTeamTime.find(id);
                if (before != fAppCpuTeamTime.end() && total > before->second) used += total - before->second;
            }
            AppCpuLevel level = fAppCpu[std::to_string(item.teamId)];
            level.target = span > 0 ? std::min(1.0f, static_cast<float>(used) / static_cast<float>(span)) : 0.0f;
            levels[std::to_string(item.teamId)] = level;
        }
        fAppCpu.swap(levels);
        fAppCpuTeamTime.swap(times);
    }
    // the bars glide to their new heights
    bool moving = false;
    for (auto& level : fAppCpu) {
        const float step = (level.second.target - level.second.shown) * 0.25f;
        if (std::fabs(step) > 0.002f) { level.second.shown += step; moving = true; }
        else level.second.shown = level.second.target;
    }
    return moving;
}

// The bar of an icon: a slim pill on its lower right, rising to half the icon's height. There is no trough: nothing shows
// while the app does nothing, and a dot at least while it does anything at all.
void DrawAppCpu(const TaskbarItem& item, const HaikuRect& icon, float size) {
    const auto found = fAppCpu.find(std::to_string(item.teamId));
    if (item.notRunning || found == fAppCpu.end() || found->second.shown <= 0.005f) return;
    const float level = found->second.shown;
    const float width = std::floor(std::max(5.0f, std::min(8.0f, size * 0.12f)) + 0.5f);
    const float height = std::floor(size * 0.5f + 0.5f);
    // (in from the edge, onto the picture: icons leave some room around it)
    const float left = std::floor(icon.left + size * 0.88f - width + 0.5f);
    const float bottom = std::floor(icon.top + size + 0.5f);
    const HaikuRect pill = { left, bottom - std::max(width, height * level), left + width, bottom };
    const float radius = gNavRoundedEdges ? width / 2.0f : 0.0f;
    float r = 0.2f, g = 1.0f, b = 0.2f;
    if (level >= 0.85f) { r = 1.0f; g = 0.27f; b = 0.2f; }
    else if (level >= 0.6f) { r = 1.0f; g = 0.82f; b = 0.12f; }
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    DrawGLRoundedRect(pill, radius, r, g, b, 0.95f, true);
    // (a thin dark rim keeps it clear on a green or bright picture; smoothed, it takes the steps off the round ends)
    glEnable(GL_LINE_SMOOTH);
    glHint(GL_LINE_SMOOTH_HINT, GL_NICEST);
    glLineWidth(1.2f);
    DrawGLRoundedRect(pill, radius, 0.03f, 0.2f, 0.03f, 0.6f, false);
    glDisable(GL_LINE_SMOOTH);
    glLineWidth(1.0f);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

// Docked apps come first, after Tracker, in the order they were docked; one that is not running has its dimmed icon there.
void PlaceDockedApps(const std::vector<TaskbarItem>& oldItems) {
    BAutolock dockedLock(gDockedLock);
    if (gDockedApps.empty()) return;
    std::vector<TaskbarItem> ordered;
    for (const auto& item : fTaskbarWindows)
        if (item.signature == "application/x-vnd.Be-TRAK") ordered.push_back(item);
    bool kept = false;
    for (auto& docked : gDockedApps) {
        const std::string key = docked.Key();
        bool running = false;
        for (const auto& item : fTaskbarWindows) {
            if (item.dockKey != key) continue;
            ordered.push_back(item);
            running = true;
            // A Windows program docked without its icon (on Vitruvian, what the dock keeps of it is the window server's
            // copy): the picture saved for the team that runs now is kept for when it does not.
            if (MayHaveSavedWineIcon(docked.signature)
                && (docked.wineIcon.empty() || access(docked.wineIcon.c_str(), R_OK) != 0))
                kept = KeepWineIcon(item.teamId, docked) || kept;
        }
        if (running) continue;

        TaskbarItem waiting;
        waiting.title = DockedLabel(docked);
        waiting.signature = docked.signature;
        waiting.teamId = docked.placeholderId;
        waiting.windowIndex = 0;
        waiting.dockKey = key;
        waiting.notRunning = true;
        waiting.isMinimized = true;
        waiting.hasVisibleWindows = false;
        waiting.icon = HaikuTexture();
        waiting.iconKey = key;
        waiting.iconStamp = AppIconStamp(key);
        for (const auto& old : oldItems)
            if (old.dockKey == key && old.icon.id > 0 && old.iconStamp == waiting.iconStamp) { waiting.icon = old.icon; break; }
        if (waiting.icon.id == 0 && waiting.iconStamp != 0) waiting.icon = LoadAppIconTexture(key);
        if (waiting.icon.id == 0 && !docked.wineIcon.empty()) waiting.icon = LoadSavedWineIcon(docked.wineIcon);
        if (waiting.icon.id == 0) waiting.icon = LoadIconFromNode(docked.path.c_str(), 128);
        if (waiting.icon.id == 0) waiting.icon = LoadIconFromNode(HdPath("/boot/system/apps/AboutSystem"), 128);
        static bool sAlwaysTrue = true;
        waiting.openStateFlag = &sAlwaysTrue;
        waiting.minimizeStateFlag = nullptr;
        ordered.push_back(waiting);
    }
    for (const auto& item : fTaskbarWindows)
        if (item.signature != "application/x-vnd.Be-TRAK" && item.dockKey.empty()) ordered.push_back(item);
    fTaskbarWindows = ordered;
    if (kept) SaveConfiguration();
}


	struct TrackerMenuArgs {
	    HaikuGlDesktopEngine* engine;
	    int32 winX;
	    int32 winY;
	    int32 winBottom; // live screen-space bottom edge of the dock window, for top-anchored placement
	    int32 mouseX;
	    int32 mouseY;
	    float currentDockH;
	    float popupCenterY; // icon's own vertical center in screen space, so the popup opens over the icon
	};


	// --- SnakeTracker rounded popup menus (same hand-over Cricket does) ---
	// With SnakeTracker's look in all programs on, a popup menu is a pill with rounded corners, which needs the screen behind it taken
	// just before it opens. SnakeControlLook keeps the pictures; it is found by name in this program's images. Not there: nothing happens.
	struct SnakeMenuTiles {
	    static inline bool sLooked = false;
	    static inline void (*sBeginChain)(bool (*)(BMenu*)) = nullptr;
	    static inline void (*sAddTile)(BBitmap*, BRect) = nullptr;
	    static inline bool (*sWantsTile)(BMenu*) = nullptr;
	    static bool AnyMenu(BMenu*) { return true; }
#ifdef IS_HAIKU_32BIT
	    // Reading the whole screen back takes seconds on a 32-bit machine's framebuffer (3.4 s on an Atom with VESA), too long to wait
	    // for as a menu opens. So it is read in a thread after a menu has closed (nothing of it is on the screen then), and that
	    // picture is what the next menu is given (a copy: the look keeps and frees what it is given). It can be a little old: it is
	    // only what shows at the rounded corners.
	    static inline BLocker sCacheLock;
	    static inline BBitmap* sCache = nullptr;
	    static inline int32 sCaching = 0;
	    static inline bool sWholeGiven = false;   // this chain has the whole screen already
	    static int32 CacheThread(void* delayMs) {
	        snooze(static_cast<bigtime_t>(reinterpret_cast<intptr_t>(delayMs)) * 1000);
	        BScreen screen(B_MAIN_SCREEN_ID);
	        BBitmap* whole = nullptr;
	        if (screen.IsValid()) {
	            // In strips, with a pause between: one read of the whole screen keeps app_server busy for seconds, in which nothing
	            // else it is asked (the next menu's window, say) is answered.
	            const BRect frame = screen.Frame();
	            const int32 kRows = 24;
	            for (int32 top = static_cast<int32>(frame.top); top <= static_cast<int32>(frame.bottom); top += kRows) {
	                BRect strip(frame.left, top, frame.right, std::min<float>(top + kRows - 1, frame.bottom));
	                BBitmap* part = nullptr;
	                if (screen.GetBitmap(&part, false, &strip) != B_OK || part == nullptr) { delete whole; whole = nullptr; break; }
	                if (whole == nullptr) {
	                    whole = new BBitmap(frame, part->ColorSpace());
	                    if (whole->InitCheck() != B_OK) { delete whole; delete part; whole = nullptr; break; }
	                }
	                const int32 rows = static_cast<int32>(part->Bounds().Height()) + 1;
	                const int32 bytes = std::min(part->BytesPerRow(), whole->BytesPerRow());
	                for (int32 row = 0; row < rows; row++)
	                    memcpy(static_cast<uint8*>(whole->Bits()) + (top - static_cast<int32>(frame.top) + row) * whole->BytesPerRow(),
	                        static_cast<uint8*>(part->Bits()) + row * part->BytesPerRow(), bytes);
	                delete part;
	                snooze(60000);
	            }
	        }
	        if (whole != nullptr) {
	            sCacheLock.Lock();
	            delete sCache;
	            sCache = whole;
	            sCacheLock.Unlock();
	        }
	        atomic_set(&sCaching, 0);
	        return B_OK;
	    }
	    static void RefreshCache(int32 delayMs) {
	        if (atomic_test_and_set(&sCaching, 1, 0) != 0) return;
	        const thread_id thread = spawn_thread(CacheThread, "menu screen picture", B_LOW_PRIORITY,
	            reinterpret_cast<void*>(static_cast<intptr_t>(delayMs)));
	        if (thread < 0) { atomic_set(&sCaching, 0); return; }
	        resume_thread(thread);
	    }
	    static BBitmap* CopyOfCache() {
	        BAutolock lock(sCacheLock);
	        return sCache != nullptr ? new BBitmap(sCache) : nullptr;
	    }
#endif
	    static bool UsingSnakeLibtracker() {
	        image_info info; int32 cookie = 0;
	        while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK)
	            if (strstr(info.name, "SnakeTracker/lib/libtracker.so") != nullptr) return true;
	        return false;
	    }
	    static void Find() {
	        if (sLooked) return;
	        sLooked = true;
	        image_info info; int32 cookie = 0;
	        while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
	            if (strstr(info.name, "SnakeControlLook") == nullptr) continue;
	            get_image_symbol(info.id, "snake_begin_menu_chain", B_SYMBOL_TYPE_TEXT, (void**)&sBeginChain);
	            get_image_symbol(info.id, "snake_add_menu_tile", B_SYMBOL_TYPE_TEXT, (void**)&sAddTile);
	            get_image_symbol(info.id, "snake_wants_tile", B_SYMBOL_TYPE_TEXT, (void**)&sWantsTile);
	        }
	    }
	    static void Tile(BRect region) {
	        BScreen screen(B_MAIN_SCREEN_ID);
	        if (!screen.IsValid()) return;
	        BRect r(floorf(region.left), floorf(region.top), ceilf(region.right), ceilf(region.bottom));
	        r = r & screen.Frame();
	        if (!r.IsValid()) return;
	        BBitmap* bm = nullptr;
	        if (screen.GetBitmap(&bm, false, &r) != B_OK || bm == nullptr) return;
	        sAddTile(bm, r);   // takes the picture
	    }
	    // Reading the screen back is slow (about 0.9 s for two monitors on NVIDIA), so a menu whose submenus are the program's
	    // own (the CPU graph's) takes only each level's own place: the root here, a submenu as it opens (Level).
	    static void BeginAt(BMenu* menu, BPoint where) {
	        Find();
	        if (sBeginChain == nullptr || sAddTile == nullptr || sWantsTile == nullptr) return;
	        sBeginChain(AnyMenu);
	        if (!sWantsTile(menu)) return;
#ifdef IS_HAIKU_32BIT
	        // (the screen as it was read after the last menu closed covers every level: nothing more is read for this chain)
	        sWholeGiven = false;
	        if (BBitmap* whole = CopyOfCache()) {
	            sAddTile(whole, BScreen(B_MAIN_SCREEN_ID).Frame());
	            sWholeGiven = true;
	            return;
	        }
#endif
	        TileRoot(menu, where);
	    }
	    static void TileRoot(BMenu* menu, BPoint where) {
	        float width = 250, height = 300;
	        menu->GetPreferredSize(&width, &height);
	        const BRect f = BScreen(B_MAIN_SCREEN_ID).Frame();
	        float left = std::max(std::min(where.x, f.right + 1 - width), f.left);
	        float top = std::max(std::min(where.y, f.bottom + 1 - height), f.top);
	        Tile(BRect(left - 8, top - 8, left + width + 48, top + height + 48));
	    }
	    // A submenu that is in its window but not on the screen yet: it opens beside its parent's item (to the left when there
	    // is no room on the right), moved up when it would pass the bottom of the screen.
	    static void Level(BMenu* menu) {
#ifdef IS_HAIKU_32BIT
	        if (sWholeGiven) return;
#endif
	        if (sBeginChain == nullptr || sAddTile == nullptr || sWantsTile == nullptr || !sWantsTile(menu)) return;
	        BMenu* parent = menu->Supermenu();
	        BMenuItem* item = menu->Superitem();
	        if (parent == nullptr || item == nullptr || !parent->LockLooper()) return;
	        const BRect beside = parent->Window()->Frame();
	        const BPoint row = parent->ConvertToScreen(item->Frame().LeftTop());
	        parent->UnlockLooper();
	        float width = 0, height = 0;
	        menu->GetPreferredSize(&width, &height);
	        const BRect f = BScreen(B_MAIN_SCREEN_ID).Frame();
	        float left = beside.right;
	        if (left + width > f.right) left = std::max(beside.left - width, f.left);
	        const float top = std::max(std::min(row.y, f.bottom - height), f.top);
	        Tile(BRect(left - 16, top - 16, left + width + 16, top + height + 16));
	    }
	    // menu is about to open with its top left at where: begin a chain, take the screen behind it and a strip to its right (submenus)
	    static void Begin(BMenu* menu, BPoint where) {
	        Find();
	        if (sBeginChain == nullptr || sAddTile == nullptr || sWantsTile == nullptr) return;
	        sBeginChain(AnyMenu);
	        if (!sWantsTile(menu)) return;
	        // The submenus are Haiku's own BNavMenu (they cannot be hooked as they open), so the whole screen is taken: whichever
	        // level opens wherever, the picture behind it is there.
	        // With SnakeTracker's libtracker the submenus take their own pictures as they open, and the root's is just its place.
	        if (UsingSnakeLibtracker()) {
	            TileRoot(menu, where);
	        } else {
#ifdef IS_HAIKU_32BIT
	            // The whole screen as it was read after the last menu closed, when there is one (see CacheThread); otherwise, the first
	            // time, the menu's place and room for its first submenu to the right and below only (the rest is read for the next).
	            BBitmap* whole = CopyOfCache();
	            if (whole != nullptr) {
	                sAddTile(whole, BScreen(B_MAIN_SCREEN_ID).Frame());
	                return;
	            }
	            float width = 250, height = 300;
	            menu->GetPreferredSize(&width, &height);
	            const BRect f = BScreen(B_MAIN_SCREEN_ID).Frame();
	            float left = std::max(std::min(where.x, f.right + 1 - width), f.left);
	            float top = std::max(std::min(where.y, f.bottom + 1 - height), f.top);
	            Tile(BRect(left - 8, top - 8, left + width + 300, top + height + 300));
#else
	            Tile(BScreen(B_MAIN_SCREEN_ID).Frame());
#endif
	        }
	    }
	};

	// 2. UPDATED BACKGROUND THREAD FUNCTION
	static int32 SpawnTrackerMenuThread(void* cookie) {
	    TrackerMenuArgs* args = static_cast<TrackerMenuArgs*>(cookie);

	    BMessenger trackerMessenger("application/x-vnd.Be-TRAK");

	    entry_ref rootRef;
	    BEntry rootEntry(HdPath("/boot/"));
	    if (rootEntry.GetRef(&rootRef) != B_OK) {
	        args->engine->fTrackerMenuIsActive = false; // Release safety latch
	        delete args;
	        return B_ERROR;
	    }

	    BPopUpMenu* navMenuWrapper = new BPopUpMenu("", false, false);
	    navMenuWrapper->SetRadioMode(false);

	    const bigtime_t tMenu0 = system_time();
	    BPrivate::BNavMenu* asyncNavMenu = new BPrivate::BNavMenu("TempNav", B_REFS_RECEIVED, trackerMessenger);
	    asyncNavMenu->SetNavDir(&rootRef);

	    asyncNavMenu->AttachedToWindow();
	    snooze(10000);

	    int32 totalNavItems = asyncNavMenu->CountItems();
	    if (totalNavItems > 0) {
	        for (int32 idx = 0; idx < totalNavItems; ++idx) {
	            BMenuItem* extractedItem = asyncNavMenu->RemoveItem(static_cast<int32>(0));
	            if (extractedItem) {
	                navMenuWrapper->AddItem(extractedItem);
	            }
	        }
	    } else {
	        navMenuWrapper->AddItem(new BMenuItem("Open Tracker /boot/", new BMessage(B_REFS_RECEIVED)));
	    }

	    DebugLog("[tracker menu] BNavMenu filled in %lld ms\n", (long long)((system_time() - tMenu0) / 1000));
	    float anchoredMenuX = static_cast<float>(args->winX + args->mouseX) - 45.0f;
	    if (anchoredMenuX < PrimaryLeft()) anchoredMenuX = PrimaryLeft() + 5.0f;

	    // Open the popup centered right over the icon's own vertical midpoint,
	    // regardless of whether the dock is pinned to the top or bottom of the screen.
	    float anchoredMenuY = args->popupCenterY;
	    BPoint screenClickPoint(anchoredMenuX, anchoredMenuY);

	    // BLOCKING CALL (Inside background thread only): Freezes safely until user chooses or clicks away
		const bigtime_t tTile0 = system_time();
		SnakeMenuTiles::Begin(navMenuWrapper, screenClickPoint);
		DebugLog("[tracker menu] screen tile taken in %lld ms\n", (long long)((system_time() - tTile0) / 1000));
		BMenuItem* chosenAction = navMenuWrapper->Go(screenClickPoint, false, false);

		args->engine->fLastTrackerMenuCloseTime = SDL_GetTicks();
		args->engine->fTrackerMenuIsActive = false;
#ifdef IS_HAIKU_32BIT
		SnakeMenuTiles::RefreshCache(600);   // (after the menu's windows are gone from the screen)
#endif

		if (chosenAction != nullptr) {
            BMessage* actionMsg = chosenAction->Message();
            if (actionMsg != nullptr && actionMsg->what == B_REFS_RECEIVED) {
                if (trackerMessenger.IsValid()) {
                    trackerMessenger.SendMessage(actionMsg);

                    // --- TRIGGER BOUNCE/POP ANIMATION HERE ---
                    team_id trackerTeam = -1;
                    app_info trackerInfo;
                    if (be_roster->GetAppInfo("application/x-vnd.Be-TRAK", &trackerInfo) == B_OK) {
                        trackerTeam = trackerInfo.team;
                    }
                    args->engine->fEffectAppTeam = trackerTeam;
                    args->engine->fEffectAppName = "";
                    args->engine->fEffectAnimationStartTime = SDL_GetTicks();
                    // ------------------------------------------
                }
            }
        }

	    delete asyncNavMenu;
	    delete navMenuWrapper;
	    delete args;
	    return B_OK;
	}



	// Shared by RenderFrame() and HandleMouseClick() so the drawn tile grid and the
	// click hit-testing always agree on how many rows/columns the switcher has.
	void GetWorkspaceGridLayout(int& outCols, int& outRows, int& outCount) {
		outCount = static_cast<int>(count_workspaces());
		if (outCount < 1) outCount = 1;
		outCols = static_cast<int>(std::ceil(std::sqrt(static_cast<float>(outCount))));
		if (outCols < 1) outCols = 1;
		outRows = static_cast<int>(std::ceil(static_cast<float>(outCount) / outCols));
		if (outRows < 1) outRows = 1;
	}

	void HandleMouseClick(int x, int y, int button) {

	    // Sync global mouse variables to match click coordinates
	    fMouseX = x;
	    fMouseY = y;

	    if (button == SDL_BUTTON_RIGHT && ShowSeparatorMenu(static_cast<float>(x), static_cast<float>(y))) return;



	    // =========================================================================
	    // DYNAMIC SYSTEM TRAY INTERCEPTOR & SERIALIZED PROPERTY INSPECTOR (NON-BLOCKING)
	    // =========================================================================
	    if (showSystemTray) {
		    for (const auto& item : fLiveTrayItems) {
		        if (item.currentRenderWidth <= 0.0f || item.name == kEyeballsItemName || IsHostedTrayItem(item.name)) continue;

		        if (x >= item.currentRenderX && x <= (item.currentRenderX + item.currentRenderWidth) &&
		   		    y >= item.currentRenderTop && y <= (item.currentRenderTop + item.currentRenderHeight)) {

		            BMessenger deskbarMessenger("application/x-vnd.be-tskb");
		            if (deskbarMessenger.IsValid()) {

		                // Every tray item gets the click itself, so it shows its own menu and does what it does in the
		                // Deskbar, whatever app it is. The menus made here for a few items (the network, the media icon,
		                // ProcessController, SuperMusicThingy) are only used when HDESKTOP_TRAY_OWN_MENUS is in the
		                // environment.
		                static const bool useOwnMenus = (getenv("HDESKTOP_TRAY_OWN_MENUS") != nullptr);
		                const bool hasOwnMenu = useOwnMenus && (item.name == "ProcessController" || item.name == "ProcessControllerView" ||
		                                         item.name == "NetworkStatus" || item.name == kSystemVolumeItemName ||
		                                         item.name == "SuperMusicTrayIcon" || item.name == "HaikuSuperMusicThingy");
		                if (!hasOwnMenu && (button == SDL_BUTTON_LEFT || button == SDL_BUTTON_RIGHT || button == SDL_BUTTON_MIDDLE)) {
		                    int forwardWinX = 0;
		                    if (gDockNativeWindow != nullptr) {
		                        forwardWinX = (int)gDockNativeWindow->Frame().left;
		                    } else {
		                        SDL_Window* focusWin = SDL_GetMouseFocus();
		                        int unusedY = 0;
		                        if (focusWin) SDL_GetWindowPosition(focusWin, &forwardWinX, &unusedY);
		                    }
		                    TrayForwardArgs* forward = new TrayForwardArgs();
		                    forward->itemId = item.internalId;
		                    forward->buttons = (button == SDL_BUTTON_LEFT) ? 1 : (button == SDL_BUTTON_RIGHT) ? 2 : 4;
		                    forward->screenX = (float)forwardWinX + item.currentRenderX + (item.currentRenderWidth / 2.0f);
		                    forward->screenY = item.currentRenderTop + (item.currentRenderHeight / 2.0f);
		                    thread_id forwardThread = spawn_thread([](void* data) -> int32 {
		                        TrayForwardArgs* a = static_cast<TrayForwardArgs*>(data);
		                        ForwardClickToTrayItem(a->itemId, a->buttons, a->screenX, a->screenY);
		                        if (a->itemId == kDeskbarClockItemId) {
		                            const float clearance = fBaseIconSize * fIconZoom / 2.0f + 8.0f;
		                            // (a menu was asked for: the calendar may be chosen from it a while later)
		                            BringClockCalendar(a->screenX,
		                                a->screenY + (gDockLocation == kDockLocationTop ? clearance : -clearance),
		                                a->buttons == 1 ? 2000000 : 20000000);
		                        }
		                        delete a;
		                        return B_OK;
		                    }, "tray_click_forward", B_NORMAL_PRIORITY, forward);
		                    if (forwardThread >= B_OK) resume_thread(forwardThread); else delete forward;
		                    return;
		                }

		                // =========================================================================
		                // CASE A: RIGHT-CLICK -> ASYNCHRONOUS DESKBAR REPLICANT MENU RESOLVER
		                // =========================================================================
		                if (button == SDL_BUTTON_RIGHT) {
                            uint32 currentClickTick = SDL_GetTicks();

                            // Reused sequential toggle shield
                            if (currentClickTick - fLastTrackerMenuCloseTime < 150) {
                                fLastTrackerMenuCloseTime = 0;
                                return;
                            }

                            // Reused active menu latch check
                            if (fTrackerMenuIsActive) {
                                return;
                            }

                            fTrackerMenuIsActive = true;
                            ClosePillPopup();   // one popup at a time
                            int winX = 0, winY = 0;
                            //int32 winX = 0, winY = 0;
                            SDL_Window* activeWin = SDL_GetMouseFocus();
                            if (activeWin) {
                                SDL_GetWindowPosition(activeWin, &winX, &winY);
                            }
                            if (gDockNativeWindow != nullptr) {
                                winX = (int)gDockNativeWindow->Frame().left;
                                winY = (int)gDockNativeWindow->Frame().top;
                            }

                            // Package specialized isolated heap variables for the background thread context
                            SystrayMenuArgs* args = new SystrayMenuArgs();
                            args->engine = this;
                            args->winX = winX;
                            args->winY = winY;
                            args->mouseX = x;
                            args->mouseY = y;
                            args->itemName = item.name; // Deep string copy guarantees memory protection
                            args->popupCenterX = item.currentRenderX + (item.currentRenderWidth / 2.0f);
                            args->popupCenterY = item.currentRenderTop + (item.currentRenderWidth / 2.0f);

                            // SELF-CONTAINED INLINE THREAD POINTER
                            int32 (*inlineSystrayFunc)(void*) = [](void* data) -> int32 {
                                SystrayMenuArgs* threadArgs = static_cast<SystrayMenuArgs*>(data);
                                if (!threadArgs || !threadArgs->engine) {
                                    delete threadArgs;
                                    return B_ERROR;
                                }

                                BMessenger deskbarMessenger("application/x-vnd.be-tskb");
                                if (deskbarMessenger.IsValid()) {

                                    BMessage menuRequest(B_GET_PROPERTY);
                                    menuRequest.AddSpecifier("Menu");
                                    menuRequest.AddSpecifier("Replicant", threadArgs->itemName.c_str());
                                    menuRequest.AddSpecifier("View", "Status");
                                    menuRequest.AddSpecifier("View", "Deskbar");

                                    BMessage menuReply;
                                    // Synchronous query happens entirely inside this worker thread context!
                                    if (deskbarMessenger.SendMessage(&menuRequest, &menuReply) == B_OK) {

                                        PillPopupMenu* localMenu = new PillPopupMenu("SystrayContext", false, false);
                                        localMenu->SetRadioMode(false);

                                        BMessage archivedItem;
                                        int32 itemIdx = 0;
                                        bool foundItems = false;

                                        while (menuReply.FindMessage("item", itemIdx, &archivedItem) == B_OK ||
                                               menuReply.FindMessage("_items", itemIdx, &archivedItem) == B_OK) {

                                            const char* label = nullptr;
                                            if (archivedItem.FindString("label", &label) == B_OK && label != nullptr) {
                                                BMessage* forwardMsg = new BMessage(archivedItem);
                                                localMenu->AddItem(new BMenuItem(label, forwardMsg));
                                                foundItems = true;
                                            }
                                            archivedItem.MakeEmpty();
                                            itemIdx++;
                                        }

										if (!foundItems) {
										    if (threadArgs->itemName == "ProcessController" || threadArgs->itemName == "ProcessControllerView") {
										        localMenu->AddItem(new BMenuItem("Memory Usage Profiles...", new BMessage('act2')));
										    } else if (threadArgs->itemName == "NetworkStatus") {
										        localMenu->AddItem(new BMenuItem("Open Network Preferences...", new BMessage('net1')));
										    } else if (threadArgs->itemName == kSystemVolumeItemName) {
										        localMenu->AddItem(new BMenuItem("Open Audio Mixer Preferences...", new BMessage('aud1')));
										    } else if (threadArgs->itemName == "SuperMusicTrayIcon" || threadArgs->itemName == "HaikuSuperMusicThingy") {
										        // --- MATCHING NATIVE HAIKUSUPERMUSICTHINGY MENU STRUCTURE & TAB ROUTING ---

										        // 1. Show Player (Targets Radio Tab)
										        BMessage* showMsg = new BMessage('atry');
										        showMsg->AddString("target_tab", "radio");
										        localMenu->AddItem(new BMenuItem("Show Player", showMsg));

										        localMenu->AddSeparatorItem();

										        // 2. Navigation Tabs
										        BMessage* stationsMsg = new BMessage('atry');
										        stationsMsg->AddString("target_tab", "stations");
										        localMenu->AddItem(new BMenuItem("Stations", stationsMsg));

										        BMessage* favsMsg = new BMessage('atry');
										        favsMsg->AddString("target_tab", "favorites");
										        localMenu->AddItem(new BMenuItem("Favorites", favsMsg));

										        BMessage* eqMsg = new BMessage('atry');
										        eqMsg->AddString("target_tab", "eq");
										        localMenu->AddItem(new BMenuItem("Config", eqMsg));

										        localMenu->AddSeparatorItem();

										        // 3. Playback Controls
										        localMenu->AddItem(new BMenuItem("Shuffle", new BMessage('shuf')));
										        localMenu->AddItem(new BMenuItem("Pause", new BMessage('paus')));
										        localMenu->AddItem(new BMenuItem("Stop", new BMessage('stop')));

										        localMenu->AddSeparatorItem();

										        // 4. Quit Option
										        localMenu->AddItem(new BMenuItem("Quit", new BMessage(B_QUIT_REQUESTED)));
										    }
										}

										// Open the popup centered right over the tray icon itself.
										float anchoredMenuX = static_cast<float>(threadArgs->winX) + threadArgs->popupCenterX;
										float anchoredMenuY = threadArgs->popupCenterY;
										BPoint screenClickPoint(anchoredMenuX, anchoredMenuY);
										PillDockAnchor(localMenu, anchoredMenuY, &screenClickPoint);

										BMenuItem* chosenItem = localMenu->Go(screenClickPoint, false, false);

										if (chosenItem != nullptr) {
										    BMessage* choiceAction = chosenItem->Message();
										    if (choiceAction != nullptr) {
										        if (choiceAction->what == 'act2') {
										            std::system(HdPath("/boot/system/apps/ActivityMonitor &"));
										        } else if (choiceAction->what == 'net1') {
										            std::system(HdPath("/boot/system/preferences/Network &"));
										        } else if (choiceAction->what == 'aud1') {
										            std::system(HdPath("/boot/system/preferences/Media &"));
										        } else if (choiceAction->what == 'atry' ||
										                   choiceAction->what == 'shuf' ||
										                   choiceAction->what == 'paus' ||
										                   choiceAction->what == 'stop' ||
										                   choiceAction->what == B_QUIT_REQUESTED) {

										            BMessenger musicApp("application/x-vnd.HaikuSuperMusicThingy");

										            // Auto-launch app using be_roster if it is not currently running
										            if (!musicApp.IsValid()) {
										                status_t launchErr = be_roster->Launch("application/x-vnd.HaikuSuperMusicThingy");
										                if (launchErr == B_OK || launchErr == B_ALREADY_RUNNING) {
										                    musicApp = BMessenger("application/x-vnd.HaikuSuperMusicThingy");
										                }
										            }

										            // Forward the full BMessage payload (including "target_tab")
										            if (musicApp.IsValid()) {
										                musicApp.SendMessage(choiceAction);
										            }
										        } else {
										            BMessenger replicantTarget("application/x-vnd.be-tskb");
										            replicantTarget.SendMessage(choiceAction);
										        }
										    }
										}
										delete localMenu;
                                    }
                                }

                                // Reset structural security latches safely upon loop completion
                                threadArgs->engine->fLastTrackerMenuCloseTime = SDL_GetTicks();
                                threadArgs->engine->fTrackerMenuIsActive = false;

                                delete threadArgs;
                                return B_OK;
                            };

                            thread_id menuThread = spawn_thread(inlineSystrayFunc, "async_systray_menu", B_NORMAL_PRIORITY, args);
                            if (menuThread >= B_OK) {
                                resume_thread(menuThread);
                            } else {
                                fTrackerMenuIsActive = false;
                                delete args;
                            }
		                }
		                // =========================================================================
		                // CASE B: LEFT-CLICK -> RESILIENT PREFERENCE PANEL LAUNCHERS (NON-BLOCKING)
		                // =========================================================================
		                else if (button == SDL_BUTTON_LEFT) {
		                    if (item.name == kSystemVolumeItemName) {
		                        std::system(HdPath("/boot/system/preferences/Media &"));
		                    } else if (item.name == "NetworkStatus") {
		                        std::system(HdPath("/boot/system/preferences/Network &"));
		                    } else if (item.name == "ProcessController" || item.name == "ProcessControllerView") {
		                        //std::system("/boot/system/apps/ProcessController &");
		                    } else if (item.name == "SuperMusicTrayIcon") {
		                        std::system(HdPath("/boot/system/apps/HaikuSuperMusicThingy &"));
		                    }
		                }
		            }
		            return; // Intercept event completely!
		        }
		    }
	    }



	    // =========================================================================
	    // CACHED VOLUME SLIDER INTERACTION INTERCEPTOR (SINGLE-CLICK SYNCED)
	    // =========================================================================
	    bool isClickOverSlider = VolumeSliderShown() && (x >= fCachedVolLeft && x <= (fCachedVolLeft + fCachedVolWidth) &&
	                              y >= fCachedVolTop && y <= (fCachedVolTop + fCachedVolHeight));

	    if (isClickOverSlider) {
	        // CASE A: MIDDLE MOUSE BUTTON CENTER-CLICK -> TOGGLE MUTE STATE
	        if (button == SDL_BUTTON_MIDDLE) {
	            if (fCurrentVolumeLevel > 0.0f) {
	                fPreMuteVolumeLevel = fCurrentVolumeLevel;
	                fCurrentVolumeLevel = 0.0f;
	            } else {
	                fCurrentVolumeLevel = (fPreMuteVolumeLevel > 0.0f) ? fPreMuteVolumeLevel : 0.2f;
	            }

	            SetHaikuMixerVolume(fCurrentVolumeLevel);
	            return; // Intercept event completely
	        }

	        // =========================================================================
	        // FIX: LEFT MOUSE BUTTON SINGLE-CLICK -> OPEN MEDIA PREFERENCES
	        // Matches the behavior of the Clock and CPU graph seamlessly!
	        // =========================================================================
	        if (button == SDL_BUTTON_LEFT) {
	            // Track mouse down coordinates to distinguish a quick tap from a drag gesture
	            static int initialClickX = -1;

	            // If the user clicked inside the bar but didn't drag back and forth across
	            // the capsule track (e.g., variance is less than 4 horizontal screen pixels),
	            // we process it as a native single click.
	            if (initialClickX == -1 || std::abs(x - initialClickX) < 4) {
	                std::system(HdPath("/boot/system/preferences/Media &"));
	                initialClickX = -1; // Reset tap latch
	                return; // Intercept event completely, prevent launcher execution bypass below
	            }
	            initialClickX = x;
	        }
	    }

        // =========================================================================
        // 3. TASKBAR-ENABLED DOCK WIDTH GEOMETRY CALCULATIONS (UNIFIED ZOOM PIPELINE)
        // =========================================================================
        // FIXED SIZING PIPELINE: Replaced the hardcoded '48.0f' float limits completely
        // with your live fBaseIconSize configuration setting variable!
        float baseSize = fIconSizeSetting;
        float padding  = 12.0f;

        size_t baselineLaunchersCount = fDesktopItems.size() + 1;

        size_t activeWindowsCount = 0;
        for (const auto& w : fTaskbarWindows) {
            if (*w.openStateFlag == true) activeWindowsCount++;
        }

        size_t totalIconsCount = baselineLaunchersCount + activeWindowsCount;

        // Configuration variables for the status widgets (Now scales dynamically relative to icon size changes!)
        float clockSectionPadding = 24.0f;
        float cpuGraphWidth       = 60.0f;
        float workspaceGraphWidth = 60.0f;
        float separatorGapPadding = 16.0f;

        // FIXED SIZING: The trash bin launcher now scales uniformly alongside your application icons
        float baseTrashSize       = fIconSizeSetting;
        float baseVolumeWidth     = 44.0f; // Slider horizontal layout width footprint allocation

        // Arrays to store real-time calculations for EVERY component
        std::vector<float> dynamicWidths;
        std::vector<float> dynamicScales;
        float maxDockHeight = baseSize;

        // -------------------------------------------------------------------------
        // PASS 1: PROGRESSIVE MULTI-PASS COORDINATE RE-ANCHORING
        // -------------------------------------------------------------------------

        float totalCalculatedWidth = 0.0f;
        // Zoom is measured against each element's *resting* (unzoomed) center,
        // not its zoomed one. Measuring against the zoomed layout fed back on
        // itself -- an element growing shifts its neighbours, which changes
        // their distance to the cursor, which changes their zoom -- and never
        // settled, which showed up as jitter, worst on the widgets farthest
        // from the dock's center. Pass 0 lays everything out at rest (scale 1)
        // and records those centers; pass 1 applies the zoom they imply.
        std::vector<float> restCenters;
        int fitSteps = 0;
        for (int convergencePass = 0; convergencePass < 2; ++convergencePass) {
            size_t zoomSlot = 0;
            auto ZoomCenterX = [&](float liveCenterX) -> float {
                if (convergencePass == 0) {
                    restCenters.push_back(liveCenterX);
                    return 1.0e9f; // far away -> scale 1 while measuring the rest layout
                }
                return (zoomSlot < restCenters.size()) ? restCenters[zoomSlot++] : liveCenterX;
            };
            dynamicWidths.clear();
            dynamicScales.clear();
            maxDockHeight = baseSize;

            // Start reading layouts from a relative left offset margin
            float progressiveX = (fWidth / 2.0f) - (totalCalculatedWidth / 2.0f);

            // 1. Process standard app launchers & active window indicators (2D SMOOTH FIX)
            for (size_t i = 0; i < totalIconsCount; ++i) {
                progressiveX += SeparatorRoomBefore(IconSpanKey(i, baselineLaunchersCount));
                float approxCenterX = progressiveX + (baseSize / 2.0f);

                // Calculate the visual center point of the icon on the Y axis
                float approxCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                // Compute independent delta vectors
                float distanceX = std::abs(fMouseX - ZoomCenterX(approxCenterX));
                float distanceY = std::abs(fMouseY - approxCenterY);

                // Calculate true 2D hypotenuse distance from the mouse to the center of the icon
                float distance2D = std::sqrt(distanceX * distanceX + distanceY * distanceY);

                float scale = 1.0f;
                if (gDockZoomEngage > 0.0f && distance2D < kDockZoomReach) {
                    scale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distance2D);
                }

                float finalSize = baseSize * scale;
                dynamicWidths.push_back(finalSize);
                dynamicScales.push_back(scale);

                if (finalSize > maxDockHeight) maxDockHeight = finalSize;
                progressiveX += finalSize + padding;
            }



            if (totalIconsCount > 0) progressiveX -= padding;

            // Account for the structural native app split divider
            if (activeWindowsCount > 0) {
                progressiveX += LaunchersSeparatorRoom();
            }


            // =========================================================================
            // PROCESS HAIKU TRASH CAN COMPONENT METRICS (2D SMOOTH FIX)
            // =========================================================================
            progressiveX += padding + TrashSeparatorRoom();
            float approxTrashCenterX = progressiveX + (baseTrashSize / 2.0f);

            // Calculate the spatial center point of the Trash Can icon on the Y axis
            float approxTrashCenterY = DockEdgeY(10.0f + (baseTrashSize / 2.0f));

            // Compute separate directional delta vectors
            float distanceTrashX = std::abs(fMouseX - ZoomCenterX(approxTrashCenterX));
            float distanceTrashY = std::abs(fMouseY - approxTrashCenterY);

            // Calculate true 2D distance using the hypotenuse formula
            float distanceTrash2D = std::sqrt(distanceTrashX * distanceTrashX + distanceTrashY * distanceTrashY);

            float trashScale = 1.0f;
            if (gDockZoomEngage > 0.0f && distanceTrash2D < kDockZoomReach) {
                trashScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceTrash2D);
            }

            float finalTrashSize = baseTrashSize * trashScale;
            dynamicWidths.push_back(finalTrashSize);
            dynamicScales.push_back(trashScale);
            if (finalTrashSize > maxDockHeight) maxDockHeight = finalTrashSize;
            progressiveX += finalTrashSize;


   	    	// =========================================================================
	        // DYNAMIC SYSTEM TRAY SLOT WIDTH PARAMETER (2D SMOOTH FIX)
	        // NOTE: Uses 6.0f internal spacing to match your main RenderFrame pipeline!
	        // =========================================================================
	        if (showSystemTray) {
            	// Run our throttled texture sync check
            	SyncDynamicSystrayTextures();
			}
	        float traySectionPadding = clockSectionPadding;

            float baselineTrayWidth = 0.0f;
            TrayLayout trayLayout;
            trayLayout.width = trayLayout.height = trayLayout.itemHeight = 0.0f;
            if (showSystemTray) {
                trayLayout = ComputeTrayLayout(baseSize);
                baselineTrayWidth = trayLayout.width;
            }

	        progressiveX += traySectionPadding + (showSystemTray ? SeparatorRoomBefore("tray") : 0.0f);
	        float approxTrayCenterX = progressiveX + (baselineTrayWidth / 2.0f);

	        // Calculate the standard spatial center point on the Y axis for the tray row
	        float approxTrayCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

	        // Compute independent delta vectors
	        float distanceTrayX = std::abs(fMouseX - ZoomCenterX(approxTrayCenterX));
	        float distanceTrayY = std::abs(fMouseY - approxTrayCenterY);

	        // Calculate true 2D distance using the hypotenuse formula
	        float distanceTray2D = std::sqrt(distanceTrayX * distanceTrayX + distanceTrayY * distanceTrayY);

	        float trayScale = 1.0f;
	        // FIX: Base magnification entirely on the 2D radial distance sphere
	        if (gDockZoomEngage > 0.0f && distanceTray2D < kDockZoomReach) {
	            trayScale = 1.0f + (TrayZoomLimit(trayLayout, fIconZoom, baseSize) - 1.0f) * DockZoomFalloff(distanceTray2D);
	        }

	        dynamicWidths.push_back(baselineTrayWidth * trayScale);
	        dynamicScales.push_back(trayScale);
	        progressiveX += (baselineTrayWidth * trayScale);
	        // =========================================================================


            // =========================================================================
            // PROCESS SYSTEM CLOCK COMPONENT METRICS (2D SMOOTH FIX)
            // =========================================================================
            if (ClockWidgetShown() && fClockTexture.id != 0) {
                progressiveX += clockSectionPadding + SeparatorRoomBefore("clock");

                float highDpiCompensateFactor = 0.42f;
                float baselineClockLayoutWidth = static_cast<float>(fClockWidth) * highDpiCompensateFactor;

                float approxClockCenterX = progressiveX + (baselineClockLayoutWidth / 2.0f);

                // Calculate spatial center point on the Y axis for the text string element
                float approxClockCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                float distanceClockX = std::abs(fMouseX - ZoomCenterX(approxClockCenterX));
                float distanceClockY = std::abs(fMouseY - approxClockCenterY);
                float distanceClock2D = std::sqrt(distanceClockX * distanceClockX + distanceClockY * distanceClockY);

                float clockScale = 1.0f;
                if (gDockZoomEngage > 0.0f && distanceClock2D < kDockZoomReach) {
                    clockScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceClock2D);
                }

                dynamicWidths.push_back(baselineClockLayoutWidth * clockScale);
                dynamicScales.push_back(clockScale);
                progressiveX += (baselineClockLayoutWidth * clockScale);
            } else {
                dynamicWidths.push_back(0.0f);
                dynamicScales.push_back(1.0f);
            }

            // The Eyeballs widget, right of the clock (its slot is the last one, see below)
            float eyeballsWidth = 0.0f, eyeballsScale = 1.0f;
            if (EyeballsBesideClock()) {
                progressiveX += clockSectionPadding + SeparatorRoomBefore("eyes");
                const float baseEyeballsWidth = 48.0f * (baseSize / 48.0f);
                const float distanceX = std::abs(fMouseX - ZoomCenterX(progressiveX + (baseEyeballsWidth / 2.0f)));
                const float distanceY = std::abs(fMouseY - DockEdgeY(10.0f + (baseSize / 2.0f)));
                const float distance2D = std::sqrt(distanceX * distanceX + distanceY * distanceY);
                if (gDockZoomEngage > 0.0f && distance2D < kDockZoomReach) {
                    eyeballsScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distance2D);
                }
                eyeballsWidth = baseEyeballsWidth * eyeballsScale;
                progressiveX += eyeballsWidth;
            }

            // =========================================================================
            // PROCESS DYNAMIC VOLUME SLIDER COMPONENT METRICS (2D SMOOTH FIX)
            // =========================================================================
            float layoutSizeRatio = baseSize / 48.0f;

            if (VolumeSliderShown()) {
                // Proportional Separator
                progressiveX += (clockSectionPadding * layoutSizeRatio) + SeparatorRoomBefore("volume");

                float scaledBaseVolumeWidth = baseVolumeWidth * layoutSizeRatio;
                float approxVolCenterX = progressiveX + (scaledBaseVolumeWidth / 2.0f);
                float approxVolCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                float distanceVolX = std::abs(fMouseX - ZoomCenterX(approxVolCenterX));
                float distanceVolY = std::abs(fMouseY - approxVolCenterY);
                float distanceVol2D = std::sqrt(distanceVolX * distanceVolX + distanceVolY * distanceVolY);

                float volScale = 1.0f;
                if (gDockZoomEngage > 0.0f && distanceVol2D < kDockZoomReach) {
                    volScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceVol2D);
                }

                dynamicWidths.push_back(scaledBaseVolumeWidth * volScale);
                dynamicScales.push_back(volScale);
                progressiveX += (scaledBaseVolumeWidth * volScale);
            } else {
                dynamicWidths.push_back(0.0f);
                dynamicScales.push_back(1.0f);
            }

            // =========================================================================
            // PROCESS GRAPHICAL CPU MONITOR METRICS (2D SMOOTH FIX)
            // =========================================================================
            if (CpuGraphShown()) {
                // Proportional Separator
                progressiveX += (clockSectionPadding * layoutSizeRatio) + SeparatorRoomBefore("cpu");

                float scaledCpuGraphWidth = cpuGraphWidth * layoutSizeRatio;
                float approxCpuCenterX = progressiveX + (scaledCpuGraphWidth / 2.0f);
                float approxCpuCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                float distanceCpuX = std::abs(fMouseX - ZoomCenterX(approxCpuCenterX));
                float distanceCpuY = std::abs(fMouseY - approxCpuCenterY);
                float distanceCpu2D = std::sqrt(distanceCpuX * distanceCpuX + distanceCpuY * distanceCpuY);

                float cpuScale = 1.0f;
                if (gDockZoomEngage > 0.0f && distanceCpu2D < kDockZoomReach) {
                    cpuScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceCpu2D);
                }

                float finalCpuWidth = scaledCpuGraphWidth * cpuScale;
                dynamicWidths.push_back(finalCpuWidth);
                dynamicScales.push_back(cpuScale);
                progressiveX += finalCpuWidth;
            } else {
                dynamicWidths.push_back(0.0f);
                dynamicScales.push_back(1.0f);
            }

            // =========================================================================
            // PROCESS WORKSPACE SWITCHER METRICS (2D SMOOTH FIX)
            // =========================================================================
            if (WorkspaceSwitcherShown()) {
                progressiveX += (clockSectionPadding * layoutSizeRatio) + SeparatorRoomBefore("workspaces");

                float scaledWorkspaceWidth = workspaceGraphWidth * layoutSizeRatio;
                float approxWorkspaceCenterX = progressiveX + (scaledWorkspaceWidth / 2.0f);
                float approxWorkspaceCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                float distanceWorkspaceX = std::abs(fMouseX - ZoomCenterX(approxWorkspaceCenterX));
                float distanceWorkspaceY = std::abs(fMouseY - approxWorkspaceCenterY);
                float distanceWorkspace2D = std::sqrt(distanceWorkspaceX * distanceWorkspaceX + distanceWorkspaceY * distanceWorkspaceY);

                float workspaceScale = 1.0f;
                if (gDockZoomEngage > 0.0f && distanceWorkspace2D < kDockZoomReach) {
                    workspaceScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceWorkspace2D);
                }

                float finalWorkspaceWidth = scaledWorkspaceWidth * workspaceScale;
                dynamicWidths.push_back(finalWorkspaceWidth);
                dynamicScales.push_back(workspaceScale);
                progressiveX += finalWorkspaceWidth;
            } else {
                dynamicWidths.push_back(0.0f);
                dynamicScales.push_back(1.0f);
            }
            dynamicWidths.push_back(eyeballsWidth);
            dynamicScales.push_back(eyeballsScale);

            float leftEdge = (fWidth / 2.0f) - (totalCalculatedWidth / 2.0f);
            totalCalculatedWidth = progressiveX - leftEdge;

            // Too wide for the screen: smaller icons, and measure again.
            if (convergencePass == 0 && fitSteps < 8) {
                const float fitted = DockFittedIconSize(baseSize, totalCalculatedWidth, static_cast<float>(fWidth));
                if (baseSize - fitted > 0.25f) {
                    ++fitSteps;
                    baseSize = baseTrashSize = fitted;
                    totalCalculatedWidth = 0.0f;
                    restCenters.clear();
                    convergencePass = -1;
                    continue;
                }
            }

            // Pass 0 started at the screen center before the width was known;
            // shift its recorded centers onto the properly centered rest layout.
            if (convergencePass == 0) {
                for (size_t c = 0; c < restCenters.size(); ++c) {
                    restCenters[c] -= totalCalculatedWidth / 2.0f;
                }
            }
        }
        fBaseIconSize = baseSize;


		//@here
		//@mouseclick
	    // -------------------------------------------------------------------------
	    // PASS 2: BOUNDS SETTLEMENT AND BACKPLATE GEOMETRY ALLOCATION
	    // -------------------------------------------------------------------------
	    size_t trashSlotIdx   = totalIconsCount;
	    size_t traySlotIdx    = totalIconsCount + 1;
	    size_t clockSlotIdx   = totalIconsCount + 2;
	    size_t volumeSlotIdx  = totalIconsCount + 3;
	    size_t cpuSlotIdx     = totalIconsCount + 4;
	    size_t workspaceSlotIdx = totalIconsCount + 5;
	    size_t eyeballsSlotIdx = totalIconsCount + 6;

	    float dockMarginBottom = 15.0f;
	    HaikuRect dockPlate;

	    // =========================================================================
	    // 1:1 RENDER MATCHING: REPLICATE THE EXACT DYNAMIC GEOMETRY
	    // =========================================================================
	    float layoutSizeRatio = baseSize / 48.0f;
	    float leftPaddingbuffer = 1.0f;
	    float internalSidePadding = std::max(20.0f, fBaseIconSize * layoutSizeRatio);

	    float clippingCompensation = 0.0f;
	    if (layoutSizeRatio > 1.0f) {
	        clippingCompensation = (leftPaddingbuffer * (layoutSizeRatio - 60.0f));
	    }

	    // Apply the identical responsive width tracking variable
	    float adjustedTotalWidth = totalCalculatedWidth + clippingCompensation;

	    // Balance the dock plate exactly how it is drawn on screen
	    dockPlate.left   = (fWidth / 2.0f) - (adjustedTotalWidth / 2.0f) - internalSidePadding;
	    dockPlate.right  = (fWidth / 2.0f) + (adjustedTotalWidth / 2.0f) + internalSidePadding;
	    if (gDockLocation == kDockLocationTop) {
	        dockPlate.top    = dockMarginBottom;
	        dockPlate.bottom = dockPlate.top + maxDockHeight + 20.0f;
	    } else {
	        dockPlate.bottom = fHeight - dockMarginBottom;
	        dockPlate.top    = dockPlate.bottom - maxDockHeight - 20.0f;
	    }

	    // Lock down definitive trash hitbox using converged data fields
	    float renderingTrashSize = dynamicWidths[trashSlotIdx];

	    float layoutTrackerX = dockPlate.left + 20.0f;

	    for (size_t idx = 0; idx < totalIconsCount; ++idx) {
	        layoutTrackerX += dynamicWidths[idx] + padding;
	    }
	    if (totalIconsCount > 0) layoutTrackerX -= padding;
	    if (activeWindowsCount > 0) layoutTrackerX += separatorGapPadding;

	    // SYNCHRONIZED: Account for the horizontal width footprint of the System Tray slot
	    layoutTrackerX += clockSectionPadding + dynamicWidths[traySlotIdx];

	    if (ClockWidgetShown() && fClockTexture.id != 0) layoutTrackerX += clockSectionPadding + dynamicWidths[clockSlotIdx];

	    // Accountability shift step past our volume metrics
	    if (EyeballsBesideClock()) layoutTrackerX += clockSectionPadding + dynamicWidths[eyeballsSlotIdx];
	    if (VolumeSliderShown()) layoutTrackerX += clockSectionPadding + dynamicWidths[volumeSlotIdx];
	    layoutTrackerX += clockSectionPadding;

	    fTrashRect.left = layoutTrackerX;
	    fTrashRect.right = fTrashRect.left + renderingTrashSize;
	    if (gDockLocation == kDockLocationTop) {
	        fTrashRect.top = dockPlate.top + 10.0f;
	        fTrashRect.bottom = dockPlate.top + 10.0f + renderingTrashSize;
	    } else {
	        fTrashRect.top = dockPlate.bottom - 10.0f - renderingTrashSize;
	        fTrashRect.bottom = dockPlate.bottom - 10.0f;
	    }

	    // =========================================================================
	    // PROGRESSIVE STRUCTURAL ROUTING INTERCEPTOR (1:1 GEOMETRY MATCH)
	    // =========================================================================
	    // The exact starting visual layout anchor coordinate used in pass 5 of rendering
	    float currentX = dockPlate.left + 20.0f;
	    size_t evaluationSlotIdx = 0;

	    // STEP A: EVALUATE BASELINE SYSTEM LAUNCHERS (MENU LEAF + FILE SHORTCUTS)
	    for (size_t i = 0; i < baselineLaunchersCount; ++i) {
	        currentX += SeparatorRoomBefore(IconSpanKey(i, baselineLaunchersCount));
	        float size = dynamicWidths[evaluationSlotIdx];

	        // Correctly calculate visual height baseline boundary metrics
	        HaikuRect realIconBounds;
	        realIconBounds.left = currentX;
	        realIconBounds.right = currentX + size;
	        if (gDockLocation == kDockLocationTop) {
	            realIconBounds.top = dockPlate.top + 10.0f;
	            realIconBounds.bottom = dockPlate.top + 10.0f + size;
	        } else {
	            realIconBounds.top = dockPlate.bottom - 10.0f - size;
	            realIconBounds.bottom = dockPlate.bottom - 10.0f;
	        }

	        if (x >= realIconBounds.left && x <= realIconBounds.right &&
	            y >= realIconBounds.top  && y <= realIconBounds.bottom) {

		            if (i == 0) {
		            // =========================================================================
		            // LEAF ICON RIGHT-CLICK: ASYNCHRONOUS NON-BLOCKING POPUP ENGINE
		            // =========================================================================
		                if (button == SDL_BUTTON_RIGHT) {
		                    if (fLeafMenuIsActive || fTrackerMenuIsActive || fCpuMenuIsActive) return;
		                    fLeafMenuIsActive = true;

		                    // FIX 1: Declared exactly ONCE so initialization properties are preserved
		                    LeafMenuArgs* args = new LeafMenuArgs();
		                    args->engine = this;
		                    args->winX = 0;
		                    args->winY = 0;
		                    args->mouseX = static_cast<int32>(x);
		                    float iconCenterY = (realIconBounds.top + realIconBounds.bottom) / 2.0f;
		                    if (gDockLocation != kDockLocationTop) {
		                        // Bottom-anchored dock: nudge the popup up from dead-center toward the
		                        // icon's top -- splits the difference between fully centered and floating
		                        // above, which reads better here than pure centering.
		                        float iconHeight = realIconBounds.bottom - realIconBounds.top;
		                        iconCenterY -= iconHeight * 0.25f;
		                    }
		                    args->popupCenterY = iconCenterY;

		                    // Match the baseline dynamic scaling formula used by the window sizing logic
		                    args->currentDockH = static_cast<float>(std::ceil(fIconSizeSetting * 3.5f));

		                    if (be_app && be_app->Lock()) {
		                        BWindow* mainNativeWin = DockNativeWindowHandle();
		                        if (mainNativeWin != nullptr) {
		                            args->winX = static_cast<int32>(mainNativeWin->Frame().left);
		                            args->winY = static_cast<int32>(mainNativeWin->Frame().top);
		                            args->winBottom = static_cast<int32>(mainNativeWin->Frame().bottom);
		                        }
		                        be_app->Unlock();
		                    }

		                    // Inline background thread function context
		                    int32 (*inlineLeafThreadFunc)(void*) = [](void* data) -> int32 {
		                        LeafMenuArgs* threadArgs = static_cast<LeafMenuArgs*>(data);
		                        if (!threadArgs || !threadArgs->engine) {
		                            if (threadArgs) delete threadArgs;
		                            return B_ERROR;
		                        }

		                        PillPopupMenu* leafMenu = new PillPopupMenu("LeafPopup", false, false);
		                        leafMenu->AddItem(new BMenuItem("Preferences…", new BMessage('lCFG')));

		                        float anchoredMenuX = static_cast<float>(threadArgs->winX + threadArgs->mouseX) - 15.0f;
		                        if (anchoredMenuX < PrimaryLeft()) anchoredMenuX = PrimaryLeft() + 5.0f;

		                        // Open the popup centered right over the icon's own vertical
		                        // midpoint, regardless of whether the dock is pinned to the top
		                        // or bottom of the screen.
		                        float anchoredMenuY = threadArgs->popupCenterY;

		                        BPoint screenClickPoint(anchoredMenuX, anchoredMenuY);
		                        PillDockAnchor(leafMenu, anchoredMenuY, &screenClickPoint);

		                        BMenuItem* chosenAction = leafMenu->Go(screenClickPoint, false, false);

		                        threadArgs->engine->fLastLeafMenuCloseTime = SDL_GetTicks();
		                        threadArgs->engine->fLeafMenuIsActive = false;
								//@here
		                        if (chosenAction != nullptr && chosenAction->Message() != nullptr) {
									if (chosenAction->Message()->what == 'lCFG') {
									    OpenSettingsWindow();
									}
		                        }

		                        delete leafMenu;
		                        delete threadArgs;
		                        return B_OK;
		                    };

                    thread_id menuThread = spawn_thread(inlineLeafThreadFunc, "async_leaf_menu", B_NORMAL_PRIORITY, args);
                    if (menuThread >= B_OK) {
                        resume_thread(menuThread);
                    } else {
                        fLeafMenuIsActive = false;
                        delete args;
                    }
                }
                // =========================================================================
                // LEAF ICON LEFT-CLICK: TOGGLE NATIVE MAIN DRAWER (ORIGINAL PIPELINE)
                // =========================================================================

					else {
                    if (gActiveDrawerInstance != nullptr) {
                        if (gActiveDrawerInstance->Lock()) {
                            gActiveDrawerInstance->Quit();
                        }
                    }
                    else {
                        gActiveDrawerInstance = new HaikuAppDrawerWindow(fHeight);
                        gActiveDrawerInstance->Show();

                        // --- TRIGGER BOUNCE/POP ANIMATION FOR LEAF ---
                        fEffectAppName = "LeafMenu";
                        fEffectAppTeam = -1;
                        fEffectAnimationStartTime = SDL_GetTicks();
                        // ---------------------------------------------
                    }

                    fShowMainMenu = false;
                }
            }
            return;

        }

	        currentX += size + padding;
	        evaluationSlotIdx++;
	    }


	    // Account for horizontal visual taskbar line padding offsets split
	    if (activeWindowsCount > 0) {
	        currentX += LaunchersSeparatorRoom();
	    }

	    // STEP B: EVALUATE LIVE OPEN RUNNING TASKBAR WINDOW APP TOGGLES
	    for (size_t w = 0; w < fTaskbarWindows.size(); ++w) {
	        auto& activeTaskWin = fTaskbarWindows[w];
	        if (*activeTaskWin.openStateFlag == false) continue;

	        currentX += SeparatorRoomBefore(AppSpanKey(activeTaskWin));
	        float size = dynamicWidths[evaluationSlotIdx];
	        HaikuRect realIconBounds;
	        realIconBounds.left = currentX;
	        realIconBounds.right = currentX + size;
	        if (gDockLocation == kDockLocationTop) {
	            realIconBounds.top = dockPlate.top + 10.0f;
	            realIconBounds.bottom = dockPlate.top + 10.0f + size;
	        } else {
	            realIconBounds.top = dockPlate.bottom - 10.0f - size;
	            realIconBounds.bottom = dockPlate.bottom - 10.0f;
	        }

	        // --- TRACKER SAFETY TOGGLE PIPELINES ---
	        bool isTracker = false;
	        app_info appInfo;
	        if (be_roster->GetRunningAppInfo(activeTaskWin.teamId, &appInfo) == B_OK) {
	            if (strcmp(appInfo.signature, "application/x-vnd.Be-TRAK") == 0) isTracker = true;
	        }

	        if (x >= realIconBounds.left && x <= realIconBounds.right &&
	            y >= realIconBounds.top  && y <= realIconBounds.bottom) {
	            // =========================================================================
	            // MIDDLE MOUSE CLICK: NATIVE APPLICATION CLOSE PROTOCOL (FIXED BUTTONS)
	            // =========================================================================
	            // FIX: Removed !isTracker condition to let the middle click target Tracker
	            if (button == SDL_BUTTON_MIDDLE && button != SDL_BUTTON_RIGHT) {
					if (activeTaskWin.notRunning) return;   // nothing to close
					fEffectAppTeam = -1;
					    fEffectAnimationStartTime = 0;

					    bool anyCloseEffectEnabled = fEffectCloseBounceEnabled || fEffectCloseSpinEnabled ||
					                                 fEffectCloseIllusionEnabled || fEffectCloseWobbleEnabled ||
					                                 fEffectCloseExplodeEnabled || fEffectCloseMeltEnabled || fEffectCloseTornadoEnabled || fEffectCloseBubblesEnabled;

					    if (anyCloseEffectEnabled && activeTaskWin.dockKey.empty()) {   // (a docked app's icon stays)
					        // Trigger close animation sequence with delay
					        fClosingAppTeam = activeTaskWin.teamId;
					        fClosingAppName = activeTaskWin.title;
					        fCloseAnimationStartTime = SDL_GetTicks();
					    } else {
					        // Close instantly with zero delay
					        fClosingAppTeam = -1;
					        fClosingAppName = "";
					        fCloseAnimationStartTime = 0;
					    }
	             	if (isTracker) {
	                    BMessenger trackerMessenger("application/x-vnd.Be-TRAK");
	                    if (trackerMessenger.IsValid()) {
	                        BMessage countRequest(B_COUNT_PROPERTIES);
	                        countRequest.AddSpecifier("Window");

	                        BMessage reply;
	                        if (trackerMessenger.SendMessage(&countRequest, &reply) == B_OK) {
	                            int32 totalWindows = 0;
	                            if (reply.FindInt32("result", &totalWindows) == B_OK) {

	     	                        // Loop backwards through windows, but STOP before Index 0
	                                // Index 0 is Tracker's critical internal framework window; quitting it kills the server!
	                                for (int32 wIdx = totalWindows - 1; wIdx > 0; --wIdx) {

	                                    // Request the title of the window first so we can evaluate it
	                                    BMessage titleRequest(B_GET_PROPERTY);
	                                    titleRequest.AddSpecifier("Title");
	                                    titleRequest.AddSpecifier("Window", wIdx);

	                                    BMessage titleReply;
	                                    BString winTitle = "";
	                                    if (trackerMessenger.SendMessage(&titleRequest, &titleReply) == B_OK) {
	                                        const char* nameStr = nullptr;
	                                        if (titleReply.FindString("result", &nameStr) == B_OK && nameStr != nullptr) {
	                                            winTitle = nameStr;
	                                        }
	                                    }

	                                    // CRITICAL SAFETY FILTER A: Drop out instantly on blank names or status panels
	                                    if (winTitle.Length() == 0 || winTitle == "Tracker status") {
	                                        continue;
	                                    }

	                                    // CRITICAL SAFETY FILTER B: Protect the system background backdrop layer
	                                    if (winTitle == "Desktop") {
	                                        continue; // Protect Tracker backdrop from crashing
	                                    }

	                                    // Safe to target user windows at indices > 0 with a Quit request
	                                    BMessage quitWindowMessage(B_QUIT_REQUESTED);
	                                    quitWindowMessage.AddSpecifier("Window", wIdx);
	                                    trackerMessenger.SendMessage(&quitWindowMessage);
	                                }
	                            }
	                        }
	                    }
	                }

	                else {
	                    // GENERAL APPLICATIONS: Standard clean closure sequence
	                    // (every team of a grouped app, e.g. all Terminal windows)
	                    std::vector<team_id> closeTeams = activeTaskWin.Teams();
	                    for (size_t t = 0; t < closeTeams.size(); ++t) {
	                        BMessenger targetAppMessenger(NULL, closeTeams[t]);
	                        if (targetAppMessenger.IsValid()) {
	                            targetAppMessenger.SendMessage(B_QUIT_REQUESTED);
	                        } else {
	                            kill_team(closeTeams[t]);
	                        }
	                    }
	                }

	                fShowMainMenu = false;
	                return;
	            }



                 if (fShowMainMenu) {
                        BWindow* nativeWin = DockNativeWindowHandle();
                        if (nativeWin != nullptr && nativeWin->Lock()) {
                            nativeWin->SetFeel(B_NORMAL_WINDOW_FEEL);
                            nativeWin->ResizeBy(0, -220.0f);
                            nativeWin->MoveBy(0, 220.0f);
                            nativeWin->Unlock();
                        }
                    }



	            fShowMainMenu = false;

				// Right click on an app's icon: dock it to hDesktop, or remove it
				if (!isTracker && button == SDL_BUTTON_RIGHT) {
				    ShowDockMenu(activeTaskWin, x, (realIconBounds.top + realIconBounds.bottom) / 2.0f);
				    return;
				}
				// A docked app that is not running: start it
				if (activeTaskWin.notRunning) {
				    if (button == SDL_BUTTON_LEFT) StartDockedApp(activeTaskWin);
				    return;
				}

				if (isTracker) {
				    // --- FIX: ONLY RIGHT CLICK SPAWNS THE ASYNC POPUP MENU ---
				    // =========================================================================
				    if (button == SDL_BUTTON_RIGHT) {
				        uint32 currentClickTick = SDL_GetTicks();

				        // SEQUENTIAL TOGGLE SHIELD: Check rapid click limits
				        if (currentClickTick - fLastTrackerMenuCloseTime < 150) {
				            fLastTrackerMenuCloseTime = 0;
				            return;
				        }

				        // ACTIVE MENU CLOSE CHECK: If the menu is currently visible and they click again, close it
				        if (fTrackerMenuIsActive) {
				            return;
				        }

				        fTrackerMenuIsActive = true; // Engage active state safety latch
				        ClosePillPopup();   // one popup at a time: an open pill popup closes before this menu shows

				        TrackerMenuArgs* args = new TrackerMenuArgs();
				        args->engine = this; // Pass engine instance pointer safely
				        args->winX = 0;
				        args->winY = 0;
				        args->mouseX = static_cast<int32>(x);
				        float iconCenterY = (realIconBounds.top + realIconBounds.bottom) / 2.0f;
				        if (gDockLocation != kDockLocationTop) {
				            // Bottom-anchored dock: nudge the popup up from dead-center toward the
				            // icon's top -- splits the difference between fully centered and floating
				            // above, which reads better here than pure centering.
				            float iconHeight = realIconBounds.bottom - realIconBounds.top;
				            iconCenterY -= iconHeight * 0.25f;
				        }
				        args->popupCenterY = iconCenterY;

				        // SMART MATCH: Mirror the exact dynamic layout sizing math
				        args->currentDockH = static_cast<float>(std::ceil(fIconSizeSetting * 3.5f));

				        // SMART NAVIGATION: Query native Haiku window coordinates like preferences popup
				        if (be_app && be_app->Lock()) {
				            BWindow* mainNativeWin = DockNativeWindowHandle();
				            if (mainNativeWin != nullptr) {
				                args->winX = static_cast<int32>(mainNativeWin->Frame().left);
				                args->winY = static_cast<int32>(mainNativeWin->Frame().top);
				                args->winBottom = static_cast<int32>(mainNativeWin->Frame().bottom);
				            }
				            be_app->Unlock();
				        }

				        thread_id menuThread = spawn_thread(SpawnTrackerMenuThread, "async_tracker_menu", B_NORMAL_PRIORITY, args);
				        if (menuThread >= B_OK) {
				            resume_thread(menuThread);
				        } else {
				            fTrackerMenuIsActive = false;
				            delete args;
				        }

				        return; // Intercept right click so it doesn't fire window minimize/restore macros
				    }
				    // =========================================================================
				}





		    // GENERAL APPLICATION BEHAVIOR (NON-TRACKER APPS)
	            #ifndef AS_MINIMIZE_TEAM
	            #define AS_MINIMIZE_TEAM 5
	            #endif
	            #ifndef AS_BRING_TEAM_TO_FRONT
	            #define AS_BRING_TEAM_TO_FRONT 6
	            #endif

                // =========================================================================
                // SINGLE-CLICK LATCH GUARD: Blocks holding down the mouse button from re-triggering
                // =========================================================================
                static std::map<std::pair<team_id, int32>, bool> isButtonLatchedMap;
                std::pair<team_id, int32> actionKey(activeTaskWin.teamId, static_cast<int32>(w));

                if (isButtonLatchedMap[actionKey]) {
                    return;
                }

                isButtonLatchedMap[actionKey] = true;
                // =========================================================================

                // Only an app that's already in front gets minimized. One that is
                // merely visible -- e.g. partly covered by another app's window --
                // is brought to the front instead, so a single click always
                // focuses it rather than minimizing it first. "In front" means it
                // owns the topmost window (see FrontmostUserWindowTeam()), not
                // whichever app the roster last saw active.
                bool isForegroundApp = activeTaskWin.HasTeam(FrontmostUserWindowTeam());
                std::vector<team_id> itemTeams = activeTaskWin.Teams();

                // READ TRUTH FROM RENDERFRAME WORKSPACE BITMASK
	            if (isForegroundApp && activeTaskWin.hasVisibleWindows) {

	                for (size_t t = 0; t < itemTeams.size(); ++t) {
	                    BPrivate::AppServerLink link;
	                    link.StartMessage(AS_MINIMIZE_TEAM);
	                    link.Attach<team_id>(itemTeams[t]);
	                    link.Flush();
	                }

	                be_roster->ActivateApp(-1);
	                // FIX 1: Removed activeTaskWin.isMinimized = true;
                    // Let RenderFrame handle state evaluation on the next frame pass.
	            }
	            else {
	                if (isTracker && button == SDL_BUTTON_LEFT) {
	                    int32 fileFolderCount = 0;
	                    int32 tokenCount = 0;
	                    int32* tokens = get_token_list(activeTaskWin.teamId, &tokenCount);

	                    if (tokens != nullptr) {
	                        for (int32 i = 0; i < tokenCount; ++i) {
	                            client_window_info* wInfo = get_window_info(tokens[i]);
	                            if (wInfo != nullptr) {
	                                // (only windows a user could have open: not the ones Tracker keeps hidden, such as its preferences
	                                // window and its cached menus)
	                                if (wInfo->name[0] != '\0' && strcmp(wInfo->name, "Tracker status") != 0
	                                    && wInfo->feel != 1025 && (wInfo->show_hide_level == 0 || wInfo->is_mini)) {
	                                    // If the window name is "Desktop", check if it is a real folder window or the system background.
	                                    // B_DESKTOP_WINDOW_FEEL has a constant value of 1024.
	                                    if (strcmp(wInfo->name, "Desktop") == 0 || BString(wInfo->name).EndsWith("/Desktop")) {
	                                        // If it is NOT the background layer (feel 1024), count it as an open folder window!
	                                        if (wInfo->feel != 1024) {
	                                            fileFolderCount++;
	                                        }
	                                    } else {
	                                        // Count any other standard tracker directory windows
	                                        fileFolderCount++;
	                                    }
	                                }
	                                free(wInfo);
	                            }
	                        }
	                        free(tokens);
	                    }

						if (fileFolderCount == 0) {
	                        BEntry entry(HdPath("/boot/home"));
	                        entry_ref ref;
	                        if (entry.GetRef(&ref) == B_OK) {
	                            BMessage message(B_REFS_RECEIVED);
	                            message.AddRef("refs", &ref);
	                            be_roster->Launch("application/x-vnd.Be-TRAK", &message);

	                            // --- TRIGGER ANIMATION ON FRESH LAUNCH ---
	                            team_id trackerTeam = -1;
	                            app_info trackerInfo;
	                            if (be_roster->GetAppInfo("application/x-vnd.Be-TRAK", &trackerInfo) == B_OK) {
	                                trackerTeam = trackerInfo.team;
	                            }
	                            fEffectAppTeam = trackerTeam;
	                            fEffectAppName = "";
	                            fEffectAnimationStartTime = SDL_GetTicks();
	                            // ----------------------------------------
                        }

                        isButtonLatchedMap[actionKey] = false;
                        return;
                    }
	                }


	                // No list of minimized windows while this restores them. Closed here, before any AppServerLink below exists:
	                // closing the popup waits for its thread, which may be waiting for the app_server connection (to make a
	                // picture), and an AppServerLink holds that connection until it goes out of scope.
	                HoldOffTitleList();
	                if (gActiveTitleListPreview != nullptr) {
	                    if (gActiveTitleListPreview->Lock()) gActiveTitleListPreview->Quit();
	                    gActiveTitleListPreview = nullptr;
	                }

	                // For a grouped app, the team that ends up focused is the one
	                // used most recently if it belongs to the group; the others
	                // are brought forward first so it lands on top.
	                team_id focusTeam = activeTaskWin.HasTeam(fLastForegroundTeam)
	                    ? fLastForegroundTeam : activeTaskWin.teamId;

	                // Trigger 3D Effect on window focus/activation
					fEffectAppTeam = activeTaskWin.teamId;
					fEffectAppName = "";
					fEffectAnimationStartTime = SDL_GetTicks();

                    // FIX 2: Group Restore Force Pipeline.
                    // This explicitly flushes window tokens belonging to group-minimized layers
                    // (like Pe or WebPositive) back onto the active workspace array.
	                for (size_t t = 0; t < itemTeams.size(); ++t) {
	                    if (itemTeams[t] == focusTeam) continue;
	                    BPrivate::AppServerLink groupLink;
	                    groupLink.StartMessage(AS_BRING_TEAM_TO_FRONT);
	                    groupLink.Attach<team_id>(itemTeams[t]);
	                    groupLink.Flush();
	                }

	                app_info targetAppInfo;
	                if (be_roster->GetRunningAppInfo(focusTeam, &targetAppInfo) == B_OK) {
	                    be_roster->ActivateApp(targetAppInfo.team);
	                } else {
	                    be_roster->ActivateApp(focusTeam);
	                }

	                BPrivate::AppServerLink link;
	                link.StartMessage(AS_BRING_TEAM_TO_FRONT);
	                link.Attach<team_id>(focusTeam);
	                link.Flush();

                    // Force focus routing loop to active window tokens to trigger layout updates
                    int32 systemCount = 0;
                    int32 currentWorkspace = current_workspace();
                    int32* systemTokens = nullptr;
                    if (BPrivate::get_window_order(currentWorkspace, &systemTokens, &systemCount) == B_OK && systemTokens != nullptr) {
                        for (int32 i = 0; i < systemCount; ++i) {
                            client_window_info* cInfo = get_window_info(systemTokens[i]);
                            if (cInfo != nullptr) {
                                if (cInfo->team == focusTeam && cInfo->feel == B_NORMAL_WINDOW_FEEL && (cInfo->show_hide_level == 0 || cInfo->is_mini)) {
                                    // Inject sub-message to force individual window wakeups
                                    BPrivate::AppServerLink winLink;
                                    winLink.StartMessage(AS_BRING_TEAM_TO_FRONT);
                                    winLink.Attach<int32>(systemTokens[i]);
                                    winLink.Flush();
                                }
                                free(cInfo);
                            }
                        }
                        free(systemTokens);
                    }

	                // FIX 1: Removed activeTaskWin.isMinimized = false;
                    // Let RenderFrame handle state evaluation on the next frame pass.
	            }


                isButtonLatchedMap[actionKey] = false;
	            return;

	        }

	        currentX += size + padding;
	        evaluationSlotIdx++;

	    }


	    // =========================================================================
	    // STEP C: EVALUATE SYSTEM TRAY COMPONENTS ( TRASH BIN -> TRAY -> CLOCK -> VOLUME -> CPU)
	    // =========================================================================

	    // -------------------------------------------------------------------------
	    // Evaluate Click Bounds for Haiku Trash Bin Component
	    // -------------------------------------------------------------------------

	    currentX += TrashSeparatorRoom();
	    float dynamicTrashSize = dynamicWidths[trashSlotIdx];
	    HaikuRect trashBounds;
	    trashBounds.left = currentX;
	    trashBounds.right = currentX + dynamicTrashSize;
	    if (gDockLocation == kDockLocationTop) {
	        trashBounds.top = dockPlate.top + 10.0f;
	        trashBounds.bottom = dockPlate.top + 10.0f + dynamicTrashSize;
	    } else {
	        trashBounds.top = dockPlate.bottom - 10.0f - dynamicTrashSize;
	        trashBounds.bottom = dockPlate.bottom - 10.0f;
	    }

	    if (x >= trashBounds.left && x <= trashBounds.right &&
	        y >= trashBounds.top  && y <= trashBounds.bottom) {

	        if (fShowMainMenu) {
	            BWindow* nativeWin = DockNativeWindowHandle();
	            if (nativeWin != nullptr && nativeWin->Lock()) {
	                nativeWin->SetFeel(B_NORMAL_WINDOW_FEEL);
	                nativeWin->ResizeBy(0, -220.0f);
	                nativeWin->MoveBy(0, 220.0f);
	                nativeWin->Unlock();
	            }
	        }
	        fShowMainMenu = false;

			if (button == SDL_BUTTON_LEFT) {
                std::system(HdPath("/boot/system/Tracker /boot/trash &"));

                // --- TRIGGER BOUNCE/POP FOR TRASH BIN ---
                fEffectAppName = "TrashBin";
                fEffectAppTeam = -1;
                fEffectAnimationStartTime = SDL_GetTicks();
                // ----------------------------------------

                return;
            }
            else if (button == SDL_BUTTON_MIDDLE) {
                std::system("trash --empty &");
                fLastTrashCheckTime = 0;

                // --- TRIGGER BOUNCE/POP FOR TRASH BIN ---
                fEffectAppName = "TrashBin";
                fEffectAppTeam = -1;
                fEffectAnimationStartTime = SDL_GetTicks();
                // ----------------------------------------

                return;
            }
	        else if (button == SDL_BUTTON_RIGHT) {
	            uint32 currentClickTick = SDL_GetTicks();

	            // Reused sequential toggle shield
	            if (currentClickTick - fLastTrackerMenuCloseTime < 150) {
	                fLastTrackerMenuCloseTime = 0;
	                return;
	            }

	            // Reused active menu latch check
	            if (fTrackerMenuIsActive) {
	                return;
	            }

	            fTrackerMenuIsActive = true;

	            TrackerMenuArgs* args = new TrackerMenuArgs();
	            args->engine = this;
	            args->winX = 0;
	            args->winY = 0;
	            args->mouseX = static_cast<int32>(x);
	            args->mouseY = static_cast<int32>(y);
	            args->popupCenterY = (trashBounds.top + trashBounds.bottom) / 2.0f;

	            // SMART MATCH: Pass the live unified dynamic scaling height parameter down
	            args->currentDockH = static_cast<float>(std::ceil(fIconSizeSetting * 3.5f));

	            // SMART NAVIGATION: Lock native Haiku app frames rather than querying raw SDL views
	            if (be_app && be_app->Lock()) {
	                BWindow* mainNativeWin = DockNativeWindowHandle();
	                if (mainNativeWin != nullptr) {
	                    args->winX = static_cast<int32>(mainNativeWin->Frame().left);
	                    args->winY = static_cast<int32>(mainNativeWin->Frame().top);
	                }
	                be_app->Unlock();
	            }

	            // SELF-CONTAINED INLINE THREAD POINTER
	            int32 (*inlineThreadFunc)(void*) = [](void* data) -> int32 {
	                TrackerMenuArgs* threadArgs = static_cast<TrackerMenuArgs*>(data);
	                if (!threadArgs || !threadArgs->engine) {
	                    delete threadArgs;
	                    return B_ERROR;
	                }

	                // Establish a native messenger channel directly to Tracker
	                BMessenger trackerMessenger("application/x-vnd.Be-TRAK");

	                PillPopupMenu* trashMenu = new PillPopupMenu("TrashPopup", false, false);
	                trashMenu->SetRadioMode(false);

	                // Streamlined to match the exact 2 clean operational choices
	                BMenuItem* emptyItem = new BMenuItem("Empty Trash", new BMessage('mEMP'));
	                BMenuItem* openItem  = new BMenuItem("Open", new BMessage(B_REFS_RECEIVED), 'O');

	                trashMenu->AddItem(emptyItem);
	                trashMenu->AddItem(openItem);

	                // EXACT TRACKER POSITION MATCHING
	                float anchoredMenuX = static_cast<float>(threadArgs->winX + threadArgs->mouseX) - 45.0f;
	                if (anchoredMenuX < PrimaryLeft()) anchoredMenuX = PrimaryLeft() + 5.0f;

	                // Open the popup centered right over the trash icon itself.
	                float anchoredMenuY = threadArgs->popupCenterY;
	                BPoint screenClickPoint(anchoredMenuX, anchoredMenuY);
	                PillDockAnchor(trashMenu, anchoredMenuY, &screenClickPoint);

	                // Open synchronously inside our background thread
	                BMenuItem* chosenAction = trashMenu->Go(screenClickPoint, false, false);

	                // Reset active safety flags
	                threadArgs->engine->fLastTrackerMenuCloseTime = SDL_GetTicks();
	                threadArgs->engine->fTrackerMenuIsActive = false;

					// PROCESS SELECTIONS VIA TRACKER MESSENGER LOOP

                    if (chosenAction != nullptr && chosenAction->Message() != nullptr) {
                        uint32 command = chosenAction->Message()->what;

                        if (command == B_REFS_RECEIVED) {
                            entry_ref ref;
                            if (get_ref_for_path(HdPath("/boot/trash"), &ref) == B_OK) {
                                BMessage openMsg(B_REFS_RECEIVED);
                                openMsg.AddRef("refs", &ref);
                                if (trackerMessenger.IsValid()) {
                                    trackerMessenger.SendMessage(&openMsg);

                                    // --- TRIGGER THE TRASH BIN BOUNCE/POP ANIMATION ---
                                    threadArgs->engine->fEffectAppTeam = -1;
                                    threadArgs->engine->fEffectAppName = "TrashBin";
                                    threadArgs->engine->fEffectAnimationStartTime = SDL_GetTicks();
                                    // ------------------------------------------------
                                }
                            }
                        }
	                    else if (command == 'mEMP') {
	                        std::system("trash --empty &");
	                    }
	                }

	                delete trashMenu;
	                delete threadArgs;
	                return B_OK;
	            };

	            thread_id menuThread = spawn_thread(inlineThreadFunc, "async_trash_menu", B_NORMAL_PRIORITY, args);
	            if (menuThread >= B_OK) {
	                resume_thread(menuThread);
	            } else {
	                fTrackerMenuIsActive = false;
	                delete args;
	            }

	            return;
	        }


	    }
	    currentX += dynamicTrashSize;

	    // -------------------------------------------------------------------------
	    // INTERCEPT AND EVALUATE CLICK BOUNDS FOR THE REPLICANT SYSTEM TRAY
	    // -------------------------------------------------------------------------
	    float dynamicTrayWidth = dynamicWidths[traySlotIdx];

	    // Only process tray metrics and click captures if the global config is enabled
	    if (showSystemTray) {
	        currentX += clockSectionPadding + SeparatorRoomBefore("tray");

	        // each item is where it was last drawn (the tray may have several rows)
	        {
	            for (size_t t = 0; t < fLiveTrayItems.size(); ++t) {
	                const TrayItem& hit = fLiveTrayItems[t];
	                if (!TrayItemIsDrawn(hit) || hit.currentRenderWidth <= 0.0f || hit.name == kEyeballsItemName
	                    || IsHostedTrayItem(hit.name)) continue;

	                if (x >= hit.currentRenderX && x <= hit.currentRenderX + hit.currentRenderWidth
	                    && y >= hit.currentRenderTop && y <= hit.currentRenderTop + hit.currentRenderHeight) {
	                    BMessenger deskbarMessenger("application/x-vnd.be-tskb");
	                    if (deskbarMessenger.IsValid()) {

	                        // =========================================================================
	                        // CASE 1: RIGHT-CLICK -> PARSE AND PRESENT REAL CONTEXT DROPDOWNS (STABLE)
	                        // =========================================================================
	                        if (button == SDL_BUTTON_RIGHT) {
	                            PillPopupMenu* localMenu = new PillPopupMenu("SystrayContext", false, false);
	                            bool foundItems = false;

	                            BMessage menuRequest(B_GET_PROPERTY);
	                            menuRequest.AddSpecifier("Menu");
	                            menuRequest.AddSpecifier("Replicant", fLiveTrayItems[t].name.c_str());
	                            menuRequest.AddSpecifier("View", "Status");
	                            menuRequest.AddSpecifier("View", "Deskbar");

	                            BMessage menuReply;
	                            if (deskbarMessenger.SendMessage(&menuRequest, &menuReply) == B_OK) {
	                                BMessage archivedItem;
	                                int32 itemIdx = 0;

	                                while (menuReply.FindMessage("item", itemIdx, &archivedItem) == B_OK ||
	                                       menuReply.FindMessage("_items", itemIdx, &archivedItem) == B_OK) {
	                                    const char* label = nullptr;
	                                    if (archivedItem.FindString("label", &label) == B_OK && label != nullptr) {
	                                        BMessage* forwardMsg = new BMessage(archivedItem);
	                                        localMenu->AddItem(new BMenuItem(label, forwardMsg));
	                                        foundItems = true;
	                                    }
	                                    archivedItem.MakeEmpty();
	                                    itemIdx++;
	                                }
	                            }

	                            if (!foundItems) {
	                                if (fLiveTrayItems[t].name == "ProcessController" || fLiveTrayItems[t].name == "ProcessControllerView") {
	                                    localMenu->AddItem(new BMenuItem("Open Performance Monitor...", new BMessage('act1')));
	                                    localMenu->AddItem(new BMenuItem("Memory Usage Profiles...", new BMessage('act2')));
	                                } else if (fLiveTrayItems[t].name == "NetworkStatus") {
	                                    localMenu->AddItem(new BMenuItem("Open Network Preferences...", new BMessage('net1')));
	                                } else if (fLiveTrayItems[t].name == kSystemVolumeItemName) {
	                                    localMenu->AddItem(new BMenuItem("Open Audio Mixer Preferences...", new BMessage('aud1')));
	                                } else if (fLiveTrayItems[t].name == "SuperMusicTrayIcon" || fLiveTrayItems[t].name == "HaikuSuperMusicThingy") {
	                                    // --- MATCHING NATIVE HAIKUSUPERMUSICTHINGY MENU STRUCTURE & TAB ROUTING ---
	                                    BMessage* showMsg = new BMessage('atry');
	                                    showMsg->AddString("target_tab", "radio");
	                                    localMenu->AddItem(new BMenuItem("Show Player", showMsg));

	                                    localMenu->AddSeparatorItem();

	                                    BMessage* stationsMsg = new BMessage('atry');
	                                    stationsMsg->AddString("target_tab", "stations");
	                                    localMenu->AddItem(new BMenuItem("Stations", stationsMsg));

	                                    BMessage* favsMsg = new BMessage('atry');
	                                    favsMsg->AddString("target_tab", "favorites");
	                                    localMenu->AddItem(new BMenuItem("Favorites", favsMsg));

	                                    BMessage* eqMsg = new BMessage('atry');
	                                    eqMsg->AddString("target_tab", "eq");
	                                    localMenu->AddItem(new BMenuItem("Config", eqMsg));

	                                    localMenu->AddSeparatorItem();

	                                    localMenu->AddItem(new BMenuItem("Shuffle", new BMessage('shuf')));
	                                    localMenu->AddItem(new BMenuItem("Pause", new BMessage('paus')));
	                                    localMenu->AddItem(new BMenuItem("Stop", new BMessage('stop')));

	                                    localMenu->AddSeparatorItem();

	                                    localMenu->AddItem(new BMenuItem("Quit", new BMessage(B_QUIT_REQUESTED)));
	                                }
	                            }

	                            // Get accurate native window coordinates
	                            int32 nativeWinX = 0;
	                            if (be_app && be_app->Lock()) {
	                                BWindow* mainNativeWin = DockNativeWindowHandle();
	                                if (mainNativeWin != nullptr) {
	                                    nativeWinX = static_cast<int32>(mainNativeWin->Frame().left);
	                                }
	                                be_app->Unlock();
	                            }

	                            // Open the popup centered right over the tray icon itself.
	                            float trayItemCenterY = hit.currentRenderTop + (hit.currentRenderHeight / 2.0f);
	                            float anchoredMenuX = static_cast<float>(nativeWinX) + hit.currentRenderX + (hit.currentRenderWidth / 2.0f);
	                            float anchoredMenuY = trayItemCenterY;
	                            BPoint screenClickPoint(anchoredMenuX, anchoredMenuY);
	                            PillDockAnchor(localMenu, anchoredMenuY, &screenClickPoint);

	                            // STABILITY FIX 2: Added explicit parameters down to Go()
	                            // false = Don't auto-send messages immediately (let our loop process it)
	                            // true  = OPEN ANYWAY. Forces the menu to stay open and ignore mouse-up glitches!
	                            BMenuItem* chosenItem = localMenu->Go(screenClickPoint, false, true);

	                            if (chosenItem != nullptr) {
	                                BMessage* choiceAction = chosenItem->Message();
	                                if (choiceAction != nullptr) {
	                                    if (choiceAction->what == 'act1') {
	                                        // std::system("/boot/system/apps/ProcessController &");
	                                    } else if (choiceAction->what == 'act2') {
	                                        std::system(HdPath("/boot/system/apps/ActivityMonitor &"));
	                                    } else if (choiceAction->what == 'net1') {
	                                        std::system(HdPath("/boot/system/preferences/Network &"));
	                                    } else if (choiceAction->what == 'aud1') {
	                                        std::system(HdPath("/boot/system/preferences/Media &"));
	                                    } else if (choiceAction->what == 'atry' ||
	                                               choiceAction->what == 'shuf' ||
	                                               choiceAction->what == 'paus' ||
	                                               choiceAction->what == 'stop' ||
	                                               choiceAction->what == B_QUIT_REQUESTED) {

	                                        BMessenger musicApp("application/x-vnd.HaikuSuperMusicThingy");

	                                        // Auto-launch app using be_roster if it is not currently running
	                                        if (!musicApp.IsValid()) {
	                                            status_t launchErr = be_roster->Launch("application/x-vnd.HaikuSuperMusicThingy");
	                                            if (launchErr == B_OK || launchErr == B_ALREADY_RUNNING) {
	                                                musicApp = BMessenger("application/x-vnd.HaikuSuperMusicThingy");
	                                            }
	                                        }

	                                        // Forward the full BMessage payload (including "target_tab")
	                                        if (musicApp.IsValid()) {
	                                            musicApp.SendMessage(choiceAction);
	                                        }
	                                    } else {
	                                        BMessenger replicantTarget("application/x-vnd.be-tskb");
	                                        replicantTarget.SendMessage(choiceAction);
	                                    }
	                                }
	                            }
	                            delete localMenu;
	                        }



	                        // CASE 2: LEFT-CLICK -> PANEL SHORTCUT LAUNCHERS
	                        else if (button == SDL_BUTTON_LEFT) {
	                            if (fLiveTrayItems[t].name == "NetworkStatus") {
	                                std::system(HdPath("/boot/system/preferences/Network &"));
	                            } else if (fLiveTrayItems[t].name == kSystemVolumeItemName) {
	                                std::system(HdPath("/boot/system/preferences/Media &"));
	                            } else if (fLiveTrayItems[t].name == "ProcessController" || fLiveTrayItems[t].name == "ProcessControllerView") {
	                               // std::system("/boot/system/apps/ProcessController &");
	                            } else if (fLiveTrayItems[t].name == "SuperMusicTrayIcon") {
	                                std::system(HdPath("/boot/system/apps/HaikuSuperMusicThingy &"));
	                            }
	                        }
	                    }
	                    fShowMainMenu = false;
	                    return;
	                }
	            }
	        }
	        currentX += dynamicTrayWidth;
	    }

	    // -------------------------------------------------------------------------
	    // Evaluate Click Bounds for System Clock Component
	    // -------------------------------------------------------------------------
	    // Establish the universal scaling ratio to keep all components in sync
	    float sizeRatio = static_cast<float>(fBaseIconSize) / 48.0f;

	    if (ClockWidgetShown() && fClockTexture.id != 0) {
	        // Apply size ratio to match exact rendering dimensions
	        float dynamicClockW = dynamicWidths[clockSlotIdx] * sizeRatio;
	        currentX += clockSectionPadding + SeparatorRoomBefore("clock");

	        HaikuRect clockBounds = { currentX, dockPlate.top, currentX + dynamicClockW, dockPlate.bottom };
	        if (x >= clockBounds.left && x <= clockBounds.right && y >= clockBounds.top && y <= clockBounds.bottom) {
	            std::system(HdPath("/boot/system/preferences/Time &"));
	            return;
	        }
	        currentX += dynamicClockW;
	    }

	    // the Eyeballs widget does nothing when clicked
	    if (EyeballsBesideClock())
	        currentX += clockSectionPadding + SeparatorRoomBefore("eyes") + dynamicWidths[eyeballsSlotIdx];

	    // -------------------------------------------------------------------------
	    // Skip past Volume Slider component space footprint natively (WITH SIZE RATIO)
	    // -------------------------------------------------------------------------
	    // Multiplying this by sizeRatio prevents the layout tracking from shifting out of position
	    if (VolumeSliderShown()) {
	        currentX += clockSectionPadding + SeparatorRoomBefore("volume") + (dynamicWidths[volumeSlotIdx] * sizeRatio);
	    }

	    // -------------------------------------------------------------------------
	    // Evaluate Click Bounds for Graphical LED CPU Monitor Component
	    // -------------------------------------------------------------------------
	    if (CpuGraphShown()) {
	        currentX += clockSectionPadding + SeparatorRoomBefore("cpu");

	        float dynamicGraphWidth = dynamicWidths[cpuSlotIdx];

	        HaikuRect cpuBounds = {
	            currentX,
	            dockPlate.top,
	            currentX + dynamicGraphWidth,
	            dockPlate.bottom
	        };

	        if (x >= cpuBounds.left && x <= cpuBounds.right && y >= cpuBounds.top && y <= cpuBounds.bottom) {
	            if (fCpuMenuIsActive) {
	                return;
	            }

	            if (button == SDL_BUTTON_LEFT || button == SDL_BUTTON_RIGHT) {
	                fCpuMenuIsActive = true;
	                ClosePillPopup();   // one popup at a time

	                CpuMenuArgs* args = new CpuMenuArgs();
	                args->engine = this;
	                args->winX = 0;
	                args->winY = 0;
	                args->mouseX = static_cast<int32>(x);
	                args->mouseY = static_cast<int32>(y);
	                args->currentDockH = static_cast<float>(std::ceil(fIconSizeSetting * 3.5f));

	                if (be_app && be_app->Lock()) {
	                    BWindow* mainNativeWin = DockNativeWindowHandle();
	                    if (mainNativeWin != nullptr) {
	                        args->winX = static_cast<int32>(mainNativeWin->Frame().left);
	                        args->winY = static_cast<int32>(mainNativeWin->Frame().top);
	                    }
	                    be_app->Unlock();
	                }

	                new AsyncCpuMenuRunner(args);
	            }
	            return;
	        }

	        currentX += dynamicGraphWidth;
	    }

	    // -------------------------------------------------------------------------
	    // Evaluate Click Bounds for Workspace Switcher Grid Component
	    // -------------------------------------------------------------------------
	    if (WorkspaceSwitcherShown()) {
	        currentX += clockSectionPadding + SeparatorRoomBefore("workspaces");

	        float dynamicWorkspaceWidth = dynamicWidths[workspaceSlotIdx];

	        HaikuRect workspaceBounds = {
	            currentX,
	            dockPlate.top,
	            currentX + dynamicWorkspaceWidth,
	            dockPlate.bottom
	        };

	        if (x >= workspaceBounds.left && x <= workspaceBounds.right &&
	            y >= workspaceBounds.top  && y <= workspaceBounds.bottom) {

	            if (button == SDL_BUTTON_LEFT) {
	                // Recompute the exact tile grid drawn in RenderFrame so a click always
	                // lands on the tile the user sees under the cursor.
	                float workspaceScale = dynamicScales[workspaceSlotIdx];
	                float dynamicWorkspaceHeight = 28.0f * workspaceScale * sizeRatio;
	                float workspaceTop = dockPlate.bottom - 10.0f - ((maxDockHeight / 2.0f) + (dynamicWorkspaceHeight / 2.0f));

	                int gridCols = 0, gridRows = 0, wsCount = 0;
	                GetWorkspaceGridLayout(gridCols, gridRows, wsCount);

	                float tileGap = 3.0f * sizeRatio;
	                float tileAreaLeft   = workspaceBounds.left + tileGap;
	                float tileAreaTop    = workspaceTop + tileGap;
	                float tileAreaWidth  = dynamicWorkspaceWidth  - (tileGap * (gridCols + 1));
	                float tileAreaHeight = dynamicWorkspaceHeight - (tileGap * (gridRows + 1));
	                float tileW = (gridCols > 0) ? (tileAreaWidth / gridCols) : 0.0f;
	                float tileH = (gridRows > 0) ? (tileAreaHeight / gridRows) : 0.0f;

	                for (int ws = 0; ws < wsCount; ++ws) {
	                    int col = ws % gridCols;
	                    int row = ws / gridCols;

	                    float tileLeft = tileAreaLeft + col * (tileW + tileGap);
	                    float tileTop  = tileAreaTop  + row * (tileH + tileGap);
	                    HaikuRect tileRect = { tileLeft, tileTop, tileLeft + tileW, tileTop + tileH };

	                    if (x >= tileRect.left && x <= tileRect.right && y >= tileRect.top && y <= tileRect.bottom) {
	                        activate_workspace(ws);
	                        break;
	                    }
	                }
	            } else if (button == SDL_BUTTON_RIGHT) {
	                // Right-click opens the bigger drag-to-move-windows preview;
	                // left-click keeps the quick-switch behavior above untouched.
	                if (gActiveWorkspacePreview != nullptr) {
	                    if (gActiveWorkspacePreview->Lock()) {
	                        gActiveWorkspacePreview->Quit();
	                    }
	                } else if (!MenuPopupOpen()) {
	                    BPoint anchorPoint(PrimaryLeft() + (workspaceBounds.left + workspaceBounds.right) / 2.0f,
	                                        (workspaceBounds.top + workspaceBounds.bottom) / 2.0f);
	                    gActiveWorkspacePreview = new WorkspacePreviewWindow(anchorPoint);
	                    gActiveWorkspacePreview->Show();
	                }
	            }
	            return;
	        }

	        currentX += dynamicWorkspaceWidth;
	    }

	} // HandleMouseClick end closing brace




	void SetHaikuMixerVolume(float targetVolumeFraction) {
#ifdef HD_VITRUVIAN
	    StartVolumeThread();
	    const int32 level = (int32)(std::min(1.0f, std::max(0.0f, targetVolumeFraction)) * 1000.0f + 0.5f);
	    atomic_set(&gVolumeWanted, level);
	    atomic_set(&gVolumeKnown, level);
	    release_sem(gVolumeAsked);
#else
	    BMediaRoster* roster = BMediaRoster::Roster();
	    if (!roster) return;

	    media_node mixerNode;
	    if (roster->GetAudioMixer(&mixerNode) == B_OK) {
	        BParameterWeb* parameterWeb = nullptr;
	        if (roster->GetParameterWebFor(mixerNode, &parameterWeb) == B_OK && parameterWeb != nullptr) {
	            int32 count = parameterWeb->CountParameters();
	            for (int32 i = 0; i < count; i++) {
	                BParameter* param = parameterWeb->ParameterAt(i);
	                if (param && (param->Type() == BParameter::B_CONTINUOUS_PARAMETER) &&
	                    (strcmp(param->Kind(), B_MASTER_GAIN) == 0 || strcmp(param->Name(), "Master") == 0)) {

	                    BContinuousParameter* gainSlider = static_cast<BContinuousParameter*>(param);
	                    float minGain = gainSlider->MinValue();
	                    float maxGain = gainSlider->MaxValue();

	                    // Convert the clean 0.0f - 1.0f percentage scale back into raw DB hardware scale factors
	                    float targetGainDb = minGain + (targetVolumeFraction * (maxGain - minGain));

	                    // Instruct Haiku's Media Server to apply the new gain limits instantly
	                    gainSlider->SetValue(&targetGainDb, sizeof(float), system_time());
	                    break;
	                }
	            }
	            delete parameterWeb;
	        }
	        roster->ReleaseNode(mixerNode);
	    }
#endif
	}



   void HandleMouseInput(int x, int y, Uint32 buttonState) {
        fMouseX = x; fMouseY = y;
        fIsResizing = false;
       if (fShowMainMenu && !fMainMenuBounds.Contains(x, y)) {
           if (y < fHeight - 140.0f) fShowMainMenu = false;
       }
    }



	void DrawGLRoundedRect(HaikuRect bounds, float radius, float r, float g, float b, float a, bool fill) {
	    int segments = 8; // Number of vertex points per corner circle slice

	    if (fill) {
	        glBegin(GL_TRIANGLE_FAN);
	    } else {
	        glBegin(GL_LINE_LOOP);
	    }

	    glColor4f(r, g, b, a);

	    // Array of corner coordinate anchors to loop through logically
	    struct Corner { float x, y, startAngle; } corners[4] = {
	        { bounds.right - radius, bounds.top + radius,    0.0f * static_cast<float>(M_PI) / 2.0f }, // Top-Right
	        { bounds.left + radius,  bounds.top + radius,    1.0f * static_cast<float>(M_PI) / 2.0f }, // Top-Left
	        { bounds.left + radius,  bounds.bottom - radius, 2.0f * static_cast<float>(M_PI) / 2.0f }, // Bottom-Left
	        { bounds.right - radius, bounds.bottom - radius, 3.0f * static_cast<float>(M_PI) / 2.0f }  // Bottom-Right
	    };

	    for (int i = 0; i < 4; ++i) {
	        for (int j = 0; j <= segments; ++j) {
	            float angle = corners[i].startAngle + (static_cast<float>(j) / static_cast<float>(segments)) * (static_cast<float>(M_PI) / 2.0f);
	            float vx = corners[i].x + std::cos(angle) * radius;
	            float vy = corners[i].y - std::sin(angle) * radius; // Inverted Y-axis tracking space
	            glVertex2f(vx, vy);
	        }
	    }
	    glEnd();
	}



	// The part of a rounded rectangle left of "right", filled: as thin columns, each as high as the shape is there.
	void DrawGLPillPart(HaikuRect bounds, float radius, float right, float r, float g, float b, float a) {
	    right = std::min(right, bounds.right);
	    if (right <= bounds.left) return;
	    glColor4f(r, g, b, a);
	    glBegin(GL_TRIANGLE_STRIP);
	    for (float x = bounds.left; ; x += 0.5f) {
	        const float at = std::min(x, right);
	        const float fromEnd = std::min(at - bounds.left, bounds.right - at);
	        float inset = 0.0f;
	        if (fromEnd < radius) {
	            const float across = radius - fromEnd;
	            inset = radius - std::sqrt(std::max(0.0f, radius * radius - across * across));
	        }
	        glVertex2f(at, bounds.top + inset);
	        glVertex2f(at, bounds.bottom - inset);
	        if (at >= right) break;
	    }
	    glEnd();
	}

	void DrawNativeSystemText(const char* text, float centerX, float baselineY, bool anchorAbove = true) {
	    if (text == nullptr || text[0] == '\0') return;

	    int textWidth = 0;
	    int textHeight = 0;

	    // Generate the bold, rounded-capsule texture matrix
	    HaikuTexture textTex = RenderWhiteTextToTexture(text, &textWidth, &textHeight, 11.0f);
	    if (textTex.id == 0) return;

	    // Direct mapping alignment bounding coordinates relative to icon centerline.
	    // anchorAbove hangs the text above baselineY (bottom-anchored dock, where the
	    // hover title floats above the icon); when false it hangs below baselineY
	    // instead (top-anchored dock, where there's no room above the icon).
	    float left = centerX - (textWidth / 2.0f);
	    float right = centerX + (textWidth / 2.0f);
	    float top = anchorAbove ? (baselineY - textHeight) : baselineY;
	    float bottom = anchorAbove ? baselineY : (baselineY + textHeight);

	    // State attribute protection sandbox
	    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT);

	    glEnable(GL_TEXTURE_2D);
	    glBindTexture(GL_TEXTURE_2D, textTex.id);

	    glEnable(GL_BLEND);
	    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	    // Keep internal color states tracking cleanly as absolute white
	    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

	    // Render the complete composite capsule quad asset onto the application layer
	    glBegin(GL_QUADS);
	        glTexCoord2f(0.0f, 0.0f); glVertex2f(left,  top);
	        glTexCoord2f(1.0f, 0.0f); glVertex2f(right, top);
	        glTexCoord2f(1.0f, 1.0f); glVertex2f(right, bottom);
	        glTexCoord2f(0.0f, 1.0f); glVertex2f(left,  bottom);
	    glEnd();

	    glPopAttrib();
	    glDeleteTextures(1, &textTex.id); // Eliminate dynamic memory leaks instantly
	}








	void RenderFrame(float yOffset) {
	    // =========================================================================
	    // 1. STEP POSIX TIMING ENGINES AND KERNEL RECORD SAMPLES
	    // =========================================================================
	    SyncDockWithRunningDeskbarApps();

	    {   // without a compositor the pictures of the cards come from reads of the screen: the fast path is set up once
	        static bool sPictureCaptureSetupAttempted = false;
	        if (!sPictureCaptureSetupAttempted && fShowWindowThumbnails && !gCompositor) {
	            sPictureCaptureSetupAttempted = true;
	            SetupDirectCaptureIfNeeded();
	        }
	    }

	    UpdateLiveClockTexture();
	    UpdateGlobalCpuLoadTracker();

	    // A menu is open: no hover popup may stay (or appear) next to it. Neither when a window of another program lies over the
	    // dock where the pointer is (a game running full screen): the user does not see the dock then.
	    if (MenuPopupOpen() || DockCoveredAtPointer()) {
	        if (gActiveTitleListPreview != nullptr) {
	            if (gActiveTitleListPreview->Lock()) gActiveTitleListPreview->Quit();
	            gActiveTitleListPreview = nullptr;
	        }
	        if (gActiveThumbnailPreview != nullptr) {
	            if (gActiveThumbnailPreview->Lock()) gActiveThumbnailPreview->Quit();
	            gActiveThumbnailPreview = nullptr;
	        }
	        if (gActiveWorkspacePreview != nullptr) {
	            if (gActiveWorkspacePreview->Lock()) gActiveWorkspacePreview->Quit();
	            gActiveWorkspacePreview = nullptr;
	        }
	    }
		static bigtime_t mouseLeftTime = 0;
		bool mouseIsOverAnyIcon = false;

	    // Read the live color from disk!
	    rgb_color systemBg = GetLiveSystemBackgroundColor();

	    // Update global class floats dynamically
	    fBgColorR = systemBg.red   / 255.0f;
	    fBgColorG = systemBg.green / 255.0f;
	    fBgColorB = systemBg.blue  / 255.0f;
	    // (or the wallpaper's picture: its mean at the dock's edge stands for it where one colour is wanted)
	    if (gDockFollowWallpaper) {
	        TakeDockBackdrop();
	        if (fBackdropTexture != 0) {
	            fBgColorR = fBackdropMean.red / 255.0f;
	            fBgColorG = fBackdropMean.green / 255.0f;
	            fBgColorB = fBackdropMean.blue / 255.0f;
	        }
	    }

	    // Clear the canvas with transparency (0.0f alpha)
	    // This allows wallpaper to show through properly!
	    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	    glClear(GL_COLOR_BUFFER_BIT);


		// Keep exploding shards from flying above the actual SDL window's visible bounds
		float fExplosionWindowTopBoundary = fHeight - DockWindowHeightFor(fIconSizeSetting);
		float fExplosionMinY = fExplosionWindowTopBoundary + 8.0f; // small safety margin (bottom-anchored dock)
		float fExplosionWindowBottomBoundary = DockWindowHeightFor(fIconSizeSetting);
		float fExplosionMaxY = fExplosionWindowBottomBoundary - 8.0f; // small safety margin (top-anchored dock)

        // =========================================================================
        // 2. FULLSCREEN WALLPAPER DRAW PASS (MODE-AWARE) - STATIONARY
        // Mirrors BPrivate::BackgroundImage::Show()'s four placement modes:
        // kCentered / kAtOffset (Manual) / kScaledToFit / kTiled
        // =========================================================================
        // Changing from the old wallpaper to the new one, over the time SnakeTracker takes for its own (the progress is 1
        // when nothing changes).
        if (!gCompositor) {
            glPushMatrix();
            glTranslatef(-PrimaryLeft(), 0.0f, 0.0f);
            const float progress = WallpaperFadeProgress();
            if (progress < 1.0f)
                DrawWallpaperTransition(progress);
            else
                DrawWallpaperLayer(fWallpaperTexture, fWallpaperMode, fWallpaperOffset, 1.0f);
            glPopMatrix();
        }

        // =========================================================================
        // NEW MATRIX TRANSLATION FOR THE AUTOHIDE OVERLAY ELEMENTS
        // =========================================================================
        glPushMatrix();
        // Bottom-anchored dock hides by sliding down off the screen's bottom edge;
        // top-anchored dock hides by sliding up off the screen's top edge instead.
        glTranslatef(0.0f, (gDockLocation == kDockLocationTop) ? -yOffset : yOffset, 0.0f);

        // =========================================================================
        // 3. TASKBAR-ENABLED DOCK WIDTH GEOMETRY CALCULATIONS (UNIFIED ZOOM PIPELINE)
        // =========================================================================
        // FIXED SIZING PIPELINE: Replaced the hardcoded '48.0f' float limits completely
        // with your live fBaseIconSize configuration setting variable!
        float baseSize = fIconSizeSetting;
        float padding  = 12.0f;

        size_t baselineLaunchersCount = fDesktopItems.size() + 1;

        size_t activeWindowsCount = 0;
        for (const auto& w : fTaskbarWindows) {
            if (*w.openStateFlag == true) activeWindowsCount++;
        }

        size_t totalIconsCount = baselineLaunchersCount + activeWindowsCount;

        // Configuration variables for the status widgets (Now scales dynamically relative to icon size changes!)
        float clockSectionPadding = 24.0f;
        float cpuGraphWidth       = 60.0f;
        float workspaceGraphWidth = 60.0f;
        float separatorGapPadding = 16.0f;

        // FIXED SIZING: The trash bin launcher now scales uniformly alongside your application icons
        float baseTrashSize       = fIconSizeSetting;
        float baseVolumeWidth     = 44.0f; // Slider horizontal layout width footprint allocation

        // Arrays to store real-time calculations for EVERY component
        std::vector<float> dynamicWidths;
        std::vector<float> dynamicScales;
        float maxDockHeight = baseSize;

        // -------------------------------------------------------------------------
        // PASS 1: PROGRESSIVE MULTI-PASS COORDINATE RE-ANCHORING
        // -------------------------------------------------------------------------

        float totalCalculatedWidth = 0.0f;
        // Zoom is measured against each element's *resting* (unzoomed) center,
        // not its zoomed one. Measuring against the zoomed layout fed back on
        // itself -- an element growing shifts its neighbours, which changes
        // their distance to the cursor, which changes their zoom -- and never
        // settled, which showed up as jitter, worst on the widgets farthest
        // from the dock's center. Pass 0 lays everything out at rest (scale 1)
        // and records those centers; pass 1 applies the zoom they imply.
        std::vector<float> restCenters;
        int fitSteps = 0;
        for (int convergencePass = 0; convergencePass < 2; ++convergencePass) {
            size_t zoomSlot = 0;
            auto ZoomCenterX = [&](float liveCenterX) -> float {
                if (convergencePass == 0) {
                    restCenters.push_back(liveCenterX);
                    return 1.0e9f; // far away -> scale 1 while measuring the rest layout
                }
                return (zoomSlot < restCenters.size()) ? restCenters[zoomSlot++] : liveCenterX;
            };
            dynamicWidths.clear();
            dynamicScales.clear();
            maxDockHeight = baseSize;

            // Start reading layouts from a relative left offset margin
            float progressiveX = (fWidth / 2.0f) - (totalCalculatedWidth / 2.0f);

            // 1. Process standard app launchers & active window indicators (2D SMOOTH FIX)
            for (size_t i = 0; i < totalIconsCount; ++i) {
                progressiveX += SeparatorRoomBefore(IconSpanKey(i, baselineLaunchersCount));
                float approxCenterX = progressiveX + (baseSize / 2.0f);

                // Calculate the visual center point of the icon on the Y axis
                float approxCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                // Compute independent delta vectors
                float distanceX = std::abs(fMouseX - ZoomCenterX(approxCenterX));
                float distanceY = std::abs(fMouseY - approxCenterY);

                // Calculate true 2D hypotenuse distance from the mouse to the center of the icon
                float distance2D = std::sqrt(distanceX * distanceX + distanceY * distanceY);

                float scale = 1.0f;
                if (gDockZoomEngage > 0.0f && distance2D < kDockZoomReach) {
                    scale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distance2D);
                }

                float finalSize = baseSize * scale;
                dynamicWidths.push_back(finalSize);
                dynamicScales.push_back(scale);

                if (finalSize > maxDockHeight) maxDockHeight = finalSize;
                progressiveX += finalSize + padding;
            }



            if (totalIconsCount > 0) progressiveX -= padding;

            // Account for the structural native app split divider
            if (activeWindowsCount > 0) {
                progressiveX += LaunchersSeparatorRoom();
            }


            // =========================================================================
            // PROCESS HAIKU TRASH CAN COMPONENT METRICS (2D SMOOTH FIX)
            // =========================================================================
            progressiveX += padding + TrashSeparatorRoom();
            float approxTrashCenterX = progressiveX + (baseTrashSize / 2.0f);

            // Calculate the spatial center point of the Trash Can icon on the Y axis
            float approxTrashCenterY = DockEdgeY(10.0f + (baseTrashSize / 2.0f));

            // Compute separate directional delta vectors
            float distanceTrashX = std::abs(fMouseX - ZoomCenterX(approxTrashCenterX));
            float distanceTrashY = std::abs(fMouseY - approxTrashCenterY);

            // Calculate true 2D distance using the hypotenuse formula
            float distanceTrash2D = std::sqrt(distanceTrashX * distanceTrashX + distanceTrashY * distanceTrashY);

            float trashScale = 1.0f;
            if (gDockZoomEngage > 0.0f && distanceTrash2D < kDockZoomReach) {
                trashScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceTrash2D);
            }

            float finalTrashSize = baseTrashSize * trashScale;
            dynamicWidths.push_back(finalTrashSize);
            dynamicScales.push_back(trashScale);
            if (finalTrashSize > maxDockHeight) maxDockHeight = finalTrashSize;
            progressiveX += finalTrashSize;


	   	    // =========================================================================
	        // DYNAMIC SYSTEM TRAY SLOT WIDTH PARAMETER (2D SMOOTH FIX)
	        // NOTE: Uses 6.0f internal spacing to match your main RenderFrame pipeline!
	        // =========================================================================
	        if (showSystemTray) {
            	// Run our throttled texture sync check
            	SyncDynamicSystrayTextures();
			}
	        float traySectionPadding = clockSectionPadding;

            float baselineTrayWidth = 0.0f;
            TrayLayout trayLayout;
            trayLayout.width = trayLayout.height = trayLayout.itemHeight = 0.0f;
            if (showSystemTray) {
                trayLayout = ComputeTrayLayout(baseSize);
                baselineTrayWidth = trayLayout.width;
            }

	        progressiveX += traySectionPadding + (showSystemTray ? SeparatorRoomBefore("tray") : 0.0f);
	        float approxTrayCenterX = progressiveX + (baselineTrayWidth / 2.0f);

	        // Calculate the standard spatial center point on the Y axis for the tray row
	        float approxTrayCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

	        // Compute independent delta vectors
	        float distanceTrayX = std::abs(fMouseX - ZoomCenterX(approxTrayCenterX));
	        float distanceTrayY = std::abs(fMouseY - approxTrayCenterY);

	        // Calculate true 2D distance using the hypotenuse formula
	        float distanceTray2D = std::sqrt(distanceTrayX * distanceTrayX + distanceTrayY * distanceTrayY);

	        float trayScale = 1.0f;
	        // FIX: Base magnification entirely on the 2D radial distance sphere
	        if (gDockZoomEngage > 0.0f && distanceTray2D < kDockZoomReach) {
	            trayScale = 1.0f + (TrayZoomLimit(trayLayout, fIconZoom, baseSize) - 1.0f) * DockZoomFalloff(distanceTray2D);
	        }

	        dynamicWidths.push_back(baselineTrayWidth * trayScale);
	        dynamicScales.push_back(trayScale);
	        progressiveX += (baselineTrayWidth * trayScale);
	        // =========================================================================


            // =========================================================================
            // PROCESS SYSTEM CLOCK COMPONENT METRICS (2D SMOOTH FIX)
            // =========================================================================
            if (ClockWidgetShown() && fClockTexture.id != 0) {
                progressiveX += clockSectionPadding + SeparatorRoomBefore("clock");

                float highDpiCompensateFactor = 0.42f;
                float baselineClockLayoutWidth = static_cast<float>(fClockWidth) * highDpiCompensateFactor;

                float approxClockCenterX = progressiveX + (baselineClockLayoutWidth / 2.0f);

                // Calculate spatial center point on the Y axis for the text string element
                float approxClockCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                float distanceClockX = std::abs(fMouseX - ZoomCenterX(approxClockCenterX));
                float distanceClockY = std::abs(fMouseY - approxClockCenterY);
                float distanceClock2D = std::sqrt(distanceClockX * distanceClockX + distanceClockY * distanceClockY);

                float clockScale = 1.0f;
                if (gDockZoomEngage > 0.0f && distanceClock2D < kDockZoomReach) {
                    clockScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceClock2D);
                }

                dynamicWidths.push_back(baselineClockLayoutWidth * clockScale);
                dynamicScales.push_back(clockScale);
                progressiveX += (baselineClockLayoutWidth * clockScale);
            } else {
                dynamicWidths.push_back(0.0f);
                dynamicScales.push_back(1.0f);
            }

            // The Eyeballs widget, right of the clock (its slot is the last one, see below)
            float eyeballsWidth = 0.0f, eyeballsScale = 1.0f;
            if (EyeballsBesideClock()) {
                progressiveX += clockSectionPadding + SeparatorRoomBefore("eyes");
                const float baseEyeballsWidth = 48.0f * (baseSize / 48.0f);
                const float distanceX = std::abs(fMouseX - ZoomCenterX(progressiveX + (baseEyeballsWidth / 2.0f)));
                const float distanceY = std::abs(fMouseY - DockEdgeY(10.0f + (baseSize / 2.0f)));
                const float distance2D = std::sqrt(distanceX * distanceX + distanceY * distanceY);
                if (gDockZoomEngage > 0.0f && distance2D < kDockZoomReach) {
                    eyeballsScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distance2D);
                }
                eyeballsWidth = baseEyeballsWidth * eyeballsScale;
                progressiveX += eyeballsWidth;
            }

            // =========================================================================
            // PROCESS DYNAMIC VOLUME SLIDER COMPONENT METRICS (2D SMOOTH FIX)
            // =========================================================================
            float layoutSizeRatio = baseSize / 48.0f;

            if (VolumeSliderShown()) {
                // Proportional Separator
                progressiveX += (clockSectionPadding * layoutSizeRatio) + SeparatorRoomBefore("volume");

                float scaledBaseVolumeWidth = baseVolumeWidth * layoutSizeRatio;
                float approxVolCenterX = progressiveX + (scaledBaseVolumeWidth / 2.0f);
                float approxVolCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                float distanceVolX = std::abs(fMouseX - ZoomCenterX(approxVolCenterX));
                float distanceVolY = std::abs(fMouseY - approxVolCenterY);
                float distanceVol2D = std::sqrt(distanceVolX * distanceVolX + distanceVolY * distanceVolY);

                float volScale = 1.0f;
                if (gDockZoomEngage > 0.0f && distanceVol2D < kDockZoomReach) {
                    volScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceVol2D);
                }

                dynamicWidths.push_back(scaledBaseVolumeWidth * volScale);
                dynamicScales.push_back(volScale);
                progressiveX += (scaledBaseVolumeWidth * volScale);
            } else {
                dynamicWidths.push_back(0.0f);
                dynamicScales.push_back(1.0f);
            }

            // =========================================================================
            // PROCESS GRAPHICAL CPU MONITOR METRICS (2D SMOOTH FIX)
            // =========================================================================
            if (CpuGraphShown()) {
                // Proportional Separator
                progressiveX += (clockSectionPadding * layoutSizeRatio) + SeparatorRoomBefore("cpu");

                float scaledCpuGraphWidth = cpuGraphWidth * layoutSizeRatio;
                float approxCpuCenterX = progressiveX + (scaledCpuGraphWidth / 2.0f);
                float approxCpuCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                float distanceCpuX = std::abs(fMouseX - ZoomCenterX(approxCpuCenterX));
                float distanceCpuY = std::abs(fMouseY - approxCpuCenterY);
                float distanceCpu2D = std::sqrt(distanceCpuX * distanceCpuX + distanceCpuY * distanceCpuY);

                float cpuScale = 1.0f;
                if (gDockZoomEngage > 0.0f && distanceCpu2D < kDockZoomReach) {
                    cpuScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceCpu2D);
                }

                float finalCpuWidth = scaledCpuGraphWidth * cpuScale;
                dynamicWidths.push_back(finalCpuWidth);
                dynamicScales.push_back(cpuScale);
                progressiveX += finalCpuWidth;
            } else {
                dynamicWidths.push_back(0.0f);
                dynamicScales.push_back(1.0f);
            }

            // =========================================================================
            // PROCESS WORKSPACE SWITCHER METRICS (2D SMOOTH FIX)
            // =========================================================================
            if (WorkspaceSwitcherShown()) {
                progressiveX += (clockSectionPadding * layoutSizeRatio) + SeparatorRoomBefore("workspaces");

                float scaledWorkspaceWidth = workspaceGraphWidth * layoutSizeRatio;
                float approxWorkspaceCenterX = progressiveX + (scaledWorkspaceWidth / 2.0f);
                float approxWorkspaceCenterY = DockEdgeY(10.0f + (baseSize / 2.0f));

                float distanceWorkspaceX = std::abs(fMouseX - ZoomCenterX(approxWorkspaceCenterX));
                float distanceWorkspaceY = std::abs(fMouseY - approxWorkspaceCenterY);
                float distanceWorkspace2D = std::sqrt(distanceWorkspaceX * distanceWorkspaceX + distanceWorkspaceY * distanceWorkspaceY);

                float workspaceScale = 1.0f;
                if (gDockZoomEngage > 0.0f && distanceWorkspace2D < kDockZoomReach) {
                    workspaceScale = 1.0f + (fIconZoom - 1.0f) * DockZoomFalloff(distanceWorkspace2D);
                }

                float finalWorkspaceWidth = scaledWorkspaceWidth * workspaceScale;
                dynamicWidths.push_back(finalWorkspaceWidth);
                dynamicScales.push_back(workspaceScale);
                progressiveX += finalWorkspaceWidth;
            } else {
                dynamicWidths.push_back(0.0f);
                dynamicScales.push_back(1.0f);
            }
            dynamicWidths.push_back(eyeballsWidth);
            dynamicScales.push_back(eyeballsScale);

            float leftEdge = (fWidth / 2.0f) - (totalCalculatedWidth / 2.0f);
            totalCalculatedWidth = progressiveX - leftEdge;

            // Too wide for the screen: smaller icons, and measure again.
            if (convergencePass == 0 && fitSteps < 8) {
                const float fitted = DockFittedIconSize(baseSize, totalCalculatedWidth, static_cast<float>(fWidth));
                if (baseSize - fitted > 0.25f) {
                    ++fitSteps;
                    baseSize = baseTrashSize = fitted;
                    totalCalculatedWidth = 0.0f;
                    restCenters.clear();
                    convergencePass = -1;
                    continue;
                }
            }

            // Pass 0 started at the screen center before the width was known;
            // shift its recorded centers onto the properly centered rest layout.
            if (convergencePass == 0) {
                for (size_t c = 0; c < restCenters.size(); ++c) {
                    restCenters[c] -= totalCalculatedWidth / 2.0f;
                }
            }
        }
        fBaseIconSize = baseSize;





		//@here0
        //Renderdraw
        // -----------------------------	--------------------------------------------
        // PASS 2: BOUNDS SETTLEMENT AND BACKPLATE GEOMETRY ALLOCATION
        // -------------------------------------------------------------------------
        size_t trashSlotIdx  = totalIconsCount;
        size_t traySlotIdx   = totalIconsCount + 1;
        size_t clockSlotIdx  = totalIconsCount + 2;
        size_t volumeSlotIdx = totalIconsCount + 3;
        size_t cpuSlotIdx    = totalIconsCount + 4;
        size_t workspaceSlotIdx = totalIconsCount + 5;
        size_t eyeballsSlotIdx = totalIconsCount + 6;

        // Calculate our dynamic size ratio multiplier based on your slider baseline
        float layoutSizeRatio = baseSize / 48.0f;
		float leftPaddingbuffer   = 1.0f;
        // --- RE-ADDED MISSING VARIABLE DECLARATIONS ---
        float dockMarginBottom = 15.0f;
        HaikuRect dockPlate;
        // ----------------------------------------------
        // SMART SIZING: Side padding changes dynamically with the icon size scale factor!
        float internalSidePadding = std::max(20.0f, fBaseIconSize * layoutSizeRatio);

        // SMART SCALED BUFFER: Calculates a safety buffer if layout drift occurs at high scales
        float clippingCompensation = 0.0f;
        if (layoutSizeRatio > 1.0f) {
            clippingCompensation = (leftPaddingbuffer * (layoutSizeRatio - 60.0f));
        }

        // Apply our responsive width tracking variable
        float adjustedTotalWidth = totalCalculatedWidth + clippingCompensation;

        // Balance the dock backplate relative to the dynamically scaled row footprint
        dockPlate.left   = (fWidth / 2.0f) - (adjustedTotalWidth / 2.0f) - internalSidePadding;
        dockPlate.right  = (fWidth / 2.0f) + (adjustedTotalWidth / 2.0f) + internalSidePadding;

        // DYNAMIC HEIGHT SCALE: Automatically adapts panel thickness to the icons
        if (gDockLocation == kDockLocationTop) {
            dockPlate.top    = dockMarginBottom;
            dockPlate.bottom = dockPlate.top + maxDockHeight + 20.0f;
        } else {
            dockPlate.bottom = fHeight - dockMarginBottom;
            dockPlate.top    = dockPlate.bottom - maxDockHeight - 20.0f;
        }

        // Lock down definitive trash hitbox using converged data fields
        float renderingTrashSize = dynamicWidths[trashSlotIdx];

        fTrashRect.right = fTrashRect.left + renderingTrashSize;
        if (gDockLocation == kDockLocationTop) {
            fTrashRect.top = dockPlate.top + 10.0f;
            fTrashRect.bottom = dockPlate.top + 10.0f + renderingTrashSize;
        } else {
            fTrashRect.top = dockPlate.bottom - 10.0f - renderingTrashSize;
            fTrashRect.bottom = dockPlate.bottom - 10.0f;
        }


        // =========================================================================
        // BACKPLATE CONTAINER SHELF RENDERING (OPTION A: DYNAMIC SYNCD FADE)
        // =========================================================================
        // (texturing off: the last thing the frame before drew may have left it on, and the panel, drawn with some picture's
        // see-through corner for its texture, then did not show at all)
        glDisable(GL_TEXTURE_2D);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        float cornerRadius = 15.0f;

        //DrawFilledRoundedRect(dockPlate, cornerRadius, 0.95f, 0.95f, 0.95f, fDockAlpha);

        if (HorizontalShelf()) {
            // (on a composited desktop the shelf goes under everything when all of it is drawn: see DrawShelfUnder())
            if (!gCompositor) {
                DrawShelf(dockPlate, false);
                KeepShelfPicture(dockPlate);     // for the mirror images: see DrawShelfMirror()
            }
        } else {
            if (gDockFollowWallpaper && fBackdropTexture != 0)
                DrawBackdropRoundedRect(dockPlate, cornerRadius, fDockAlpha);
            else
                DrawFilledRoundedRect(dockPlate, cornerRadius, fBgColorR, fBgColorG, fBgColorB, fDockAlpha);

            DrawOutlineRoundedRect(dockPlate, cornerRadius, 0.15f, 0.15f, 0.15f, fDockAlpha);
        }

        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

        // =========================================================================
        // 5. CORE ICON RENDERING ENGINE WITH ACTIVE RUNNING TASKBAR SPLITS
        // =========================================================================
        // -------------------------------------------------------------------------
        // DEFERRED HOVER STATE REGISTERS (Clears state for the fresh rendering pass)
        // -------------------------------------------------------------------------


        BString activeDisplayString = "";

        // -------------------------------------------------------------------------
        // VERTICAL PREVIEW LIST SETUP
        // -------------------------------------------------------------------------
        fShouldDrawList = false;
        float listBaseX = 0.0f;
        float listBaseY = 0.0f;


        float currentX = dockPlate.left + 20.0f;
        size_t renderingSlotIdx = 0;

		// Step A
        // STEP 1: RENDER THE BASELINE SYSTEM SHORTCUTS (LEAF MENU + DESKTOP DIRECTORY ENTRIES)
        fDockSpans.clear();
        for (size_t i = 0; i < baselineLaunchersCount; ++i) {
            float size = dynamicWidths[renderingSlotIdx];
            currentX += SeparatorRoomBefore(IconSpanKey(i, baselineLaunchersCount));
            fDockSpans.push_back({ IconSpanKey(i, baselineLaunchersCount), currentX, currentX + size });
            float scale = dynamicScales[renderingSlotIdx];
            HaikuRect iconBounds;
            iconBounds.left = currentX;
            iconBounds.right = currentX + size;
            if (gDockLocation == kDockLocationTop) {
                iconBounds.top = dockPlate.top + 10.0f;
                iconBounds.bottom = dockPlate.top + 10.0f + size;
            } else {
                iconBounds.top = dockPlate.bottom - 10.0f - size;
                iconBounds.bottom = dockPlate.bottom - 10.0f;
            }

            if (i == 0) {
                if (fHaikuMenuIcon.id != 0) {
                    glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, fHaikuMenuIcon.id);

                    // --- BOUNCE AND POP TRANSFORM FOR LEAF ICON ---
                    glPushMatrix();
                    float centerX = iconBounds.left + (size / 2.0f);
                    float centerY = iconBounds.top + (size / 2.0f);

                    float bounceOffset = 0.0f;
                    float popScale = 1.0f;
                    float rotationAngle = 0.0f;
                    float scaleX = 1.0f;
                    float scaleY = 1.0f;
            		float animProgress = 0.0f;
            		bool isExploding = false;
            bool isMelting = false;

                    if (!fEffectAppName.empty() && fEffectAppName == "LeafMenu" && fEffectAnimationStartTime > 0) {
                        uint32 elapsedTicks = SDL_GetTicks() - fEffectAnimationStartTime;
						if (elapsedTicks < OpenEffectDurationMs()) {
                            animProgress = static_cast<float>(elapsedTicks) / static_cast<float>(OpenEffectDurationMs());

                            if (fEffectBounceEnabled) {
                                bounceOffset = std::sin(animProgress * 3.14159f * 3.0f) * (1.0f - animProgress) * 30.0f;
                                popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.4f;
                                scaleX = popScale;
                                scaleY = popScale;
                            } else if (fEffectSpinEnabled) {
                                rotationAngle = animProgress * 360.0f;
                                popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.2f;
                                scaleX = popScale;
                                scaleY = popScale;
                            } else if (fEffectIllusionEnabled) {
                                scaleX = 1.0f + std::sin(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                                scaleY = 1.0f + std::cos(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                                rotationAngle = std::sin(animProgress * 3.14159f * 2.0f) * 15.0f;
                            } else if (fEffectWobbleEnabled) {
                                rotationAngle = std::sin(animProgress * 3.14159f * 8.0f) * 22.0f * (1.0f - animProgress);
                                popScale = 1.0f + std::sin(animProgress * 3.14159f * 2.0f) * 0.2f * (1.0f - animProgress);
                                scaleX = popScale;
                                scaleY = popScale;
                            } else if (fEffectMeltEnabled || fEffectTornadoEnabled || fEffectBubblesEnabled) {
                                isMelting = true;
                            } else if (fEffectExplodeEnabled) {
                                isExploding = true;
                                animProgress = 1.0f - animProgress;     // opening: the pieces fly together
                            } else {
                                // No Effects selected: keep default identities (no animation offset)
                            }
                        }
                    }

					float directionalBounceOffset = (gDockLocation == kDockLocationTop) ? -bounceOffset : bounceOffset;
				glTranslatef(centerX, centerY - directionalBounceOffset, 0.0f);
                    if (rotationAngle != 0.0f) {
                        glRotatef(rotationAngle, 0.0f, 0.0f, 1.0f);
                    }
                    glScalef(scaleX, scaleY, 1.0f);
                    if (isMelting && animProgress > 0.0f) {
                        DrawOwnEffect(size, animProgress, 1u, false);
                    } else if (isExploding && animProgress > 0.0f) {
                        // Shatter into a 5x5 grid of flying pieces with gravity drop
                        int cols = 5;
                        int rows = 5;
                        float subSize = size / cols;

                        glBegin(GL_QUADS);
                        for (int y = 0; y < rows; ++y) {
                            for (int x = 0; x < cols; ++x) {
                                float relX = (x + 0.5f) / cols - 0.5f;
                                float relY = (y + 0.5f) / rows - 0.5f;

                                float scatterDist = animProgress * 140.0f;
                                float angle = static_cast<float>(x * 37 + y * 59);
                                float dirX = relX + std::cos(angle) * 0.3f;
                                float dirY = relY + std::sin(angle) * 0.3f;

                                float len = std::sqrt(dirX * dirX + dirY * dirY);
                                if (len > 0.001f) {
                                    dirX /= len;
                                    dirY /= len;
                                }

                                float offsetX = dirX * scatterDist * (0.8f + (x % 2) * 0.4f);
                                float offsetY = dirY * scatterDist * (0.8f + (y % 2) * 0.4f) + (animProgress * animProgress * 50.0f); // Gravity

								float pLeft = -size/2.0f + x * subSize + offsetX;
                                float pRight = pLeft + subSize;
								float pTop = -size/2.0f + y * subSize + offsetY;
								float pBottom = pTop + subSize;

								// Keep the shard within the dock window's visible bounds, whichever
								// screen edge the dock (and its small SDL window) is anchored to.
								if (gDockLocation == kDockLocationTop) {
								    float absoluteBottom = (centerY - directionalBounceOffset) + pBottom;
								    if (absoluteBottom > fExplosionMaxY) {
								        float correction = absoluteBottom - fExplosionMaxY;
								        pTop -= correction;
								        pBottom -= correction;
								    }
								} else {
								    float absoluteTop = (centerY - directionalBounceOffset) + pTop;
								    if (absoluteTop < fExplosionMinY) {
								        float correction = fExplosionMinY - absoluteTop;
								        pTop += correction;
								        pBottom += correction;
								    }
								}

                                float u1 = static_cast<float>(x) / cols;
                                float u2 = static_cast<float>(x + 1) / cols;
                                float v1 = static_cast<float>(y) / rows;
                                float v2 = static_cast<float>(y + 1) / rows;

                                glTexCoord2f(u1, v1); glVertex2f(pLeft, pTop);
                                glTexCoord2f(u2, v1); glVertex2f(pRight, pTop);
                                glTexCoord2f(u2, v2); glVertex2f(pRight, pBottom);
                                glTexCoord2f(u1, v2); glVertex2f(pLeft, pBottom);
                            }
                        }
                        glEnd();
                    } else {
                    glBegin(GL_QUADS);
                        glTexCoord2f(0.0f, 0.0f); glVertex2f(-size/2.0f, -size/2.0f);
                        glTexCoord2f(1.0f, 0.0f); glVertex2f(size/2.0f, -size/2.0f);
                        glTexCoord2f(1.0f, 1.0f); glVertex2f(size/2.0f, size/2.0f);
                        glTexCoord2f(0.0f, 1.0f); glVertex2f(-size/2.0f, size/2.0f);
                    glEnd();
                    }
                    glPopMatrix();
                    // ----------------------------------------------

                    glBindTexture(GL_TEXTURE_2D, 0); glDisable(GL_TEXTURE_2D);
                }
            } else {
                size_t itemIdx = i - 1; auto& item = fDesktopItems[itemIdx];
                if (item.texture.id != 0) {
                    glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, item.texture.id);

                    // Bounce and Pop pass 1
                    glPushMatrix();
                    float centerX = iconBounds.left + (size / 2.0f);
                    float centerY = iconBounds.top + (size / 2.0f);

                    float bounceOffset = 0.0f;
                    float popScale = 1.0f;
                    float rotationAngle = 0.0f;
                    float scaleX = 1.0f;
                    float scaleY = 1.0f;
            		float animProgress = 0.0f;
            		bool isExploding = false;
            bool isMelting = false;

                    if (!fEffectAppName.empty() && item.name == fEffectAppName && fEffectAnimationStartTime > 0) {
                        uint32 elapsedTicks = SDL_GetTicks() - fEffectAnimationStartTime;
						if (elapsedTicks < OpenEffectDurationMs()) {
                            animProgress = static_cast<float>(elapsedTicks) / static_cast<float>(OpenEffectDurationMs());

                            if (fEffectBounceEnabled) {
                                bounceOffset = std::sin(animProgress * 3.14159f * 3.0f) * (1.0f - animProgress) * 30.0f;
                                popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.4f;
                                scaleX = popScale;
                                scaleY = popScale;
                            } else if (fEffectSpinEnabled) {
                                rotationAngle = animProgress * 360.0f;
                                popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.2f;
                                scaleX = popScale;
                                scaleY = popScale;
                            } else if (fEffectIllusionEnabled) {
                                scaleX = 1.0f + std::sin(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                                scaleY = 1.0f + std::cos(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                                rotationAngle = std::sin(animProgress * 3.14159f * 2.0f) * 15.0f;
                            } else if (fEffectWobbleEnabled) {
                                rotationAngle = std::sin(animProgress * 3.14159f * 8.0f) * 22.0f * (1.0f - animProgress);
                                popScale = 1.0f + std::sin(animProgress * 3.14159f * 2.0f) * 0.2f * (1.0f - animProgress);
                                scaleX = popScale;
                                scaleY = popScale;
                            } else if (fEffectMeltEnabled || fEffectTornadoEnabled || fEffectBubblesEnabled) {
                                isMelting = true;
                            } else if (fEffectExplodeEnabled) {
                                isExploding = true;
                                animProgress = 1.0f - animProgress;     // opening: the pieces fly together
                            } else {
                                // No Effects selected: keep default identities (no animation offset)
                            }
                        }
                    }
					float directionalBounceOffset = (gDockLocation == kDockLocationTop) ? -bounceOffset : bounceOffset;
				glTranslatef(centerX, centerY - directionalBounceOffset, 0.0f);
                    if (rotationAngle != 0.0f) {
                        glRotatef(rotationAngle, 0.0f, 0.0f, 1.0f);
                    }
                    glScalef(scaleX, scaleY, 1.0f);
                    if (isMelting && animProgress > 0.0f) {
                        DrawOwnEffect(size, animProgress, static_cast<uint32>(std::hash<std::string>()(item.name)), false);
                    } else if (isExploding && animProgress > 0.0f) {
                        // Shatter into a 5x5 grid of flying pieces with gravity drop
                        int cols = 5;
                        int rows = 5;
                        float subSize = size / cols;

                        glBegin(GL_QUADS);
                        for (int y = 0; y < rows; ++y) {
                            for (int x = 0; x < cols; ++x) {
                                float relX = (x + 0.5f) / cols - 0.5f;
                                float relY = (y + 0.5f) / rows - 0.5f;

                                float scatterDist = animProgress * 140.0f;
                                float angle = static_cast<float>(x * 37 + y * 59);
                                float dirX = relX + std::cos(angle) * 0.3f;
                                float dirY = relY + std::sin(angle) * 0.3f;

                                float len = std::sqrt(dirX * dirX + dirY * dirY);
                                if (len > 0.001f) {
                                    dirX /= len;
                                    dirY /= len;
                                }

                                float offsetX = dirX * scatterDist * (0.8f + (x % 2) * 0.4f);
                                float offsetY = dirY * scatterDist * (0.8f + (y % 2) * 0.4f) + (animProgress * animProgress * 50.0f); // Gravity

								float pLeft = -size/2.0f + x * subSize + offsetX;
                                float pRight = pLeft + subSize;
								float pTop = -size/2.0f + y * subSize + offsetY;
								float pBottom = pTop + subSize;

								// Keep the shard within the dock window's visible bounds, whichever
								// screen edge the dock (and its small SDL window) is anchored to.
								if (gDockLocation == kDockLocationTop) {
								    float absoluteBottom = (centerY - directionalBounceOffset) + pBottom;
								    if (absoluteBottom > fExplosionMaxY) {
								        float correction = absoluteBottom - fExplosionMaxY;
								        pTop -= correction;
								        pBottom -= correction;
								    }
								} else {
								    float absoluteTop = (centerY - directionalBounceOffset) + pTop;
								    if (absoluteTop < fExplosionMinY) {
								        float correction = fExplosionMinY - absoluteTop;
								        pTop += correction;
								        pBottom += correction;
								    }
								}

                                float u1 = static_cast<float>(x) / cols;
                                float u2 = static_cast<float>(x + 1) / cols;
                                float v1 = static_cast<float>(y) / rows;
                                float v2 = static_cast<float>(y + 1) / rows;

                                glTexCoord2f(u1, v1); glVertex2f(pLeft, pTop);
                                glTexCoord2f(u2, v1); glVertex2f(pRight, pTop);
                                glTexCoord2f(u2, v2); glVertex2f(pRight, pBottom);
                                glTexCoord2f(u1, v2); glVertex2f(pLeft, pBottom);
                            }
                        }
                        glEnd();
                    } else {
                    glBegin(GL_QUADS);
                        glTexCoord2f(0.0f, 0.0f); glVertex2f(-size/2.0f, -size/2.0f);
                        glTexCoord2f(1.0f, 0.0f); glVertex2f(size/2.0f, -size/2.0f);
                        glTexCoord2f(1.0f, 1.0f); glVertex2f(size/2.0f, size/2.0f);
                        glTexCoord2f(0.0f, 1.0f); glVertex2f(-size/2.0f, size/2.0f);
                    glEnd();
                    }
                    glPopMatrix();
                    //
                    glBindTexture(GL_TEXTURE_2D, 0); glDisable(GL_TEXTURE_2D);
                }

                if (scale > 1.0f + (fIconZoom - 1.0f) * 0.5f && item.textTexture.id != 0) {
                    int tw = 0, th = 0;
                    glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, item.textTexture.id);
                    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &tw);
                    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &th);
                    glColor4f(1.0f, 1.0f, 1.0f, 1.0f); // Solid crisp white tooltip text ink
                    float tx = currentX + (size / 2.0f) - (tw / 2.0f); float ty = iconBounds.top - th - 6.0f;
                    glBegin(GL_QUADS);
                        glTexCoord2f(0.0f, 0.0f); glVertex2f(tx, ty); glTexCoord2f(1.0f, 0.0f); glVertex2f(tx + tw, ty);
                        glTexCoord2f(1.0f, 1.0f); glVertex2f(tx + tw, ty + th); glTexCoord2f(0.0f, 1.0f); glVertex2f(tx, ty + th);
                    glEnd();
                    glBindTexture(GL_TEXTURE_2D, 0); glDisable(GL_TEXTURE_2D);
                }
            }
            currentX += size + padding;
            renderingSlotIdx++;
        }

		// STEP 2: IF RUNNING WINDOWS EXIST, DRAW A STRUCTURAL TASKBAR VERTICAL DIVIDER LINE
		// (unless the user took it away: then the first app follows the launchers as closely as any icon follows another)
		if (activeWindowsCount > 0 && SeparatorShown("launchers")) {
				// DIVIDER LINE, in the middle of the space it takes
		        float lineLeftSnappedX = std::floor(currentX + (kSeparatorRoom - padding) / 2.0f + 0.5f);
		        glLineWidth(2.0f);
		        glColor4f(0.15f, 0.15f, 0.15f, fDockAlpha * 0.5f);
		        glBegin(GL_LINES);
		            glVertex2f(lineLeftSnappedX, SeparatorTop(dockPlate));
		            glVertex2f(lineLeftSnappedX, SeparatorBottom(dockPlate));
		        glEnd();
		        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

			currentX += kSeparatorRoom;
		}


		// =========================================================================
		// STEP 3: RENDER THE LIVE RUNNING APPLICATION WINDOW CONTEXT TAIL LOG MODULES
		// =========================================================================

		// PERFORMANCE ANCHOR: Fetch the active workspace and system window tokens ONCE
		// before drawing. This reduces CPU utilization to virtually zero during redrawing.
		int32 currentWorkspace = current_workspace();
		int32* windowTokens = nullptr;
		int32 totalWindows = 0;
		BPrivate::get_window_order(currentWorkspace, &windowTokens, &totalWindows);
		team_id ownTeam = be_app ? be_app->Team() : -1;

		for (size_t w = 0; w < fTaskbarWindows.size(); ++w) {
		    auto& activeTaskWin = fTaskbarWindows[w];
		    currentX += SeparatorRoomBefore(AppSpanKey(activeTaskWin));
		    float size = dynamicWidths[renderingSlotIdx];
		    HaikuRect iconBounds;
		    iconBounds.left = currentX;
		    iconBounds.right = currentX + size;
		    if (gDockLocation == kDockLocationTop) {
		        iconBounds.top = dockPlate.top + 10.0f;
		        iconBounds.bottom = dockPlate.top + 10.0f + size;
		    } else {
		        iconBounds.top = dockPlate.bottom - 10.0f - size;
		        iconBounds.bottom = dockPlate.bottom - 10.0f;
		    }

		    bool isTracker = (activeTaskWin.title == "Tracker");
		    int32 normalVisibleWindows = 0;
		    int32 totalTeamWindows = 0;

		    // Thumbnail source selection: independent of the minimized-state
		    // counters above -- picks the topmost qualifying window's on-screen
		    // frame for the hover-preview capture below. Only ever considers
		    // windows on the current workspace, same as the counters above.
		    BRect activeTaskWinThumbnailFrame;
		    bool haveActiveTaskWinThumbnailFrame = false;
		    int32 activeTaskWinThumbnailToken = -1; // that window's server token -- a click on the preview raises it
		    // Whether some other app's window is drawn on top of the chosen
		    // window, at least partially -- if so, a capture would show that
		    // other window's content in the overlap, not this app's own (see
		    // IsThumbnailCandidateOccluded's own comment for why). Checked
		    // once the frame is chosen, using its index in windowTokens.
		    bool activeTaskWinThumbnailOccluded = false;

		    // 1. UNIVERSAL STATE CHECKING PIPELINE (Replaces thread counters and streaks)
		    if (windowTokens != nullptr && totalWindows > 0) {
		        for (int32 i = 0; i < totalWindows; ++i) {
		            client_window_info* info = get_window_info(windowTokens[i]);
		            if (info == nullptr) continue;

		            if (activeTaskWin.HasTeam(info->team)) {
		                if (isTracker) {
		                    // TRACKER RULE: Target only active folder panels (layer 3+)
		                    // Discards desktop backdrop (1024) and right-click popups (1025)
		                    if (info->feel == B_NORMAL_WINDOW_FEEL && info->layer >= 3) {
		                        totalTeamWindows++;
		                        if (!info->is_mini && (info->workspaces & (1 << currentWorkspace))) {
		                            normalVisibleWindows++;
		                            if (!haveActiveTaskWinThumbnailFrame) {
		                                activeTaskWinThumbnailFrame.Set(info->window_left, info->window_top,
		                                    info->window_right, info->window_bottom);
		                                haveActiveTaskWinThumbnailFrame = true;
		                                activeTaskWinThumbnailToken = info->server_token;
		                                activeTaskWinThumbnailOccluded = IsThumbnailCandidateOccluded(
		                                    windowTokens, i, activeTaskWinThumbnailFrame, currentWorkspace, ownTeam);
		                            }
		                        }
		                    }
		                } else {
		                    // STANDARD APPLICATIONS RULE: Filter by standard user-facing window behaviors
		                    if (info->feel == B_NORMAL_WINDOW_FEEL) {
		                        totalTeamWindows++;
		                        if (!info->is_mini && info->layer > 0) {
		                            if (info->workspaces & (1 << currentWorkspace)) {
		                                normalVisibleWindows++;
		                                if (!haveActiveTaskWinThumbnailFrame) {
		                                    activeTaskWinThumbnailFrame.Set(info->window_left, info->window_top,
		                                        info->window_right, info->window_bottom);
		                                    haveActiveTaskWinThumbnailFrame = true;
		                                    activeTaskWinThumbnailToken = info->server_token;
		                                    activeTaskWinThumbnailOccluded = IsThumbnailCandidateOccluded(
		                                        windowTokens, i, activeTaskWinThumbnailFrame, currentWorkspace, ownTeam);
		                                }
		                            }
		                        }
		                    }
		                }
		            }
		            free(info);
		        }
		    }

		    // On a composited desktop app_server hands out the window's own pixels, covered or not.
		    if (gCompositor && gServerWindowRead.load() != 0)
		        activeTaskWinThumbnailOccluded = false;

		    // Deduce if the application's graphical canvas is completely folded down
		    bool appIsGenuinelyMinimized = false;
		    if (isTracker) {
		        appIsGenuinelyMinimized = (normalVisibleWindows == 0);
		    } else if (totalTeamWindows > 0) {
		        appIsGenuinelyMinimized = (normalVisibleWindows == 0);
		    }
		    activeTaskWin.hasVisibleWindows = !appIsGenuinelyMinimized;

		    // 2. NATIVE FOREGROUND FOCUS CHECKING
		    app_info activeAppInfo;
		    bool isCurrentlyForeground = false;

		    if (be_roster->GetActiveAppInfo(&activeAppInfo) == B_OK) {
		        if (activeTaskWin.HasTeam(activeAppInfo.team)) {
		            isCurrentlyForeground = true;

		            // If Tracker is currently focused but has no active folder windows open,
		            // it is definitively a desktop background click. Treat it as minimized.
		            if (isTracker && normalVisibleWindows == 0) {
		                isCurrentlyForeground = false;
		                appIsGenuinelyMinimized = true;
		            }
		        }
		    }

			// 3. ZERO-LAG ASSIGNMENT
		    if (activeTaskWin.teamId == fClosingAppTeam) {
		        // Force lock the closing app's visual state so it doesn't flash or dim mid-animation
		        activeTaskWin.isMinimized = false;
		    } else if (activeTaskWin.notRunning) {
		        activeTaskWin.isMinimized = true;
		        activeTaskWin.hasVisibleWindows = false;
		    } else if (isCurrentlyForeground) {
		        activeTaskWin.isMinimized = false;
		    } else {
		        activeTaskWin.isMinimized = appIsGenuinelyMinimized;
		    }
			// =========================================================================
		    // STEP 4: DRAW WINDOW ICON THUMBNAIL CORES AND ACTIVE INDICATORS
		    // =========================================================================

		    // A. Draw active task window application vector icon thumbnail with 3D effec support
		    if (activeTaskWin.icon.id != 0) {
		        glEnable(GL_TEXTURE_2D);
		        glBindTexture(GL_TEXTURE_2D, activeTaskWin.icon.id);

		        if (activeTaskWin.isMinimized == true) {
		            glColor4f(1.0f, 1.0f, 1.0f, 0.45f);
		        } else {
		            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
		        }
				// Bounce and Pop pass 2
				glPushMatrix();
				float centerX = iconBounds.left + (size / 2.0f);
				float centerY = iconBounds.top + (size / 2.0f);

				float bounceOffset = 0.0f;
                float popScale = 1.0f;
                float rotationAngle = 0.0f;
                float scaleX = 1.0f;
                float scaleY = 1.0f;
                float animProgress = 0.0f;
                bool isExploding = false;
            bool isMelting = false;

                if (fEffectAppTeam != -1 && activeTaskWin.HasTeam(fEffectAppTeam) && fEffectAnimationStartTime > 0) {
                    uint32 elapsedTicks = SDL_GetTicks() - fEffectAnimationStartTime;
                    if (elapsedTicks < OpenEffectDurationMs()) {
                        animProgress = static_cast<float>(elapsedTicks) / static_cast<float>(OpenEffectDurationMs());

                        if (fEffectBounceEnabled) {
                            bounceOffset = std::sin(animProgress * 3.14159f * 3.0f) * (1.0f - animProgress) * 30.0f;
                            popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.4f;
                            scaleX = popScale;
                            scaleY = popScale;
                        } else if (fEffectSpinEnabled) {
                            rotationAngle = animProgress * 360.0f;
                            popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.2f;
                            scaleX = popScale;
                            scaleY = popScale;
                        } else if (fEffectIllusionEnabled) {
                            scaleX = 1.0f + std::sin(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                            scaleY = 1.0f + std::cos(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                            rotationAngle = std::sin(animProgress * 3.14159f * 2.0f) * 15.0f;
                        } else if (fEffectWobbleEnabled) {
                            rotationAngle = std::sin(animProgress * 3.14159f * 8.0f) * 22.0f * (1.0f - animProgress);
                            popScale = 1.0f + std::sin(animProgress * 3.14159f * 2.0f) * 0.2f * (1.0f - animProgress);
                            scaleX = popScale;
                            scaleY = popScale;
                        } else if (fEffectMeltEnabled || fEffectTornadoEnabled || fEffectBubblesEnabled) {
                            isMelting = true;
                        } else if (fEffectExplodeEnabled) {
                            isExploding = true;
                            animProgress = 1.0f - animProgress;     // opening: the pieces fly together
                        }
                    } else {
                        fEffectAppTeam = -1;
                        fEffectAnimationStartTime = 0;
                    }
                } else if (fClosingAppTeam != -1 && activeTaskWin.teamId == fClosingAppTeam && fCloseAnimationStartTime > 0) {
                    uint32 elapsedTicks = SDL_GetTicks() - fCloseAnimationStartTime;
                    if (elapsedTicks < CloseEffectDurationMs()) {
						animProgress = static_cast<float>(elapsedTicks) / static_cast<float>(CloseEffectDurationMs());
						if (animProgress > 1.0f) animProgress = 1.0f;

                        if (fEffectCloseBounceEnabled) {
                            bounceOffset = std::sin(animProgress * 3.14159f * 3.0f) * (1.0f - animProgress) * 30.0f;
                            popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.4f;
                            scaleX = popScale;
                            scaleY = popScale;
                        } else if (fEffectCloseSpinEnabled) {
                            rotationAngle = animProgress * 360.0f;
                            popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.2f;
                            scaleX = popScale;
                            scaleY = popScale;
                        } else if (fEffectCloseIllusionEnabled) {
                            scaleX = 1.0f + std::sin(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                            scaleY = 1.0f + std::cos(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                            rotationAngle = std::sin(animProgress * 3.14159f * 2.0f) * 15.0f;
                        } else if (fEffectCloseWobbleEnabled) {
                            rotationAngle = std::sin(animProgress * 3.14159f * 8.0f) * 22.0f * (1.0f - animProgress);
                            popScale = 1.0f + std::sin(animProgress * 3.14159f * 2.0f) * 0.2f * (1.0f - animProgress);
                            scaleX = popScale;
                            scaleY = popScale;
                        } else if (fEffectCloseMeltEnabled || fEffectCloseTornadoEnabled || fEffectCloseBubblesEnabled) {
                            isMelting = true;
                        } else if (fEffectCloseExplodeEnabled) {
                            isExploding = true;
                        }
                    } else {
                        // Over, between this frame's refresh of the list and its drawing: the icon is not shown again, and the
                        // next refresh takes it off the dock (forgetting it here showed it whole for a frame, and let that
                        // refresh take it for another program that had just closed, and play the effect once more)
                        scaleX = 0.0f;
                        scaleY = 0.0f;
                    }
                }

				float directionalBounceOffset = (gDockLocation == kDockLocationTop) ? -bounceOffset : bounceOffset;
				glTranslatef(centerX, centerY - directionalBounceOffset, 0.0f);
	                if (rotationAngle != 0.0f) {
	                    glRotatef(rotationAngle, 0.0f, 0.0f, 1.0f);
	                }
	                glScalef(scaleX, scaleY, 1.0f);

				if (isMelting && animProgress > 0.0f) {
				    DrawOwnEffect(size, animProgress, static_cast<uint32>(std::hash<std::string>()(activeTaskWin.title)),
				        fClosingAppTeam != -1 && activeTaskWin.teamId == fClosingAppTeam);
				} else if (isExploding && animProgress > 0.0f) {
                        // Shatter into a 5x5 grid of flying pieces with gravity drop
                        int cols = 5;
                        int rows = 5;
                        float subSize = size / cols;

                        glBegin(GL_QUADS);
                        for (int y = 0; y < rows; ++y) {
                            for (int x = 0; x < cols; ++x) {
                                float relX = (x + 0.5f) / cols - 0.5f;
                                float relY = (y + 0.5f) / rows - 0.5f;

                                float scatterDist = animProgress * 140.0f;
                                float angle = static_cast<float>(x * 37 + y * 59);
                                float dirX = relX + std::cos(angle) * 0.3f;
                                float dirY = relY + std::sin(angle) * 0.3f;

                                float len = std::sqrt(dirX * dirX + dirY * dirY);
                                if (len > 0.001f) {
                                    dirX /= len;
                                    dirY /= len;
                                }

                                float offsetX = dirX * scatterDist * (0.8f + (x % 2) * 0.4f);
                                float offsetY = dirY * scatterDist * (0.8f + (y % 2) * 0.4f) + (animProgress * animProgress * 50.0f); // Gravity

								float pLeft = -size/2.0f + x * subSize + offsetX;
                                float pRight = pLeft + subSize;
  								float pTop = -size/2.0f + y * subSize + offsetY;
								float pBottom = pTop + subSize;

								// Keep the shard within the dock window's visible bounds, whichever
								// screen edge the dock (and its small SDL window) is anchored to.
								if (gDockLocation == kDockLocationTop) {
								    float absoluteBottom = (centerY - directionalBounceOffset) + pBottom;
								    if (absoluteBottom > fExplosionMaxY) {
								        float correction = absoluteBottom - fExplosionMaxY;
								        pTop -= correction;
								        pBottom -= correction;
								    }
								} else {
								    float absoluteTop = (centerY - directionalBounceOffset) + pTop;
								    if (absoluteTop < fExplosionMinY) {
								        float correction = fExplosionMinY - absoluteTop;
								        pTop += correction;
								        pBottom += correction;
								    }
								}



                                float u1 = static_cast<float>(x) / cols;
                                float u2 = static_cast<float>(x + 1) / cols;
                                float v1 = static_cast<float>(y) / rows;
                                float v2 = static_cast<float>(y + 1) / rows;

                                glTexCoord2f(u1, v1); glVertex2f(pLeft, pTop);
                                glTexCoord2f(u2, v1); glVertex2f(pRight, pTop);
                                glTexCoord2f(u2, v2); glVertex2f(pRight, pBottom);
                                glTexCoord2f(u1, v2); glVertex2f(pLeft, pBottom);
                            }
                        }
                        glEnd();
                    } else {
				glBegin(GL_QUADS);
				    glTexCoord2f(0.0f, 0.0f); glVertex2f(-size/2.0f, -size/2.0f);
				    glTexCoord2f(1.0f, 0.0f); glVertex2f(size/2.0f, -size/2.0f);
				    glTexCoord2f(1.0f, 1.0f); glVertex2f(size/2.0f, size/2.0f);
				    glTexCoord2f(0.0f, 1.0f); glVertex2f(-size/2.0f, size/2.0f);
				glEnd();
                    }
				glPopMatrix();
				//
		        glBindTexture(GL_TEXTURE_2D, 0);
		        glDisable(GL_TEXTURE_2D);
		    }


			//@here titles

		    // =========================================================================
		    // HOVER TITLE SYSTEM TEXT OVERLAY (Inside the loop)
		    // =========================================================================
		  // Also gates the thumbnail preview popup below -- both share this same
		  // hover-proximity detection and fShouldDrawList lifecycle, so thumbnails
		  // need this block to run even with both title-overlay modes off.
		  // Suppressed while the Tracker right-click popup is open, so navigating its
		  // folder submenus near the icon doesn't also trigger the hover title overlay's
		  // restore-minimized-window behavior.
		  if ((fShowTitleOverlaysHaiku || fShowTitleOverlaysSDL || fShowWindowThumbnails) && !MenuPopupOpen() && !fDockCovered) {
			bool cursorNearIcon = (gDockLocation == kDockLocationTop)
			    ? (fMouseY >= iconBounds.top && fMouseY <= (iconBounds.bottom + 40.0f))
			    : (fMouseY >= (iconBounds.top - 40.0f) && fMouseY <= iconBounds.bottom);
			if (fMouseX >= iconBounds.left && fMouseX <= iconBounds.right && cursorNearIcon) {

			    listBaseX = iconBounds.left + ((iconBounds.right - iconBounds.left) / 2.0f);
			    // Bottom-anchored dock: hang the title above the icon. Top-anchored
			    // dock: there's no room above, so hang it below instead.
			    listBaseY = (gDockLocation == kDockLocationTop)
			        ? (iconBounds.bottom + 12.0f)
			        : (iconBounds.top - 12.0f);

			    bigtime_t nowTime = system_time();
			    bool teamChanged = (fHoveredTeam != activeTaskWin.teamId);
			    bool refreshDue = (nowTime - fLastHoverListRefreshTime) >= 300000; // 300ms

			    if (teamChanged || refreshDue) {
			        fHoveredTeam = activeTaskWin.teamId;
			        GetTrackedWindowsForItem(activeTaskWin, fCurrentWindowsList);
			        fLastHoverListRefreshTime = nowTime;
			    }

			    // Live preview popup: a separate native BWindow (see
			    // ThumbnailPreviewWindow), not something drawn into this SDL/GL
			    // surface -- so opening/closing it never resizes this window.
			    // iconBounds is already in real screen coordinates here (this
			    // engine's whole coordinate space is set up to match the desktop
			    // 1:1 -- see the gluOrtho2D call in main()), so it can be handed
			    // straight to the popup for anchoring.
			    // (The preview popup of a window that can be seen is there with Restored or Both in the settings; the cards for minimized
			    // windows are in the title list below.)
			    bool previewOffscreen = false;
			    if (ThumbnailPreviewOn() && !haveActiveTaskWinThumbnailFrame) {
			        // An app whose windows are all on other workspaces: the first of them that is not minimized (its picture is the
			        // one app_server or hdesktop kept of it, not a read of the screen)
			        std::vector<team_id> previewTeams = activeTaskWin.Teams();
			        for (size_t pt = 0; pt < previewTeams.size() && !haveActiveTaskWinThumbnailFrame; ++pt) {
			            int32 otherCount = 0;
			            int32* otherTokens = get_token_list(previewTeams[pt], &otherCount);
			            if (otherTokens == nullptr) continue;
			            for (int32 o = 0; o < otherCount && !haveActiveTaskWinThumbnailFrame; ++o) {
			                client_window_info* other = get_window_info(otherTokens[o]);
			                if (other == nullptr) continue;
			                if (other->feel == B_NORMAL_WINDOW_FEEL && !other->is_mini && other->show_hide_level == 0
			                        && (other->workspaces & (1 << currentWorkspace)) == 0 && other->name[0] != '\0') {
			                    activeTaskWinThumbnailFrame.Set(other->window_left, other->window_top, other->window_right, other->window_bottom);
			                    activeTaskWinThumbnailToken = other->server_token;
			                    activeTaskWinThumbnailOccluded = false;
			                    haveActiveTaskWinThumbnailFrame = true;
			                    previewOffscreen = true;
			                }
			                free(other);
			            }
			            free(otherTokens);
			        }
			    }
			    if (ThumbnailPreviewOn() && haveActiveTaskWinThumbnailFrame) {
			        // Lazy, one-time: only the first thumbnail a session actually
			        // shows pays for BDirectWindow setup/verification -- see
			        // SetupDirectCaptureIfNeeded()'s own comment for why this isn't
			        // done unconditionally at startup instead.
			        static bool sDirectCaptureSetupAttempted = false;
			        if (!sDirectCaptureSetupAttempted && !gCompositor) {   // (not on a composited desktop: the pixels come from app_server)
			            sDirectCaptureSetupAttempted = true;
			            SetupDirectCaptureIfNeeded();
			        }

			        if (gActiveThumbnailPreview == nullptr ||
			            gActiveThumbnailPreview->Team() != activeTaskWin.teamId) {
			            if (gActiveThumbnailPreview != nullptr) {
			                if (gActiveThumbnailPreview->Lock()) {
			                    gActiveThumbnailPreview->Quit();
			                }
			                gActiveThumbnailPreview = nullptr;
			            }

			            BPoint anchorScreenPoint(
			                PrimaryLeft() + (iconBounds.left + iconBounds.right) / 2.0f,
			                (iconBounds.top + iconBounds.bottom) / 2.0f);
			            gActiveThumbnailPreview = new ThumbnailPreviewWindow(anchorScreenPoint, iconBounds,
			                activeTaskWin.teamId, activeTaskWinThumbnailFrame, activeTaskWinThumbnailOccluded,
			                activeTaskWinThumbnailToken, previewOffscreen);
			            gActiveThumbnailPreview->Show();
			        } else {
			            // Same popup, same app -- just tell it whether the target
			            // is currently covered. It freezes on the last good frame
			            // instead of capturing wrong content or going blank; see
			            // ThumbnailPreviewWindow::SetOccluded().
			            gActiveThumbnailPreview->SetOccluded(activeTaskWinThumbnailOccluded);
			        }
			    } else if (gActiveThumbnailPreview != nullptr) {
			        // Nothing capturable for this app right now (fully minimized
			        // or thumbnails turned off). Occlusion alone no longer closes
			        // the popup -- see the SetOccluded() branch above.
			        if (gActiveThumbnailPreview->Lock()) {
			            gActiveThumbnailPreview->Quit();
			        }
			        gActiveThumbnailPreview = nullptr;
			    }

			    // Clickable window-title list popup -- same native BWindow
			    // pattern as the thumbnail preview above. See
			    // TitleListPreviewWindow's own comment for why this replaced
			    // the old single-line hover text and its 750ms auto-focus.
			    // The thumbnail popup sits right above the icon; the title list
			    // stacks above it (below it, for a top dock) so neither covers
			    // the other. Gap: thumbnail panel height + 8px margin each side.
			    float titleStackOffset = (gActiveThumbnailPreview != nullptr)
			        ? (ThumbnailMaxHeight() + 8.0f) + 16.0f : 0.0f;
			    // The list: every window with title overlays on. With cards (a composited desktop, thumbnails on) the minimized ones
			    // are in it, each with its picture, also when the overlays are off.
			    std::vector<TrackedWindowInfo> popupEntries;
			    if (ThumbnailCardsOn()) {
			        for (size_t e = 0; e < fCurrentWindowsList.size(); ++e)
			            if (fShowTitleOverlaysHaiku || fCurrentWindowsList[e].minimized) popupEntries.push_back(fCurrentWindowsList[e]);
			    } else if (fShowTitleOverlaysHaiku) {
			        popupEntries = fCurrentWindowsList;
			    }
			    if (system_time() < gTitleListHoldOffUntil) popupEntries.clear();      // a restore is going on
			    if (!popupEntries.empty()) {
			        if (gActiveTitleListPreview == nullptr ||
			            gActiveTitleListPreview->Team() != activeTaskWin.teamId) {
			            if (gActiveTitleListPreview != nullptr) {
			                if (gActiveTitleListPreview->Lock()) {
			                    gActiveTitleListPreview->Quit();
			                }
			                gActiveTitleListPreview = nullptr;
			            }

			            BPoint anchorScreenPoint(PrimaryLeft() + listBaseX, listBaseY);
			            gActiveTitleListPreview = new TitleListPreviewWindow(anchorScreenPoint, iconBounds,
			                activeTaskWin.teamId, popupEntries, titleStackOffset);
			            gActiveTitleListPreview->Show();
			        } else {
			            // Same popup, same app -- just refresh its list in place
			            // (a window may have opened/closed/moved workspace since
			            // the last 300ms refresh) instead of tearing it down.
			            gActiveTitleListPreview->UpdateEntries(popupEntries);
			            gActiveTitleListPreview->SetStackOffset(titleStackOffset);
			        }
			    } else if (gActiveTitleListPreview != nullptr) {
			        if (gActiveTitleListPreview->Lock()) {
			            gActiveTitleListPreview->Quit();
			        }
			        gActiveTitleListPreview = nullptr;
			    }

			    fShouldDrawList = true;
			    mouseIsOverAnyIcon = true;
			    mouseLeftTime = 0;
			}
		  }
		    fDockSpans.push_back({ AppSpanKey(activeTaskWin), iconBounds.left, iconBounds.right });
		    glPushAttrib(GL_ENABLE_BIT | GL_CURRENT_BIT | GL_LINE_BIT);
		    DrawAppCpu(activeTaskWin, iconBounds, size);
		    glPopAttrib();
		    currentX += size + padding;
		    renderingSlotIdx++;
		}


	    // 4. RESOURCE CLEANUP PAIRING
	    if (windowTokens != nullptr) {
	        free(windowTokens);
	    }

	    glColor4f(1.0f, 1.0f, 1.0f, 1.0f); // Reset texture filters cleanly

	    // =========================================================================
	    // NO-HOVER DETECTOR
	    // =========================================================================
	    // If the loop finished and the mouse wasn't over any icon, trigger the countdown
	    if (!mouseIsOverAnyIcon && fShouldDrawList) {
	        if (mouseLeftTime == 0) {
	            mouseLeftTime = system_time(); // Mark the microsecond timestamp when the mouse left
	        }

	        // Check if 2 seconds (2,000,000 microseconds) have passed
	        if ((system_time() - mouseLeftTime) >= 2000000) {
	            fShouldDrawList = false; // This turns off the rendering pipeline block cleanly
	            mouseLeftTime = 0;
	        }
	    }


        // =========================================================================
        // LEFT CLOCK DIVIDER LINE
        // =========================================================================
        float lineLeftSnappedX = std::floor(currentX + (kSeparatorRoom - padding) / 2.0f + 0.5f);
        glLineWidth(2.0f);

        // FIXED HYBRID SCALING: We multiply fDockAlpha by 0.5f.
        // This caps the divider's maximum opacity to a beautifully soft 50%,
        // but drops all the way down to a clean 0.0f if full transparency is activated!
        glColor4f(0.15f, 0.15f, 0.15f, SeparatorShown("trash") ? fDockAlpha * 0.5f : 0.0f);

        glBegin(GL_LINES);
            glVertex2f(lineLeftSnappedX, SeparatorTop(dockPlate));
            glVertex2f(lineLeftSnappedX, SeparatorBottom(dockPlate));
        glEnd();

        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);


		// =========================================================================
        // 6C. DRAW HAIKU TRASH BIN
        // =========================================================================
        uint32 currentTicks = SDL_GetTicks();
        if (currentTicks - fLastTrashCheckTime > 500) {
            fLastTrashCheckTime = currentTicks;
            // (a chosen picture only when another is wanted, or its file changed: drawing an SVG takes a while)
            const std::string wanted = ChosenTrashIconKey();
            if (wanted.empty() || wanted != fTrashIconKey || fHaikuTrashIcon.id == 0) {
                fTrashIconKey = wanted;
                if (fHaikuTrashIcon.id != 0) {
                    glDeleteTextures(1, &fHaikuTrashIcon.id);
                    fHaikuTrashIcon.id = 0;
                }
                fHaikuTrashIcon = LoadTrashTexture();
            }
        }

        // The room of the separator before the trash, while it is there
        currentX += TrashSeparatorRoom();

        // Pin hitbox geometry directly to our current track pointer
        fTrashRect.left   = currentX;
        fTrashRect.right  = fTrashRect.left + renderingTrashSize;
        if (gDockLocation == kDockLocationTop) {
            fTrashRect.top = dockPlate.top + 10.0f;
            fTrashRect.bottom = dockPlate.top + 10.0f + renderingTrashSize;
        } else {
            fTrashRect.top = dockPlate.bottom - 10.0f - renderingTrashSize;
            fTrashRect.bottom = dockPlate.bottom - 10.0f;
        }

        if (fHaikuTrashIcon.id != 0) {
            glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, fHaikuTrashIcon.id);
            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

            // --- BOUNCE AND POP TRANSFORM FOR TRASH BIN ---
            glPushMatrix();
            float centerX = fTrashRect.left + (renderingTrashSize / 2.0f);
            float centerY = fTrashRect.top + (renderingTrashSize / 2.0f);

            float bounceOffset = 0.0f;
            float popScale = 1.0f;
            float rotationAngle = 0.0f;
            float scaleX = 1.0f;
            float scaleY = 1.0f;
            float animProgress = 0.0f;
            bool isExploding = false;
            bool isMelting = false;

            if (!fEffectAppName.empty() && fEffectAppName == "TrashBin" && fEffectAnimationStartTime > 0) {
                uint32 elapsedTicks = SDL_GetTicks() - fEffectAnimationStartTime;
					if (elapsedTicks < OpenEffectDurationMs()) {
                            animProgress = static_cast<float>(elapsedTicks) / static_cast<float>(OpenEffectDurationMs());

                            if (fEffectBounceEnabled) {
                                bounceOffset = std::sin(animProgress * 3.14159f * 3.0f) * (1.0f - animProgress) * 30.0f;
                                popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.4f;
                                scaleX = popScale;
                                scaleY = popScale;
                            } else if (fEffectSpinEnabled) {
                                rotationAngle = animProgress * 360.0f;
                                popScale = 1.0f + std::sin(animProgress * 3.14159f) * 0.2f;
                                scaleX = popScale;
                                scaleY = popScale;
                            } else if (fEffectIllusionEnabled) {
                                scaleX = 1.0f + std::sin(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                                scaleY = 1.0f + std::cos(animProgress * 3.14159f * 4.0f) * 0.4f * (1.0f - animProgress);
                                rotationAngle = std::sin(animProgress * 3.14159f * 2.0f) * 15.0f;
                            } else if (fEffectWobbleEnabled) {
                                rotationAngle = std::sin(animProgress * 3.14159f * 8.0f) * 22.0f * (1.0f - animProgress);
                                popScale = 1.0f + std::sin(animProgress * 3.14159f * 2.0f) * 0.2f * (1.0f - animProgress);
                                scaleX = popScale;
                                scaleY = popScale;
                            } else if (fEffectMeltEnabled || fEffectTornadoEnabled || fEffectBubblesEnabled) {
                                isMelting = true;
                            } else if (fEffectExplodeEnabled) {
                                isExploding = true;
                                animProgress = 1.0f - animProgress;     // opening: the pieces fly together
                            } else {
                                // No Effects selected: keep default identities (no animation offset)
                            }
                        }
                    }
					float directionalBounceOffset = (gDockLocation == kDockLocationTop) ? -bounceOffset : bounceOffset;
				glTranslatef(centerX, centerY - directionalBounceOffset, 0.0f);
                    if (rotationAngle != 0.0f) {
                        glRotatef(rotationAngle, 0.0f, 0.0f, 1.0f);
                    }
                    glScalef(scaleX, scaleY, 1.0f);
					if (isMelting && animProgress > 0.0f) {
					    DrawOwnEffect(renderingTrashSize, animProgress, 3u, false);
					} else if (isExploding && animProgress > 0.0f) {
                        // Shatter into a 5x5 grid of flying pieces with gravity drop
                        int cols = 5;
                        int rows = 5;
                        float subSize = renderingTrashSize / cols;

                        glBegin(GL_QUADS);
                        for (int y = 0; y < rows; ++y) {
                            for (int x = 0; x < cols; ++x) {
                                float relX = (x + 0.5f) / cols - 0.5f;
                                float relY = (y + 0.5f) / rows - 0.5f;

                                float scatterDist = animProgress * 140.0f;
                                float angle = static_cast<float>(x * 37 + y * 59);
                                float dirX = relX + std::cos(angle) * 0.3f;
                                float dirY = relY + std::sin(angle) * 0.3f;

                                float len = std::sqrt(dirX * dirX + dirY * dirY);
                                if (len > 0.001f) {
                                    dirX /= len;
                                    dirY /= len;
                                }

                                float offsetX = dirX * scatterDist * (0.8f + (x % 2) * 0.4f);
                                float offsetY = dirY * scatterDist * (0.8f + (y % 2) * 0.4f) + (animProgress * animProgress * 50.0f); // Gravity

                                float pLeft = -renderingTrashSize/2.0f + x * subSize + offsetX;
                                float pRight = pLeft + subSize;
								float pTop = -renderingTrashSize/2.0f + y * subSize + offsetY;
								float pBottom = pTop + subSize;

								// Keep the shard within the dock window's visible bounds, whichever
								// screen edge the dock (and its small SDL window) is anchored to.
								if (gDockLocation == kDockLocationTop) {
								    float absoluteBottom = (centerY - directionalBounceOffset) + pBottom;
								    if (absoluteBottom > fExplosionMaxY) {
								        float correction = absoluteBottom - fExplosionMaxY;
								        pTop -= correction;
								        pBottom -= correction;
								    }
								} else {
								    float absoluteTop = (centerY - directionalBounceOffset) + pTop;
								    if (absoluteTop < fExplosionMinY) {
								        float correction = fExplosionMinY - absoluteTop;
								        pTop += correction;
								        pBottom += correction;
								    }
								}



                                float u1 = static_cast<float>(x) / cols;
                                float u2 = static_cast<float>(x + 1) / cols;
                                float v1 = static_cast<float>(y) / rows;
                                float v2 = static_cast<float>(y + 1) / rows;

                                glTexCoord2f(u1, v1); glVertex2f(pLeft, pTop);
                                glTexCoord2f(u2, v1); glVertex2f(pRight, pTop);
                                glTexCoord2f(u2, v2); glVertex2f(pRight, pBottom);
                                glTexCoord2f(u1, v2); glVertex2f(pLeft, pBottom);
                            }
                        }
                        glEnd();
                    } else {
            glBegin(GL_QUADS);
                glTexCoord2f(0.0f, 0.0f); glVertex2f(-renderingTrashSize/2.0f, -renderingTrashSize/2.0f);
                glTexCoord2f(1.0f, 0.0f); glVertex2f(renderingTrashSize/2.0f, -renderingTrashSize/2.0f);
                glTexCoord2f(1.0f, 1.0f); glVertex2f(renderingTrashSize/2.0f, renderingTrashSize/2.0f);
                glTexCoord2f(0.0f, 1.0f); glVertex2f(-renderingTrashSize/2.0f, renderingTrashSize/2.0f);
            glEnd();
                    }
            glPopMatrix();
            // ----------------------------------------------

            glBindTexture(GL_TEXTURE_2D, 0); glDisable(GL_TEXTURE_2D);
        }

        currentX = fTrashRect.right;
        fDockSpans.push_back({ "trash", fTrashRect.left, fTrashRect.right });



        // =========================================================================
        // NATIVE INTEGRATION: DRAW THE SYSTEM TRAY (DYNAMIC DOCK ENGINE REWRITE)
        // =========================================================================
        if (showSystemTray) {
	        float dynamicTrayWidth = dynamicWidths[traySlotIdx];
	        float trayScaleFactor  = dynamicScales[traySlotIdx];

	        currentX += clockSectionPadding + SeparatorRoomBefore("tray");

	        // The block of rows is centered where a single row would be; a tall block that is zoomed grows away from the
	        // screen's edge instead of over it
	        const TrayLayout trayLayout = ComputeTrayLayout(baseSize);
	        const float trayBlockHeight = trayLayout.height * trayScaleFactor;
	        float trayRenderTopY = dockPlate.bottom - 10.0f - (maxDockHeight / 2.0f) - (trayBlockHeight / 2.0f);
	        if (gDockLocation == kDockLocationTop)
	            trayRenderTopY = std::max(trayRenderTopY, dockPlate.top + 4.0f);
	        else
	            trayRenderTopY = std::min(trayRenderTopY, dockPlate.bottom - 4.0f - trayBlockHeight);

	        // Force a completely clean OpenGL texturing environment state block
	        glEnable(GL_BLEND);
	        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	        glEnable(GL_TEXTURE_2D);
	        glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

	        // (an item that is not in the layout has no place to be clicked)
	        for (size_t i = 0; i < fLiveTrayItems.size(); ++i) fLiveTrayItems[i].currentRenderWidth = 0.0f;

	        for (size_t n = 0; n < trayLayout.slots.size(); ++n) {
	            const TraySlot& slot = trayLayout.slots[n];
	            TrayItem& item = fLiveTrayItems[slot.item];
	            const GLuint trayTexID = item.liveTextureId != 0 ? item.liveTextureId : item.textureId;

	            const float itemLeft = currentX + slot.x * trayScaleFactor;
	            const float itemTop = trayRenderTopY + slot.y * trayScaleFactor;
	            const float itemWidth = slot.width * trayScaleFactor;
	            const float itemHeight = trayLayout.itemHeight * trayScaleFactor;

	            // =========================================================================
	            // CACHE RENDER POSITION METRICS FOR FAST PASS-2 HIT TESTING IN MOUSE CLICK
	            // =========================================================================
	            item.currentRenderX = itemLeft;
	            item.currentRenderWidth = itemWidth;
	            item.currentRenderTop = itemTop;
	            item.currentRenderHeight = itemHeight;

	            if (item.isEyes)
	                DrawTrayEyes(itemLeft, itemTop, itemWidth, itemHeight, trayScaleFactor);
	            else if (IsHostedTrayItem(item.name)) {
	                // its window lies over this place; this shows while the dock slides
	                // (only where the window will be: ProcessController's is as wide as its bars, in the middle of the place)
	                const float covered = item.name == kSystemWorkspacesItemName ? itemWidth
	                    : FittedProcessControllerWidth(std::floor(itemWidth) - 1.0f, std::floor(itemHeight) - 1.0f) + 1.0f;
	                const float coveredLeft = itemLeft + std::floor((itemWidth - covered) / 2.0f);
	                glDisable(GL_TEXTURE_2D);
	                DrawFilledRect({ coveredLeft, itemTop, coveredLeft + covered, itemTop + itemHeight }, 0.09f, 0.09f, 0.11f, 0.95f);
	                glEnable(GL_TEXTURE_2D);
	                glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	            } else
	                TrayQuad(trayTexID, itemLeft + itemWidth / 2.0f, itemTop + itemHeight / 2.0f,
	                    itemWidth / 2.0f, itemHeight / 2.0f);
	        }
			/*
	        // --- CRITICAL DEFENSIVE SHIELD: FORCE FULL OpenGL STATE SHUTDOWN ---
	        // This explicitly cuts off the texture matrix pipeline, guaranteeing the clock text
	        // and trash bin drawing routines downstream inherit a pristine state machine!
	        glBindTexture(GL_TEXTURE_2D, 0);
	        glDisable(GL_TEXTURE_2D);
	        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	        glColor4f(fBgColorR, fBgColorG, fBgColorB, 1.0f);
	        // =========================================================================
			*/
	        if (dynamicTrayWidth > 0.0f) fDockSpans.push_back({ "tray", currentX, currentX + dynamicTrayWidth });
	        currentX += dynamicTrayWidth;
        }





        // =========================================================================
        // 6. DRAW SYSTEM CLOCK STATUS TEXT (PROPORTIONAL SIZE SCALING)
        // =========================================================================
        if (ClockWidgetShown() && fClockTexture.id != 0) {

            float clockScale = dynamicScales[clockSlotIdx];

            // DYNAMIC SIZING: Calculate scaling ratio relative to our base 48.0f profile
            float sizeRatio = baseSize / 48.0f;

            // Dynamically scales text width and texture height relative to the slider settings
            float dynamicClockW = dynamicWidths[clockSlotIdx] * sizeRatio;
            float highDpiCompensateFactor = 0.42f;
            float dynamicClockH = static_cast<float>(fClockHeight) * highDpiCompensateFactor * clockScale * sizeRatio;

            currentX += clockSectionPadding + SeparatorRoomBefore("clock");
            float clockY = dockPlate.bottom - 10.0f - ((maxDockHeight / 2.0f) + (dynamicClockH / 2.0f));

            HaikuRect clockB = {
                std::floor(currentX + 0.5f),
                std::floor(clockY + 0.5f),
                std::floor(currentX + dynamicClockW + 0.5f),
                std::floor(clockY + dynamicClockH + 0.5f)
            };

            // Light text over a dark wallpaper, dark text over a light one: read from what is behind the clock.
            const bool clockLight = BackdropWantsLightText(clockB, fClockBackdrop);
            fDockSpans.push_back({ "clock", clockB.left, clockB.right });

            // Hover date detection boundaries scale automatically too!
            bool isMouseHoveringClock = (fMouseX >= clockB.left && fMouseX <= clockB.right &&
                                         fMouseY >= clockB.top  && fMouseY <= clockB.bottom);

            if (isMouseHoveringClock) {
                time_t rawTime = time(nullptr);
                struct tm* timeInfo = localtime(&rawTime);

                int day = timeInfo->tm_mday;
                BString suffix = "th";
                if (day == 1 || day == 21 || day == 31) suffix = "st";
                else if (day == 2 || day == 22) suffix = "nd";
                else if (day == 3 || day == 23) suffix = "rd";

                char dateBuffer[32];
                strftime(dateBuffer, sizeof(dateBuffer), "%b ", timeInfo);

                BString dateStr;
                dateStr << dateBuffer << day << suffix << " " << (timeInfo->tm_year + 1900);

                float textCenterX = clockB.left + (dynamicClockW / 2.0f);
                // (the date floats above the clock, or below it for a top dock: its backdrop is read there)
                const float dateY = (gDockLocation == kDockLocationTop)
                    ? clockB.bottom + (16.0f * sizeRatio) : clockY - (16.0f * sizeRatio);
                const HaikuRect dateRect = { textCenterX - 40.0f, dateY - 8.0f, textCenterX + 40.0f, dateY + 8.0f };
                if (BackdropWantsLightText(dateRect, fDateBackdrop)) {
                    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
                } else {
                    glColor4f(0.0f, 0.0f, 0.0f, 1.0f);
                }

                // Offset the floating date height proportionally to stay clear of the larger text.
                // Bottom-anchored dock: float the date above the clock. Top-anchored dock:
                // there's no room above, so drop it below the clock instead.
                if (gDockLocation == kDockLocationTop) {
                    DrawNativeSystemText(dateStr.String(), textCenterX, clockB.bottom + (16.0f * sizeRatio), false);
                } else {
                    DrawNativeSystemText(dateStr.String(), textCenterX, clockY - (16.0f * sizeRatio));
                }
            }

            // Draw standard time texture matching your high-contrast logic
            glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, fClockTexture.id);

            if (clockLight) {
                glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
                glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_REPLACE);
                glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_PRIMARY_COLOR);
                glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_SRC_COLOR);
                glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
            } else {
                glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
                glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
            }

            glBegin(GL_QUADS);
                glTexCoord2f(0.0f, 0.0f); glVertex2f(clockB.left, clockB.top);
                glTexCoord2f(1.0f, 0.0f); glVertex2f(clockB.right, clockB.top);
                glTexCoord2f(1.0f, 1.0f); glVertex2f(clockB.right, clockB.bottom);
                glTexCoord2f(0.0f, 1.0f); glVertex2f(clockB.left, clockB.bottom);
            glEnd();

            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
            glBindTexture(GL_TEXTURE_2D, 0); glDisable(GL_TEXTURE_2D);

            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
            currentX += dynamicClockW;
        }




        // The Eyeballs widget, right of the clock
        if (EyeballsBesideClock()) {
            currentX += clockSectionPadding + SeparatorRoomBefore("eyes");
            const float width = dynamicWidths[eyeballsSlotIdx];
            const float height = width * (2.0f / 3.0f);
            const float top = dockPlate.bottom - 10.0f - ((maxDockHeight / 2.0f) + (height / 2.0f));
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glEnable(GL_TEXTURE_2D);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
            DrawTrayEyes(currentX, top, width, height, dynamicScales[eyeballsSlotIdx]);
            fDockSpans.push_back({ "eyes", currentX, currentX + width });
            glBindTexture(GL_TEXTURE_2D, 0);
            glDisable(GL_TEXTURE_2D);
            currentX += width;
        }

        // =========================================================================
        // NEW: DRAW DYNAMIC VOLUME CONTROL SLIDER (DYNAMIC SIZE SCALING & SOLID BLACK)
        // =========================================================================
        if (VolumeSliderShown()) {
            FetchHaikuMixerVolume();

            currentX += clockSectionPadding + SeparatorRoomBefore("volume");

            float volScale = dynamicScales[volumeSlotIdx];

            // FIXED TYPE RESOLUTION: Declared as an independent local 'float volSizeRatio' variable
            // to bypass any surrounding variable declaration scope conflicts completely!
            float volSizeRatio = baseSize / 48.0f;

            // Dynamically scale width and height relative to the slider settings
            float dynamicVolWidth   = dynamicWidths[volumeSlotIdx] * volSizeRatio;
            float dynamicVolHeight  = 12.0f * volScale * volSizeRatio;
            float volTop = dockPlate.bottom - 10.0f - ((maxDockHeight / 2.0f) + (dynamicVolHeight / 2.0f));

            // CACHE PIPELINE: Store the updated, scaled bounds so hit-testing inputs align perfectly
            fCachedVolLeft   = currentX;
            fCachedVolTop    = volTop;
            fCachedVolWidth  = dynamicVolWidth;
            fCachedVolHeight = dynamicVolHeight;

            HaikuRect volBounds = { currentX, volTop, currentX + dynamicVolWidth, volTop + dynamicVolHeight };
            fDockSpans.push_back({ "volume", volBounds.left, volBounds.right });
            // (plain shapes: texturing off, whatever was drawn before; which widgets that is depends on the settings)
            glDisable(GL_TEXTURE_2D);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

            // A pill with rounded ends, like the dock's other small tiles (square with Rounded Edges off): the dark trough, the
            // level in green up to its share of the width, and a thin outline.
            const float volRadius = gNavRoundedEdges ? std::min(dynamicVolHeight * 0.5f, dynamicVolWidth / 2.0f) : 0.0f;
            DrawGLRoundedRect(volBounds, volRadius, 0.03f, 0.05f, 0.03f, 0.95f, true);
            DrawGLPillPart(volBounds, volRadius, volBounds.left + (dynamicVolWidth * fCurrentVolumeLevel),
                0.2f, 1.0f, 0.2f, 0.85f);
            // (the outline is smoothed: it takes the steps off the rounded ends)
            glEnable(GL_LINE_SMOOTH);
            glHint(GL_LINE_SMOOTH_HINT, GL_NICEST);
            glLineWidth(1.2f);
            DrawGLRoundedRect(volBounds, volRadius, 0.15f, 0.15f, 0.15f, 0.75f, false);
            glDisable(GL_LINE_SMOOTH);
            glLineWidth(1.0f);

            // Restore universal color state safety pass
            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

            currentX += dynamicVolWidth;
        }



        // =========================================================================
        // 6B. DRAW GRAPHICAL PURPLE BOUNCING CPU METERS (DYNAMIC SIZING & SOLID BLACK)
        // =========================================================================
        // DYNAMIC SIZING: Calculate a scale ratio relative to your base 48.0f icon setting
        // (declared outside the toggle below -- the workspace switcher uses it too)
        float sizeRatio = baseSize / 48.0f;

        if (CpuGraphShown()) {
            // (plain shapes: texturing off, whatever was drawn before; which widgets that is depends on the settings)
            glDisable(GL_TEXTURE_2D);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glLineWidth(2.0f);
            currentX += clockSectionPadding + SeparatorRoomBefore("cpu");

            float cpuScale = dynamicScales[cpuSlotIdx];


            // Scales the width and height parameters proportionally as you move the slider
            float dynamicGraphWidth  = dynamicWidths[cpuSlotIdx];
            float dynamicGraphHeight = 28.0f * cpuScale * sizeRatio;

            float graphTop = dockPlate.bottom - 10.0f - ((maxDockHeight / 2.0f) + (dynamicGraphHeight / 2.0f));
            HaikuRect cpuGraphBounds = { currentX, graphTop, currentX + dynamicGraphWidth, graphTop + dynamicGraphHeight };
            fDockSpans.push_back({ "cpu", cpuGraphBounds.left, cpuGraphBounds.right });

            // RESTORED DARK BLACK BACKGROUND: Opacity locked back to a rich 95% dark charcoal capsule,
            // ensuring the purple bars pop with maximum contrast even over 100% clear backplates!
            DrawGLRoundedRect(cpuGraphBounds, gNavRoundedEdges ? 4.0f : 0.0f, 0.03f, 0.03f, 0.05f, 0.95f, true);

            UpdateGlobalCpuLoadTracker();

            int numBars = (fCpuHistoryIndex > 0 && fCpuHistoryIndex <= 40) ? fCpuHistoryIndex : 16;
            float barSpacing = 1.5f * sizeRatio; // Scale bar spacing proportionally
            float totalSpacingSpace = barSpacing * (numBars + 1);
            float barWidth = (dynamicGraphWidth - totalSpacingSpace) / numBars;

            static std::vector<float> visualBouncingHeights(40, 0.0f);

            glBegin(GL_QUADS);
            for (int i = 0; i < numBars; ++i) {
                float targetLoadFactor = fCpuHistory[i];
                visualBouncingHeights[i] = (visualBouncingHeights[i] * 0.82f) + (targetLoadFactor * 0.18f);

                float barLeft = cpuGraphBounds.left + barSpacing + (i * (barWidth + barSpacing));
                float barRight = barLeft + barWidth;

                float barTop = cpuGraphBounds.bottom - (visualBouncingHeights[i] * (dynamicGraphHeight - 2.0f)) - 1.0f;

                // Dynamic Contrast: keep them bright and vivid
                if (fDockAlpha < 0.35f) {
                    glColor4f(0.68f, 0.25f, 1.00f, 0.95f); // Bright luminous purple
                } else {
                    glColor4f(0.57f, 0.12f, 0.99f, 0.90f); // Default Neon Purple
                }

                glVertex2f(barLeft,  barTop);
                glVertex2f(barRight, barTop);
                glVertex2f(barRight, cpuGraphBounds.bottom - 1.0f);
                glVertex2f(barLeft,  cpuGraphBounds.bottom - 1.0f);
            }
            glEnd();

            // Restore global color state sanity
            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

            currentX += dynamicGraphWidth;


            // =========================================================================
            // ADDED: HOVER PROXIMITY TEST AND DYNAMIC PERCENTAGE TEXT LAYER
            // =========================================================================

            if (cpuGraphBounds.Contains(fMouseX, fMouseY)) {
                glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                int latestIndex = (fCpuHistoryIndex == 0) ? 39 : fCpuHistoryIndex - 1;
                int cpuPercent = static_cast<int>(fCpuHistory[latestIndex] * 100.0f);

                char textBuffer[32]; snprintf(textBuffer, sizeof(textBuffer), "CPU: %d%%", cpuPercent);
                std::string currentTooltipStr(textBuffer);

                if (currentTooltipStr != fLastCpuTooltipStr) {
                    if (fCpuTooltipTex.id != 0) {
                        glDeleteTextures(1, &fCpuTooltipTex.id);
                        fCpuTooltipTex.id = 0;
                    }
                    fLastCpuTooltipStr = currentTooltipStr;
                    fCpuTooltipTex = RenderTextToTexture(fLastCpuTooltipStr.c_str(), &fCpuTooltipW, &fCpuTooltipH);
                }

                float tooltipH = static_cast<float>(fCpuTooltipH) + 8.0f;
                float tooltipW = static_cast<float>(fCpuTooltipW) + tooltipH; // pill: room for the round ends
                float tooltipLeft = cpuGraphBounds.left + (cpuGraphBounds.Width() / 2.0f) - (tooltipW / 2.0f);

                // Bottom-anchored dock: pop the tooltip up above the graph. Top-anchored
                // dock: there's no room above, so drop it below the graph instead.
                HaikuRect tooltipBounds;
                if (gDockLocation == kDockLocationTop) {
                    float tooltipTop = cpuGraphBounds.bottom + 1.0f;
                    tooltipBounds = { tooltipLeft, tooltipTop, tooltipLeft + tooltipW, tooltipTop + tooltipH };
                } else {
                    // FIX: Brought the box lower down closer to the graph frame edge (changed from -8.0f to -1.0f)
                    float tooltipBottom = cpuGraphBounds.top - 1.0f;
                    tooltipBounds = { tooltipLeft, tooltipBottom - tooltipH, tooltipLeft + tooltipW, tooltipBottom };
                }
                // a pill in the same colours as before (the title popup's shape)
                const float tooltipR = gNavRoundedEdges ? tooltipH / 2.0f : 0.0f;
                DrawGLRoundedRect(tooltipBounds, tooltipR, 0.15f, 0.15f, 0.15f, 0.75f, true);
                DrawGLRoundedRect(tooltipBounds, tooltipR, 0.10f, 0.10f, 0.10f, 0.5f, false);

                if (fCpuTooltipTex.id != 0) {
                    glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, fCpuTooltipTex.id);
                    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
                    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_REPLACE);
                    glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_RGB, GL_PRIMARY_COLOR);
                    glColor4f(0.2f, 1.0f, 0.2f, 1.0f);
                    float textX = tooltipBounds.left + (tooltipW - static_cast<float>(fCpuTooltipW)) / 2.0f; float textY = tooltipBounds.top + 4.0f;

                    glBegin(GL_QUADS);
                        glTexCoord2f(0.0f, 0.0f); glVertex2f(textX, textY);
                        glTexCoord2f(1.0f, 0.0f); glVertex2f(textX + fCpuTooltipW, textY);
                        // FIXED: Replaced fTrashTooltipH with fCpuTooltipH to fix empty initialization geometry layout bug
                        glTexCoord2f(1.0f, 1.0f); glVertex2f(textX + fCpuTooltipW, textY + fCpuTooltipH);
                        glTexCoord2f(0.0f, 1.0f); glVertex2f(textX, textY + fCpuTooltipH);
                    glEnd();

                    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
                    glBindTexture(GL_TEXTURE_2D, 0); glDisable(GL_TEXTURE_2D);
                }
            }

            glDisable(GL_BLEND);
        }



        // 4. Update the tracker pointer past the cpu monitor graph layout bounds area cleanly
        currentX += clockSectionPadding;

        // =========================================================================
        // 6C. DRAW WORKSPACE SWITCHER GRID (BLACK BACKPLATE, PER-WORKSPACE TILES)
        // =========================================================================
        if (WorkspaceSwitcherShown()) {
            currentX += SeparatorRoomBefore("workspaces");
            // (plain shapes: texturing off, whatever was drawn before; which widgets that is depends on the settings)
            glDisable(GL_TEXTURE_2D);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            float workspaceScale = dynamicScales[workspaceSlotIdx];
            float dynamicWorkspaceWidth  = dynamicWidths[workspaceSlotIdx];
            float dynamicWorkspaceHeight = 28.0f * workspaceScale * sizeRatio;

            float workspaceTop = dockPlate.bottom - 10.0f - ((maxDockHeight / 2.0f) + (dynamicWorkspaceHeight / 2.0f));
            HaikuRect workspaceBounds = { currentX, workspaceTop, currentX + dynamicWorkspaceWidth, workspaceTop + dynamicWorkspaceHeight };
            fDockSpans.push_back({ "workspaces", workspaceBounds.left, workspaceBounds.right });

            DrawGLRoundedRect(workspaceBounds, gNavRoundedEdges ? 4.0f : 0.0f, 0.03f, 0.03f, 0.05f, 0.95f, true);

            int gridCols = 0, gridRows = 0, wsCount = 0;
            GetWorkspaceGridLayout(gridCols, gridRows, wsCount);
            int32 activeWorkspace = current_workspace();

            float tileGap = 3.0f * sizeRatio;
            float tileAreaLeft   = workspaceBounds.left + tileGap;
            float tileAreaTop    = workspaceBounds.top + tileGap;
            float tileAreaWidth  = workspaceBounds.Width()  - (tileGap * (gridCols + 1));
            float tileAreaHeight = workspaceBounds.Height() - (tileGap * (gridRows + 1));
            float tileW = (gridCols > 0) ? (tileAreaWidth / gridCols) : 0.0f;
            float tileH = (gridRows > 0) ? (tileAreaHeight / gridRows) : 0.0f;

            for (int ws = 0; ws < wsCount; ++ws) {
                int col = ws % gridCols;
                int row = ws / gridCols;

                float tileLeft = tileAreaLeft + col * (tileW + tileGap);
                float tileTop  = tileAreaTop  + row * (tileH + tileGap);
                HaikuRect tileRect = { tileLeft, tileTop, tileLeft + tileW, tileTop + tileH };

                bool isActive = (ws == activeWorkspace);
                bool isHovered = tileRect.Contains(fMouseX, fMouseY);

                if (isActive) {
                    glColor4f(0.57f, 0.12f, 0.99f, 0.95f); // matches the CPU widget's neon purple accent
                } else if (isHovered) {
                    glColor4f(0.45f, 0.45f, 0.50f, 0.90f);
                } else {
                    glColor4f(0.22f, 0.22f, 0.26f, 0.90f);
                }

                glBegin(GL_QUADS);
                    glVertex2f(tileRect.left,  tileRect.top);
                    glVertex2f(tileRect.right, tileRect.top);
                    glVertex2f(tileRect.right, tileRect.bottom);
                    glVertex2f(tileRect.left,  tileRect.bottom);
                glEnd();
            }

            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
            currentX += dynamicWorkspaceWidth;
        }

        FinishDockSeparators(dockPlate);
        if (HorizontalShelf()) {
            if (gCompositor) DrawShelfUnder(dockPlate);
            else DrawShelfMirror(dockPlate);
        }

        fLastCalculatedWidth = totalCalculatedWidth;

        // =========================================================================
        // SDL MODE: SINGLE-LINE HOVER TITLE + AUTO-FOCUS
        // =========================================================================
        // The original title-overlay implementation, kept available as an
        // explicit opt-in choice alongside Haiku mode's BWindow popup (see
        // TitleListPreviewWindow's own comment for the tradeoffs of each).
        // Draws one line of text straight into this SDL/GL surface (no
        // native popup), and auto-activates the hovered team -- every one
        // of its windows -- after 750ms of hovering that text, with no
        // click required. GetTrackedWindowsFromTeam() now gives Tracker's
        // own windows individual entries rather than one combined summary
        // string (added for Haiku mode's clickable list), so with several
        // Tracker windows open, this mode shows only whichever one happens
        // to be frontmost, not a combined line the way it originally did --
        // a minor, accepted side effect of the two modes sharing one list,
        // rather than reintroducing Tracker-specific combining just for
        // this one.
        if (fShowTitleOverlaysSDL && fShouldDrawList && !fCurrentWindowsList.empty()) {
            BString displayTitle = fCurrentWindowsList[0].title;

            float textEstimatedWidth = 240.0f;
            BRect unifiedBox;
            unifiedBox.left   = listBaseX - (textEstimatedWidth / 2.0f);
            unifiedBox.right  = listBaseX + (textEstimatedWidth / 2.0f);
            // Mirrors DrawNativeSystemText's anchorAbove flip below: the text sits
            // above listBaseY for a bottom-anchored dock, below it for a top-anchored one.
            if (gDockLocation == kDockLocationTop) {
                unifiedBox.top    = listBaseY - 4.0f;
                unifiedBox.bottom = listBaseY + 14.0f;
            } else {
                unifiedBox.top    = listBaseY - 14.0f;
                unifiedBox.bottom = listBaseY + 4.0f;
            }

            // Tracking registers to compute the elapsed hover duration safely across draw frames
            static team_id lastCheckedTeam = -1;
            static bigtime_t hoverStartTime = 0;
            bigtime_t currentTime = system_time();

            if (fMouseX >= unifiedBox.left && fMouseX <= unifiedBox.right &&
                fMouseY >= unifiedBox.top  && fMouseY <= unifiedBox.bottom) {

                // 1. If this is the very first frame the mouse entered this box, start the stopwatch
                if (hoverStartTime == 0 || fHoveredTeam != lastCheckedTeam) {
                    hoverStartTime = currentTime;
                    lastCheckedTeam = fHoveredTeam;
                }

                // 2. Compute the difference. 0.75 seconds translates to exactly 750,000 microseconds.
                if (currentTime - hoverStartTime >= 750000) {

                    // =========================================================================
                    // LOW-LEVEL HOVER FOCUS PIPELINE
                    // =========================================================================
                    app_info targetAppInfo;
                    if (be_roster->GetRunningAppInfo(fHoveredTeam, &targetAppInfo) == B_OK) {
                        be_roster->ActivateApp(targetAppInfo.team);
                    } else {
                        be_roster->ActivateApp(fHoveredTeam);
                    }

                    // Flush low-level bring-to-front message straight to the app_server link
                    BPrivate::AppServerLink link;
                    link.StartMessage(AS_BRING_TEAM_TO_FRONT);
                    link.Attach<team_id>(fHoveredTeam);
                    link.Flush();

                    // Wake up hidden/minimized windows belonging to this specific team thread context
                    int32 systemCount = 0;
                    int32 currentWorkspace = current_workspace();
                    int32* systemTokens = nullptr;
                    if (BPrivate::get_window_order(currentWorkspace, &systemTokens, &systemCount) == B_OK && systemTokens != nullptr) {
                        for (int32 i = 0; i < systemCount; ++i) {
                            client_window_info* cInfo = get_window_info(systemTokens[i]);
                            if (cInfo != nullptr) {
                                if (cInfo->team == fHoveredTeam && cInfo->feel == B_NORMAL_WINDOW_FEEL && (cInfo->show_hide_level == 0 || cInfo->is_mini)) {
                                    BPrivate::AppServerLink winLink;
                                    winLink.StartMessage(AS_BRING_TEAM_TO_FRONT);
                                    winLink.Attach<int32>(systemTokens[i]);
                                    winLink.Flush();
                                }
                                free(cInfo);
                            }
                        }
                        free(systemTokens);
                    }
                    // =========================================================================

                    // Optional: Reset timer after execution so it doesn't endlessly refire link updates
                    // if you keep your mouse parked on the text bar.
                    hoverStartTime = currentTime;
                }
            } else {
                // The cursor slipped out of the box boundaries; clear the stopwatch register instantly!
                hoverStartTime = 0;
            }

            DrawNativeSystemText(displayTitle.String(), listBaseX, listBaseY, gDockLocation != kDockLocationTop);
        }

        // =========================================================================
        // HOVER STATE CLEANUP
        // =========================================================================
        // The window-title list and thumbnail popups are both real BWindows
        // managed up where the icon hover is actually detected (see
        // TitleListPreviewWindow's own comment for why Haiku mode replaced
        // this block's old job of drawing a hover title and auto-focusing after
        // 750ms) -- this only needs to clear the tracked-team state and
        // close both popups once the mouse isn't over any icon at all.
        if (!fShouldDrawList) {
            fHoveredTeam = -1;
            fCurrentWindowsList.clear();
            if (gActiveThumbnailPreview != nullptr) {
                if (gActiveThumbnailPreview->Lock()) {
                    gActiveThumbnailPreview->Quit();
                }
                gActiveThumbnailPreview = nullptr;
            }
            if (gActiveTitleListPreview != nullptr) {
                // fShouldDrawList going false only means the cursor left
                // the icon's own tight proximity zone (iconBounds +/- 40px)
                // -- tuned for the old single-line hover text, which never
                // needed more room than that. This popup can be much
                // taller with several rows, so reaching a row further up
                // than 40px means exceeding that zone while the cursor is
                // still genuinely over the popup itself. Confirmed to be
                // exactly what made every row but the closest one
                // unclickable: this cleanup ran the instant the zone was
                // exceeded, with no real grace period (the 2-second
                // countdown above never actually triggers here, since
                // fShouldDrawList is already false the same frame it's
                // checked -- it guards a case that can't happen the way
                // it's currently wired). Checking the popup's own real
                // Frame() here instead means the outer loop only closes it
                // once the cursor has left that too; the popup's own
                // 'tltk' tick (see TitleListPreviewWindow::MessageReceived)
                // already does the equivalent check independently, so this
                // is redundant, not a substitute -- both just need to agree.
                BPoint mousePt((float)fMouseX + PrimaryLeft(), (float)fMouseY);
                if (gActiveTitleListPreview->Lock()) {
                    if (!gActiveTitleListPreview->Frame().Contains(mousePt)) {
                        gActiveTitleListPreview->Quit(); // Quit() unlocks internally
                        gActiveTitleListPreview = nullptr;
                    } else {
                        gActiveTitleListPreview->Unlock();
                    }
                }
                // Lock() failing just means try again next frame -- leave
                // the pointer alone rather than risk leaking the window.
            }
        }

        glDisable(GL_BLEND);
        glPopMatrix();

    } // Exact functional closing brace of RenderFrame() method!









private:

       void UpdateGlobalCpuLoadTracker() {
        uint32 currentTicks = SDL_GetTicks();
        // Sample every 100ms for fast, hyper-responsive bouncing action
        if (currentTicks - fLastCpuPulseTime < 100) return;
        fLastCpuPulseTime = currentTicks;

        system_info info;
        if (get_system_info(&info) != B_OK) return;

        cpu_info* cpuInfos = new cpu_info[info.cpu_count];
        if (get_cpu_info(0, info.cpu_count, cpuInfos) != B_OK) {
            delete[] cpuInfos;
            return;
        }

        // Persistent tracking array for previous ticks per core (declare as static or class members)
        static std::vector<bigtime_t> prevActiveTicks(info.cpu_count, 0);
        static bigtime_t prevSystemTime = system_time();

        bigtime_t currentSystemTime = system_time();
        bigtime_t totalDelta = currentSystemTime - prevSystemTime;
        prevSystemTime = currentSystemTime;

        // Calculate and update the fixed slot load for each core independently
        for (uint32 i = 0; i < info.cpu_count; ++i) {
            bigtime_t activeDelta = cpuInfos[i].active_time - prevActiveTicks[i];
            prevActiveTicks[i] = cpuInfos[i].active_time;

            float coreLoad = 0.0f;
            if (totalDelta > 0) {
                coreLoad = static_cast<float>(activeDelta) / static_cast<float>(totalDelta);
            }

            if (coreLoad < 0.0f) coreLoad = 0.0f;
            if (coreLoad > 1.0f) coreLoad = 1.0f;

            // Store each core directly into its own fixed array slot (fCpuHistory handles up to 40)
            if (i < 40) {
                fCpuHistory[i] = coreLoad;
            }
        }
        delete[] cpuInfos;

        // Cache the total count of active cores currently being tracked
        fCpuHistoryIndex = info.cpu_count;
    }





    // The pictures of the workspaces, kept as textures: decoding one takes long enough (a sixth of a second for a 4K one)
    // that the dock changed after the desktop on a switch of workspaces.
    static const size_t kKeptWallpapers = 8;

    HaikuTexture WallpaperTextureFor(const char* path) {
        struct stat info;
        if (path == nullptr || path[0] == '\0' || stat(path, &info) != 0) return HaikuTexture();
        for (auto& kept : fWallpaperCache) {
            if (kept.path == path && kept.changed == info.st_mtime) {
                kept.used = ++fWallpaperUses;
                return kept.texture;
            }
        }
        const HaikuTexture texture = LoadWallpaperViaTranslationKit(path);
        fWallpaperCache.push_back({ path, info.st_mtime, texture, ++fWallpaperUses });
        while (fWallpaperCache.size() > kKeptWallpapers) {
            // the one used longest ago goes, never one that is being drawn
            auto oldest = fWallpaperCache.end();
            for (auto it = fWallpaperCache.begin(); it != fWallpaperCache.end() - 1; ++it) {
                if (it->texture.id != 0 && (it->texture.id == fWallpaperTexture.id || it->texture.id == fOldWallpaperTexture.id))
                    continue;
                if (oldest == fWallpaperCache.end() || it->used < oldest->used) oldest = it;
            }
            if (oldest == fWallpaperCache.end()) break;
            if (oldest->texture.id != 0) glDeleteTextures(1, &oldest->texture.id);
            fWallpaperCache.erase(oldest);
        }
        return texture;
    }

public:
    // Called from the main loop: fetches the picture of one more workspace at a time, between fades.
    void PreloadNextWallpaper() {
        if (!fPreloadWallpapers || fWallpaperFading) return;
        BPath desktop;
        BMessage all;
        attr_info info;
        if (find_directory(B_DESKTOP_DIRECTORY, &desktop) == B_OK) {
            BNode node(desktop.Path());
            if (node.GetAttrInfo("be:bgndimginfo", &info) == B_OK && info.size > 0) {
                std::vector<char> data(info.size);
                if (node.ReadAttr("be:bgndimginfo", info.type, 0, data.data(), info.size) == info.size)
                    all.Unflatten(data.data());
            }
        }
        const uint32 used = count_workspaces() >= 32 ? ~0u : (1u << count_workspaces()) - 1;
        std::vector<std::string> seen;
        const char* path = nullptr;
        int32 workspaces = 0;
        for (int32 i = 0; all.FindString("be:bgndimginfopath", i, &path) == B_OK && seen.size() < kKeptWallpapers; ++i) {
            if (all.FindInt32("be:bgndimginfoworkspaces", i, &workspaces) != B_OK
                || (static_cast<uint32>(workspaces) & used) == 0 || path[0] == '\0') continue;
            if (std::find(seen.begin(), seen.end(), path) != seen.end()) continue;
            seen.push_back(path);
            const bool kept = std::any_of(fWallpaperCache.begin(), fWallpaperCache.end(),
                [&](const CachedWallpaper& cached) { return cached.path == path; });
            struct stat there;
            if (!kept && stat(path, &there) == 0) {
                WallpaperTextureFor(path);
                return;
            }
        }
        fPreloadWallpapers = false;
    }
private:

    HaikuTexture LoadWallpaperViaTranslationKit(const char* filepath) {
        HaikuTexture tex;

        // Use Haiku's native translation kit utility to parse ANY common format (PNG, JPEG, etc.)
        BBitmap* haikuBitmap = BTranslationUtils::GetBitmap(filepath);
        if (haikuBitmap == nullptr) {
            std::cerr << "[WALLPAPER WARN] Could not decode image via Translation Kit: " << filepath << std::endl;
            return tex;
        }

        tex.width = (int)haikuBitmap->Bounds().Width() + 1;
        tex.height = (int)haikuBitmap->Bounds().Height() + 1;

        // Generate the texture allocation slots on the GPU
        glGenTextures(1, &tex.id);
        glBindTexture(GL_TEXTURE_2D, tex.id);

        // Linear filtering ensures the image smooths out cleanly if its resolution doesn't match your monitor!
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        // Upload using native BGRA structure matching Little-Endian memory architectures
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGB8, tex.width, tex.height, 0,
            GL_BGRA, GL_UNSIGNED_BYTE, haikuBitmap->Bits()
        );

        delete haikuBitmap; // Clean up temporary host CPU memory container safely
        return tex;
    }


    void UpdateLiveClockTexture() {
        time_t rawTime = ::time(nullptr);
        struct tm* timeInfo = ::localtime(&rawTime);
        if (!timeInfo) return;

        char timeBuffer[32];
        ::strftime(timeBuffer, sizeof(timeBuffer), "%I:%M %p", timeInfo);
        std::string currentTimeStr(timeBuffer);

        if (!currentTimeStr.empty() && currentTimeStr[0] == '0') {
            currentTimeStr.erase(0, 1);
        }

        // as many pixels as the clock has at its largest, under the zoom: 0.42 is its size beside the picture's (as drawn below)
        const float sharpness = std::min(6.0f, std::max(1.0f, 0.42f * std::max(1.0f, fIconZoom) * (fBaseIconSize / 48.0f)));

        if (currentTimeStr != fLastClockTimeString || sharpness != fClockSharpness) {
            fClockSharpness = sharpness;
            if (fClockTexture.id != 0) {
                glDeleteTextures(1, &fClockTexture.id);
                fClockTexture.id = 0;
            }

            fLastClockTimeString = currentTimeStr;

            // laid out as 32 point text, rasterized as large as it gets (once a minute, and when the zoom or icon size changes)
            fClockTexture = RenderTextToTexture(fLastClockTimeString.c_str(), &fClockWidth, &fClockHeight, 32.0f, sharpness);
        }
    }


	void FetchHaikuMixerVolume() {
#ifdef HD_VITRUVIAN
	    StartVolumeThread();
	    const int32 known = atomic_get(&gVolumeKnown);
	    if (known >= 0) fCurrentVolumeLevel = known / 1000.0f;
#else
	    uint32 ticksNow = SDL_GetTicks();
	    if (ticksNow - fLastVolumeCheckTime < 250) return; // Rate-limit checking to save CPU
	    fLastVolumeCheckTime = ticksNow;

	    BMediaRoster* roster = BMediaRoster::Roster();
	    if (!roster) return;

	    media_node mixerNode;
	    if (roster->GetAudioMixer(&mixerNode) == B_OK) {
	        BParameterWeb* parameterWeb = nullptr;
	        // Query the active hardware routing configuration graph properties
	        if (roster->GetParameterWebFor(mixerNode, &parameterWeb) == B_OK && parameterWeb != nullptr) {
	            int32 count = parameterWeb->CountParameters();
	            for (int32 i = 0; i < count; i++) {
	                BParameter* param = parameterWeb->ParameterAt(i);
	                // Look for the absolute master output volume gain slider controller item
	                if (param && (param->Type() == BParameter::B_CONTINUOUS_PARAMETER) &&
	                    (strcmp(param->Kind(), B_MASTER_GAIN) == 0 || strcmp(param->Name(), "Master") == 0)) {

	                    BContinuousParameter* gainSlider = static_cast<BContinuousParameter*>(param);
	                    float rawGain = 0.0f;
	                    bigtime_t lastChanged;
	                    size_t bytesRead = sizeof(float);

	                    if (gainSlider->GetValue(&rawGain, &bytesRead, &lastChanged) == B_OK) {
	                        float minGain = gainSlider->MinValue();
	                        float maxGain = gainSlider->MaxValue();
	                        // Normalize the raw DB float metrics directly into a clean 0.0f - 1.0f range
	                        fCurrentVolumeLevel = (rawGain - minGain) / (maxGain - minGain);
	                        if (fCurrentVolumeLevel < 0.0f) fCurrentVolumeLevel = 0.0f;
	                        if (fCurrentVolumeLevel > 1.0f) fCurrentVolumeLevel = 1.0f;
	                    }
	                    break;
	                }
	            }
	            delete parameterWeb; // Clean up parameter tree to prevent memory leaks
	        }
	        // Release hardware node thread reference counters
	        roster->ReleaseNode(mixerNode);
	    }
#endif
	}




    void DrawFilledRoundedRect(const HaikuRect& rect, float radius, float r, float g, float b, float a) {
        glColor4f(r, g, b, a);
        glBegin(GL_POLYGON);
            // Top Right Corner
            DrawCornerArc(rect.right - radius, rect.top + radius, radius, 270.0f, 360.0f);
            // Bottom Right Corner
            DrawCornerArc(rect.right - radius, rect.bottom - radius, radius, 0.0f, 90.0f);
            // Bottom Left Corner
            DrawCornerArc(rect.left + radius, rect.bottom - radius, radius, 90.0f, 180.0f);
            // Top Left Corner
            DrawCornerArc(rect.left + radius, rect.top + radius, radius, 180.0f, 270.0f);
        glEnd();
    }

    // The picture made by WallpaperColorThread(), as a texture (the GL calls are this thread's).
    void TakeDockBackdrop() {
        if (fBackdropSerial == gDockBackdropSerial) return;
        BAutolock lock(gDockBackdropLock);
        fBackdropSerial = gDockBackdropSerial;
        if (gDockBackdrop.pixels.empty()) return;
        if (fBackdropTexture == 0) glGenTextures(1, &fBackdropTexture);
        glBindTexture(GL_TEXTURE_2D, fBackdropTexture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, gDockBackdrop.width, gDockBackdrop.height, 0, GL_BGRA, GL_UNSIGNED_BYTE,
            gDockBackdrop.pixels.data());
        glBindTexture(GL_TEXTURE_2D, 0);
        fBackdropMean = gDockBackdrop.mean;
    }

    // The panel filled with the part of that picture that is behind it (the dock's coordinates are the screen's).
    void DrawBackdropRoundedRect(const HaikuRect& rect, float radius, float a) {
        const BRect screen = BScreen(B_MAIN_SCREEN_ID).Frame();
        const float screenW = screen.Width() + 1.0f, screenH = screen.Height() + 1.0f;
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, fBackdropTexture);
        glColor4f(1.0f, 1.0f, 1.0f, a);
        const float corners[4][3] = { { rect.right - radius, rect.top + radius, 270.0f },
            { rect.right - radius, rect.bottom - radius, 0.0f }, { rect.left + radius, rect.bottom - radius, 90.0f },
            { rect.left + radius, rect.top + radius, 180.0f } };
        glBegin(GL_POLYGON);
        for (const auto& corner : corners) {
            for (float angle = corner[2]; angle <= corner[2] + 90.0f; angle += 10.0f) {
                const float rad = angle * 3.14159265f / 180.0f;
                const float x = corner[0] + radius * std::cos(rad), y = corner[1] + radius * std::sin(rad);
                glTexCoord2f((x + PrimaryLeft()) / screenW, y / screenH);
                glVertex2f(x, y);
            }
        }
        glEnd();
        glBindTexture(GL_TEXTURE_2D, 0);
        glDisable(GL_TEXTURE_2D);
    }

    bool HorizontalShelf() const { return gDockShelf == kShelfHorizontal && gDockLocation != kDockLocationTop; }

    // the shelf's far and near edges: the icons stand a little behind the near one
    float ShelfBack(const HaikuRect& plate) const { return plate.bottom - 10.0f - fBaseIconSize * 0.26f; }
    float ShelfFront(const HaikuRect& plate) const { return plate.bottom + 2.0f; }
    float SeparatorTop(const HaikuRect& plate) const { return HorizontalShelf() ? ShelfBack(plate) + 2.0f : plate.top + 8.0f; }
    float SeparatorBottom(const HaikuRect& plate) const {
        return HorizontalShelf() ? ShelfFront(plate) - 2.0f : plate.bottom - 8.0f;
    }

    // The horizontal shelf: a paper-thin sheet seen from a little above, narrower at its far edge, with rounded corners and
    // a fine light line round it, brightest at the near edge. Its colour is the panel's (or the wallpaper's picture, when
    // the panel follows it), lighter towards the near edge.
    // `under`: drawn behind what the buffer already holds (its colours are multiplied by their opacity there).
    // "Melt": the icon, its texture bound, drawn around the origin as a lump of wax over a flame. It slumps unevenly, spreads in a
    // pool along its foot, and drips fall from it across the shelf and over the shelf's front edge; at the end the wax fades.
    // For a program that opens it runs backwards, the pool gathering itself into the icon. 'progress' runs from 0 to 1;
    // 'seed' makes each icon melt in its own way.
    void DrawMeltedIcon(float size, float progress, uint32 seed, bool closing) {
        if (!closing) progress = 1.0f - progress;     // opening: from a pool into shape
        auto smooth = [](float t) { t = std::max(0.0f, std::min(1.0f, t)); return t * t * (3.0f - 2.0f * t); };
        auto chance = [seed](int n) {
            const uint32 h = (seed ^ (static_cast<uint32>(n) * 2654435761u)) * 2246822519u;
            return static_cast<float>((h >> 8) & 0xffff) / 65535.0f;
        };
        const float melt = smooth(progress / 0.8f), ending = smooth((progress - 0.8f) / 0.2f);
        const float floorY = size / 2.0f;
        float colour[4];
        glGetFloatv(GL_CURRENT_COLOR, colour);
        // (warm from the flame)
        auto wax = [&colour, melt](float alpha) {
            glColor4f(colour[0], colour[1] * (1.0f - 0.06f * melt), colour[2] * (1.0f - 0.16f * melt), colour[3] * alpha);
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

    // Melt, Tornado and Bubbles draw the icon themselves (its texture bound, around the origin): the one chosen for opening
    // or for closing programs.
    void DrawOwnEffect(float size, float progress, uint32 seed, bool closing) {
        if (closing ? fEffectCloseTornadoEnabled : fEffectTornadoEnabled) DrawTornadoIcon(size, progress, closing);
        else if (closing ? fEffectCloseBubblesEnabled : fEffectBubblesEnabled) DrawBubbledIcon(size, progress, seed, closing);
        else DrawMeltedIcon(size, progress, seed, closing);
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
        glColor4f(colour[0], colour[1], colour[2], colour[3] * alpha);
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
            glColor4f(colour[0] * light, colour[1] * light, colour[2] * light, colour[3] * alpha);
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
                glColor4f(0.92f, 0.95f, 1.0f, 0.55f * air * t * colour[3]);
                glVertex2f(x + std::cos(angle) * wide, y + std::sin(angle) * wide * 0.26f);
            }
            glEnd();
        }
        glPopAttrib();
    }

    // "Bubbles": a program that closes breaks up into see-through bubbles of many sizes that rise away from it as it fades;
    // for one that opens, the bubbles sink down onto its place and the icon forms from them. (At the top of the screen the
    // dock's "up" is downwards.)
    void DrawBubbledIcon(float size, float progress, uint32 seed, bool closing) {
        auto smooth = [](float t) { t = std::max(0.0f, std::min(1.0f, t)); return t * t * (3.0f - 2.0f * t); };
        auto chance = [seed](int n) {
            const uint32 h = (seed ^ (static_cast<uint32>(n) * 2654435761u)) * 2246822519u;
            return static_cast<float>((h >> 8) & 0xffff) / 65535.0f;
        };
        const float away = closing ? progress : 1.0f - progress;      // how far the icon has gone into bubbles
        const float direction = gDockLocation == kDockLocationTop ? 1.0f : -1.0f;
        glPushAttrib(GL_ENABLE_BIT | GL_CURRENT_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT);
        float colour[4];
        glGetFloatv(GL_CURRENT_COLOR, colour);
        const float shown = 1.0f - smooth((away - 0.12f) / 0.60f);
        const float half = size * 0.5f * (1.0f - 0.12f * (1.0f - shown));
        glColor4f(colour[0], colour[1], colour[2], colour[3] * shown);
        glBegin(GL_QUADS);
            glTexCoord2f(0.0f, 0.0f); glVertex2f(-half, -half);
            glTexCoord2f(1.0f, 0.0f); glVertex2f(half, -half);
            glTexCoord2f(1.0f, 1.0f); glVertex2f(half, half);
            glTexCoord2f(0.0f, 1.0f); glVertex2f(-half, half);
        glEnd();
        glDisable(GL_TEXTURE_2D);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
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
            glColor4f(0.80f, 0.91f, 1.0f, 0.05f * strength);
            glVertex2f(x, y);
            glColor4f(0.72f, 0.87f, 1.0f, 0.36f * strength);
            for (int k = 0; k <= 24; ++k)
                glVertex2f(x + std::cos(k * 6.2832f / 24.0f) * radius, y + std::sin(k * 6.2832f / 24.0f) * radius);
            glEnd();
            glColor4f(0.93f, 0.97f, 1.0f, 0.75f * strength);
            glBegin(GL_LINE_LOOP);
            for (int k = 0; k < 24; ++k)
                glVertex2f(x + std::cos(k * 6.2832f / 24.0f) * radius, y + std::sin(k * 6.2832f / 24.0f) * radius);
            glEnd();
            // the light on it
            glColor4f(1.0f, 1.0f, 1.0f, 0.85f * strength);
            glBegin(GL_TRIANGLE_FAN);
            for (int k = 0; k < 12; ++k)
                glVertex2f(x - radius * 0.38f + std::cos(k * 6.2832f / 12.0f) * radius * 0.22f,
                    y - radius * 0.40f + std::sin(k * 6.2832f / 12.0f) * radius * 0.16f);
            glEnd();
        }
        glPopAttrib();
    }

    void DrawShelf(const HaikuRect& plate, bool under) {
        auto paint = [under](float r, float g, float b, float a) {
            if (under) glColor4f(r * a, g * a, b * a, a);
            else glColor4f(r, g, b, a);
        };
        if (under) gHdBlendFuncSeparate(GL_ONE_MINUS_DST_ALPHA, GL_ONE, GL_ONE_MINUS_DST_ALPHA, GL_ONE);
        // (its straight edges run through the middle of a row or column of pixels: on a boundary between two, the fine line
        // round it came out a pixel higher in the corners than along the edge)
        auto onPixel = [](float v) { return std::floor(v) + 0.5f; };
        const float back = onPixel(ShelfBack(plate)), front = onPixel(ShelfFront(plate));
        const float slant = fBaseIconSize * 0.45f;
        const float frontLeft = onPixel(plate.left - slant * 0.35f), frontRight = onPixel(plate.right + slant * 0.35f);
        const float alpha = std::max(fDockAlpha, 0.30f);
        const bool pictured = gDockFollowWallpaper && fBackdropTexture != 0;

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
        auto sheet = [&outline](const std::function<void(float, float)>& colour, bool textured) {
            const BRect screen = BScreen(B_MAIN_SCREEN_ID).Frame();
            glBegin(GL_POLYGON);
            for (const auto& point : outline) {
                colour(point.first, point.second);
                if (textured) glTexCoord2f((point.first + PrimaryLeft()) / (screen.Width() + 1.0f), point.second / (screen.Height() + 1.0f));
                glVertex2f(point.first, point.second);
            }
            glEnd();
        };
        auto outlineStroke = [&]() {
            glEnable(GL_LINE_SMOOTH);
            glLineWidth(1.0f);
            glBegin(GL_LINE_LOOP);
            for (const auto& point : outline) {
                paint(1.0f, 1.0f, 1.0f, 0.14f + 0.46f * nearness(point.second));
                glVertex2f(point.first, point.second);
            }
            glEnd();
            glDisable(GL_LINE_SMOOTH);
        };
        if (under) outlineStroke();
        if (pictured) {
            // (behind, the sheen goes first: it is the nearer of the two)
            auto sheen = [&]() { sheet([&](float, float y) { paint(1.0f, 1.0f, 1.0f, 0.02f + 0.14f * nearness(y)); }, false); };
            if (under) sheen();
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, fBackdropTexture);
            sheet([&](float, float y) { paint(1.0f, 1.0f, 1.0f, alpha * (0.6f + 0.4f * nearness(y))); }, true);
            glBindTexture(GL_TEXTURE_2D, 0);
            glDisable(GL_TEXTURE_2D);
            if (!under) sheen();
        } else {
            sheet([&](float, float y) {
                const float t = nearness(y), light = 0.30f * t;
                paint(fBgColorR + (1.0f - fBgColorR) * light, fBgColorG + (1.0f - fBgColorG) * light,
                    fBgColorB + (1.0f - fBgColorB) * light, alpha * (0.55f + 0.45f * t));
            }, false);
        }
        if (!under) outlineStroke();
        else glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    }

    // The system's views over the tray (Workspaces, ProcessController) are windows of their own, not in the dock's picture:
    // for the mirror image they are taken from the screen, twice a second.
    struct HostedPicture {
        BBitmap* picture = nullptr;
        BRect frame;
        bigtime_t when = 0;
    };
    HostedPicture fHostedPictures[2];

    const HostedPicture* HostedPictureOf(int which) {
        BWindow* window = which == 0 ? static_cast<BWindow*>(gWorkspacesWindow) : static_cast<BWindow*>(gProcessControllerWindow);
        HostedPicture& held = fHostedPictures[which];
        if (window == nullptr || !window->Lock()) return nullptr;
        const bool hidden = window->IsHidden();
        const BRect frame = window->Frame();
        window->Unlock();
        if (hidden) return nullptr;
        if (held.picture == nullptr || held.frame != frame || system_time() - held.when > 500000) {
            if (held.picture == nullptr || held.frame != frame) {
                delete held.picture;
                held.picture = new BBitmap(frame.OffsetToCopy(B_ORIGIN), B_RGB32);
                held.frame = frame;
            }
            BRect part = frame;
            if (held.picture->InitCheck() != B_OK || BScreen(B_MAIN_SCREEN_ID).ReadBitmap(held.picture, false, &part) != B_OK)
                return nullptr;
            held.when = system_time();
        }
        return &held;
    }

    // What stands on the horizontal shelf (icons, tray items, widgets) is mirrored below the foot of each, fading away.
    // The part of the buffer they stand in:
    static const int kMirrorHigh = 22, kMirrorStanding = 46;    // the mirror's height, how far up an item's foot is looked for
    struct ShelfPicture {
        float left = 0, top = 0;
        int width = 0, rows = 0;
        std::vector<uint8> pixels;      // RGBA, the top row first
    };
    ShelfPicture fShelfBefore;          // without a compositor: the shelf before anything stood on it

    float MirrorLine(const HaikuRect& plate) const { return plate.bottom - 10.0f; }

    bool ReadShelfPicture(const HaikuRect& plate, ShelfPicture& picture) {
        const float line = MirrorLine(plate);
        GLdouble modelview[16], projection[16];
        GLint viewport[4];
        glGetDoublev(GL_MODELVIEW_MATRIX, modelview);
        glGetDoublev(GL_PROJECTION_MATRIX, projection);
        glGetIntegerv(GL_VIEWPORT, viewport);
        picture.left = std::floor(std::max(0.0f, plate.left - 20.0f));
        picture.top = std::floor(line - kMirrorStanding);
        GLdouble ax, ay, az;
        if (gluProject(picture.left, picture.top, 0.0, modelview, projection, viewport, &ax, &ay, &az) != GL_TRUE) return false;
        const int x = static_cast<int>(ax + 0.5), topRow = static_cast<int>(ay + 0.5);     // (rows count upwards)
        const int width = std::min(static_cast<int>(plate.right - plate.left) + 40, viewport[0] + viewport[2] - x);
        const int rows = std::min(static_cast<int>(line - picture.top) + 4, topRow - viewport[1]);
        if (width <= 4 || rows <= 4 || x < viewport[0]) return false;
        std::vector<uint8> read(static_cast<size_t>(width) * rows * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(x, topRow - rows, width, rows, GL_RGBA, GL_UNSIGNED_BYTE, read.data());
        picture.width = width;
        picture.rows = rows;
        picture.pixels.resize(read.size());
        for (int y = 0; y < rows; ++y)
            memcpy(&picture.pixels[static_cast<size_t>(y) * width * 4], &read[static_cast<size_t>(rows - 1 - y) * width * 4],
                static_cast<size_t>(width) * 4);
        return true;
    }

    // `above`: what stands on the shelf, see-through where nothing does (its colours multiplied by their opacity). The
    // system's widgets are added to it, and the mirror images drawn over what the buffer holds.
    void DrawMirrorImages(const HaikuRect& plate, ShelfPicture& above) {
        const float line = MirrorLine(plate), left = above.left, top = above.top;
        const int width = above.width, rows = above.rows;
        for (int which = 0; which < 2; ++which) {
            const HostedPicture* hosted = HostedPictureOf(which);
            if (hosted == nullptr) continue;
            const uint8* bits = static_cast<const uint8*>(hosted->picture->Bits());
            for (int y = 0; y <= hosted->frame.IntegerHeight(); ++y) {
                const int row = static_cast<int>(hosted->frame.top - top) + y;
                if (row < 0 || row >= rows) continue;
                for (int column = 0; column <= hosted->frame.IntegerWidth(); ++column) {
                    const int at = static_cast<int>(hosted->frame.left - PrimaryLeft() - left) + column;
                    if (at < 0 || at >= width) continue;
                    const uint8* from = bits + y * hosted->picture->BytesPerRow() + column * 4;
                    uint8* to = &above.pixels[(static_cast<size_t>(row) * width + at) * 4];
                    to[0] = from[2]; to[1] = from[1]; to[2] = from[0]; to[3] = 255;
                }
            }
        }
        // each item (a run of columns with something to be seen, apart from the next by a few empty ones)
        const int outRows = rows + kMirrorHigh;
        std::vector<uint8> mirror(static_cast<size_t>(width) * outRows * 4, 0);
        std::vector<int> foot(width, -1);
        for (int column = 0; column < width; ++column)
            for (int row = rows - 1; row >= 0; --row)
                if (above.pixels[(static_cast<size_t>(row) * width + column) * 4 + 3] > 60) {
                    foot[column] = row;
                    break;
                }
        for (int column = 0; column < width;) {
            if (foot[column] < 0) { ++column; continue; }
            int end = column, empty = 0, lowest = foot[column];
            for (int next = column + 1; next < width && empty < 3; ++next) {
                if (foot[next] < 0) { ++empty; continue; }
                empty = 0;
                end = next;
                lowest = std::max(lowest, foot[next]);
            }
            // (what stands higher than the icons, a widget in the middle of the dock, has its mirror image on the shelf
            // like theirs, not in the air under it)
            const int start = std::max(lowest, static_cast<int>(line - top) - 5);
            for (int k = 0; k < kMirrorHigh && lowest - k >= 0 && start + 1 + k < outRows; ++k) {
                const float strength = 0.45f * (1.0f - static_cast<float>(k) / kMirrorHigh);
                for (int at = column; at <= end; ++at) {
                    const uint8* from = &above.pixels[(static_cast<size_t>(lowest - k) * width + at) * 4];
                    uint8* to = &mirror[(static_cast<size_t>(start + 1 + k) * width + at) * 4];
                    for (int c = 0; c < 4; ++c) to[c] = static_cast<uint8>(from[c] * strength);
                }
            }
            column = end + 1;
        }
        // The mirror images lie on the shelf only: they fade out towards its front edge, and stop at its slanted ends (a
        // zoomed icon, the Trash most of all, stands wider and lower there than the shelf reaches).
        const float back = ShelfBack(plate), front = ShelfFront(plate), slant = fBaseIconSize * 0.45f;
        const float frontLeft = plate.left - slant * 0.35f, frontRight = plate.right + slant * 0.35f;
        auto part = [](float v) { return std::max(0.0f, std::min(1.0f, v)); };
        for (int row = 0; row < outRows; ++row) {
            const float y = top + row + 0.5f;
            const float down = part((front - 1.0f - y) / 7.0f);
            const float inset = slant * part((front - y) / std::max(1.0f, front - back));
            const float from = frontLeft + inset + 2.0f, to = frontRight - inset - 2.0f;
            for (int at = 0; at < width; ++at) {
                uint8* pixel = &mirror[(static_cast<size_t>(row) * width + at) * 4];
                if (pixel[3] == 0) continue;
                const float x = left + at + 0.5f;
                const float held = down * part((x - from) / 4.0f) * part((to - x) / 4.0f);
                if (held >= 1.0f) continue;
                for (int c = 0; c < 4; ++c) pixel[c] = static_cast<uint8>(pixel[c] * held);
            }
        }
        if (fMirrorTexture == 0) glGenTextures(1, &fMirrorTexture);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, fMirrorTexture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, outRows, 0, GL_RGBA, GL_UNSIGNED_BYTE, mirror.data());
        if (gCompositor) gHdBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        else glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        glBegin(GL_QUADS);
            glTexCoord2f(0.0f, 0.0f); glVertex2f(left, top);
            glTexCoord2f(1.0f, 0.0f); glVertex2f(left + width, top);
            glTexCoord2f(1.0f, 1.0f); glVertex2f(left + width, top + outRows);
            glTexCoord2f(0.0f, 1.0f); glVertex2f(left, top + outRows);
        glEnd();
        glBindTexture(GL_TEXTURE_2D, 0);
        glDisable(GL_TEXTURE_2D);
        if (!gCompositor) glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }

    // On a composited desktop the buffer holds only what stands on the shelf: it is mirrored, and the shelf is then drawn
    // behind all of it.
    void DrawShelfUnder(const HaikuRect& plate) {
        glEnable(GL_BLEND);     // (the last thing drawn may have switched it off)
        ShelfPicture above;
        if (ReadShelfPicture(plate, above)) DrawMirrorImages(plate, above);
        DrawShelf(plate, true);
    }

    // Without one the buffer holds the picture of the screen behind the dock too: what stands on the shelf is what has
    // changed since the shelf was drawn.
    void KeepShelfPicture(const HaikuRect& plate) {
        if (!ReadShelfPicture(plate, fShelfBefore)) fShelfBefore.width = 0;
    }

    void DrawShelfMirror(const HaikuRect& plate) {
        glEnable(GL_BLEND);
        ShelfPicture above;
        if (!ReadShelfPicture(plate, above) || above.width != fShelfBefore.width || above.rows != fShelfBefore.rows) return;
        for (size_t i = 0; i < above.pixels.size(); i += 4) {
            uint8* now = &above.pixels[i];
            const uint8* was = &fShelfBefore.pixels[i];
            const int change = std::max({ std::abs(now[0] - was[0]), std::abs(now[1] - was[1]), std::abs(now[2] - was[2]) });
            // (a slight change, a soft shadow or the edge of a shape, counts for less)
            const int opacity = std::min(255, change * 10);
            for (int c = 0; c < 3; ++c) now[c] = static_cast<uint8>(now[c] * opacity / 255);
            now[3] = static_cast<uint8>(opacity);
        }
        DrawMirrorImages(plate, above);
    }

    void DrawOutlineRoundedRect(const HaikuRect& rect, float radius, float r, float g, float b, float a) {
        glColor4f(r, g, b, a);
        glLineWidth(1.0f);
        glBegin(GL_LINE_LOOP);
            DrawCornerArc(rect.right - radius, rect.top + radius, radius, 270.0f, 360.0f);
            DrawCornerArc(rect.right - radius, rect.bottom - radius, radius, 0.0f, 90.0f);
            DrawCornerArc(rect.left + radius, rect.bottom - radius, radius, 90.0f, 180.0f);
            DrawCornerArc(rect.left + radius, rect.top + radius, radius, 180.0f, 270.0f);
        glEnd();
    }

    void DrawCornerArc(float cx, float cy, float radius, float startAngle, float endAngle) {
        // Step through angles to draw a smooth quarter circle arc frame segment
        const float degToRad = 3.14159265f / 180.0f;
        for (float angle = startAngle; angle <= endAngle; angle += 10.0f) {
            float rad = angle * degToRad;
            glVertex2f(cx + radius * std::cos(rad), cy + radius * std::sin(rad));
        }
    }

	HaikuTexture RenderWhiteTextToTexture(const char* labelText, int* outWidth, int* outHeight, float targetFontSize = -1.0f) {
	    HaikuTexture textTex;

	    // 1. Configure the font to use B_BOLD_FACE for high readability
	    BFont localFont(be_plain_font);
	    localFont.SetFace(B_BOLD_FACE);

	    if (targetFontSize > 0.0f) {
	        localFont.SetSize(targetFontSize);
	    } else {
	        localFont.SetSize(12.0f);
	    }

	    // Add extra horizontal breathing padding specifically for bold text sizing
	    float stringPixelWidth = localFont.StringWidth(labelText);
	    font_height fontMetrics;
	    localFont.GetHeight(&fontMetrics);
	    float fontTotalHeight = fontMetrics.ascent + fontMetrics.descent + fontMetrics.leading;

	    // Expand the allocation dimensions to perfectly containerize our rounded capsule edges. The capsule is a pill:
	    // fully rounded ends (radius = half the height), with that much room at each end for the text.
	    int bitmapH = (int)(fontTotalHeight + 10.0f);
	    int bitmapW = (int)(stringPixelWidth + (float)bitmapH);

	    if (bitmapW % 2 != 0) bitmapW++;

	    *outWidth = bitmapW;
	    *outHeight = bitmapH;

	    BRect drawingBounds(0, 0, bitmapW - 1, bitmapH - 1);
	    BBitmap* textBitmap = new BBitmap(drawingBounds, B_RGBA32, true);

	    memset(textBitmap->Bits(), 0, textBitmap->BitsLength());

	    BView* drawTarget = new BView(drawingBounds, "text_raster_view", B_FOLLOW_NONE, B_WILL_DRAW);
	    textBitmap->AddChild(drawTarget);

	    if (textBitmap->Lock()) {
	        // Clear background pixels to absolute transparency
	        drawTarget->SetLowColor(B_TRANSPARENT_COLOR);
	        drawTarget->FillRect(drawTarget->Bounds(), B_SOLID_LOW);

	        // Configure native alpha compositing pass
	        drawTarget->SetDrawingMode(B_OP_ALPHA);
	        drawTarget->SetBlendingMode(B_CONSTANT_ALPHA, B_ALPHA_COMPOSITE);

	        // 2. Draw a native, perfect anti-aliased dark background capsule with rounded corners
	        drawTarget->SetHighColor(15, 15, 15, 190); // 190 alpha sleek translucent dark bubble
	        if (gNavRoundedEdges)
	            drawTarget->FillRoundRect(drawTarget->Bounds(), bitmapH / 2.0f, bitmapH / 2.0f); // pill: radius = half the height
	        else
	            drawTarget->FillRect(drawTarget->Bounds());

	        // 3. Render the solid white bold system text safely on top of the capsule
	        drawTarget->SetHighColor(255, 255, 255, 255);
	        drawTarget->SetFont(&localFont);

	        // Center the bold layout string context vertically and horizontally inside our bounding container
	        float textX = bitmapH / 2.0f;
	        float textY = fontMetrics.ascent + 5.0f;
	        drawTarget->DrawString(labelText, BPoint(textX, textY));

	        drawTarget->Sync();
	        textBitmap->Unlock();
	    }

	    glGenTextures(1, &textTex.id);
	    glBindTexture(GL_TEXTURE_2D, textTex.id);

	    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	    glTexImage2D(
	        GL_TEXTURE_2D, 0, GL_RGBA8, bitmapW, bitmapH, 0,
	        GL_BGRA, GL_UNSIGNED_BYTE, textBitmap->Bits()
	    );

	    delete textBitmap;
	    return textTex;
	}




    // (sharpness: the picture has that many times the pixels of the size given back, with smaller copies for drawing it small)
    HaikuTexture RenderTextToTexture(const char* labelText, int* outWidth, int* outHeight, float targetFontSize = -1.0f,
        float sharpness = 1.0f) {
        HaikuTexture textTex;

        // 1. Setup a dynamic local font object to override point sizes cleanly
        BFont localFont(be_plain_font);
        if (targetFontSize > 0.0f) {
            localFont.SetSize(targetFontSize);
        } else {
            // Default baseline fallback if no font size is explicitly provided
            localFont.SetSize(12.0f);
        }

        // Fetch font preferences and text metrics using our dynamic font instance
        float stringPixelWidth = localFont.StringWidth(labelText);
        font_height fontMetrics;
        localFont.GetHeight(&fontMetrics);
        float fontTotalHeight = fontMetrics.ascent + fontMetrics.descent + fontMetrics.leading;

        int bitmapW = (int)(stringPixelWidth + 6.0f);
        int bitmapH = (int)(fontTotalHeight + 4.0f);

        if (bitmapW % 2 != 0) bitmapW++;

        *outWidth = bitmapW;
        *outHeight = bitmapH;

        const bool sharp = sharpness > 1.0f;
        if (sharp) {
            localFont.SetSize(localFont.Size() * sharpness);
            localFont.GetHeight(&fontMetrics);
            bitmapW = static_cast<int>(std::ceil(bitmapW * sharpness));
            bitmapH = static_cast<int>(std::ceil(bitmapH * sharpness));
        }

        // 2. Allocate an offscreen bitmap surface layer with an alpha channel
        BRect drawingBounds(0, 0, bitmapW - 1, bitmapH - 1);
        BBitmap* textBitmap = new BBitmap(drawingBounds, B_RGBA32, true);

        memset(textBitmap->Bits(), 0, textBitmap->BitsLength());

        BView* drawTarget = new BView(drawingBounds, "text_raster_view", B_FOLLOW_NONE, B_WILL_DRAW);
        textBitmap->AddChild(drawTarget);

        if (textBitmap->Lock()) {
            // FIX: Rasterize text as crisp solid BLACK to match dock tray styling.
            // This prevents sub-pixel anti-aliasing color bleeding in OpenGL.
            drawTarget->SetHighColor(0, 0, 0, 255);
            drawTarget->SetLowColor(0, 0, 0, 0);

            drawTarget->SetDrawingMode(B_OP_ALPHA);
            drawTarget->SetBlendingMode(B_CONSTANT_ALPHA, B_ALPHA_COMPOSITE);

            drawTarget->SetFont(&localFont); // Use our custom-sized font instance

            const float inset = sharp ? sharpness : 1.0f;
            drawTarget->DrawString(labelText, BPoint(3.0f * inset, fontMetrics.ascent + 2.0f * inset));
            drawTarget->Sync();
            textBitmap->Unlock();
        }

        // 3. Register and upload the text image matrix data blocks directly to OpenGL
        glGenTextures(1, &textTex.id);
        glBindTexture(GL_TEXTURE_2D, textTex.id);

        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, sharp ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        if (sharp) glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);   // (before the picture is given)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, bitmapW, bitmapH, 0,
            GL_BGRA, GL_UNSIGNED_BYTE, textBitmap->Bits()
        );

        delete textBitmap;
        return textTex;
    }




	void DrawFilledRect(const HaikuRect& rect, float r, float g, float b, float a = 1.0f) {
	    glColor4f(r, g, b, a); // 4f adds the Alpha opacity channel!
	    glBegin(GL_QUADS);
	        glVertex2f(rect.left,  rect.top);
	        glVertex2f(rect.right, rect.top);
	        glVertex2f(rect.right, rect.bottom);
	        glVertex2f(rect.left,  rect.bottom);
	    glEnd();
	}


    // The icon the user chose for Tracker in the SnakeTracker Settings (an HVIF file in the settings folder), as a texture; an empty
    // one when there is none.
    // (SnakeTracker's: an HVIF icon or a PNG or SVG picture, whatever the file's name)
    HaikuTexture LoadCustomTrackerTexture(int targetSize) {
        BPath path;
        if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("snaketracker_tracker_icon.hvif") != B_OK)
            return HaikuTexture();
        BBitmap* bitmap = BitmapFromIconFile(path.Path(), targetSize);
        HaikuTexture texture = TextureFromBitmap(bitmap, targetSize);
        delete bitmap;
        return texture;
    }

    // The icon the user chose for the leaf menu or for Tracker in hDesktop's settings, as a texture; an empty one when none.
    HaikuTexture LoadChosenIconTexture(int which, int targetSize) {
        BBitmap* bitmap = BitmapFromIconFile(CustomIconPath(which).c_str(), targetSize);
        HaikuTexture texture = TextureFromBitmap(bitmap, targetSize);
        delete bitmap;
        return texture;
    }

    HaikuTexture TextureFromBitmap(BBitmap* bitmap, int targetSize) {
        HaikuTexture texture;
        if (bitmap == nullptr) return texture;
        texture.width = targetSize;
        texture.height = targetSize;
        glGenTextures(1, &texture.id);
        glBindTexture(GL_TEXTURE_2D, texture.id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, targetSize, targetSize, 0, GL_BGRA, GL_UNSIGNED_BYTE, bitmap->Bits());
        return texture;
    }

    // The icon the user gave an app, as a texture; an empty one when there is none.
    HaikuTexture LoadAppIconTexture(const std::string& key) {
        BBitmap* bitmap = BitmapFromIconData(AppIconData(key), 128);
        HaikuTexture texture = TextureFromBitmap(bitmap, 128);
        delete bitmap;
        return texture;
    }

    // The Trash's picture as it is now, empty or not: the one chosen for that, else the system's (Tracker changes it).
    HaikuTexture LoadTrashTexture() {
        HaikuTexture custom = LoadChosenIconTexture(TrashHasItems() ? kDockIconTrashFull : kDockIconTrashEmpty, 128);
        if (custom.id != 0) return custom;
        return LoadIconFromNode(HdPath("/boot/trash"), 128);
    }

    // Which chosen picture the Trash is to show now (empty: none, the system's).
    static std::string ChosenTrashIconKey() {
        const int which = TrashHasItems() ? kDockIconTrashFull : kDockIconTrashEmpty;
        BEntry entry(CustomIconPath(which).c_str());
        time_t changed = 0;
        if (!entry.Exists() || entry.GetModificationTime(&changed) != B_OK) return std::string();
        return std::to_string(which) + ":" + std::to_string(static_cast<long long>(changed));
    }

    HaikuTexture LoadLeafTexture() {
        HaikuTexture custom = LoadChosenIconTexture(kDockIconLeaf, 128);
        return custom.id != 0 ? custom : LoadIconFromNode(HdPath("/boot/system/apps/AboutSystem"), 128);
    }

    // What the right-click menu of a dock icon says, shown in a thread of its own; the choice comes back to the main loop.
    struct DockMenuArgs {
        HaikuGlDesktopEngine* engine;
        std::string label;
        DockRequest* request;   // null: the item cannot be chosen
        float x, centerY;
        bool offerEdit = false;  // an app's menu: "Edit Icon" too
        EditIconApp edit;        // (an empty key: this app's icon cannot be changed)
        DockRequest* replace = nullptr;   // a docked app that is running from another file: "start it this way from now on"
    };

    static int32 DockMenuThread(void* data) {
        DockMenuArgs* args = static_cast<DockMenuArgs*>(data);
        PillPopupMenu* menu = new PillPopupMenu("DockPopup", false, false);
        BMenuItem* item = new BMenuItem(args->label.c_str(), new BMessage('dock'));
        item->SetEnabled(args->request != nullptr);
        menu->AddItem(item);
        if (args->offerEdit) {
            BMenuItem* edit = new BMenuItem("Edit Icon", new BMessage('edic'));
            edit->SetEnabled(!args->edit.key.empty());
            menu->AddItem(edit);
        }
        if (args->replace != nullptr)
            menu->AddItem(new BMenuItem("Start It This Way From Now On", new BMessage('dkre')));
        BPoint where(std::max(5.0f, args->x), args->centerY);
        PillDockAnchor(menu, args->centerY, &where);
        BMenuItem* chosen = menu->Go(where, false, false);
        args->engine->fLastTrackerMenuCloseTime = SDL_GetTicks();
        args->engine->fTrackerMenuIsActive = false;
        if (chosen != nullptr && chosen->Message() != nullptr && chosen->Message()->what == 'dkre' && args->replace != nullptr) {
            SDL_Event event;
            SDL_zero(event);
            event.type = SDL_EVENT_WALLPAPER_CHANGED;
            event.user.code = 5;
            event.user.data1 = args->replace;
            if (SDL_PushEvent(&event) != 1) delete args->replace;
            args->replace = nullptr;
            delete args->request;
        } else if (chosen != nullptr && chosen->Message() != nullptr && chosen->Message()->what == 'edic') {
            ShowEditIconWindow(args->edit);
            delete args->request;
        } else if (chosen != nullptr && args->request != nullptr) {
            SDL_Event event;
            SDL_zero(event);
            event.type = SDL_EVENT_WALLPAPER_CHANGED;
            event.user.code = 5;
            event.user.data1 = args->request;
            if (SDL_PushEvent(&event) != 1) delete args->request;
        } else {
            delete args->request;
        }
        delete args->replace;
        delete menu;
        delete args;
        return B_OK;
    }

    void ShowDockMenu(const TaskbarItem& item, float x, float centerY) {
        if (SDL_GetTicks() - fLastTrackerMenuCloseTime < 150) {
            fLastTrackerMenuCloseTime = 0;
            return;
        }
        if (fTrackerMenuIsActive) return;

        DockMenuArgs* args = new DockMenuArgs();
        args->engine = this;
        args->request = nullptr;
        args->offerEdit = true;
        if (!item.dockKey.empty()) {
            std::string name = item.title;
            {
                BAutolock lock(gDockedLock);
                for (const auto& docked : gDockedApps) {
                    if (docked.Key() != item.dockKey) continue;
                    name = DockedLabel(docked);
                    args->edit = { item.dockKey, name, docked.path, docked.wine ? docked.wineIcon : std::string() };
                }
            }
            args->label = "Remove " + name + " from hDesktop?";
            args->request = new DockRequest();
            args->request->key = item.dockKey;
            // The same program running from another file than the one docked (Firefox started through a script that sets
            // it up, the docked one the program itself): the dock offers to start it the way this one was started.
            app_info info;
            BPath runPath;
            if (!IsWineSignature(item.signature) && be_roster->GetRunningAppInfo(item.teamId, &info) == B_OK
                && runPath.SetTo(&info.ref) == B_OK) {
                DockedApp now;
                now.signature = item.signature;
                now.path = StableAppPath(runPath.Path());
                now.name = info.ref.name;
                bool different = false;
                {
                    BAutolock lock(gDockedLock);
                    for (const auto& docked : gDockedApps)
                        if (docked.Key() == item.dockKey && !docked.wine && docked.path != now.path) different = true;
                }
                if (different) {
                    args->replace = new DockRequest();
                    args->replace->add = true;
                    args->replace->app = now;
                }
            }
        } else {
            DockedApp app;
            app.signature = item.signature;
            app_info info;
            BPath path;
            bool known = be_roster->GetRunningAppInfo(item.teamId, &info) == B_OK && path.SetTo(&info.ref) == B_OK;
            if (known) {
                app.path = StableAppPath(path.Path());
                app.name = info.ref.name;
            }
            if (known && IsWineSignature(item.signature)) {
                app.signature.clear();
                known = ReadWineLaunch(item.teamId, app);
                if (known) {
                    KeepWineIcon(item.teamId, app);
                }
            } else if (known) {
                // arguments it was started with, if the system kept all of them (it cuts long command lines off)
                team_info team;
                if (get_team_info(item.teamId, &team) == B_OK && team.argc > 1 && strlen(team.args) < sizeof(team.args) - 1) {
                    const std::string line = team.args;
                    const std::string starts[2] = { std::string(path.Path()) + " ", app.path + " " };
                    for (int i = 0; i < 2; ++i) {
                        if (line.compare(0, starts[i].size(), starts[i]) != 0) continue;
                        std::istringstream words(line.substr(starts[i].size()));
                        std::string word;
                        while (words >> word) app.args.push_back(word);
                        break;
                    }
                }
            }
            if (known) {
                args->edit = { app.Key(), app.name, app.path,
                    app.wine ? SavedWineIconPath(item.teamId) : std::string() };
                args->label = "Dock " + DockedLabel(app) + " to hDesktop?";
                args->request = new DockRequest();
                args->request->add = true;
                args->request->app = app;
            } else {
                args->label = IsWineSignature(item.signature) ? "Docking this needs a newer Wine package"
                    : "This app cannot be docked";
            }
        }

        OpenDockMenu(args, x, centerY);
    }

    // The menu of a right click in the space between two parts of the dock: its separator.
    bool ShowSeparatorMenu(float x, float y) {
        if (y < fDockGapTop || y > fDockGapBottom) return false;
        for (const auto& gap : fDockGaps) {
            if (x <= gap.left || x >= gap.right) continue;
            if (fTrackerMenuIsActive || SDL_GetTicks() - fLastTrackerMenuCloseTime < 150) return true;
            DockMenuArgs* args = new DockMenuArgs();
            args->engine = this;
            args->label = SeparatorShown(gap.key) ? "Remove separator" : "Add separator here";
            args->request = new DockRequest();
            args->request->separator = gap.key;
            float centerY = (fDockGapTop + fDockGapBottom) / 2.0f;
            OpenDockMenu(args, x, centerY);
            return true;
        }
        return false;
    }

    // The extra room a separator takes between two parts; without it they are as far apart as any two.
    static constexpr float kSeparatorRoom = 16.0f;

    static std::string AppSpanKey(const TaskbarItem& item) {
        // (an app keeps its separator by what it is; a Windows program that is not docked, only while it runs)
        return "app:" + (!item.signature.empty() && !IsWineSignature(item.signature) ? item.signature
            : !item.dockKey.empty() ? item.dockKey : std::to_string(item.teamId));
    }

    // The name of the dock's icon number i: the launchers, then the apps.
    std::string IconSpanKey(size_t i, size_t launchers) {
        if (i < launchers) return i == 0 ? std::string("leaf") : "launcher:" + std::to_string(i);
        size_t open = launchers;
        for (const auto& item : fTaskbarWindows)
            if (*item.openStateFlag == true && open++ == i) return AppSpanKey(item);
        return std::string();
    }

    // The room to leave before a part for a separator the user put there (the dock's own two are seen to where they are).
    float SeparatorRoomBefore(const std::string& key) {
        const auto before = fSpanBefore.find(key);
        if (before == fSpanBefore.end() || key == "trash") return 0.0f;
        if (key.compare(0, 4, "app:") == 0 && before->second.compare(0, 4, "app:") != 0) return 0.0f;
        return SeparatorShown("after:" + before->second) ? kSeparatorRoom : 0.0f;
    }

    static float TrashSeparatorRoom() { return SeparatorShown("trash") ? kSeparatorRoom : 0.0f; }
    static float LaunchersSeparatorRoom() { return SeparatorShown("launchers") ? kSeparatorRoom : 0.0f; }

    static bool SeparatorShown(const std::string& key) {
        BAutolock lock(gDockedLock);
        if (key == "launchers" || key == "trash") return gSeparatorsOff.count(key) == 0;
        return gSeparatorsAdded.count(key) != 0;
    }

    // The spaces between the parts as they were just drawn, and the separators the user put into them.
    void FinishDockSeparators(const HaikuRect& plate) {
        std::sort(fDockSpans.begin(), fDockSpans.end(),
            [](const DockSpan& a, const DockSpan& b) { return a.left < b.left; });
        fDockGaps.clear();
        fSpanBefore.clear();
        for (size_t i = 0; i + 1 < fDockSpans.size(); ++i) fSpanBefore[fDockSpans[i + 1].key] = fDockSpans[i].key;
        fDockGapTop = plate.top;
        fDockGapBottom = plate.bottom;
        for (size_t i = 0; i + 1 < fDockSpans.size(); ++i) {
            const DockSpan& before = fDockSpans[i];
            const DockSpan& after = fDockSpans[i + 1];
            DockGap gap = { "after:" + before.key, before.right, after.left };
            if (after.key == "trash") gap.key = "trash";
            else if (after.key.compare(0, 4, "app:") == 0 && before.key.compare(0, 4, "app:") != 0) gap.key = "launchers";
            if (gap.right - gap.left < 2.0f) continue;
            fDockGaps.push_back(gap);
            if (gap.key == "trash" || gap.key == "launchers" || !SeparatorShown(gap.key)) continue;
            const float at = std::floor((gap.left + gap.right) / 2.0f + 0.5f);
            glDisable(GL_TEXTURE_2D);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glLineWidth(2.0f);
            glColor4f(0.15f, 0.15f, 0.15f, fDockAlpha * 0.5f);
            glBegin(GL_LINES);
                glVertex2f(at, SeparatorTop(plate));
                glVertex2f(at, SeparatorBottom(plate));
            glEnd();
            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        }
    }

    void OpenDockMenu(DockMenuArgs* args, float x, float centerY) {
        // where the dock window is on the screen
        float left = 0.0f;
        if (be_app && be_app->Lock()) {
            BWindow* window = DockNativeWindowHandle();
            if (window != nullptr) left = window->Frame().left;
            be_app->Unlock();
        }
        args->x = left + x - 60.0f;
        args->centerY = centerY;

        fTrackerMenuIsActive = true;
        ClosePillPopup();
        thread_id thread = spawn_thread(DockMenuThread, "dock_icon_menu", B_NORMAL_PRIORITY, args);
        if (thread >= B_OK) {
            resume_thread(thread);
        } else {
            fTrackerMenuIsActive = false;
            delete args->request;
            delete args;
        }
    }

    void StartDockedApp(const TaskbarItem& item) {
        // (one click starts it once, however long it takes to show up)
        static std::map<std::string, bigtime_t> started;
        if (started.count(item.dockKey) != 0 && system_time() - started[item.dockKey] < 3000000) return;
        DockedApp app;
        {
            BAutolock lock(gDockedLock);
            for (const auto& docked : gDockedApps)
                if (docked.Key() == item.dockKey) app = docked;
        }
        if (app.path.empty()) return;
        started[item.dockKey] = system_time();
        fEffectAppTeam = item.teamId;
        fEffectAppName = "";
        fEffectAnimationStartTime = SDL_GetTicks();
        LaunchDockedApp(app);
    }

public:
    void ApplyDockRequest(DockRequest* request) {
        if (request == nullptr) return;
        if (!request->iconKey.empty()) {
            SetAppIcon(request->iconKey, request->icon);
            delete request;
            SaveConfiguration();
            SyncDockWithRunningDeskbarApps();
            return;
        }
        if (!request->separator.empty()) {
            {
                BAutolock lock(gDockedLock);
                const std::string key = request->separator;
                std::set<std::string>& set = (key == "launchers" || key == "trash") ? gSeparatorsOff : gSeparatorsAdded;
                if (set.erase(key) == 0) set.insert(key);
            }
            delete request;
            SaveConfiguration();
            return;
        }
        if (request->add) {
            // (the same program docked from another file: that one is used from now on)
            if (!ReplaceDockedProgram(request->app)) AddDockedApp(request->app);
        } else {
            BAutolock lock(gDockedLock);
            for (size_t i = 0; i < gDockedApps.size(); ++i) {
                if (gDockedApps[i].Key() != request->key) continue;
                if (!gDockedApps[i].wineIcon.empty()) unlink(gDockedApps[i].wineIcon.c_str());
                gDockedApps.erase(gDockedApps.begin() + i);
                break;
            }
            // (a running app keeps its entry, as any other)
            for (auto& item : fTaskbarWindows)
                if (item.dockKey == request->key && !item.notRunning) item.dockKey.clear();
        }
        delete request;
        atomic_add(&gDockedChanges, 1);
        SaveConfiguration();
        SyncDockWithRunningDeskbarApps();
    }

    // (loaded anew at the next drawing)
    void ReloadTrashIcon() { fLastTrashCheckTime = 0; fTrashIconKey.clear(); }

    void ReloadLeafIcon() {
        HaikuTexture fresh = LoadLeafTexture();
        if (fresh.id == 0) return;
        if (fHaikuMenuIcon.id != 0) glDeleteTextures(1, &fHaikuMenuIcon.id);
        fHaikuMenuIcon = fresh;
    }
private:

    // The user chose another icon for Tracker (or went back to the default one): its entry in the dock is given the new picture.
public:
    void ReloadTrackerIcon() {
        for (auto& item : fTaskbarWindows) {
            if (item.signature != "application/x-vnd.Be-TRAK") continue;
            app_info info;
            if (be_roster->GetAppInfo(item.signature.c_str(), &info) != B_OK) continue;
            BPath path(&info.ref);
            if (path.InitCheck() != B_OK) continue;
            HaikuTexture fresh = LoadIconFromNode(path.Path(), 128);
            if (fresh.id == 0) continue;
            if (item.icon.id != 0) glDeleteTextures(1, &item.icon.id);
            item.icon = fresh;
        }
    }
private:

    // Helper function that handles real files, directories, and symlink resolution paths
    // Where Wine saves the icon of the program that runs in a team (winewayland's systray_haiku.c); empty without HOME.
    static std::string SavedWineIconPath(team_id team) {
        BPath path;
        if (find_directory(B_USER_CACHE_DIRECTORY, &path) != B_OK) return std::string();
        char name[64];
        snprintf(name, sizeof(name), "wine-icons/%d.wicn", (int)team);
        if (path.Append(name) != B_OK) return std::string();
        return path.Path();
    }

    // The picture Wine saved for a team, copied to the settings for a docked program: the team's file goes with it.
    static bool KeepWineIcon(team_id team, DockedApp& app) {
        const std::string saved = SavedWineIconPath(team);
        BPath settings;
        if (saved.empty() || find_directory(B_USER_SETTINGS_DIRECTORY, &settings) != B_OK) return false;
        std::ifstream in(saved.c_str(), std::ios::binary);
        if (!in) return false;
        char name[64];
        snprintf(name, sizeof(name), "hdesktop_docked_%08x.wicn", static_cast<unsigned>(std::hash<std::string>()(app.Key())));
        settings.Append(name);
        std::ofstream out(settings.Path(), std::ios::binary | std::ios::trunc);
        out << in.rdbuf();
        out.close();
        if (!out) return false;
        app.wineIcon = settings.Path();
        return true;
    }

    // "WICN", width, height (int32), then the pixels (B_RGBA32, not premultiplied).
    HaikuTexture LoadSavedWineIcon(const std::string& file) {
        HaikuTexture texture;
        FILE* in = fopen(file.c_str(), "rb");
        if (in == nullptr) return texture;
        char magic[4];
        int32 size[2] = { 0, 0 };
        std::vector<uint32> pixels;
        if (fread(magic, 1, 4, in) == 4 && memcmp(magic, "WICN", 4) == 0 && fread(size, 4, 2, in) == 2
            && size[0] > 0 && size[1] > 0 && size[0] <= 512 && size[1] <= 512) {
            pixels.resize((size_t)size[0] * size[1]);
            if (fread(pixels.data(), 4, pixels.size(), in) != pixels.size()) pixels.clear();
        }
        fclose(in);
        if (pixels.empty() || IsStockWineIcon(size[0], size[1], pixels.data())) return texture;   // Wine's stock icon: the caller uses the program's own
        BleedIconEdges(pixels, size[0], size[1]);
        texture.width = size[0];
        texture.height = size[1];
        glGenTextures(1, &texture.id);
        glBindTexture(GL_TEXTURE_2D, texture.id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size[0], size[1], 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels.data());
        glBindTexture(GL_TEXTURE_2D, 0);
        return texture;
    }

    HaikuTexture LoadIconFromNode(const char* filepath, int targetSize) {
        HaikuTexture texture;

        // 1. Instantiate a file entry handle to check for symlinks
        BEntry entry(filepath, true); // Setting the second argument to true forces auto-traversal!

        // Safety check: If a link is completely broken, fall back to a raw un-traversed path
        if (entry.InitCheck() != B_OK || !entry.Exists()) {
            entry.SetTo(filepath, false);
        }

        // Fetch the absolute resolved path of the target item
        BPath resolvedPath;
        entry.GetPath(&resolvedPath);
        if (resolvedPath.Path() == nullptr) return texture;    // (the path's folder is not there)

        // Tracker, when the user chose an icon for it
        {
            const char* leaf = std::strrchr(resolvedPath.Path(), '/');
            if (leaf != nullptr && std::strcmp(leaf + 1, "Tracker") == 0) {
                HaikuTexture custom = LoadChosenIconTexture(kDockIconTracker, targetSize);
                if (custom.id == 0) custom = LoadCustomTrackerTexture(targetSize);
                if (custom.id != 0) return custom;
            }
        }

        // 2. Open the true resolved node target
        BNode node(resolvedPath.Path());
        BNodeInfo nodeInfo(&node);

        if (node.InitCheck() != B_OK || nodeInfo.InitCheck() != B_OK) return texture;

        BRect bounds(0, 0, targetSize - 1, targetSize - 1);
        BBitmap* haikuBitmap = new BBitmap(bounds, B_RGBA32);

        // Pull the icon information from the true target node
        if (DrawThemedKindIcon(resolvedPath.Path(), haikuBitmap)
            || nodeInfo.GetTrackerIcon(haikuBitmap, icon_size(targetSize)) == B_OK) {
            texture.width = targetSize;
            texture.height = targetSize;

            glGenTextures(1, &texture.id);
            glBindTexture(GL_TEXTURE_2D, texture.id);

            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
            // Support Haiku Standard Mesa as well as x512's nebula driver with this update.
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, targetSize, targetSize, 0, GL_BGRA, GL_UNSIGNED_BYTE, haikuBitmap->Bits());
        }

        delete haikuBitmap;
        return texture;
    }


    int fWidth, fHeight;
    float fBgColorR, fBgColorG, fBgColorB;
    GLuint fMirrorTexture = 0;
    GLuint fBackdropTexture = 0;          // the wallpaper's picture for the panel, and which one it is
    int32 fBackdropSerial = 0;
    rgb_color fBackdropMean = {0, 0, 0, 255};
    HaikuRect fDeskbarBounds;

    // Vector list array tracking real system files dynamically
    std::vector<DesktopIconItem> fDesktopItems;

    int fMouseX;
    int fMouseY;

    BackdropSample fClockBackdrop;   // what is behind the clock (see BackdropWantsLightText())
    BackdropSample fDateBackdrop;    // and behind the date that shows over it
    bool           fDockCovered = false;
    bigtime_t      fDockCoverCheckUs = 0;

    HaikuTexture fClockTexture;
    int          fClockWidth = 0;
    int          fClockHeight = 0;
    float        fClockSharpness = 0.0f;   // the pixels of its picture for each of that size
    std::string  fLastClockTimeString = "";

    HaikuTexture fWallpaperTexture;
    int32        fWallpaperMode = kWallpaperScaledToFit;
    BPoint       fWallpaperOffset = BPoint(0.0f, 0.0f);
    HaikuTexture fOldWallpaperTexture;   // the picture a wallpaper fade starts from (id 0: no fade)
    struct CachedWallpaper { std::string path; time_t changed; HaikuTexture texture; uint64 used; };
    std::vector<CachedWallpaper> fWallpaperCache;   // owns the textures of the two above
    uint64 fWallpaperUses = 0;
    bool fPreloadWallpapers = true;
    int32        fOldWallpaperMode = kWallpaperScaledToFit;
    BPoint       fOldWallpaperOffset = BPoint(0.0f, 0.0f);
    bool         fWallpaperFading = false;
    bigtime_t    fWallpaperFadeStartUs = 0;
    bool         fWallpaperWaiting = false;
    BString      fWallpaperLoadedPath;     // the file of the picture the dock shows now
    Uint32       fWallpaperWaitDeadline = 0;
    bool         fHavePendingFade = false;
    bigtime_t    fPendingFadeStart = 0;
    int32        fPendingFadeMs = 0;
    int32        fPendingFadeEffect = 0;
    int32        fWallpaperFadeMs = 1;
    int32        fWallpaperEffect = 0;   // 0 fade, 1 wipe, 2 slide, 3 circle reveal (as SnakeTracker's wallpaper settings)
    bool         fHasStencil = false;
    HaikuTexture fHaikuMenuIcon;
    HaikuTexture fHaikuTrashIcon;
    std::string fTrashIconKey;      // see ChosenTrashIconKey()

    bool      fShowMainMenu = false;
    HaikuRect fMainMenuBounds = { 0.0f, 0.0f, 0.0f, 0.0f };

    // Tracking parameters for mouse interaction
    uint32 fLastClickTime = 0;
    int fLastClickedIndex = -1;

    float fScrollOffset = 0.0f;
    float fMaxScrollOffset = 0.0f;

    // CPU Global Graph Pulse Metrics (Ring Buffer tracking the last 40 seconds)
    float fCpuHistory[40] = { 0.0f };
    int   fCpuHistoryIndex = 0;
    uint32 fLastCpuPulseTime = 0;

    // Tracking the previous raw CPU ticks to compute accurate differential delta load
    bigtime_t fPrevActiveTicks = 0;
    bigtime_t fPrevTotalTicks = 0;

    HaikuTexture fCpuTooltipTex;
    int          fCpuTooltipW = 0, fCpuTooltipH = 0;
    std::string  fLastCpuTooltipStr = "";

	bool  fIsResizing = false;
    float fResizeStartX = 0.0f;
    float fResizeStartY = 0.0f;
    float fResizeStartWidth = 0.0f;
    float fResizeStartHeight = 0.0f;

    std::vector<TaskbarItem> fTaskbarWindows;
    struct DockSpan { std::string key; float left, right; };           // a part of the dock, as last drawn
    struct DockGap { std::string key; float left, right; };            // the space after it, and its separator's name
    std::vector<DockSpan> fDockSpans;
    std::vector<DockGap> fDockGaps;
    std::map<std::string, std::string> fSpanBefore;   // each part's neighbour on the left, as last drawn
    float fDockGapTop = 0.0f, fDockGapBottom = 0.0f;
    struct AppCpuLevel { float target = 0.0f, shown = 0.0f; };
    std::map<std::string, AppCpuLevel> fAppCpu;        // by the dock entry's team
    std::map<team_id, bigtime_t> fAppCpuTeamTime;      // each team's processor time when last asked
    bigtime_t fAppCpuSampled = 0;
    HaikuRect fTrashRect;

    uint32 fLastTrashCheckTime;
    float fTrashTooltipAlpha = 0.0f;

    unsigned int fTrashTooltipTexId = 0;
    int          fTrashTooltipW = 0;
    int          fTrashTooltipH = 0;
    bool         fTrashTextGenerated = false;

    float fCurrentVolumeLevel = 0.5f;
	uint32 fLastVolumeCheckTime = 0;
	bool fIsDraggingVolumeSlider = false;
	float fCachedVolLeft = 0.0f;
	float fCachedVolTop = 0.0f;
	float fCachedVolWidth = 0.0f;
	float fCachedVolHeight = 0.0f;
	float fPreMuteVolumeLevel = 0.5f;
	uint32 fLastTrackerMenuCloseTime;
	uint32 fLastHoverListRefreshTime;
	team_id fLastForegroundTeam = -1; // last app in front other than hDesktop -- see SyncDockWithRunningDeskbarApps()
	bool fTrackerMenuIsActive = false;

//@private

public:
    float fLastCalculatedWidth = 0.0f;
    bool fCpuMenuIsActive;
    bool fCursorIsInsideHitbox = false;
    bool fLeafMenuIsActive = false;
    // Any menu open (stock or pill): the dock then opens no hover popup, and closes the ones that are open.
    bool MenuPopupOpen() const { return fTrackerMenuIsActive || fLeafMenuIsActive || fCpuMenuIsActive || PillPopupOpen(); }

    // The icons as last drawn, each with its name: the places a bird of the animated wallpaper may sit on.
    void IconPlaces(std::vector<std::pair<std::string, BRect>>& places) const {
        for (const DockSpan& span : fDockSpans) {
            if (span.key == "tray" || span.key == "clock" || span.key == "eyes" || span.key == "volume"
                    || span.key == "cpu" || span.key == "workspaces" || span.key.empty())
                continue;
            places.push_back({ span.key, BRect(span.left, fTrashRect.top, span.right, fTrashRect.bottom) });
        }
    }
	uint32 fLastLeafMenuCloseTime = 0;
};


// Birds of SnakeTracker's animated wallpaper rest on the dock's icons. The Desktop that draws them is below the dock's
// window, so it asks where the icons are ('hdBq', answered with their places) and sends the pictures of the birds that
// are at the dock ('hdBd'), which are drawn over the dock here. The messages arrive on the application's thread; the main
// loop leaves the icons' places for them, and draws.
struct VisitingBird {
    BRect frame;                      // on the screen
    int width, height, row;
    std::vector<uint8> pixels;        // BGRA
    bool operator==(const VisitingBird& other) const {
        return frame == other.frame && width == other.width && height == other.height && pixels == other.pixels;
    }
};
static BLocker gBirdLock("visiting birds");
static std::vector<VisitingBird> gBirds;
static bool gBirdsChanged = false;
static bigtime_t gBirdsHeard = 0;
static std::vector<std::pair<std::string, BRect>> gBirdIcons;     // where a bird may sit now (screen places)
static BRect gBirdDockWindow;

static filter_result VisitingBirdsFilter(BMessage* message, BHandler**, BMessageFilter*) {
    BAutolock lock(gBirdLock);
    if (message->what == 'hdBq') {
        BMessage reply('hdBa');
        for (const auto& icon : gBirdIcons) {
            reply.AddRect("icon", icon.second);
            reply.AddString("key", icon.first.c_str());
        }
        reply.AddRect("window", gBirdDockWindow);
        message->SendReply(&reply);
        return B_SKIP_MESSAGE;
    }
    std::vector<VisitingBird> birds;
    VisitingBird bird;
    int32 width, height, row;
    const void* data;
    ssize_t size;
    for (int32 i = 0; i < 8 && message->FindRect("frame", i, &bird.frame) == B_OK
            && message->FindInt32("width", i, &width) == B_OK && message->FindInt32("height", i, &height) == B_OK
            && message->FindInt32("row", i, &row) == B_OK
            && message->FindData("pixels", B_RAW_TYPE, i, &data, &size) == B_OK; ++i) {
        if (width < 1 || height < 1 || width > 1024 || height > 1024 || row < width * 4 || row % 4 != 0
                || size < static_cast<ssize_t>(row) * height)
            continue;
        bird.width = width;
        bird.height = height;
        bird.row = row;
        bird.pixels.assign(static_cast<const uint8*>(data), static_cast<const uint8*>(data) + static_cast<size_t>(row) * height);
        birds.push_back(bird);
    }
    gBirdsHeard = system_time();
    if (!(birds == gBirds)) {      // (a bird sitting still is not drawn again and again)
        gBirds.swap(birds);
        gBirdsChanged = true;
    }
    return B_SKIP_MESSAGE;
}

// Whether the dock is to be drawn again for them; they go when nothing has been heard for a second.
static bool VisitingBirdsChanged() {
    BAutolock lock(gBirdLock);
    if (!gBirds.empty() && system_time() - gBirdsHeard > 1000000) {
        gBirds.clear();
        gBirdsChanged = true;
    }
    const bool changed = gBirdsChanged;
    gBirdsChanged = false;
    return changed;
}

// Over everything the dock has drawn (its drawing coordinates are the screen's).
static void DrawVisitingBirds() {
    BAutolock lock(gBirdLock);
    if (gBirds.empty()) return;
    static GLuint texture = 0;
    if (texture == 0) glGenTextures(1, &texture);
    glPushAttrib(GL_ENABLE_BIT | GL_CURRENT_BIT | GL_COLOR_BUFFER_BIT | GL_TEXTURE_BIT);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    for (const VisitingBird& bird : gBirds) {
        glPixelStorei(GL_UNPACK_ROW_LENGTH, bird.row / 4);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, bird.width, bird.height, 0, GL_BGRA, GL_UNSIGNED_BYTE, bird.pixels.data());
        const float left = bird.frame.left, top = bird.frame.top;
        const float right = left + bird.width, bottom = top + bird.height;
        glBegin(GL_QUADS);
            glTexCoord2f(0.0f, 0.0f); glVertex2f(left, top);
            glTexCoord2f(1.0f, 0.0f); glVertex2f(right, top);
            glTexCoord2f(1.0f, 1.0f); glVertex2f(right, bottom);
            glTexCoord2f(0.0f, 1.0f); glVertex2f(left, bottom);
        glEnd();
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    glPopMatrix();
    glPopClientAttrib();
    glPopAttrib();
}

// SnakeTracker's message 'SnkF' (its change of the desktop picture begins): handed to the main loop as an SDL event.
static bigtime_t gTrackerFadeStart = 0;
static int32 gTrackerFadeMs = 0;
static int32 gTrackerFadeEffect = 0;

static filter_result TrackerFadeFilter(BMessage* message, BHandler**, BMessageFilter*) {
    if (message->what == IconThemes::kChanged) {
        // an icon theme was applied (here or in SnakeTracker): the dock's Trash is loaded anew
        SDL_Event trashEvent;
        SDL_zero(trashEvent);
        trashEvent.type = SDL_EVENT_WALLPAPER_CHANGED;
        trashEvent.user.code = 8;
        SDL_PushEvent(&trashEvent);
        // (and Tracker's, which a theme may bring)
        SDL_Event trackerEvent = trashEvent;
        trackerEvent.user.code = 4;
        SDL_PushEvent(&trackerEvent);
        gConfigViewMessenger.SendMessage('ictr');
        // The Tracker icon's menu is made by libtracker in this program, which keeps the icons it has drawn: SnakeTracker's
        // library lets them go when asked (found at run time: Haiku's own library has no such call)
        void (*forgetDrawnIcons)() = reinterpret_cast<void (*)()>(dlsym(RTLD_DEFAULT, "snake_forget_drawn_icons"));
        if (forgetDrawnIcons != nullptr) forgetDrawnIcons();
        return B_SKIP_MESSAGE;
    }
    if (message->what == 'SnkI') {
        // SnakeTracker Settings: Tracker has another icon now (told to the main loop, which owns the textures)
        SDL_Event iconEvent;
        SDL_zero(iconEvent);
        iconEvent.type = SDL_EVENT_WALLPAPER_CHANGED;
        iconEvent.user.code = 4;
        SDL_PushEvent(&iconEvent);
        return B_SKIP_MESSAGE;
    }
    if (message->what != 'SnkF')
        return B_DISPATCH_MESSAGE;
    int64 start = 0;
    int32 ms = 0, effect = 0;
    if (message->FindInt64("start", &start) == B_OK && message->FindInt32("ms", &ms) == B_OK) {
        message->FindInt32("effect", &effect);
        gTrackerFadeStart = start;
        gTrackerFadeMs = ms;
        gTrackerFadeEffect = effect;
        SDL_Event userEvent;
        SDL_zero(userEvent);
        userEvent.type = SDL_EVENT_WALLPAPER_CHANGED;
        userEvent.user.code = 2;
        SDL_PushEvent(&userEvent);
    }
    return B_SKIP_MESSAGE;
}

class WallpaperWatcher : public BHandler {
private:
    node_ref fDesktopNodeRef;

public:
    WallpaperWatcher() : BHandler("WallpaperWatcher") {
        BPath desktopPath;
        if (find_directory(B_DESKTOP_DIRECTORY, &desktopPath) == B_OK) {
            BNode desktopNode(desktopPath.Path());
            if (desktopNode.InitCheck() == B_OK) {
                // Get the unique node reference identifiers
                desktopNode.GetNodeRef(&fDesktopNodeRef);

                // Start watching for any attribute changes on the desktop directory node
                if (be_app && be_app->Lock()) {
                    be_app->AddHandler(this);
                    watch_node(&fDesktopNodeRef, B_WATCH_ATTR, this);
                    be_app->Unlock();
                }
            }
        }
    }

    virtual ~WallpaperWatcher() {
        // Safely unregister monitoring on deletion
        stop_watching(this);
        if (be_app && be_app->Lock()) {
            be_app->RemoveHandler(this);
            be_app->Unlock();
        }
    }

    virtual void MessageReceived(BMessage* message) {
        if (message->what == B_NODE_MONITOR) {
            int32 opcode;
            if (message->FindInt32("opcode", &opcode) == B_OK && opcode == B_ATTR_CHANGED) {
                const char* attrName;
                if (message->FindString("attr", &attrName) == B_OK && strcmp(attrName, "be:bgndimginfo") == 0) {
                    // Trigger a thread-safe custom event directly into the SDL processing stream
                    SDL_Event userEvent;
                    SDL_zero(userEvent);
                    userEvent.type = SDL_EVENT_WALLPAPER_CHANGED;
                    userEvent.user.code = 1;   // the wallpaper itself changed (SnakeTracker may fade to it)
                    SDL_PushEvent(&userEvent);
                }
            }
        } else {
            BHandler::MessageReceived(message);
        }
    }
};



void SaveConfiguration() {
    BPath path;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK) {
        path.Append("hdesktop_settings");
        BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
        if (file.InitCheck() == B_OK) {
            BMessage settingsMsg;
            settingsMsg.AddBool("auto_hide", autoHideEnabled);
            settingsMsg.AddBool("system_tray", showSystemTray);
            settingsMsg.AddBool("auto_raise", dockAlwaysOnTop);
            settingsMsg.AddBool("maximize_to_dock", gKeepMaximizedClear);
            ShellSaveThemes(settingsMsg);   // (shell/shell_settings.h: the theme, what each has, the favourites, the docked programs)
            settingsMsg.AddBool("text_overlays", fShowTitleOverlaysHaiku);
            settingsMsg.AddBool("text_overlays_sdl", fShowTitleOverlaysSDL);
            settingsMsg.AddBool("window_thumbnails", fShowWindowThumbnails);
            settingsMsg.AddBool("advanced_options", fShowAdvancedOptions);
            settingsMsg.AddInt32("thumbnail_fps", fThumbnailCaptureFps);
            settingsMsg.AddInt32("thumbnail_size", fThumbnailSize);
            settingsMsg.AddInt32("thumbnail_mode", gThumbnailMode);
            settingsMsg.AddBool("workspace_switcher", fShowWorkspaceSwitcher);
            settingsMsg.AddInt32("nav_accent", (static_cast<int32>(gNavAccent.red) << 16) |
                (static_cast<int32>(gNavAccent.green) << 8) | static_cast<int32>(gNavAccent.blue));
            settingsMsg.AddBool("nav_rounded_edges", gNavRoundedEdges);
            settingsMsg.AddBool("nav_use_system_colors", gNavUseSystemColors);
            settingsMsg.AddBool("nav_follow_wallpaper", gNavFollowWallpaper);
            settingsMsg.AddBool("dock_follow_wallpaper", gDockFollowWallpaper);
            settingsMsg.AddInt32("dock_shelf", gDockShelf);
            if (gHaveWallpaperAccent)
                settingsMsg.AddInt32("nav_wallpaper_accent", (static_cast<int32>(gWallpaperAccent.red) << 16) |
                    (static_cast<int32>(gWallpaperAccent.green) << 8) | static_cast<int32>(gWallpaperAccent.blue));
            settingsMsg.AddBool("drawer_use_system_colors", gDrawerUseSystemColors);
            settingsMsg.AddBool("drawer_color_auto", gDrawerColorAuto);
            settingsMsg.AddBool("drawer_follow_wallpaper", gDrawerFollowWallpaper);
            settingsMsg.AddInt32("drawer_color", (static_cast<int32>(gDrawerColor.red) << 16) |
                (static_cast<int32>(gDrawerColor.green) << 8) | static_cast<int32>(gDrawerColor.blue));
            settingsMsg.AddInt32("drawer_transparency", gDrawerTransparency);
            settingsMsg.AddBool("show_clock", fShowClock);
            settingsMsg.AddInt32("clock_style", gClockStyle);
            settingsMsg.AddBool("app_cpu_overlays", fShowAppCpu);
            settingsMsg.AddInt32("volume_style", gVolumeStyle);
            {
                BAutolock lock(gDockedLock);
                for (const auto& key : gSeparatorsOff) settingsMsg.AddString("separator_off", key.c_str());
                for (const auto& key : gSeparatorsAdded) settingsMsg.AddString("separator_on", key.c_str());
            }
            settingsMsg.AddBool("show_volume", fShowVolume);
            settingsMsg.AddBool("show_cpu_graph", fShowCpuGraph);
            settingsMsg.AddInt32("cpu_monitor_style", gCpuMonitorStyle);
            settingsMsg.AddInt32("workspace_style", gWorkspaceStyle);
            settingsMsg.AddBool("show_eyeballs", fShowEyeballs);
            settingsMsg.AddInt32("eyeballs_place", gEyeballsPlace);
            settingsMsg.AddBool("eyeballs_over_deskbar", gEyeballsOverOther);
            settingsMsg.AddInt32("dock_location", gDockLocation);

			settingsMsg.AddFloat(kSettingsIconSizeKey, fIconSizeSetting);
            settingsMsg.AddFloat(kSettingsIconZoomKey, fIconZoom);
            settingsMsg.AddInt32("tray_icon_percent", gTrayIconPercent);
            settingsMsg.AddFloat(kSettingsAlphaKey, fDockAlpha);
            settingsMsg.AddInt32(kSettingsSpinDurationKey, static_cast<int32>(fSpinDurationMs));

            // Open effects
            settingsMsg.AddBool("effect_bounce", fEffectBounceEnabled);
            settingsMsg.AddBool("effect_spin", fEffectSpinEnabled);
            settingsMsg.AddBool("effect_illusion", fEffectIllusionEnabled);
            settingsMsg.AddBool("effect_wobble", fEffectWobbleEnabled);
            settingsMsg.AddBool("effect_explode", fEffectExplodeEnabled);
            settingsMsg.AddBool("effect_melt", fEffectMeltEnabled);
            settingsMsg.AddBool("effect_tornado", fEffectTornadoEnabled);
            settingsMsg.AddBool("effect_bubbles", fEffectBubblesEnabled);

            // Close effects
            settingsMsg.AddBool("effect_close_bounce", fEffectCloseBounceEnabled);
            settingsMsg.AddBool("effect_close_spin", fEffectCloseSpinEnabled);
            settingsMsg.AddBool("effect_close_illusion", fEffectCloseIllusionEnabled);
            settingsMsg.AddBool("effect_close_wobble", fEffectCloseWobbleEnabled);
            settingsMsg.AddBool("effect_close_explode", fEffectCloseExplodeEnabled);
            settingsMsg.AddBool("effect_close_melt", fEffectCloseMeltEnabled);
            settingsMsg.AddBool("effect_close_tornado", fEffectCloseTornadoEnabled);
            settingsMsg.AddBool("effect_close_bubbles", fEffectCloseBubblesEnabled);


            ssize_t size = settingsMsg.FlattenedSize();
            char* buffer = new(std::nothrow) char[size];
            if (buffer != nullptr) {
                if (settingsMsg.Flatten(buffer, size) == B_OK) {
                    file.Write(buffer, size);
                }
                delete[] buffer;
            }
        }
    }
}

void LoadConfiguration() {
    BPath path;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK) {
        path.Append("hdesktop_settings");
        BFile file(path.Path(), B_READ_ONLY);
        if (file.InitCheck() == B_OK) {
            BMessage settingsMsg;
            if (settingsMsg.Unflatten(&file) == B_OK) {
                bool valBool;
                float valFloat;
				int32 valInt32;

                if (settingsMsg.FindBool("auto_hide", &valBool) == B_OK) autoHideEnabled = valBool;
                if (settingsMsg.FindBool("system_tray", &valBool) == B_OK) showSystemTray = valBool;
                if (settingsMsg.FindBool("auto_raise", &valBool) == B_OK) dockAlwaysOnTop = valBool;
                if (settingsMsg.FindBool("maximize_to_dock", &valBool) == B_OK) gKeepMaximizedClear = valBool;
                ShellLoadThemes(settingsMsg);
                if (settingsMsg.FindBool("text_overlays", &valBool) == B_OK) fShowTitleOverlaysHaiku = valBool;
                fShowTitleOverlaysSDL = false; // SDL (label) mode retired; ignore any saved value
                if (settingsMsg.FindBool("window_thumbnails", &valBool) == B_OK) fShowWindowThumbnails = valBool;
                if (settingsMsg.FindBool("advanced_options", &valBool) == B_OK) fShowAdvancedOptions = valBool;
                if (settingsMsg.FindInt32("thumbnail_fps", &valInt32) == B_OK) fThumbnailCaptureFps = valInt32;
                if (settingsMsg.FindInt32("thumbnail_mode", &valInt32) == B_OK) gThumbnailMode = std::max<int32>(0, std::min<int32>(2, valInt32));
                if (settingsMsg.FindInt32("thumbnail_size", &valInt32) == B_OK) {
                    fThumbnailSize = std::max<int32>(120, std::min<int32>(360, valInt32));
                }
                if (settingsMsg.FindBool("workspace_switcher", &valBool) == B_OK) fShowWorkspaceSwitcher = valBool;
                if (settingsMsg.FindInt32("nav_accent", &valInt32) == B_OK) {
                    gNavAccent = rgb_color{static_cast<uint8>((valInt32 >> 16) & 0xFF),
                        static_cast<uint8>((valInt32 >> 8) & 0xFF), static_cast<uint8>(valInt32 & 0xFF), 255};
                }
                if (settingsMsg.FindBool("nav_rounded_edges", &valBool) == B_OK) gNavRoundedEdges = valBool;
                if (settingsMsg.FindBool("nav_use_system_colors", &valBool) == B_OK) gNavUseSystemColors = valBool;
                if (settingsMsg.FindBool("nav_follow_wallpaper", &valBool) == B_OK) gNavFollowWallpaper = valBool;
                else gNavFollowWallpaper = !gNavUseSystemColors;     // (new: on, unless Haiku's own colours are chosen)
                if (settingsMsg.FindBool("dock_follow_wallpaper", &valBool) == B_OK) gDockFollowWallpaper = valBool;
                int32 shelf;
                if (settingsMsg.FindInt32("dock_shelf", &shelf) == B_OK)
                    gDockShelf = shelf == kShelfHorizontal ? kShelfHorizontal : kShelfVertical;
                int32 wallpaperColor;
                if (settingsMsg.FindInt32("nav_wallpaper_accent", &wallpaperColor) == B_OK) {
                    gWallpaperAccent = rgb_color{static_cast<uint8>((wallpaperColor >> 16) & 0xFF),
                        static_cast<uint8>((wallpaperColor >> 8) & 0xFF), static_cast<uint8>(wallpaperColor & 0xFF), 255};
                    gHaveWallpaperAccent = true;
                }
                if (settingsMsg.FindBool("drawer_use_system_colors", &valBool) == B_OK) gDrawerUseSystemColors = valBool;
                if (settingsMsg.FindBool("drawer_color_auto", &valBool) == B_OK) gDrawerColorAuto = valBool;
                if (settingsMsg.FindBool("drawer_follow_wallpaper", &valBool) == B_OK) gDrawerFollowWallpaper = valBool;
                else gDrawerFollowWallpaper = gDrawerColorAuto && !gDrawerUseSystemColors;   // (settings from before: keep a colour chosen)
                if (settingsMsg.FindInt32("drawer_color", &valInt32) == B_OK) {
                    gDrawerColor = rgb_color{static_cast<uint8>((valInt32 >> 16) & 0xFF),
                        static_cast<uint8>((valInt32 >> 8) & 0xFF), static_cast<uint8>(valInt32 & 0xFF), 255};
                }
                if (settingsMsg.FindInt32("drawer_transparency", &valInt32) == B_OK)
                    gDrawerTransparency = std::min(80, std::max(0, static_cast<int>(valInt32)));
                if (settingsMsg.FindBool("show_clock", &valBool) == B_OK) fShowClock = valBool;
                if (settingsMsg.FindInt32("clock_style", &valInt32) == B_OK)
                    gClockStyle = (valInt32 == kClockStyleDeskbar) ? kClockStyleDeskbar : kClockStyleOwn;
                if (settingsMsg.FindBool("app_cpu_overlays", &valBool) == B_OK) fShowAppCpu = valBool;
                if (settingsMsg.FindInt32("volume_style", &valInt32) == B_OK)
                    gVolumeStyle = (valInt32 == kVolumeStyleSystem) ? kVolumeStyleSystem : kVolumeStyleOwn;
                {
                    BAutolock lock(gDockedLock);
                    const char* key = nullptr;
                    gSeparatorsOff.clear();
                    gSeparatorsAdded.clear();
                    for (int32 k = 0; settingsMsg.FindString("separator_off", k, &key) == B_OK; ++k) gSeparatorsOff.insert(key);
                    for (int32 k = 0; settingsMsg.FindString("separator_on", k, &key) == B_OK; ++k) gSeparatorsAdded.insert(key);
                }
                if (settingsMsg.FindBool("show_volume", &valBool) == B_OK) fShowVolume = valBool;
                if (settingsMsg.FindBool("show_cpu_graph", &valBool) == B_OK) fShowCpuGraph = valBool;
                if (settingsMsg.FindInt32("workspace_style", &valInt32) == B_OK)
                    gWorkspaceStyle = (valInt32 == kWorkspaceStyleSystem) ? kWorkspaceStyleSystem : kWorkspaceStyleOwn;
                // (saved settings without the choice are from before it: they had ProcessController)
                if (settingsMsg.FindInt32("cpu_monitor_style", &valInt32) != B_OK) gCpuMonitorStyle = kCpuMonitorProcessController;
                else gCpuMonitorStyle = (valInt32 == kCpuMonitorProcessController) ? kCpuMonitorProcessController : kCpuMonitorGraph;
                if (settingsMsg.FindBool("show_eyeballs", &valBool) == B_OK) fShowEyeballs = valBool;
                if (settingsMsg.FindInt32("eyeballs_place", &valInt32) == B_OK)
                    gEyeballsPlace = (valInt32 == kEyeballsBesideClock) ? kEyeballsBesideClock : kEyeballsInTray;
                if (settingsMsg.FindBool("eyeballs_over_deskbar", &valBool) == B_OK) gEyeballsOverOther = valBool;
                if (settingsMsg.FindInt32("dock_location", &valInt32) == B_OK) {
                    gDockLocation = (valInt32 == kDockLocationTop) ? kDockLocationTop : kDockLocationBottom;
                }

                if (settingsMsg.FindFloat(kSettingsIconSizeKey, &valFloat) == B_OK) fBaseIconSize = fIconSizeSetting = valFloat;
                if (settingsMsg.FindInt32("tray_icon_percent", &valInt32) == B_OK)
                    gTrayIconPercent = std::max(kTrayIconPercentMin, std::min(kTrayIconPercentMax, valInt32));
                if (settingsMsg.FindFloat(kSettingsIconZoomKey, &valFloat) == B_OK) {
                    fIconZoom = std::max(1.0f, std::min(2.5f, valFloat));
                }
                if (settingsMsg.FindFloat(kSettingsAlphaKey, &valFloat) == B_OK) fDockAlpha = valFloat;
                if (settingsMsg.FindInt32(kSettingsSpinDurationKey, &valInt32) == B_OK) fSpinDurationMs = static_cast<uint32>(valInt32);

                // Open effects
                if (settingsMsg.FindBool("effect_bounce", &valBool) == B_OK) fEffectBounceEnabled = valBool;
                if (settingsMsg.FindBool("effect_spin", &valBool) == B_OK) fEffectSpinEnabled = valBool;
                if (settingsMsg.FindBool("effect_illusion", &valBool) == B_OK) fEffectIllusionEnabled = valBool;
                if (settingsMsg.FindBool("effect_wobble", &valBool) == B_OK) fEffectWobbleEnabled = valBool;
                if (settingsMsg.FindBool("effect_explode", &valBool) == B_OK) fEffectExplodeEnabled = valBool;
                if (settingsMsg.FindBool("effect_melt", &valBool) == B_OK) fEffectMeltEnabled = valBool;

                // Close effects
                if (settingsMsg.FindBool("effect_close_bounce", &valBool) == B_OK) fEffectCloseBounceEnabled = valBool;
                if (settingsMsg.FindBool("effect_close_spin", &valBool) == B_OK) fEffectCloseSpinEnabled = valBool;
                if (settingsMsg.FindBool("effect_close_illusion", &valBool) == B_OK) fEffectCloseIllusionEnabled = valBool;
                if (settingsMsg.FindBool("effect_close_wobble", &valBool) == B_OK) fEffectCloseWobbleEnabled = valBool;
                if (settingsMsg.FindBool("effect_close_explode", &valBool) == B_OK) fEffectCloseExplodeEnabled = valBool;
                // (saved settings without it are from before there was Melt: nothing is added to what was chosen then)
                fEffectCloseMeltEnabled = settingsMsg.FindBool("effect_close_melt", &valBool) == B_OK && valBool;
                if (settingsMsg.FindBool("effect_tornado", &valBool) == B_OK) fEffectTornadoEnabled = valBool;
                if (settingsMsg.FindBool("effect_bubbles", &valBool) == B_OK) fEffectBubblesEnabled = valBool;
                if (settingsMsg.FindBool("effect_close_tornado", &valBool) == B_OK) fEffectCloseTornadoEnabled = valBool;
                if (settingsMsg.FindBool("effect_close_bubbles", &valBool) == B_OK) fEffectCloseBubblesEnabled = valBool;

            }
        }
    }
}





// =========================================================================
// ASYNC CPU MENU RUNNER
// =========================================================================
static void ShellCpuMenuBegin(BMenu* menu, BPoint where) { HaikuGlDesktopEngine::SnakeMenuTiles::BeginAt(menu, where); }

// A folder's menu in the drawer: Tracker's own navigation menu of what is in it, as on the dock's Tracker icon.
struct DrawerFolderMenu {
    entry_ref folder;
    BPoint where;
    BMessenger drawer;
};

static BLocker gDrawerMenuLock("drawer folder menu");
static BMenu* gDrawerMenu = nullptr;    // the one that is up

static bool CloseDrawerFolderMenuUnlessAt(BPoint screen) {
    BAutolock lock(gDrawerMenuLock);
    if (gDrawerMenu == nullptr) return false;
    // down the open submenus: the pointer in any of them leaves the menu up
    BMenu* deepest = nullptr;
    for (BMenu* menu = gDrawerMenu; menu != nullptr;) {
        BWindow* window = menu->Window();
        if (window == nullptr) break;
        if (window->Frame().Contains(screen)) return false;
        deepest = menu;
        BMenu* next = nullptr;
        for (int32 i = 0; i < menu->CountItems() && next == nullptr; i++) {
            BMenu* sub = menu->SubmenuAt(i);
            if (sub != nullptr && sub->Window() != nullptr) next = sub;
        }
        menu = next;
    }
    if (deepest == nullptr) return false;
    // Esc to the deepest one, which closes the whole of it (a menu has no other way to be closed from outside)
    BMessage escape(B_KEY_DOWN);
    escape.AddString("bytes", "\x1b");
    BMessenger(deepest, deepest->Window()).SendMessage(&escape);
    return true;
}

static int32 DrawerFolderMenuThread(void* cookie) {
    DrawerFolderMenu* args = static_cast<DrawerFolderMenu*>(cookie);
    BMessenger tracker("application/x-vnd.Be-TRAK");

    BPopUpMenu* menu = new BPopUpMenu("", false, false);
    menu->SetRadioMode(false);
    BPrivate::BNavMenu* contents = new BPrivate::BNavMenu("folder", B_REFS_RECEIVED, tracker);
    contents->SetNavDir(&args->folder);
    contents->AttachedToWindow();
    snooze(10000);
    while (contents->CountItems() > 0) {
        BMenuItem* item = contents->RemoveItem(static_cast<int32>(0));
        if (item == nullptr) break;
        menu->AddItem(item);
    }
    if (menu->CountItems() == 0) {
        BMessage* open = new BMessage(B_REFS_RECEIVED);
        open->AddRef("refs", &args->folder);
        menu->AddItem(new BMenuItem("Open", open));
    }

    HaikuGlDesktopEngine::SnakeMenuTiles::Begin(menu, args->where);
    { BAutolock lock(gDrawerMenuLock); gDrawerMenu = menu; }
    BMenuItem* chosen = menu->Go(args->where, false, true);     // (stays up: nothing is held down)
    { BAutolock lock(gDrawerMenuLock); gDrawerMenu = nullptr; }
    if (chosen != nullptr && chosen->Message() != nullptr && chosen->Message()->what == B_REFS_RECEIVED) {
        tracker.SendMessage(chosen->Message());
        args->drawer.SendMessage(B_QUIT_REQUESTED);
    }
#ifdef IS_HAIKU_32BIT
    HaikuGlDesktopEngine::SnakeMenuTiles::RefreshCache(600);
#endif
    delete contents;
    delete menu;
    delete args;
    atomic_set(&gDrawerFolderMenuOpen, 0);
    return B_OK;
}

static void OpenDrawerFolderMenu(const entry_ref& folder, BPoint where, const BMessenger& drawer) {
    if (atomic_test_and_set(&gDrawerFolderMenuOpen, 1, 0) != 0) return;
    DrawerFolderMenu* args = new DrawerFolderMenu{ folder, where, drawer };
    const thread_id thread = spawn_thread(DrawerFolderMenuThread, "drawer folder menu", B_NORMAL_PRIORITY, args);
    if (thread < 0 || resume_thread(thread) != B_OK) {
        delete args;
        atomic_set(&gDrawerFolderMenuOpen, 0);
    }
}
static void ShellCpuMenuLevel(BMenu* menu) { HaikuGlDesktopEngine::SnakeMenuTiles::Level(menu); }
static void ShellCpuMenuDone(void* engine) { if (engine != nullptr) static_cast<HaikuGlDesktopEngine*>(engine)->fCpuMenuIsActive = false; }




// =========================================================================
// AUTOHIDE CONFIGURATION & STATES (STAGE 1)
// =========================================================================
enum AutoHideState {
    STATE_VISIBLE,
    STATE_HIDING,
    STATE_HIDDEN,
    STATE_SHOWING
};



// =========================================================================
// NATIVE ASYNCHRONOUS UPDATE ENGINE (libcurl, ported from HaikuSuperMusicThingy)
// =========================================================================
static size_t WriteCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    ((std::string*)userp)->append((char*)contents, size * nmemb);
    return size * nmemb;
}

// The window that offers to download and install an update is a program of its own. It replaces itself along with the rest
// of the package, so a copy in the cache folder is run.
static bool StartThemeDownload() {
    entry_ref ref;
    if (!FindHelper(HDESKTOP_UPDATE_HELPER_NAME, ref)) return false;
    BPath helper(&ref);
    const char* arguments[] = { helper.Path(), "--themes", nullptr };
    const thread_id thread = load_image(2, arguments, const_cast<const char**>(environ));
    return thread >= 0 && resume_thread(thread) == B_OK;
}

static bool StartUpdateHelper(const char* newVersion, const char* runningVersion) {
    entry_ref ref;
    if (!FindHelper(HDESKTOP_UPDATE_HELPER_NAME, ref)) return false;
    BPath installed(&ref), copy;
    if (find_directory(B_USER_CACHE_DIRECTORY, &copy) != B_OK || copy.Append("hdesktop") != B_OK
        || create_directory(copy.Path(), 0755) != B_OK || copy.Append(HDESKTOP_UPDATE_HELPER_NAME) != B_OK) return false;
    unlink(copy.Path());                 // (one still open keeps its own file)
    {
        BFile from(installed.Path(), B_READ_ONLY);
        BFile to(copy.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
        if (from.InitCheck() != B_OK || to.InitCheck() != B_OK) return false;
        char buffer[16384];
        ssize_t read;
        while ((read = from.Read(buffer, sizeof(buffer))) > 0)
            if (to.Write(buffer, read) != read) return false;
        if (read < 0 || to.SetPermissions(0755) != B_OK) return false;
    }
    const char* arguments[] = { copy.Path(), newVersion, runningVersion, nullptr };
    const thread_id helper = load_image(3, arguments, const_cast<const char**>(environ));
    return helper >= 0 && resume_thread(helper) == B_OK;
}

static int32 BackgroundUpdateChecker(void* data) {
    DebugLog("[hdesktop update] checker thread started, local version = '%s'\n", APP_LOCAL_VERSION);

    // Wait a brief moment after boot to let the dock finish rendering first.
    snooze(5000000);

    const char* targetUrl = "https://raw.githubusercontent.com/ablyssx74/hdesktop/refs/heads/main/VERSION";
    DebugLog("[hdesktop update] fetching '%s'\n", targetUrl);
    DebugLog("[hdesktop update] libcurl version: %s\n", curl_version());

    std::string buffer;
    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        DebugLog("[hdesktop update] curl_easy_init() failed -- aborting\n");
        return B_ERROR;
    }

    curl_easy_setopt(curl, CURLOPT_URL, targetUrl);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "hdesktop/1.0");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode curlResult = curl_easy_perform(curl);
    if (curlResult != CURLE_OK) {
        DebugLog("[hdesktop update] curl_easy_perform() failed: %s\n", curl_easy_strerror(curlResult));
    } else {
        long httpStatus = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpStatus);
        DebugLog("[hdesktop update] curl_easy_perform() OK, HTTP status = %ld, %zu bytes received\n",
            httpStatus, buffer.size());
    }
    curl_easy_cleanup(curl);
    DebugLog("[hdesktop update] curl_easy_cleanup() done\n");

    DebugLog("[hdesktop update] raw response body: '%s'\n", buffer.c_str());

    BString remoteVersionStr = buffer.c_str();
    remoteVersionStr.Trim();
    DebugLog("[hdesktop update] trimmed remote version string: '%s'\n", remoteVersionStr.String());

    if (remoteVersionStr.Length() == 0) {
        DebugLog("[hdesktop update] remote version string is empty -- aborting\n");
        return B_OK;
    }

    // The first number of the form X.Y.Z in a text: "Haiku v1.0.4 (x)", "v1.0.4" and a plain "1.0.4" all work. (The old
    // pattern needed a letter in front of the number, so a version file holding "1.0.4" was read as 0.0.0.)
    auto parseVersion = [](const char* text, int32& major, int32& minor, int32& revision) {
        for (const char* p = text; *p != '\0'; p++) {
            if (*p < '0' || *p > '9') continue;
            int a = 0, b = 0, c = 0;
            if (sscanf(p, "%d.%d.%d", &a, &b, &c) == 3) {
                major = a; minor = b; revision = c;
                return;
            }
            while (p[1] >= '0' && p[1] <= '9') p++;
        }
    };
    int32 curMajor = 0, curMinor = 0, curRevision = 0;
    int32 remMajor = 0, remMinor = 0, remRevision = 0;

    parseVersion(APP_LOCAL_VERSION, curMajor, curMinor, curRevision);

    parseVersion(remoteVersionStr.String(), remMajor, remMinor, remRevision);

    int32 currentFlattened = (curMajor * 1000000) + (curMinor * 1000) + curRevision;
    int32 remoteFlattened  = (remMajor * 1000000) + (remMinor * 1000) + remRevision;

    DebugLog("[hdesktop update] parsed local %d.%d.%d (%d) vs remote %d.%d.%d (%d)\n",
        (int)curMajor, (int)curMinor, (int)curRevision, (int)currentFlattened,
        (int)remMajor, (int)remMinor, (int)remRevision, (int)remoteFlattened);

    if (remoteFlattened > currentFlattened) {
        char newVersion[40], runningVersion[40];
        snprintf(newVersion, sizeof(newVersion), "%d.%d.%d", (int)remMajor, (int)remMinor, (int)remRevision);
        snprintf(runningVersion, sizeof(runningVersion), "%d.%d.%d", (int)curMajor, (int)curMinor, (int)curRevision);
        if (StartUpdateHelper(newVersion, runningVersion)) {
            DebugLog("[hdesktop update] update available -- " HDESKTOP_UPDATE_HELPER_NAME " started\n");
            return B_OK;
        }
        DebugLog("[hdesktop update] update available, no helper -- sending notification\n");

        BNotification updateAlert(B_INFORMATION_NOTIFICATION);
        updateAlert.SetGroup("hDesktop");
        updateAlert.SetTitle("Update Available");

        BString alertContent;
        alertContent << "A newer version of hDesktop is available! (" << remoteVersionStr << ")";
        updateAlert.SetContent(alertContent.String());

        status_t sendResult = updateAlert.Send();
        DebugLog("[hdesktop update] BNotification::Send() returned %s (%d)\n",
            strerror(sendResult), (int)sendResult);
    } else {
        DebugLog("[hdesktop update] already up to date, no notification sent\n");
    }

    DebugLog("[hdesktop update] checker thread finished\n");
    return B_OK;
}

// =========================================================================
// MAIN SDL2 SYSTEM WRAPPER CONTAINER PIPELINE ENTRYPOINT
// =========================================================================
// With SnakeTracker's Snake control look not chosen in Appearance, hDesktop loads it for its own menus (the Tracker icon's menu, the
// CPU graph's menus, the dock's popups), the way SnakeTracker's Tracker and Deskbar do. Nothing is loaded when it is chosen already,
// when SnakeTracker's "Raised Snake look for Tracker and Deskbar" is off, or when the look is not installed. Needs the BApplication.
static void InstallSnakeControlLook()
{
    image_info info;
    int32 cookie = 0;
    while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
        if (strstr(info.name, "SnakeControlLook") != nullptr) {
            DebugLog("[control look] %s is loaded already\n", info.name);
            return;
        }
    }
    BPath settingsPath;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &settingsPath) == B_OK && settingsPath.Append("Tracker/SnakeSettings") == B_OK) {
        FILE* file = fopen(settingsPath.Path(), "r");
        if (file != nullptr) {
            char line[256];
            while (fgets(line, sizeof(line), file) != nullptr) {
                if (strncmp(line, "SnakeLook ", 10) == 0
                        && (strncmp(line + 10, "off", 3) == 0 || strncmp(line + 10, "0", 1) == 0 || strncmp(line + 10, "false", 5) == 0)) {
                    fclose(file);
                    DebugLog("[control look] Snake look is off in SnakeTracker's settings\n");
                    return;
                }
            }
            fclose(file);
        }
    }
    static const directory_which kDirectories[] = { B_USER_NONPACKAGED_ADDONS_DIRECTORY, B_USER_ADDONS_DIRECTORY,
        B_SYSTEM_NONPACKAGED_ADDONS_DIRECTORY, B_SYSTEM_ADDONS_DIRECTORY };
    // (on a 32-bit Haiku hDesktop is a gcc 13 program, for which find_directory gives the secondary architecture's add-ons folders:
    // add-ons/x86/control_look/ is looked in, where SnakeTracker's package has a gcc 13 build; the gcc 2 one of control_look/ cannot
    // be loaded into it)
    static const char* const kLookPath = "control_look/SnakeControlLook";
    for (size_t i = 0; i < sizeof(kDirectories) / sizeof(kDirectories[0]); i++) {
        BPath path;
        if (find_directory(kDirectories[i], &path) != B_OK || path.Append(kLookPath) != B_OK
                || !BEntry(path.Path()).Exists())
            continue;
        image_id image = load_add_on(path.Path());
        DebugLog("[control look] load_add_on(%s) -> %ld\n", path.Path(), (long)image);
        if (image < 0)
            continue;
        BControlLook* (*instantiate)(image_id) = nullptr;
        if (get_image_symbol(image, "instantiate_control_look", B_SYMBOL_TYPE_TEXT, (void**)&instantiate) == B_OK
                && instantiate != nullptr) {
            BControlLook* look = instantiate(image);
            DebugLog("[control look] instantiate_control_look -> %p\n", (void*)look);
            if (look != nullptr) {
                be_control_look = look;
                return;
            }
        }
        unload_add_on(image);
    }
}

// The popups over the dock, closed when the dock goes (the QNX theme).
static void CloseDockPopups() {
    if (gActiveTitleListPreview != nullptr) {
        if (gActiveTitleListPreview->Lock()) gActiveTitleListPreview->Quit();
        gActiveTitleListPreview = nullptr;
    }
    if (gActiveThumbnailPreview != nullptr) {
        if (gActiveThumbnailPreview->Lock()) gActiveThumbnailPreview->Quit();
        gActiveThumbnailPreview = nullptr;
    }
}

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--debug") == 0) {
            gDebugEnabled = true;
            break;
        }
    }

    // libcurl's global init is NOT thread-safe against other concurrently running
    // threads in the process. Doing it once here, from the main thread, before any
    // background thread ever calls curl_easy_init(), avoids the implicit lazy
    // global init racing with the dock's other background threads later.
    curl_global_init(CURL_GLOBAL_DEFAULT);

    // Started by the one before (to put back a backup of the settings): that one has to be gone first.
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--after") != 0) continue;
        const team_id before = static_cast<team_id>(atoi(argv[i + 1]));
        const bigtime_t until = system_time() + 20000000;
        team_info info;
        while (before > 0 && get_team_info(before, &info) == B_OK) {
            if (system_time() > until) return 1;
            snooze(100000);
        }
        snooze(500000);
    }

    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    setenv("MESA_GLSL_CACHE_DISABLE", "true", 1); // older Mesa versions' name for the same switch


#ifdef HD_VITRUVIAN
    // (started from the UserBootscript there is no session environment, which wpctl needs to find PipeWire)
    {
        const std::string runtime = "/run/user/" + std::to_string(getuid());
        setenv("XDG_RUNTIME_DIR", runtime.c_str(), 0);
        setenv("DBUS_SESSION_BUS_ADDRESS", ("unix:path=" + std::string(getenv("XDG_RUNTIME_DIR")) + "/bus").c_str(), 0);
    }
    // SDL makes no application object here, and only has to give OpenGL a context
    if (!StartVitruvianApplication()) return -1;
    setenv("SDL_VIDEODRIVER", "offscreen", 1);
#endif
    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        std::cerr << "SDL Subsystem initialization failure: " << SDL_GetError() << std::endl;
        return -1;
    }

    {   // asks app_server: only after SDL has made the application object
        bool (*isComposited)() = (bool (*)())dlsym(RTLD_DEFAULT, "is_composited_desktop");
        // (a Haiku with Looncraz's compositor has it as BPrivate::is_compositing_enabled())
        bool (*isCompositing)() = (bool (*)())dlsym(RTLD_DEFAULT, "_ZN8BPrivate22is_compositing_enabledEv");
        const bool renkuComposited = (isComposited != nullptr && isComposited());
        const bool composited = renkuComposited || (isCompositing != nullptr && isCompositing());
        if (!renkuComposited) gHdTransparentWindowFlag = 0x01000000;   // B_COMPOSITE_WINDOW
        gCompositor = (composited && getenv("HDESKTOP_FAKE_TRANSPARENCY") == nullptr);
        DebugLog("[hdesktop] composited desktop: %s\n", gCompositor ? "yes (real transparency)" : "no (transparency is faked)");
    }
    InstallSnakeControlLook();
#ifdef IS_HAIKU_32BIT
    HaikuGlDesktopEngine::SnakeMenuTiles::RefreshCache(15000);   // the screen behind the first menu, read once the desktop is up
#endif
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);   // (the circle reveal of a wallpaper change needs one)

    // =========================================================================
    // RESOLVE MONITOR RESOLUTION BOUNDS DYNAMICALLY
    // =========================================================================
    SDL_DisplayMode currentDisplayMode;
    if (SDL_GetCurrentDisplayMode(0, &currentDisplayMode) != 0) {
        std::cerr << "Display tracking lookup failure: " << SDL_GetError() << std::endl;
        SDL_Quit();
        return -1;
    }

    // =========================================================================
    // RESOLVE MONITOR RESOLUTION BOUNDS DYNAMICALLY
    // =========================================================================
    int screenWidth  = static_cast<int>(PrimaryFrame().Width()) + 1;
    const int dockLeft = static_cast<int>(PrimaryLeft());
#ifdef HD_VITRUVIAN
    int screenHeight = static_cast<int>(BScreen(B_MAIN_SCREEN_ID).Frame().Height()) + 1;   // (SDL's offscreen display is not it)
#else
    int screenHeight = currentDisplayMode.h;
#endif

    // Choose a safe, sensible base height for the window to open with initially
    int dockPanelW = screenWidth;
    int dockPanelH = 140;
    int sensorHeight = 4;

    // Load settings (including the dock's screen edge) before computing any
    // geometry that depends on it.
    dockAlwaysOnTop = gCompositor;      // Auto-Raise, until the settings say otherwise
    SettingsBackup::ApplyWaiting();
    LoadConfiguration();
    {
        const thread_id watcher = spawn_thread(WallpaperColorThread, "wallpaper color", B_LOW_PRIORITY, nullptr);
        if (watcher >= 0) resume_thread(watcher);
    }
    AvoidDeskbarEdge();
    WallpaperWatcher wallpaperWatcher;
    if (be_app != nullptr && be_app->Lock()) {
        be_app->AddCommonFilter(new BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE, 'hdwa', FreeScreenAreaFilter));
        be_app->AddCommonFilter(new BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE, 'hdBq', VisitingBirdsFilter));
        be_app->AddCommonFilter(new BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE, 'hdBd', VisitingBirdsFilter));
        be_app->AddCommonFilter(new BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE, 'SnkF', TrackerFadeFilter));
        be_app->AddCommonFilter(new BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE, 'SnkI', TrackerFadeFilter));
        be_app->AddCommonFilter(new BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE, IconThemes::kChanged, TrackerFadeFilter));
        be_app->Unlock();
    }

    // Converts a window-local Y coordinate into world/screen space, and gives
    // the SDL window's own screen-space Y position -- 0 when the dock is
    // pinned to the top edge, (screenHeight - panelH) when pinned to bottom.
    auto HiddenScreenOffsetFor = [&](int panelH) -> int {
        return (gDockLocation == kDockLocationTop) ? 0 : (screenHeight - panelH);
    };

    // Use yExpanded to position the actual SDL window frame at the dock's screen edge
    int yExpanded  = HiddenScreenOffsetFor(dockPanelH);

    // Animation tracking (0.0f means elements draw normally inside the dock window)
    float currentY = 0.0f;
    float targetY  = 0.0f;
    AutoHideState dockState = STATE_VISIBLE;
    bool hidingSettled = false;

    // FIX: Force the initial window creation to the dock's anchored screen edge using yExpanded!
    SDL_Window* window = SDL_CreateWindow(
        "Haiku Desktop Taskbar Overlay Component",
        dockLeft, yExpanded,
        dockPanelW, dockPanelH,
        SDL_WINDOW_OPENGL | SDL_WINDOW_BORDERLESS | (gNativeDock ? SDL_WINDOW_HIDDEN : 0)
        //SDL_WINDOW_OPENGL | SDL_WINDOW_BORDERLESS | SDL_WINDOW_SHOWN | SDL_WINDOW_ALWAYS_ON_TOP
    );


    if (!window) {
        std::cerr << "OpenGL Window creation aborted: " << SDL_GetError() << std::endl;
        SDL_Quit();
        return -1;
    }

    if (gNativeDock) {
        // SDL's window only holds the GL context: out of the way (and never shown), the dock is the native window.
        SDL_SetWindowSize(window, 1, 1);
        SDL_SetWindowPosition(window, -4000, -4000);
        SDL_HideWindow(window);
        gDockNativeWindow = new DockNativeWindow(BRect(dockLeft, yExpanded, dockLeft + dockPanelW - 1, yExpanded + dockPanelH - 1));
        gDockNativeWindow->Show();
        if (be_app != nullptr && be_app->Lock()) {
            for (int32 i = 0; i < be_app->CountWindows(); ++i) {
                BWindow* w = be_app->WindowAt(i);
                if (w != nullptr && w->Lock()) {
                    DebugLog("[hdesktop] window %d '%s' frame %.0f,%.0f %.0fx%.0f hidden %d flags %#x\n", (int)i, w->Title(),
                        w->Frame().left, w->Frame().top, w->Frame().Width() + 1, w->Frame().Height() + 1, (int)w->IsHidden(), (unsigned)w->Flags());
                    w->Unlock();
                }
            }
            be_app->Unlock();
        }
    }

    // FIX: Pin the dock to every workspace (mirrors Haiku's DesktopWindow.cpp),
    // otherwise the overlay only shows on whichever workspace it was launched on.
    if (be_app && be_app->Lock()) {
        BWindow* nativeWin = DockNativeWindowHandle();
        if (nativeWin != nullptr) {
            nativeWin->SetWorkspaces(B_ALL_WORKSPACES);
            // ... and it cannot be dragged away from its edge, by its picture in a Workspaces view either (the dock itself
            // still moves it)
            nativeWin->SetFlags(nativeWin->Flags() | B_NOT_MOVABLE);
        }
        be_app->Unlock();
    }

    SDL_GLContext glContext = SDL_GL_CreateContext(window);

    if (!glContext) {
        SDL_DestroyWindow(window);
        SDL_Quit();
        return -1;
    }


    SDL_GL_SetSwapInterval(1);
    if (!gCompositor && be_app != nullptr && be_app->Lock()) {
        BWindow* nativeWin = DockNativeWindowHandle();
        if (nativeWin != nullptr && nativeWin->Lock()) {
            LeaveUnerased(nativeWin, true);
            nativeWin->Unlock();
        }
        be_app->Unlock();
    }
    if (gNativeDock) {
        if (!gDockOffscreen.Create(screenWidth, screenHeight)) {
            DebugLog("[hdesktop] offscreen buffer failed: falling back to the faked transparency\n");
#ifdef HD_VITRUVIAN
            std::cerr << "hdesktop: no OpenGL offscreen buffer" << std::endl;
            return -1;
#endif
            gCompositor = false;
            if (gDockNativeWindow != nullptr) { gDockNativeWindow->Lock(); gDockNativeWindow->Quit(); gDockNativeWindow = nullptr; }
            SDL_ShowWindow(window);
        }
    }
	glViewport(0, 0, screenWidth, dockPanelH);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();

    // --- WALLPAPER RE-STITCH ALIGNMENT MATH ---
    // Maps this small window onto whichever slice of the full-screen world
    // coordinate space its anchored edge covers: [0, dockPanelH] at the top,
    // or [screenHeight - dockPanelH, screenHeight] at the bottom.
    float panelTopY, panelBottomY;
    if (gDockLocation == kDockLocationTop) {
        panelTopY = 0.0f;
        panelBottomY = static_cast<float>(dockPanelH);
    } else {
        panelTopY = static_cast<float>(screenHeight) - static_cast<float>(dockPanelH);
        panelBottomY = static_cast<float>(screenHeight);
    }

    gluOrtho2D(0.0, static_cast<float>(screenWidth), panelBottomY, panelTopY);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    HaikuGlDesktopEngine desktopEngine(screenWidth, screenHeight);
    {
        int stencilBits = 0;
        SDL_GL_GetAttribute(SDL_GL_STENCIL_SIZE, &stencilBits);
        desktopEngine.SetHasStencil(stencilBits > 0 || gCompositor);
    }


    bool appExecuting = true;
    SDL_Event incomingEventPackage;


#ifndef HD_VITRUVIAN   // (the updates there are Haiku packages)
	// Update Checker
	{
	    thread_id updateThread = spawn_thread(BackgroundUpdateChecker, "hdesktop_update_checker", B_LOW_PRIORITY, nullptr);
	    if (updateThread >= B_OK) {
	        resume_thread(updateThread);
	    }
	}
#endif



    // =========================================================================
    // RENDER-ON-DEMAND EVENT PIPELINE (DROPS CPU TO ~0%)
    // =========================================================================
    uint32 lastRosterScanTime = 0;
    uint32 lastMetricsUpdateTime = 0;
    bool needsRender = true;
    int32 lastKnownWorkspace = current_workspace();

    // Tracks the window geometry we last actually applied via SDL_SetWindowSize/
    // SDL_SetWindowPosition, so the resizing engine below can skip redundant OS
    // calls -- but forced back to -1 on a workspace switch (see below), since
    // Haiku can silently reset this pinned-to-all-workspaces window's on-screen
    // position when it becomes visible on a workspace it wasn't drawn on before,
    // which would otherwise leave the dock's real window position out of sync
    // with gDockLocation (rendered content correct, physical window stuck at
    // the old edge).
    int lastSetH = -1;
    int lastSetY = -1;

        // --- TIMING ENGINES FOR SMOOTH ANIMATION ---
    Uint64 lastPerfTime = SDL_GetPerformanceCounter();
    Uint64 perfFrequency = SDL_GetPerformanceFrequency();

    // Adjusted base speed parameter (now scaled against real seconds)
    float baseAnimationSpeed = 12.0f;
    int localMouseX = 0;
    int localMouseY = 0;
    uint32 nativeButtons = 0;
    bool cursorIsInsideDock = false;

    gPictureKeeper = new WindowPictureKeeper();      // (without a compositor: the pictures for the cards of minimized windows)
    StartLiveTray();

    while (appExecuting) {
        if (HdWaitEvent(&incomingEventPackage, (gDockZoomSettling || (gNativeDock && needsRender)) ? 8 : 30)) {
            do {
                // =========================================================================
                // ANTI-FOCUS HIJACK INTERCEPTION PROTOCOL
                // =========================================================================

                if (incomingEventPackage.type == SDL_WINDOWEVENT) {
                    if (incomingEventPackage.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ||
                        incomingEventPackage.window.event == SDL_WINDOWEVENT_TAKE_FOCUS) {

                        if (be_app && be_app->Lock()) {
                            int32 windowCount = be_app->CountWindows();
                            for (int32 i = 0; i < windowCount; i++) {
                                BWindow* win = be_app->WindowAt(i);
                                if (win != nullptr && win->Lock()) {
                                    win->SendBehind(nullptr); // Sink to the bottom
                                    gHostedTrayReorder = true;
                                    win->Unlock();
                                    break;
                                }
                            }
                            be_app->Unlock();
                        }
                        continue;
                    }
                }

                // =========================================================================

                if (incomingEventPackage.type == SDL_QUIT) {
                    appExecuting = false;
                }
                // =========================================================================
                // NATIVE WALLPAPER MONITOR INTERACTION PROTOCOL
                // =========================================================================
                else if (incomingEventPackage.type == SDL_EVENT_WALLPAPER_CHANGED && incomingEventPackage.user.code == 4) {
                    desktopEngine.ReloadTrackerIcon();
                    needsRender = true;
                }
                else if (incomingEventPackage.type == SDL_EVENT_WALLPAPER_CHANGED && incomingEventPackage.user.code == 5) {
                    desktopEngine.ApplyDockRequest(static_cast<DockRequest*>(incomingEventPackage.user.data1));
                    needsRender = true;
                }
                else if (incomingEventPackage.type == SDL_EVENT_WALLPAPER_CHANGED && incomingEventPackage.user.code == 6) {
                    desktopEngine.ReloadLeafIcon();
                    needsRender = true;
                }
                else if (incomingEventPackage.type == SDL_EVENT_WALLPAPER_CHANGED && incomingEventPackage.user.code == 2) {
                    desktopEngine.TrackerFadeStarted(gTrackerFadeStart, gTrackerFadeMs, gTrackerFadeEffect);
                    needsRender = true;
                }
                else if (incomingEventPackage.type == SDL_EVENT_WALLPAPER_CHANGED && incomingEventPackage.user.code == 8) {
                    desktopEngine.ReloadTrashIcon();
                    needsRender = true;
                }
                else if (incomingEventPackage.type == SDL_EVENT_WALLPAPER_CHANGED && incomingEventPackage.user.code == 7) {
                    needsRender = true;     // (a new picture for the dock's panel)
                }
                else if (incomingEventPackage.type == SDL_EVENT_WALLPAPER_CHANGED) {
                    desktopEngine.ReloadWallpaperBackground(incomingEventPackage.user.code == 1 || incomingEventPackage.user.code == 3,
                        incomingEventPackage.user.code == 3);
                    desktopEngine.SyncDockWithRunningDeskbarApps();


                    needsRender = true;
                }
                // =========================================================================
                else if (incomingEventPackage.type == SDL_KEYDOWN) {

                    if (incomingEventPackage.key.keysym.sym == SDLK_ESCAPE) {
                        appExecuting = false;
                    }
                }
                else if (incomingEventPackage.type == SDL_MOUSEMOTION ||
                         incomingEventPackage.type == SDL_MOUSEBUTTONDOWN ||
                         incomingEventPackage.type == SDL_MOUSEBUTTONUP) {

                    int mouseX, mouseY;
                    Uint32 buttons;
                    if (gNativeDock) { mouseX = gCompMouseX; mouseY = gCompMouseY; buttons = gCompButtons; }
                    else buttons = SDL_GetMouseState(&mouseX, &mouseY);

                    if (dockState == STATE_HIDDEN && !cursorIsInsideDock) {
                        needsRender = true;
                        continue;
                    }

                    int hiddenScreenOffset = HiddenScreenOffsetFor(dockPanelH);
                    int adjustedMouseY = mouseY + hiddenScreenOffset;

                    // (a click can bring the dock's window to the front, over the hosted tray items)
                    if (incomingEventPackage.type != SDL_MOUSEMOTION) gHostedTrayReorder = true;

                    // Feed smooth radial zoom parameters
                    desktopEngine.HandleMouseInput(mouseX, adjustedMouseY, buttons);

                    if (incomingEventPackage.type == SDL_MOUSEBUTTONDOWN) {
                        if (incomingEventPackage.button.button == SDL_BUTTON_LEFT ||
                            incomingEventPackage.button.button == SDL_BUTTON_RIGHT ||
                            incomingEventPackage.button.button == SDL_BUTTON_MIDDLE) {

                            desktopEngine.HandleMouseClick(mouseX, adjustedMouseY, incomingEventPackage.button.button);


				        }

				    }

				    needsRender = true;
				}


                else if (incomingEventPackage.type == SDL_MOUSEWHEEL) {
                    desktopEngine.HandleMouseWheel(incomingEventPackage.wheel.y);
                    needsRender = true;
                }
            } while (SDL_PollEvent(&incomingEventPackage));
        }

        // =========================================================================
        // NATIVE HAIKU BOUNDARY & INTERNAL SLIDE TRIGGER LOGIC (STAGE 3 - FIXED)
        // =========================================================================
        if (be_app && be_app->Lock()) {
            int32 windowCount = be_app->CountWindows();
            if (windowCount > 0) {
                BWindow* nativeWin = DockNativeWindowHandle();
                if (nativeWin && nativeWin->Lock()) {
                    BView* mainView = nativeWin->ChildAt(0);
                    if (mainView) {
                        BPoint localPoint;
                        mainView->GetMouse(&localPoint, &nativeButtons, false);
                        gDockMouseButtons = nativeButtons;
                        if (IsShellTheme(gTheme)) localPoint.Set(-10000.0f, -10000.0f);   // no dock for the pointer to be over

                        localMouseX = static_cast<int>(localPoint.x);
                        localMouseY = static_cast<int>(localPoint.y);

                        // If hidden, check if cursor hit the tiny sensor row on the dock's
                        // anchored screen edge (window bottom if pinned to the bottom,
                        // window top if pinned to the top).
                        // If visible or animating, check the entire active height of the window
                        if (dockState == STATE_HIDDEN) {
                            bool inSensorRow = (gDockLocation == kDockLocationTop)
                                ? (localMouseY >= 0 && localMouseY < sensorHeight)
                                : (localMouseY >= (dockPanelH - sensorHeight) && localMouseY < dockPanelH);
                            cursorIsInsideDock = (localMouseX >= 0 && localMouseX < dockPanelW && inSensorRow);
                        } else {
                            cursorIsInsideDock = (localMouseX >= 0 && localMouseX < dockPanelW &&
                                                  localMouseY >= 0 && localMouseY < dockPanelH);
                        }
                    }
                    nativeWin->Unlock();
                }
            }
            be_app->Unlock();
        }

        // =========================================================================
        // NATIVE HAIKU BOUNDARY & LOCAL OFFSET CONSTRAINTS (STAGE 11 - PADDED HITBOX)
        // =========================================================================
        // 1. Fetch your active animated width
        float currentDynamicWidth = desktopEngine.fLastCalculatedWidth;
        if (currentDynamicWidth <= 0.0f) currentDynamicWidth = 600.0f;

        // 2. DEFINE PHANTOM PADDING BUFFERS
        // FIX: Re-expand horizontal padding to give the zoom engine plenty of runway
        int horizontalPaddingZoom = 250; // Wide buffer to catch mouse early for gradual scaling
        int horizontalPaddingPlate = 30;  // Tight buffer matched to the physical dock edges
        int verticalTopPadding = 12;      // Clearance padding for text overlays and menus

        // Calculate the wide limits for the zoom engine
        int paddedLeftX_Zoom  = (dockPanelW / 2) - (static_cast<int>(currentDynamicWidth) / 2) - horizontalPaddingZoom;
        int paddedRightX_Zoom = (dockPanelW / 2) + (static_cast<int>(currentDynamicWidth) / 2) + horizontalPaddingZoom;

        // Calculate the tight limits for window layering adjustments
        int paddedLeftX_Plate  = (dockPanelW / 2) - (static_cast<int>(currentDynamicWidth) / 2) - horizontalPaddingPlate;
        int paddedRightX_Plate = (dockPanelW / 2) + (static_cast<int>(currentDynamicWidth) / 2) + horizontalPaddingPlate;

        // 3. TRACKER 1: Primary Dock Hitbox (Wide for Smooth Zooming Mechanics)
        // Bottom-anchored dock: dynamic edge tracks down toward the window's fixed
        // bottom edge while hiding. Top-anchored dock: mirrored, dynamic edge tracks
        // up toward the window's fixed top edge instead.
        if (dockState == STATE_HIDDEN) {
            bool inSensorRow = (gDockLocation == kDockLocationTop)
                ? (localMouseY >= 0 && localMouseY < sensorHeight)
                : (localMouseY >= (dockPanelH - sensorHeight) && localMouseY < dockPanelH);
            cursorIsInsideDock = (localMouseX >= paddedLeftX_Zoom && localMouseX <= paddedRightX_Zoom && inSensorRow);
        } else if (gDockLocation == kDockLocationTop) {
            cursorIsInsideDock = (localMouseX >= paddedLeftX_Zoom && localMouseX <= paddedRightX_Zoom &&
                                  localMouseY >= 0 && localMouseY < (dockPanelH - static_cast<int>(currentY) + verticalTopPadding));
        } else {
            cursorIsInsideDock = (localMouseX >= paddedLeftX_Zoom && localMouseX <= paddedRightX_Zoom &&
                                  localMouseY >= (static_cast<int>(currentY) - verticalTopPadding) && localMouseY < dockPanelH);
        }

        // TRACKER 2: Physical Plate Check (Tight to prevent wide window-focus stealing)
        bool cursorIsOverPhysicalPlate = false;

        // FIX: Only evaluate the physical plate if the dock is fully deployed or actively sliding out.
        // We include currentY in the calculation so the focus boundary follows the physical graphic asset!
        if (dockState == STATE_VISIBLE || dockState == STATE_SHOWING) {
            int visualDockHeight = static_cast<int>(fBaseIconSize + 80.0f); // Approximate height of the physical plate asset
            if (gDockLocation == kDockLocationTop) {
                int livePlateBottomBound = visualDockHeight - static_cast<int>(currentY);
                cursorIsOverPhysicalPlate = (localMouseX >= paddedLeftX_Plate && localMouseX <= paddedRightX_Plate &&
                                             localMouseY >= 0 && localMouseY < (livePlateBottomBound + verticalTopPadding));
            } else {
                int livePlateTopBound = (dockPanelH - visualDockHeight) + static_cast<int>(currentY);
                cursorIsOverPhysicalPlate = (localMouseX >= paddedLeftX_Plate && localMouseX <= paddedRightX_Plate &&
                                             localMouseY >= (livePlateTopBound - verticalTopPadding) && localMouseY < dockPanelH);
            }
        }


        // Pass the wide tracking flag to the background rendering engine
        desktopEngine.fCursorIsInsideHitbox = cursorIsInsideDock;

          // =========================================================================
        // EDGE-TRIGGERED NATIVE HOVER LAYERING SYSTEM
        // =========================================================================
        static bool lastHoverState = false;
        static team_id raisedOverTeam = -1;     // the program in front when Auto-Raise brought the dock forward
        static uint32 restingFlags = 0;         // the dock window's own flags, as before Auto-Raise brought it forward

        // FIX: Drive the focus rules smoothly by tracking the physical plate status alongside visibility state
        if (dockAlwaysOnTop && ((cursorIsOverPhysicalPlate != lastHoverState) || (dockState == STATE_VISIBLE && lastHoverState))) {
            lastHoverState = cursorIsOverPhysicalPlate;

            bool trackerSubmenuIsOpen = false;
            app_info activeAppInfo;

            if (be_roster && be_roster->GetActiveAppInfo(&activeAppInfo) == B_OK) {
                if (strcmp(activeAppInfo.signature, "application/x-vnd.Be-TRAK") == 0) {
                    int32 currentWorkspace = current_workspace();
                    int32* tokens = nullptr;
                    int32 totalTokens = 0;

                    if (BPrivate::get_window_order(currentWorkspace, &tokens, &totalTokens) == B_OK && tokens != nullptr) {
                        for (int32 i = 0; i < totalTokens; i++) {
                            client_window_info* wInfo = get_window_info(tokens[i]);
                            if (wInfo != nullptr) {
                                if (wInfo->team == activeAppInfo.team) {
                                    if (wInfo->feel == 1025) {
                                        trackerSubmenuIsOpen = true;
                                        free(wInfo);
                                        break;
                                    }
                                }
                                free(wInfo);
                            }
                        }
                        free(tokens);
                    }
                }
            }

            // PERMISSION RULE:
            if (!trackerSubmenuIsOpen) {
                if (be_app && be_app->Lock()) {
                    int32 windowCount = be_app->CountWindows();
                    for (int32 i = 0; i < windowCount; i++) {
                        // (the dock's own window on a composited desktop: SDL's window is only the hidden holder of the GL context)
                        BWindow* win = (gDockNativeWindow != nullptr) ? static_cast<BWindow*>(gDockNativeWindow) : be_app->WindowAt(i);
                        if (win != nullptr && win->Lock()) {
                            uint32 flags = win->Flags();

                            // FIX: Only float the window over other apps if the mouse is touching the
                            // physical plate AND the dock animation has successfully finished deploying (STATE_VISIBLE)
                            if (cursorIsOverPhysicalPlate && dockState == STATE_VISIBLE) {
                                if (win->Feel() != B_FLOATING_ALL_WINDOW_FEEL) {
                                    app_info inFront;
                                    raisedOverTeam = (be_roster != nullptr && be_roster->GetActiveAppInfo(&inFront) == B_OK
                                        && inFront.team != be_app->Team()) ? inFront.team : -1;
                                    restingFlags = flags;
                                    win->SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
                                    flags &= ~B_AVOID_FRONT;
                                    flags &= ~B_AVOID_FOCUS;
                                    win->Activate(true);
                                }
                            } else {
                                // Return to normal depth layering when hidden or in transparent space
                                if (win->Feel() != B_NORMAL_WINDOW_FEEL) {
                                    win->SetFeel(B_NORMAL_WINDOW_FEEL);
                                    // Exactly the flags it had. (A dock that kept B_AVOID_FOCUS from here was still brought
                                    // forward by a click, got no focus, and so was never sent back: see the focus events above.)
                                    if (restingFlags != 0) flags = restingFlags;
                                    win->SendBehind(nullptr);

                                    // The front goes back to whoever has it, and when that is hDesktop (coming forward made
                                    // it so) to the program that had it before. Activating hDesktop here brought the dock's
                                    // window back over every other one, where it stayed, hidden by Auto-Hide but still
                                    // covering the windows below it.
                                    app_info currentActiveInfo;
                                    if (be_roster && be_roster->GetActiveAppInfo(&currentActiveInfo) == B_OK) {
                                        const team_id next = currentActiveInfo.team != be_app->Team()
                                            ? currentActiveInfo.team : raisedOverTeam;
                                        if (next >= 0) be_roster->ActivateApp(next);
                                    }
                                }
                            }

                            win->SetFlags(flags);
                            win->Unlock();
                            break;
                        }
                    }
                    be_app->Unlock();
                }
            }
            needsRender = true;
        }

        // =========================================================================
        // AUTO-HIDE TRIGGER EVALUATOR
        // =========================================================================
        if (autoHideEnabled) {
            if (cursorIsInsideDock) {
                if (!hidingSettled) {
                    targetY = 0.0f;
                    if (dockState == STATE_HIDDEN || dockState == STATE_HIDING) {
                        dockState = STATE_SHOWING;
                    }
                }
            } else {
                targetY = static_cast<float>(dockPanelH - sensorHeight);
                hidingSettled = false;
                if (dockState == STATE_VISIBLE || dockState == STATE_SHOWING) {
                    dockState = STATE_HIDING;
                }
            }
        } else {
            targetY = 0.0f;
            dockState = STATE_VISIBLE;
            hidingSettled = false;
        }


        // =========================================================================
        // TIMING DELTA CALCULATIONS (SMOOTHING MULTIPLIER)
        // =========================================================================
        Uint64 currentPerfTime = SDL_GetPerformanceCounter();
        float deltaTime = static_cast<float>(currentPerfTime - lastPerfTime) / static_cast<float>(perfFrequency);
        lastPerfTime = currentPerfTime;

        if (deltaTime > 0.1f) deltaTime = 0.1f;

        float smoothingMultiplier = 1.0f - std::exp(-baseAnimationSpeed * deltaTime);

        // The zoom comes in over the margin between the edge of the dock's area away from the screen's edge and the top of a
        // fully zoomed icon, so nothing changes size under a pointer that is on the icons.
        float zoomWanted = 0.0f;
        if (cursorIsInsideDock) {
            const float depth = (gDockLocation == kDockLocationTop)
                ? static_cast<float>(dockPanelH - localMouseY) - currentY + verticalTopPadding
                : static_cast<float>(localMouseY) - currentY + verticalTopPadding;
            const float margin = std::min(90.0f, std::max(36.0f,
                static_cast<float>(dockPanelH + verticalTopPadding) - (10.0f + fIconSizeSetting * fIconZoom)));
            const float t = std::min(1.0f, std::max(0.0f, depth / margin));
            zoomWanted = t * t * (3.0f - 2.0f * t);
        }
        const bool zoomMoving = std::abs(zoomWanted - gDockZoomEngage) > 0.004f;
        if (zoomMoving) {
            gDockZoomEngage += (zoomWanted - gDockZoomEngage) * (1.0f - std::exp(-deltaTime / 0.065f));
            needsRender = true;
        } else if (gDockZoomEngage != zoomWanted) {
            gDockZoomEngage = zoomWanted;
            needsRender = true;
        }
        gDockZoomSettling = std::abs(zoomWanted - gDockZoomEngage) > 0.004f;

        if (std::abs(currentY - targetY) > 0.1f) {
            currentY += (targetY - currentY) * smoothingMultiplier;
            needsRender = true;
        } else {
            currentY = targetY;
            if (autoHideEnabled) {
                if (dockState == STATE_SHOWING) dockState = STATE_VISIBLE;
                if (dockState == STATE_HIDING) {
                    dockState = STATE_HIDDEN;
                    hidingSettled = true;
                }
            }
        }

        // =========================================================================
        // CPU-OPTIMIZED RENDER INJECTION
        // =========================================================================

		if (desktopEngine.fEffectAnimationStartTime > 0 || desktopEngine.fCloseAnimationStartTime > 0) {
		    needsRender = true;
		}

        static int lastSentX = -1;
        static int lastSentY = -1;
        static uint32 lastSentButtons = 0;

        int hiddenScreenOffset = HiddenScreenOffsetFor(dockPanelH);
        int adjustedMouseY = localMouseY + hiddenScreenOffset;

        if (!cursorIsInsideDock) {
            if (lastSentX != -1 || lastSentY != -1) {
                desktopEngine.HandleMouseInput(localMouseX, adjustedMouseY, 0);
                needsRender = true;

                lastSentX = -1;
                lastSentY = -1;
                lastSentButtons = 0;
            }
        } else {
            if (localMouseX != lastSentX || adjustedMouseY != lastSentY || nativeButtons != lastSentButtons) {
                desktopEngine.HandleMouseInput(localMouseX, adjustedMouseY, nativeButtons);
                needsRender = true;

                lastSentX = localMouseX;
                lastSentY = adjustedMouseY;
                lastSentButtons = nativeButtons;
            }
        }

        uint32 currentTime = SDL_GetTicks();

        // =========================================================================
        // NATIVE WORKSPACE SWITCH DETECTION (per-desktop wallpapers)
        // =========================================================================
        int32 activeWorkspace = current_workspace();
        if (activeWorkspace != lastKnownWorkspace) {
            lastKnownWorkspace = activeWorkspace;

            // Haiku can silently reset this window's on-screen position when a
            // workspace it wasn't drawn on before becomes active (even though
            // it's pinned to all workspaces), leaving it sitting at a stale edge
            // while the rendered content still follows gDockLocation correctly.
            // Force the resizing engine below to reassert the real position.
            lastSetH = -1;
            lastSetY = -1;
            gHostedTrayReorder = true;

            // Route through the same handler the attribute-change watcher uses,
            // so the rescan (and dependent dock refresh) stays in one place.
            SDL_Event workspaceSwitchEvent;
            SDL_zero(workspaceSwitchEvent);
            workspaceSwitchEvent.type = SDL_EVENT_WALLPAPER_CHANGED;
            workspaceSwitchEvent.user.code = 3;   // the workspace changed (SnakeTracker Workspaces may blend to its picture)
            SDL_PushEvent(&workspaceSwitchEvent);
        }
        desktopEngine.PreloadNextWallpaper();

        if (currentTime - lastMetricsUpdateTime >= 1000 || lastMetricsUpdateTime == 0) {
            lastMetricsUpdateTime = currentTime;
            needsRender = true;
        }

        if (currentTime - lastRosterScanTime >= 400 || lastRosterScanTime == 0) {
            desktopEngine.SyncDockWithRunningDeskbarApps();
            lastRosterScanTime = currentTime;
            needsRender = true;
        }

        if (desktopEngine.WallpaperFadeActive())
            needsRender = true;

        if (desktopEngine.UpdateAppCpu())
            needsRender = true;

        if (showSystemTray && ApplyLiveTrayPictures())
            needsRender = true;

        if (VisitingBirdsChanged())
            needsRender = true;
        {
            // where a bird may sit: nowhere while the pointer is at the dock (it zooms, and is being used), while the dock
            // is away or slides, or in the themes with a taskbar
            std::vector<std::pair<std::string, BRect>> places;
            if (dockState == STATE_VISIBLE && !cursorIsInsideDock && !desktopEngine.MenuPopupOpen()
                    && !IsShellTheme(gTheme) && !ThemeTaskbarThere() && lastSetH > 0)
                desktopEngine.IconPlaces(places);
            for (auto& place : places) place.second.OffsetBy(dockLeft, 0.0f);
            BAutolock lock(gBirdLock);
            gBirdIcons.swap(places);
            gBirdDockWindow.Set(dockLeft, lastSetY, dockLeft + screenWidth - 1, lastSetY + lastSetH - 1);
        }

        // the eyes look after the pointer wherever it goes, while the dock is on the screen
        gEyesMouseX = static_cast<float>(localMouseX);
        gEyesMouseY = static_cast<float>(adjustedMouseY);
        CheckForOtherEyes();
        if (dockState != STATE_HIDDEN) {
            static float eyesDrawnX = 0.0f, eyesDrawnY = 0.0f;
            if ((gEyesMouseX != eyesDrawnX || gEyesMouseY != eyesDrawnY)) {
                if (EyeballsBesideClock()) {
                    eyesDrawnX = gEyesMouseX;
                    eyesDrawnY = gEyesMouseY;
                    needsRender = true;
                }
                for (size_t i = 0; showSystemTray && i < fLiveTrayItems.size(); ++i) {
                    if (!fLiveTrayItems[i].isEyes) continue;
                    eyesDrawnX = gEyesMouseX;
                    eyesDrawnY = gEyesMouseY;
                    needsRender = true;
                    break;
                }
            }
        }

        UpdateTrayTip(dockState == STATE_VISIBLE && cursorIsInsideDock && nativeButtons == 0
                && !desktopEngine.MenuPopupOpen(), static_cast<float>(localMouseX), static_cast<float>(adjustedMouseY), 0.0f);

        if (needsRender && !IsShellTheme(gTheme)) {
            // =========================================================================
            // DYNAMIC HARDWARE WINDOW RESIZING ENGINE
            // =========================================================================
            // (the window's size follows the chosen icon size, so it stays as it is while the icons are made to fit)
            float liveIconSize = fIconSizeSetting;
            if (liveIconSize <= 0.0f) liveIconSize = 48.0f; // Fail-safe default

            // Apply your dynamic scaling height equation
            int targetWindowHeight = static_cast<int>(DockWindowHeightFor(liveIconSize));
            int targetWindowWidth  = screenWidth;
            int targetWindowY      = HiddenScreenOffsetFor(targetWindowHeight);

            if (targetWindowHeight != lastSetH || targetWindowY != lastSetY) {
                if (gDockNativeWindow != nullptr) {
                    if (gDockNativeWindow->Lock()) {
                        gDockNativeWindow->ResizeTo(targetWindowWidth - 1, targetWindowHeight - 1);
                        gDockNativeWindow->MoveTo(dockLeft, targetWindowY);
                        gDockNativeWindow->Unlock();
                    }
                } else {
                    SDL_SetWindowSize(window, targetWindowWidth, targetWindowHeight);
                    SDL_SetWindowPosition(window, dockLeft, targetWindowY);
                }

                glViewport(0, 0, targetWindowWidth, targetWindowHeight);

                glMatrixMode(GL_PROJECTION);
                glLoadIdentity();
                float panelTopY, panelBottomY;
                if (gDockLocation == kDockLocationTop) {
                    panelTopY = 0.0f;
                    panelBottomY = static_cast<float>(targetWindowHeight);
                } else {
                    panelTopY = static_cast<float>(screenHeight - targetWindowHeight);
                    panelBottomY = static_cast<float>(screenHeight);
                }
                gluOrtho2D(0.0, static_cast<float>(screenWidth), panelBottomY, panelTopY);
                glMatrixMode(GL_MODELVIEW);

                dockPanelH = targetWindowHeight;
                lastSetH = targetWindowHeight;
                lastSetY = targetWindowY;
            }
            // =========================================================================

            if (gNativeDock) {
                gDockOffscreen.Bind();
                desktopEngine.RenderFrame(currentY);
                DrawVisitingBirds();
                gDockOffscreen.Present(screenWidth, dockPanelH);
                gDockOffscreen.Unbind();
            } else {
                desktopEngine.RenderFrame(currentY);
                DrawVisitingBirds();
                SDL_GL_SwapWindow(window);
            }
            needsRender = false;
        }

        // the hosted tray items follow their places in the tray (they are not shown while the dock slides or is hidden)
        {
            BRect workspaces, processController;
            const bool themed = IsShellTheme(gTheme) || ThemeTaskbarThere();
            // (a theme's taskbar has a ProcessController of its own: the dock's goes, rather than be a second one)
            if (themed && gProcessControllerWindow != nullptr && gProcessControllerWindow->Lock()) {
                gProcessControllerWindow->Quit();
                gProcessControllerWindow = nullptr;
            }
            if (showSystemTray && dockState == STATE_VISIBLE && !themed) {
                for (size_t i = 0; i < fLiveTrayItems.size(); ++i) {
                    const TrayItem& item = fLiveTrayItems[i];
                    if (item.currentRenderWidth <= 0.0f || !IsHostedTrayItem(item.name)) continue;
                    const bool isWorkspaces = item.name == kSystemWorkspacesItemName;
                    if (isWorkspaces ? !SystemWorkspacesWanted() : !ProcessControllerWanted()) continue;
                    (isWorkspaces ? workspaces : processController).Set(std::floor(item.currentRenderX + 0.5f),
                        std::floor(item.currentRenderTop + 0.5f),
                        std::floor(item.currentRenderX + item.currentRenderWidth + 0.5f) - 1.0f,
                        std::floor(item.currentRenderTop + item.currentRenderHeight + 0.5f) - 1.0f);
                }
            }
            if (workspaces.IsValid()) workspaces.OffsetBy(PrimaryLeft(), 0.0f);
            if (processController.IsValid()) processController.OffsetBy(PrimaryLeft(), 0.0f);
            PlaceHostedTrayWindows(workspaces, processController, DockNativeWindowHandle());
        }
        UpdateWorkspacesPatches(DockNativeWindowHandle());
        WatchPrimaryMonitor();

        // The theme chosen in the settings: the dock goes and the QNX shelf and taskbar come, or the other way round.
        {
            static int32 shownTheme = kThemeDefault;
            if (shownTheme != gTheme) {
                // (from one such theme to another: its windows are made again)
                if (IsShellTheme(shownTheme) && IsShellTheme(gTheme)) QnxThemeStop();
                shownTheme = gTheme;
                const bool neutrino = IsShellTheme(shownTheme);
                MatchWindowDecorator(shownTheme);
                if (neutrino) {
                    HideTrayTip();
                    ClosePillPopup();
                    CloseDockPopups();
                    PlaceHostedTrayWindows(BRect(), BRect(), DockNativeWindowHandle());
                }
                if (gDockNativeWindow != nullptr) {
                    if (gDockNativeWindow->Lock()) {
                        if (neutrino && !gDockNativeWindow->IsHidden()) gDockNativeWindow->Hide();
                        else if (!neutrino && gDockNativeWindow->IsHidden()) gDockNativeWindow->Show();
                        gDockNativeWindow->Unlock();
                    }
                } else if (neutrino) {
                    SDL_HideWindow(window);
                } else {
                    SDL_ShowWindow(window);
                }
                if (neutrino) QnxThemeStart();
                else QnxThemeStop();
                needsRender = true;
            }
        }
        UpdateDeskbarHiding();
        KeepMaximizedWindowsClear(nativeButtons);

    }

    HideTrayTip();
    if (IsShellTheme(gTheme)) QnxThemeStop();
    QnxPutDeskbarBack();                         // the Deskbar goes back where it was
    StopLiveTray();
    for (HostedTrayWindow** hosted : { &gWorkspacesWindow, &gProcessControllerWindow }) {
        if (*hosted != nullptr && (*hosted)->Lock()) (*hosted)->Quit();
        *hosted = nullptr;
    }
    if (gDockNativeWindow != nullptr) { if (gDockNativeWindow->Lock()) gDockNativeWindow->Quit(); gDockNativeWindow = nullptr; }
    SDL_GL_DeleteContext(glContext);
    SDL_DestroyWindow(window);
    if (LeaveDirectCaptureWindow()) {      // (SDL_Quit() would destroy it, with the application's other windows)
        std::cout.flush();
        fflush(nullptr);
        _exit(0);
    }
    SDL_Quit();
    curl_global_cleanup();
    return 0;
}

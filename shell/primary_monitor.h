// The monitor the dock, the bars and their popups go on. With two monitors combined into one wide desktop (Screen preferences,
// "Combine displays: horizontally") that is one half of it, chosen with "Primary monitor" there; the graphics driver keeps the
// choice. In every other case it is the whole screen. Coordinates on screen stay those of the whole desktop.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#include <Application.h>
#include <Messenger.h>
#include <OS.h>
#include <Screen.h>
#include <image.h>

extern bool gDebugEnabled;

static BRect gPrimaryScreen;    // as read at startup; a change starts hDesktop anew (see WatchPrimaryMonitor)
static BRect gWholeScreen;

static BRect ReadPrimaryMonitor(BRect* whole = nullptr) {
    BScreen screen(B_MAIN_SCREEN_ID);
    const BRect all = screen.Frame();
    if (whole != nullptr) *whole = all;
    display_mode mode;
    if (screen.GetMode(&mode) != B_OK || mode.virtual_width != 2 * mode.timing.h_display) return all;

    // asked of the driver the way Screen preferences asks for "Swap displays"; a driver that does not know it says no
    display_mode target, low, high;
    memset(&target, 0, sizeof(target));
    memset(&low, 0, sizeof(low));
    memset(&high, 0, sizeof(high));
    low.virtual_width = 0xffff;
    low.virtual_height = 0xffff;
    low.timing.pixel_clock = 'TKTK';
    high.timing.pixel_clock = 'KTKT';
    target.h_display_start = 'pm';
    const bool right = screen.ProposeMode(&target, &low, &high) == B_OK && target.timing.flags != 0;

    const float half = static_cast<float>(mode.timing.h_display);
    BRect one = all;
    if (right) one.left = all.left + half;
    else one.right = all.left + half - 1.0f;
    return one;
}

static BRect PrimaryFrame() {
    if (!gPrimaryScreen.IsValid()) gPrimaryScreen = ReadPrimaryMonitor(&gWholeScreen);
    return gPrimaryScreen;
}

static float PrimaryLeft() { return PrimaryFrame().left; }

static float WholeScreenWidth() {
    PrimaryFrame();
    return gWholeScreen.Width() + 1.0f;
}

// Starts hDesktop anew: the new one waits for this one to be gone.
static bool RestartHDesktopProgram() {
    image_info info;
    int32 cookie = 0;
    while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
        if (info.type != B_APP_IMAGE) continue;
        thread_info self;
        if (get_thread_info(find_thread(nullptr), &self) != B_OK) return false;
        char team[16];
        snprintf(team, sizeof(team), "%d", static_cast<int>(self.team));
        const char* arguments[] = { info.name, "--after", team, gDebugEnabled ? "--debug" : nullptr, nullptr };
        const thread_id next = load_image(gDebugEnabled ? 4 : 3, arguments, const_cast<const char**>(environ));
        if (next < 0 || resume_thread(next) != B_OK) return false;
        be_app->PostMessage(B_QUIT_REQUESTED);
        return true;
    }
    return false;
}

// Called on every pass of the main loop. The dock's sizes are all set up at startup, so when the primary monitor or the screen
// changes (and has stayed changed for a moment), hDesktop starts anew.
static void WatchPrimaryMonitor() {
    static bigtime_t last = 0;
    static int seen = 0;
    static bool restarting = false;
    if (restarting || system_time() - last < 1000000) return;
    last = system_time();
    BRect whole;
    const BRect one = ReadPrimaryMonitor(&whole);
    if (one == PrimaryFrame() && whole == gWholeScreen) {
        seen = 0;
        return;
    }
    if (++seen < 2) return;
    // Tracker stretches the desktop's picture when the screen changes size (it only places a centred one anew), so it no
    // longer matches what is drawn here: asked to read its backgrounds again, it draws the picture for the new size.
    if (whole != gWholeScreen) BMessenger("application/x-vnd.Be-TRAK").SendMessage('Tbgr');
    restarting = RestartHDesktopProgram();
}

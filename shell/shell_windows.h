// Which programs have a window, and which has the front one: what the theme taskbars show as running. Shared by hDesktop and
// SnakeTracker.
#ifndef SHELL_WINDOWS_H
#define SHELL_WINDOWS_H

#include "shell_apps.h"

// Wine runs each of its processes (the desktop's explorer, services, a program) as a team of the one signature below, named "wine",
// that the roster lists like an application. Only one with a window of its own is an application to the user.
static const char* const kWineSignature = "application/x-vnd.Wayland-App";
// (a program whose team first became an app through Wine's own Haiku library, as VLC does, has that library's signature)
static const char* const kWineShimSignature = "application/x-vnd.wine-haikushim";
static bool IsWineSignature(const std::string& signature) {
    return signature == kWineSignature || signature == kWineShimSignature;
}

// Whether a team has its program's own picture saved (wine-icons/<team>.wicn). On Vitruvian that team is the window
// server vos-wine starts for each Windows program.
static bool MayHaveSavedWineIcon(const std::string& signature) {
#ifdef HD_VITRUVIAN
    if (signature.rfind("application/x-vnd.haiway-", 0) == 0) return true;
#endif
    return IsWineSignature(signature);
}

static bool TeamHasUserWindow(team_id team) {
    int32 workspaces = count_workspaces();
    for (int32 ws = 0; ws < workspaces; ++ws) {
        int32* tokens = nullptr;
        int32 count = 0;
        if (BPrivate::get_window_order(ws, &tokens, &count) != B_OK || tokens == nullptr) continue;
        bool found = false;
        for (int32 i = 0; i < count && !found; ++i) {
            client_window_info* info = get_window_info(tokens[i]);
            if (info == nullptr) continue;
            found = info->team == team && info->feel == B_NORMAL_WINDOW_FEEL
                && (info->show_hide_level == 0 || info->is_mini);
            free(info);
        }
        free(tokens);
        if (found) return true;
    }
    return false;
}

// The team that owns the frontmost real window on the current workspace --
// what the user actually sees on top -- skipping hDesktop's own windows, the
// Desktop and other non-normal feels (menus, floating palettes), minimized and
// hidden windows. For Tracker only its folder windows count (layer 3+, the
// same rule the taskbar's dimming uses). -1 if there is none.
//
// Taskbar clicks decide "minimize or bring to front" from this rather than
// from the roster's active app: which app is active at click time depends on
// the focus mode and on the path the pointer took to reach the dock (with
// focus-follows-mouse, every window it crossed became active in turn), while
// the stacking order doesn't.
team_id FrontmostUserWindowTeam() {
    team_id ownTeam = (be_app != nullptr) ? be_app->Team() : -1;
    team_id trackerTeam = -1;
    app_info trackerInfo;
    if (be_roster->GetAppInfo("application/x-vnd.Be-TRAK", &trackerInfo) == B_OK) {
        trackerTeam = trackerInfo.team;
    }

    int32 currentWorkspace = current_workspace();
    int32 count = 0;
    int32* tokens = nullptr;
    if (BPrivate::get_window_order(currentWorkspace, &tokens, &count) != B_OK || tokens == nullptr) {
        return -1;
    }
    team_id front = -1;
    for (int32 i = 0; i < count && front < 0; ++i) { // frontmost first
        client_window_info* info = get_window_info(tokens[i]);
        if (info == nullptr) continue;
        bool candidate = info->team != ownTeam
            && info->feel == B_NORMAL_WINDOW_FEEL
            && !info->is_mini
            && (info->workspaces & (1 << currentWorkspace)) != 0
            && (info->team == trackerTeam ? info->layer >= 3 : info->layer > 0);
        if (candidate) front = info->team;
        free(info);
    }
    free(tokens);
    return front;
}

#endif

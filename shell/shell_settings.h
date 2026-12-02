// The themes' part of a settings message, the same in hDesktop's file and SnakeTracker's: the theme in use, what each theme has
// (widgets, Deskbar hidden), the QNX shelf's closed groups and CD Player, the Deskbar's state before a theme hid it, the Start
// menus' favourites, the docked programs and their icons.
#ifndef SHELL_SETTINGS_H
#define SHELL_SETTINGS_H

#include <Autolock.h>
#include <Message.h>

#include "shell_types.h"
#include "shell_apps.h"

static const char* const kHideDeskbarKeys[kThemeCount] = { "hide_deskbar_default", "hide_deskbar_qnx", "hide_deskbar_qnx_dark",
    "hide_deskbar_xp", "hide_deskbar_xp_dark", "hide_deskbar_11", "hide_deskbar_11_dark" };

static void ShellSaveThemes(BMessage& settings) {
    settings.AddInt32("theme", gTheme);
    if (!gUserDecorator.empty()) settings.AddString("user_decorator", gUserDecorator.c_str());
    for (int t = 0; t < kThemeCount; ++t) settings.AddBool(kHideDeskbarKeys[t], gHideDeskbar[t]);
    for (int t = 0; t < kThemeCount; ++t) settings.AddInt32("theme_widgets", gThemeWidgets[t]);
    {
        BAutolock lock(gDockedLock);
        if (!gQnxMediaApp.empty()) settings.AddString("qnx_media_app", gQnxMediaApp.c_str());
    }
    if (gQnxDeskbar.location >= 0) {
        settings.AddInt32("qnx_deskbar_location", gQnxDeskbar.location);
        settings.AddBool("qnx_deskbar_expanded", gQnxDeskbar.expanded);
        settings.AddBool("qnx_deskbar_autohide", gQnxDeskbar.autoHide);
    }
    {
        BAutolock lock(gDockedLock);
        settings.AddBool("qnx_groups_saved", true);
        for (const auto& group : gQnxClosedGroups) settings.AddString("qnx_closed", group.c_str());
    }
    for (const auto& fav : gFavoritePaths) settings.AddString("favorite_path", fav.c_str());
    SaveDockedApps(settings);
    SaveAppIcons(settings);
}

static void ShellLoadThemes(const BMessage& settings) {
    int32 valInt32;
    bool valBool;
    if (settings.FindInt32("theme", &valInt32) == B_OK)
        gTheme = IsShellTheme(valInt32) ? valInt32 : kThemeDefault;
    {
        const char* decorator = nullptr;
        if (settings.FindString("user_decorator", &decorator) == B_OK) gUserDecorator = decorator;
    }
    for (int t = 0; t < kThemeCount; ++t)
        if (settings.FindBool(kHideDeskbarKeys[t], &valBool) == B_OK) gHideDeskbar[t] = valBool;
    for (int t = 0; t < kThemeCount; ++t)
        gThemeWidgets[t] = settings.FindInt32("theme_widgets", t, &valInt32) == B_OK ? valInt32 : 0;
    if (settings.FindInt32("qnx_deskbar_location", &valInt32) == B_OK) {
        gQnxDeskbar.location = valInt32;
        gQnxDeskbar.expanded = settings.GetBool("qnx_deskbar_expanded", false);
        gQnxDeskbar.autoHide = settings.GetBool("qnx_deskbar_autohide", false);
    }
    {
        const char* mediaApp = nullptr;
        if (settings.FindString("qnx_media_app", &mediaApp) == B_OK) {
            BAutolock lock(gDockedLock);
            gQnxMediaApp = mediaApp;
        }
    }
    if (settings.GetBool("qnx_groups_saved", false)) {
        BAutolock lock(gDockedLock);
        gQnxClosedGroups.clear();
        const char* group = nullptr;
        for (int32 g = 0; settings.FindString("qnx_closed", g, &group) == B_OK; ++g) gQnxClosedGroups.insert(group);
    }
    LoadDockedApps(settings);
    LoadAppIcons(settings);
    const char* favPath;
    gFavoritePaths.clear();
    for (int32 i = 0; settings.FindString("favorite_path", i, &favPath) == B_OK; ++i)
        gFavoritePaths.insert(PreferredProgram(favPath));
}

#endif

// What the theme headers (qnx_theme.h, xp_theme.h, eleven_theme.h, shell_widgets.h) ask of the program that includes them.
// They are included once, after the program has defined these (hDesktop in hdesktop.cpp, SnakeTracker in snake_shell_host.h).
// The names are the same in both, so the theme code is the same file in both.
//
// Settings (shell_types.h, shared): gTheme, gThemeWidgets[], gHideDeskbar[], gQnxClosedGroups, gQnxMediaApp, TaskbarThemeHas().
//
// The programs on the shelf and in the Start menu:
//   struct DockedApp, gDockedApps, gDockedChanges, gDockedLock, DockedLabel(), StableAppPath(), PreferredProgram(),
//   IsReplacedProgram(), kSummitGpuPath/Name, gFavoritePaths (the favourites of the Start menus), DockRequest (a pin asked for)
// The icons:
//   AppIconStamp(), AppIconData(), BitmapFromIconData()
// The running programs:
//   FrontmostUserWindowTeam(), TeamHasUserWindow(), ReadWineLaunch(), IsWineSignature()
// The tray (the Deskbar's items and their pictures, clicks go back to the Deskbar's replicants):
//   AllDeskbarItems(), gLiveTrayPictures/gLiveTrayLock/LiveTrayPicture, TrayItemIsLeftOut(), IsEyesItem(), kDeskbarClockItemId
// The widgets of the taskbars:
//   MakeSystemWorkspacesView(), MakeProcessControllerView(), WorkspacePreviewWindow, CpuMenuArgs, AsyncCpuMenuRunner,
//   SystemWorkspacesBaseWidth(), ProcessControllerBaseWidth(), FittedProcessControllerWidth()
// Looks borrowed from the dock: gDockBackdrop (the wallpaper behind the bar), gWallpaperAccent/gHaveWallpaperAccent,
//   PillPopupMenu, hdTransparentPopupFlag, gCompositor
// The Deskbar kept out of the way: gQnxDeskbar (how it was before it was hidden)
//
// A program that has no dock (SnakeTracker) gives these from its own Deskbar and settings; one that has (hDesktop) from the dock.
// The list below was got by compiling the theme headers on their own (shell/ headers only, nothing of hdesktop.cpp); what the
// compiler still asked for is exactly what a host has to give (2026-12-02):
//   gFavoritePaths, kDeskbarClockItemId, gProcessControllerMissing, gWallpaperAccent, gHaveWallpaperAccent, gCompositor,
//   hdTransparentPopupFlag, SaveConfiguration, OpenSettingsWindow, ForEachProgram, BringClockCalendar, ForwardClickToTrayItem,
//   AllDeskbarItems, LiveTrayPicture, gLiveTrayPictures, gLiveTrayLock, TrayItemIsLeftOut, IsEyesItem,
//   gDockBackdrop, gDockBackdropLock, gDockBackdropSerial, PillPopupMenu, CpuMenuArgs, SystemWorkspacesBaseWidth,
//   ProcessControllerBaseWidth, FittedProcessControllerWidth, MakeSystemWorkspacesView, MakeProcessControllerView,
//   ReadWorkspaceContents, ApplyWorkspacePatches, gActiveWorkspacePreview/WorkspacePreviewWindow, SDL_EVENT_WALLPAPER_CHANGED
// and from the system: app_server's private window calls (get_window_info, get_token_list, do_window_action, do_minimize_team,
// do_bring_to_front_team: headers private/app and private/interface), BVolumeRoster.
#ifndef SHELL_HOST_H
#define SHELL_HOST_H
#endif

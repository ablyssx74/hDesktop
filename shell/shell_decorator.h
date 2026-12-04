// The window decorator that goes with a theme (xfwm_decorators' "Xfwm-qnx", "Xfwm-xp", "Xfwm-11", light and dark): put in use
// when a theme is chosen, and the one in use before given back with the default theme. Shared by hDesktop and SnakeTracker's
// Deskbar.
#ifndef SHELL_DECORATOR_H
#define SHELL_DECORATOR_H

#include <String.h>
#include <DecoratorPrivate.h>
#include <InterfacePrivate.h>

#include <string>

#include "shell_types.h"
#include "qnx_decor.h"

// the decorator that goes with a theme
static const char* ThemeDecoratorName(int32 theme) {
    return theme == kThemeQnxDark ? "Xfwm-qnx-dark" : theme == kThemeXp ? "Xfwm-xp" : theme == kThemeXpDark ? "Xfwm-xp-dark"
        : theme == kThemeEleven ? "Xfwm-11" : theme == kThemeElevenDark ? "Xfwm-11-dark" : "Xfwm-qnx";
}

static bool ThemeDecoratorsInstalled(int32 theme) {
    if (IsOceanTheme(theme)) return true;      // (it has no window frames of its own: the ones in use stay)
    return DecoratorPairInstalled(IsXpTheme(theme) ? "Xfwm-xp" : IsElevenTheme(theme) ? "Xfwm-11" : "Xfwm-qnx");
}

// A theme's decorator comes light and dark: while one of the themes' decorators is the system's, it follows the theme
// chosen here. Any other decorator is left alone.
static void MatchWindowDecorator(int32 theme) {
    if (!IsShellTheme(theme) || IsOceanTheme(theme)) return;
    BString current;             // (the add-on's path)
    if (!BPrivate::get_decorator(current)) return;
    const char* wanted = ThemeDecoratorName(theme);
    BString name = current;
    const int32 slash = name.FindLast('/');
    if (slash >= 0) name.Remove(0, slash + 1);
    if (!IsThemeDecorator(name.String()) || name == wanted) return;
    const std::string other = FindDecorator(wanted, current.String());
    if (!other.empty()) BPrivate::set_decorator(BString(other.c_str()));
}

// A theme chosen in the settings brings its window frames. The decorator in use until then is remembered, and comes back
// with the default theme. One chosen by hand in the meantime stays, and is the one remembered from then on.
static void SwitchWindowDecorator(int32 theme) {
    BString current;             // (the add-on's path, or "Default")
    if (!BPrivate::get_decorator(current)) return;
    BString name = current;
    const int32 slash = name.FindLast('/');
    if (slash >= 0) name.Remove(0, slash + 1);
    const bool aThemes = IsThemeDecorator(name.String());
    if (!aThemes) gUserDecorator = current.String();
    if (IsShellTheme(theme) && !IsOceanTheme(theme)) {
        const std::string wanted = FindDecorator(ThemeDecoratorName(theme), aThemes ? current.String() : nullptr);
        if (!wanted.empty() && wanted != current.String()) BPrivate::set_decorator(BString(wanted.c_str()));
    } else if (aThemes && !gUserDecorator.empty()
            && (gUserDecorator == "Default" || BEntry(gUserDecorator.c_str()).Exists())) {
        BPrivate::set_decorator(BString(gUserDecorator.c_str()));
    }
}

#endif

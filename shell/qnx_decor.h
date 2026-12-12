// The window decorators made to go with the themes, "qnx", "xp" and "11" with their "-dark" ones, in the xfwm_decorators package: what hDesktop
// and the program that fetches it (decor_helper.cpp) both need to know about it.
#ifndef HDESKTOP_QNX_DECOR_H
#define HDESKTOP_QNX_DECOR_H

#include <Entry.h>
#include <FindDirectory.h>
#include <Path.h>

#include <string.h>
#include <string>
#include <vector>

// (SnakeTracker's own build of the helper has its own name and signature)
#ifndef HDESKTOP_DECOR_HELPER_NAME
#define HDESKTOP_DECOR_HELPER_NAME "hDesktopDecorHelper"
#define HDESKTOP_DECOR_HELPER_SIGNATURE "application/x-vnd.hdesktop-decorhelper"
#endif

// The path of an installed decorator of that name, looked for where app_server looks, and beside the one at `near`.
static std::string FindDecorator(const char* name, const char* near = nullptr) {
    std::vector<std::string> folders;
    if (near != nullptr && strrchr(near, '/') != nullptr)
        folders.push_back(std::string(near, strrchr(near, '/') - near));
    for (directory_which which : { B_USER_NONPACKAGED_ADDONS_DIRECTORY, B_SYSTEM_NONPACKAGED_ADDONS_DIRECTORY,
            B_SYSTEM_ADDONS_DIRECTORY }) {
        BPath path;
        if (find_directory(which, &path) != B_OK) continue;
        // (a program of a 32-bit Haiku's secondary architecture, hDesktop with gcc 13, is given the add-ons folder of that one,
        // ".../add-ons/x86": app_server, and the package that holds the decorators, use the primary's, ".../add-ons")
        std::string base = path.Path();
        if (base.size() > 4 && base.compare(base.size() - 4, 4, "/x86") == 0) {
            const std::string primary = base.substr(0, base.size() - 4);
            folders.push_back(primary + "/decorators");
        }
        folders.push_back(base + "/decorators");
    }
    for (const std::string& folder : folders) {
        const std::string path = folder + "/" + name;
        if (BEntry(path.c_str()).Exists()) return path;
    }
    return std::string();
}

// Both of a theme's two, "<name>" and "<name>-dark".
static bool DecoratorPairInstalled(const char* name) {
    return !FindDecorator(name).empty() && !FindDecorator((std::string(name) + "-dark").c_str()).empty();
}

static bool IsThemeDecorator(const char* name) {
    for (const char* ours : { "Xfwm-qnx", "Xfwm-qnx-dark", "Xfwm-xp", "Xfwm-xp-dark", "Xfwm-11", "Xfwm-11-dark" })
        if (strcmp(name, ours) == 0) return true;
    return false;
}

#endif // HDESKTOP_QNX_DECOR_H

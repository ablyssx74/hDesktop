// The window decorator made to go with the QNX theme, "qnx" and "qnx-dark" in the xfwm_decorators package: what hDesktop
// and the program that fetches it (decor_helper.cpp) both need to know about it.
#ifndef HDESKTOP_QNX_DECOR_H
#define HDESKTOP_QNX_DECOR_H

#include <Entry.h>
#include <FindDirectory.h>
#include <Path.h>

#include <string.h>
#include <string>
#include <vector>

#define HDESKTOP_DECOR_HELPER_NAME "hDesktopDecorHelper"
#define HDESKTOP_DECOR_HELPER_SIGNATURE "application/x-vnd.hdesktop-decorhelper"

// The path of an installed decorator of that name, looked for where app_server looks, and beside the one at `near`.
static std::string FindDecorator(const char* name, const char* near = nullptr) {
    std::vector<std::string> folders;
    if (near != nullptr && strrchr(near, '/') != nullptr)
        folders.push_back(std::string(near, strrchr(near, '/') - near));
    for (directory_which which : { B_USER_NONPACKAGED_ADDONS_DIRECTORY, B_SYSTEM_NONPACKAGED_ADDONS_DIRECTORY,
            B_SYSTEM_ADDONS_DIRECTORY }) {
        BPath path;
        if (find_directory(which, &path) == B_OK && path.Append("decorators") == B_OK) folders.push_back(path.Path());
    }
    for (const std::string& folder : folders) {
        const std::string path = folder + "/" + name;
        if (BEntry(path.c_str()).Exists()) return path;
    }
    return std::string();
}

static bool QnxDecoratorsInstalled() {
    return !FindDecorator("Xfwm-qnx").empty() && !FindDecorator("Xfwm-qnx-dark").empty();
}

#endif // HDESKTOP_QNX_DECOR_H

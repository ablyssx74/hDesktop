// hDesktop names Haiku's folders in full. HdPath() gives the same place here: as written on Haiku, mapped on Vitruvian,
// which has its system under /system, the user's home in /home/<name> and no /boot.
#ifndef HD_PATHS_H
#define HD_PATHS_H

#ifndef HD_VITRUVIAN
#define HdPath(literal) (literal)
#else

#include <cstdlib>
#include <map>
#include <string>
#include <FindDirectory.h>
#include <Locker.h>
#include <Autolock.h>
#include <Path.h>

static const char* HdPath(const char* literal) {
    static BLocker lock("hdesktop paths");
    static std::map<std::string, std::string> mapped;
    BAutolock locked(lock);
    auto found = mapped.find(literal);
    if (found != mapped.end()) return found->second.c_str();

    const char* home = getenv("HOME");
    BPath trash;
    const bool haveTrash = find_directory(B_TRASH_DIRECTORY, &trash) == B_OK;
    std::string path = literal;
    auto replace = [&path](const std::string& from, const std::string& to) {
        for (size_t at = path.find(from); at != std::string::npos; at = path.find(from, at + to.size()))
            path.replace(at, from.size(), to);
    };
    replace("/boot/system", "/system");
    replace("/boot/home", home != nullptr ? home : "/root");
    if (haveTrash) replace("/boot/trash", trash.Path());
    if (path == "/boot" || path == "/boot/") path = "/";
    return mapped.emplace(literal, path).first->second.c_str();
}

#endif
#endif

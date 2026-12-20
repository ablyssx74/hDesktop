// The programs on the shelf and in the Start menu, and the icons the user gave them: what the theme taskbars list. Shared by
// hDesktop (its dock) and SnakeTracker (its Deskbar), each saving them in its own settings.
#ifndef SHELL_APPS_H
#define SHELL_APPS_H

#include <Autolock.h>
#include <Entry.h>
#include <Locker.h>
#include <OS.h>
#include <AppFileInfo.h>
#include <Directory.h>
#include <File.h>
#include <Node.h>
#include <NodeInfo.h>
#include <Path.h>
#include <SupportDefs.h>

#include <ctype.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

// =========================================================================
// APPS DOCKED TO HDESKTOP
// =========================================================================
// An app the user docked keeps its icon in the dock while it is not running, dimmed, and a click on it starts it again, the
// way it was started when it was docked.
static std::string LowerCase(std::string text) {
    for (size_t i = 0; i < text.size(); ++i) text[i] = static_cast<char>(tolower(static_cast<unsigned char>(text[i])));
    return text;
}

// Summit with the GPU: the summit_gpu package's "Summit GPU" starts the same browser with what its GPU drawing needs, and
// the running program is just Summit to the system, so a docked Summit would start without it. While that package is
// installed, "Summit GPU" stands in for Summit wherever hDesktop lists or starts programs.
static const char* const kSummitPath = HdPath("/boot/system/apps/Summit");
static const char* const kSummitGpuPath = HdPath("/boot/system/apps/Summit GPU");
static const char* const kSummitGpuName = "Summit GPU";
static const char* const kSummitSignature = "application/x-vnd.Kunanyi-Summit";

static bool IsReplacedProgram(const std::string& path) {
    BEntry entry(path.c_str(), true);        // (a link, as in the Deskbar menu, stands for its program)
    BPath at;
    return entry.InitCheck() == B_OK && entry.GetPath(&at) == B_OK && strcmp(at.Path(), kSummitPath) == 0
        && BEntry(kSummitGpuPath).Exists();
}

static std::string PreferredProgram(const std::string& path) {
    return IsReplacedProgram(path) ? std::string(kSummitGpuPath) : path;
}

struct DockedApp {
    std::string name;                  // in the menu, and the icon's title
    std::string path;                  // a native program's file; for a Windows program, the Wine that ran it
    std::string signature;             // native programs only
    std::vector<std::string> args;     // the arguments after the program
    bool wine = false;
    std::string winePrefix;            // WINEPREFIX (empty: the default one)
    std::string wineImage;             // the program, as Windows names it
    std::string wineCwd;               // its folder, as Windows names it
    std::string wineIcon;              // our copy of its icon
    team_id placeholderId = -1;        // (not saved) the id of its entry while it is not running

    std::string Key() const {
        if (wine) return "wine:" + winePrefix + "|" + LowerCase(wineImage);
        return signature.empty() ? "path:" + path : "sig:" + signature;
    }
};

static std::vector<DockedApp> gDockedApps;
static int32 gDockedChanges = 0;   // goes up when an app is docked or removed (the QNX side bar reads them again)

// A docked app's name as it is shown.
static std::string DockedLabel(const DockedApp& app) {
    return !app.wine && IsReplacedProgram(app.path) ? std::string(kSummitGpuName) : app.name;
}
static BLocker gDockedLock("hDesktop docked apps");

static void AddDockedApp(DockedApp app) {
    static int32 sSerial = 0;
    BAutolock lock(gDockedLock);
    for (size_t i = 0; i < gDockedApps.size(); ++i)
        if (gDockedApps[i].Key() == app.Key()) return;
    app.placeholderId = static_cast<team_id>(-(100 + sSerial++));
    gDockedApps.push_back(app);
}

// Docking a program that is docked already, but from another file (the same program, started through a script that sets
// it up: the system calls both the same program), puts the new file in the old one's place. The icon and the name the
// dock has for it stay; it is how it is started that changes. True when something changed.
static bool ReplaceDockedProgram(const DockedApp& app) {
    if (app.wine) return false;
    BAutolock lock(gDockedLock);
    for (size_t i = 0; i < gDockedApps.size(); ++i) {
        DockedApp& docked = gDockedApps[i];
        if (docked.Key() != app.Key() || docked.wine) continue;
        if (docked.path == app.path) return false;
        docked.path = app.path;
        if (!app.args.empty()) docked.args = app.args;      // (its own arguments stay when this one has none)
        return true;
    }
    return false;
}

// The icons the user gave apps (a dock icon's "Edit Icon"): the picture itself, kept in the settings file under the app's
// name there (DockedApp::Key(), as for a docked app). The stamp tells the dock that an icon it holds is out of date.
struct CustomAppIcon {
    std::vector<uint8> data;    // an HVIF icon, or an image file the translators know
    uint32 stamp = 0;           // (not saved)
};
static std::map<std::string, CustomAppIcon> gAppIcons;     // guarded by gDockedLock

static void SetAppIcon(const std::string& key, const std::vector<uint8>& data) {
    static uint32 sStamp = 0;
    BAutolock lock(gDockedLock);
    if (data.empty()) {
        gAppIcons.erase(key);
        return;
    }
    CustomAppIcon& icon = gAppIcons[key];
    icon.data = data;
    icon.stamp = ++sStamp;
}

static uint32 AppIconStamp(const std::string& key) {
    BAutolock lock(gDockedLock);
    const auto found = gAppIcons.find(key);
    return found == gAppIcons.end() ? 0 : found->second.stamp;
}

static std::vector<uint8> AppIconData(const std::string& key) {
    BAutolock lock(gDockedLock);
    const auto found = gAppIcons.find(key);
    return found == gAppIcons.end() ? std::vector<uint8>() : found->second.data;
}

// The path of a program that stays the same when its package is updated: a team can be known by the place inside the mounted
// package (/packages/<name>-<version>/.self/..., as when a program in a folder of its own, LMMS for one, is started through
// a link in bin), which names the version.
static std::string StableAppPath(const std::string& path) {
    const size_t self = path.find("/.self/");
    if (self == std::string::npos) return path;
    const std::string rest = path.substr(self + 7);
    const char* const bases[2] = { HdPath("/boot/system/"), HdPath("/boot/home/config/") };
    const int first = path.compare(0, 11, HdPath("/boot/home/")) == 0 ? 1 : 0;
    for (int i = 0; i < 2; ++i) {
        const std::string candidate = bases[(first + i) % 2] + rest;
        if (BEntry(candidate.c_str()).Exists()) return candidate;
    }
    return path;
}

// The first lines of a start script (a file that begins with #!), or nothing.
static std::string ScriptText(const BEntry& file) {
    char start[8192];
    BFile script(&file, B_READ_ONLY);
    const ssize_t got = script.InitCheck() == B_OK ? script.Read(start, sizeof(start) - 1) : 0;
    return got > 2 && start[0] == '#' && start[1] == '!' ? std::string(start, got) : std::string();
}

// True when the script names the program called base ("/Firefox" in "$dir/Firefox", not "/Firefox2" or "/Firefox.new").
static bool ScriptNamesProgram(const std::string& text, const std::string& base) {
    if (text.empty() || base.size() < 3) return false;
    for (size_t at = 0; (at = text.find("/" + base, at)) != std::string::npos; at += base.size()) {
        const size_t after = at + 1 + base.size();
        const char next = after < text.size() ? text[after] : ' ';
        if (!(isalnum((unsigned char)next) || next == '_' || next == '-' || next == '.')) return true;
    }
    return false;
}

// Programs like Firefox's are started by a script that copies the Haiway server to ~/config/cache/vos-wine/<Name> and runs
// that: the dock and the system know the copy, not the script. The programs there that the script names.
static std::vector<std::string> ProgramsNamedBy(const std::string& text) {
    std::vector<std::string> found;
    BPath cache;
    if (text.empty() || find_directory(B_USER_CACHE_DIRECTORY, &cache) != B_OK || cache.Append("vos-wine") != B_OK) return found;
    BDirectory directory(cache.Path());
    BEntry entry;
    while (directory.InitCheck() == B_OK && directory.GetNextEntry(&entry) == B_OK) {
        char name[B_FILE_NAME_LENGTH];
        BPath at;
        if (entry.IsFile() && entry.GetName(name) == B_OK && entry.GetPath(&at) == B_OK && ScriptNamesProgram(text, name))
            found.push_back(at.Path());
    }
    return found;
}

// The start script in ~/config/non-packaged/bin that starts the program at the path, when that is a copy of the Haiway server
// the script made (see above) and the dock has no arguments for it: starting the copy by itself opens no window to speak of.
static std::string LauncherScriptOf(const std::string& program) {
    const size_t slash = program.rfind('/');
    if (slash == std::string::npos || slash == 0) return std::string();
    const size_t parent = program.rfind('/', slash - 1);
    if (program.substr(parent == std::string::npos ? 0 : parent + 1, slash - (parent == std::string::npos ? 0 : parent + 1)) != "vos-wine")
        return std::string();
    BPath bin;
    if (find_directory(B_USER_NONPACKAGED_DIRECTORY, &bin) != B_OK || bin.Append("bin") != B_OK) return std::string();
    BDirectory directory(bin.Path());
    BEntry entry;
    while (directory.InitCheck() == B_OK && directory.GetNextEntry(&entry) == B_OK) {
        BPath at;
        if (entry.IsFile() && ScriptNamesProgram(ScriptText(entry), program.substr(slash + 1)) && entry.GetPath(&at) == B_OK)
            return at.Path();
    }
    return std::string();
}

// The key a program's chosen icon (see gAppIcons) is kept under, found from the program's file: its signature, then its
// path, then those of the other programs in its folder when it stands for a folder of its own (Firefox's launcher is not the
// program the dock knows). A start script also stands for the program it starts. Empty: the user has chosen none for it.
static std::string ChosenIconKeyOfProgram(const BEntry& file, const BEntry* folder) {
    std::vector<std::string> keys;
    auto addOwnKeys = [&keys](const BEntry& one) {
        entry_ref ref;
        if (one.GetRef(&ref) != B_OK) return;
        BEntry real(&ref, true);
        BFile program(&real, B_READ_ONLY);
        char signature[B_MIME_TYPE_LENGTH];
        if (program.InitCheck() == B_OK && BAppFileInfo(&program).GetSignature(signature) == B_OK && signature[0] != '\0')
            keys.push_back(std::string("sig:") + signature);
        BPath path;
        if (real.GetPath(&path) == B_OK) keys.push_back("path:" + StableAppPath(path.Path()));
    };
    auto addKeys = [&keys, &addOwnKeys](const BEntry& one) {
        addOwnKeys(one);
        entry_ref ref;
        if (one.GetRef(&ref) != B_OK) return;
        BEntry real(&ref, true);
        const std::string text = ScriptText(real);
        // the program the script starts: its own keys, whether or not the dock holds it just now
        const std::vector<std::string> started = ProgramsNamedBy(text);
        for (size_t i = 0; i < started.size(); ++i) addOwnKeys(BEntry(started[i].c_str()));
        // and a docked app (the dock's key for it) launched from this file or named in it
        BPath path;
        if (text.empty() && real.GetPath(&path) != B_OK) return;
        const std::string stable = real.GetPath(&path) == B_OK ? StableAppPath(path.Path()) : std::string();
        BAutolock lock(gDockedLock);
        for (size_t i = 0; i < gDockedApps.size(); ++i) {
            const DockedApp& docked = gDockedApps[i];
            if (docked.wine || docked.path.empty()) continue;
            const size_t slash = docked.path.rfind('/');
            if (docked.path == stable
                    || ScriptNamesProgram(text, slash == std::string::npos ? docked.path : docked.path.substr(slash + 1)))
                keys.push_back(docked.Key());
        }
    };
    addKeys(file);
    if (folder != nullptr) {
        BDirectory directory(folder);
        BEntry sibling;
        while (directory.InitCheck() == B_OK && directory.GetNextEntry(&sibling) == B_OK)
            if (sibling.IsFile()) addKeys(sibling);
    }
    for (const std::string& key : keys)
        if (AppIconStamp(key) != 0) return key;
    return std::string();
}

// The same for a program given by its path (or a link to one, or a folder of its own with programs in it): all the themes'
// lists and menus use it, so that a chosen icon is shown wherever the program is.
static std::string ChosenIconKeyOfPath(const std::string& path) {
    entry_ref ref;
    BEntry link(path.c_str(), true);
    if (link.GetRef(&ref) != B_OK) return std::string();
    BEntry target(&ref);
    if (target.IsDirectory()) {
        BDirectory directory(&target);
        BEntry inside;
        while (directory.InitCheck() == B_OK && directory.GetNextEntry(&inside) == B_OK) {
            if (!inside.IsFile()) continue;
            const std::string key = ChosenIconKeyOfProgram(inside, nullptr);
            if (!key.empty()) return key;
        }
        return std::string();
    }
    BEntry folder;
    BPath at;
    // (a program in a folder of its own stands for the folder; not the folders that hold all programs)
    const bool inOwnFolder = target.GetParent(&folder) == B_OK && folder.GetPath(&at) == B_OK
        && strcmp(at.Path(), HdPath("/boot/system/apps")) != 0 && strcmp(at.Path(), HdPath("/boot/system/preferences")) != 0
        && strcmp(at.Path(), HdPath("/boot/system/demos")) != 0 && strcmp(at.Path(), HdPath("/boot/system/bin")) != 0
        && strcmp(at.Path(), HdPath("/boot/system")) != 0 && strcmp(at.Path(), HdPath("/boot")) != 0
        && strncmp(at.Path(), HdPath("/boot/home/config/non-packaged/"), 31) != 0;
    return ChosenIconKeyOfProgram(target, inOwnFolder ? &folder : nullptr);
}

static BBitmap* BitmapFromIconData(const std::vector<uint8>& data, int size);     // (shell_icons.h)

// The picture the user chose for the program at the path, size pixels square (the caller's to delete), or nullptr.
static BBitmap* ChosenProgramIcon(const std::string& path, int size) {
    const std::string key = ChosenIconKeyOfPath(path);
    return key.empty() ? nullptr : BitmapFromIconData(AppIconData(key), size);
}

// Wine's own picture of a wine glass (32x32), which a program with no icon of its own gets from Wine and which winewayland saves like
// any other: a dock shows the icon of the Wine program instead, which is sharp at any size. (A hash of its pixels, B_RGBA32.)
static bool IsStockWineIcon(int width, int height, const void* pixels) {
    if (width != 32 || height != 32) return false;
    uint64_t hash = 0xcbf29ce484222325ULL;
    const unsigned char* bytes = static_cast<const unsigned char*>(pixels);
    for (size_t i = 0; i < 32 * 32 * 4; ++i) hash = (hash ^ bytes[i]) * 0x100000001b3ULL;
    return hash == 0xc8e14e7607bf7139ULL;
}

// What a Windows program's team runs: Wine (winewayland) writes it as ~/config/cache/wine-icons/<team>.launch, since the
// command line the system keeps for a team is cut off long before it says which program that is.
static bool ReadWineLaunch(team_id team, DockedApp& app) {
    BPath path;
    if (find_directory(B_USER_CACHE_DIRECTORY, &path) != B_OK) return false;
    char name[64];
    snprintf(name, sizeof(name), "wine-icons/%d.launch", static_cast<int>(team));
    if (path.Append(name) != B_OK) return false;
    struct stat written;
    team_info info;
    if (stat(path.Path(), &written) != 0 || get_team_info(team, &info) != B_OK) return false;
    // (one left by an earlier team that had this number does not count)
    const time_t booted = real_time_clock() - static_cast<time_t>(system_time() / 1000000);
    if (written.st_mtime + 2 < booted + static_cast<time_t>(info.start_time / 1000000)) return false;
    std::ifstream in(path.Path());
    std::string line, image, prefix, cwd, command;
    while (std::getline(in, line)) {
        const size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const std::string key = line.substr(0, tab), value = line.substr(tab + 1);
        if (key == "image") image = value;
        else if (key == "prefix") prefix = value;
        else if (key == "cwd") cwd = value;
        else if (key == "command") command = value;
    }
    if (image.empty()) return false;

    // the arguments: the command line without its first word, split by Windows' rules
    std::vector<std::string> words;
    std::string word;
    bool quoted = false, started = false;
    for (size_t i = 0; i < command.size(); ++i) {
        const char c = command[i];
        if (c == '\\') {
            size_t slashes = 1;
            while (i + slashes < command.size() && command[i + slashes] == '\\') slashes++;
            if (i + slashes < command.size() && command[i + slashes] == '"') {
                word.append(slashes / 2, '\\');
                if (slashes % 2 != 0) { word += '"'; i += slashes; }
                else i += slashes - 1;
            } else {
                word.append(slashes, '\\');
                i += slashes - 1;
            }
            started = true;
        } else if (c == '"') {
            quoted = !quoted;
            started = true;
        } else if ((c == ' ' || c == '\t') && !quoted) {
            if (started) words.push_back(word);
            word.clear();
            started = false;
        } else {
            word += c;
            started = true;
        }
    }
    if (started) words.push_back(word);
    if (!words.empty()) words.erase(words.begin());

    // Steam's windows belong to its web helper: it is Steam that is started
    const std::string lower = LowerCase(image);
    const size_t helper = lower.rfind("\\steamwebhelper.exe");
    const size_t cef = lower.find("\\bin\\cef\\");
    if (helper != std::string::npos && cef != std::string::npos) {
        cwd = image.substr(0, cef);
        image = cwd + "\\steam.exe";
        words.clear();
    }

    app.wine = true;
    app.wineImage = image;
    app.winePrefix = prefix;
    app.wineCwd = cwd;
    app.args = words;
    const size_t slash = image.find_last_of("\\/");
    app.name = slash == std::string::npos ? image : image.substr(slash + 1);
    if (app.name.size() > 4 && LowerCase(app.name.substr(app.name.size() - 4)) == ".exe")
        app.name.resize(app.name.size() - 4);
    if (!app.name.empty() && app.name == LowerCase(app.name))
        app.name[0] = static_cast<char>(toupper(static_cast<unsigned char>(app.name[0])));
    return true;
}

#ifdef HD_VITRUVIAN
// hDesktop started from the UserBootscript has none of the session's variables (XDG_CONFIG_HOME, DBUS_SESSION_BUS_ADDRESS, ...), and
// a program it starts inherits that: Firefox then looks for its profile in the wrong place. The Deskbar is started with them, so
// the ones missing are taken from it (once it is up).
static void ImportSessionEnvironment() {
    if (getenv("XDG_CONFIG_HOME") != nullptr) return;
    const team_id deskbar = be_roster->TeamFor("application/x-vnd.Be-TSKB");
    if (deskbar < 0) return;
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/environ", static_cast<int>(deskbar));
    FILE* file = fopen(path, "r");
    if (file == nullptr) return;
    std::string all;
    char block[4096];
    size_t got;
    while ((got = fread(block, 1, sizeof(block), file)) > 0) all.append(block, got);
    fclose(file);
    size_t at = 0;
    while (at < all.size()) {
        const size_t end = all.find('\0', at);
        const std::string entry = all.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? all.size() : end + 1;
        const size_t equals = entry.find('=');
        if (equals == std::string::npos || equals == 0) continue;
        const std::string name = entry.substr(0, equals);
        if (name == "PATH" || name == "PWD" || name == "OLDPWD" || name == "SHLVL" || name == "_" || name == "JANUS_READY_FD"
                || name.compare(0, 5, "SUDO_") == 0)
            continue;
        setenv(name.c_str(), entry.c_str() + equals + 1, 0);
    }
}
#endif

// Starts a docked app the way it was docked.
static void LaunchDockedApp(const DockedApp& app) {
    status_t result = B_ENTRY_NOT_FOUND;
#ifdef HD_VITRUVIAN
    if (!app.wine) ImportSessionEnvironment();
#endif
    if (app.wine) {
        // the Wine that ran it, if it is still there
        const std::string loader = BEntry(app.path.c_str()).Exists() ? app.path : std::string(HdPath("/boot/system/bin/wine"));
        std::vector<std::string> words;
        words.push_back(loader);
        words.push_back("start");
        if (!app.wineCwd.empty()) {
            words.push_back("/d");
            words.push_back(app.wineCwd);
        }
        words.push_back(app.wineImage);
        words.insert(words.end(), app.args.begin(), app.args.end());
        std::vector<std::string> variables;
        for (char** variable = environ; *variable != nullptr; ++variable)
            if (strncmp(*variable, "WINEPREFIX=", 11) != 0) variables.push_back(*variable);
        if (!app.winePrefix.empty()) variables.push_back("WINEPREFIX=" + app.winePrefix);
        std::vector<const char*> argv, envp;
        for (size_t i = 0; i < words.size(); ++i) argv.push_back(words[i].c_str());
        argv.push_back(nullptr);
        for (size_t i = 0; i < variables.size(); ++i) envp.push_back(variables[i].c_str());
        envp.push_back(nullptr);
        const thread_id thread = load_image(static_cast<int32>(words.size()), argv.data(), envp.data());
        result = thread >= 0 ? resume_thread(thread) : static_cast<status_t>(thread);
    } else {
        std::vector<const char*> argv;
        for (size_t i = 0; i < app.args.size(); ++i) argv.push_back(app.args[i].c_str());
        std::string path = PreferredProgram(app.path);
        // (a running Summit is only brought forward: its stand-in would start another)
        if (path != app.path && argv.empty()) {
            const team_id running = be_roster->TeamFor(kSummitSignature);
            if (running >= 0 && be_roster->ActivateApp(running) == B_OK) return;
        }
        // a Haiway server copy docked without arguments: the script that made it is what starts the program
        if (path == app.path && argv.empty()) {
            const std::string script = LauncherScriptOf(app.path);
            if (!script.empty()) path = script;
        }
        entry_ref ref;
        BEntry entry(path.c_str(), true);
        if (entry.Exists() && entry.GetRef(&ref) == B_OK) {
            result = argv.empty() ? be_roster->Launch(&ref)
                : be_roster->Launch(&ref, static_cast<int>(argv.size()), argv.data());
        } else if (!app.signature.empty()) {
            // (moved since it was docked: the system may know where it is now)
            result = argv.empty() ? be_roster->Launch(app.signature.c_str())
                : be_roster->Launch(app.signature.c_str(), static_cast<int>(argv.size()), argv.data());
        }
        if (result == B_ALREADY_RUNNING) result = B_OK;
    }
    if (result != B_OK) {
        BString text;
        text.SetToFormat("\"%s\" could not be started: %s", app.name.c_str(), strerror(result));
        BAlert* alert = new BAlert("hDesktop", text.String(), "OK", nullptr, nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
        alert->Go(nullptr);
    }
}

// What a dock icon's right-click menu asks the main loop to do (the list and the textures are its own).
struct DockRequest {
    bool add = false;
    DockedApp app;       // add
    std::string key;     // remove
    std::string separator;   // a separator to put in or take away (see gSeparatorsOff)
    std::string iconKey;     // an app's icon to change (see gAppIcons) ...
    std::vector<uint8> icon; // ... to this picture; empty: back to its own
};

// The programs the app drawer shows, one by one: what the user put in their Deskbar menu, then those of the system's apps,
// demos and preferences folders (a program in a folder of its own stands for that folder): the entry, a name to use instead
// of its own (or none), and its folder. An item of the user's stands in for a system one of the same name, or for the same
// file. An entry that is a folder is shown as one.

// One of the user's Deskbar menu folders (deskbar/menu). Its sorting folders (Applications, Preferences...) are looked into;
// anything else in it, a program, a folder or a link to one, is an item of its own, under the name it has there.
template<typename Add>
static void ForEachUserMenuEntry(const BDirectory& from, bool top, Add add) {
    BDirectory dir(from);
    dir.Rewind();
    BEntry entry;
    while (dir.GetNextEntry(&entry) == B_OK) {
        char name[B_FILE_NAME_LENGTH];
        if (entry.GetName(name) != B_OK || name[0] == '.') continue;
        if (top && entry.IsDirectory() && (strcmp(name, "Applications") == 0 || strcmp(name, "Preferences") == 0
                || strcmp(name, "Demos") == 0 || strcmp(name, "Desktop applets") == 0)) {
            ForEachUserMenuEntry(BDirectory(&entry), false, add);
            continue;
        }
        entry_ref ref;
        if (entry.GetRef(&ref) != B_OK) continue;
        BEntry target(&ref, true);      // (a link: what it leads to; one that leads nowhere is left out)
        if (target.InitCheck() != B_OK || !target.Exists()) continue;
        add(target, static_cast<const char*>(name));
    }
}

template<typename Add>
static void ForEachProgram(Add add) {
    std::set<std::string> names, files;     // what the user's menu already has
    const auto lower = [](std::string text) {
        for (char& c : text) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return text;
    };

    // The Deskbar menus of the user's: what they added themselves (settings: the one of these that can be written to by hand
    // on a packaged system), then what their unpackaged and packaged programs put there.
#ifdef HD_VITRUVIAN
    // (and the system's: a package there links a program, or a folder that is shown as one with its menu, as in the Deskbar's
    // Applications menu; a program that the apps folder has too is only listed once)
    const directory_which menus[] = { B_USER_SETTINGS_DIRECTORY, B_USER_NONPACKAGED_DATA_DIRECTORY, B_USER_DATA_DIRECTORY,
        B_SYSTEM_DATA_DIRECTORY };
#else
    const directory_which menus[] = { B_USER_SETTINGS_DIRECTORY, B_USER_NONPACKAGED_DATA_DIRECTORY, B_USER_DATA_DIRECTORY };
#endif
    for (const directory_which which : menus) {
        BPath menu;
        if (find_directory(which, &menu) != B_OK || menu.Append("deskbar/menu") != B_OK) continue;
        ForEachUserMenuEntry(BDirectory(menu.Path()), true, [&](BEntry& entry, const char* name) {
            BPath at;
            if (entry.GetPath(&at) != B_OK) return;
            // (both lists must be kept up: the same name or the same file only once)
            const bool newName = names.insert(lower(name)).second;
            if (!files.insert(at.Path()).second || !newName) return;
            add(entry, name, static_cast<BEntry*>(nullptr));
        });
    }

    const auto addSystem = [&](BEntry& entry, const char* name, BEntry* parent) {
        char own[B_FILE_NAME_LENGTH] = {0};
        if (name == nullptr && entry.GetName(own) != B_OK) return;
        BPath at;
        if (entry.GetPath(&at) != B_OK) return;
        if (names.count(lower(name != nullptr ? name : own)) != 0 || files.count(at.Path()) != 0) return;
        add(entry, name, parent);
    };

	    const char* paths[] = { HdPath("/boot/system/apps"), HdPath("/boot/system/demos"), HdPath("/boot/system/preferences") };

	    for (int p = 0; p < 3; p++) {
	        BDirectory dir(paths[p]);
	        if (dir.InitCheck() != B_OK) continue;

	        BEntry entry;
	        while (dir.GetNextEntry(&entry) == B_OK) {
	            if (entry.IsDirectory()) {
	                char folderName[B_FILE_NAME_LENGTH];
	                if (entry.GetName(folderName) != B_OK) continue;

	                BDirectory subDir(&entry);
	                if (subDir.InitCheck() == B_OK) {
	                    BEntry subEntry;

	                    // Track choices across the folder inspection sweep
	                    BEntry bestAppEntry;
	                    char bestAppName[B_FILE_NAME_LENGTH] = {0};
	                    while (subDir.GetNextEntry(&subEntry) == B_OK) {
	                        char subName[B_FILE_NAME_LENGTH];
	                        if (subEntry.GetName(subName) != B_OK) continue;

	                        BNode subNode(&subEntry);
	                        BNodeInfo subNodeInfo(&subNode);
	                        char mimeType[B_MIME_TYPE_LENGTH] = {0};
	                        subNodeInfo.GetType(mimeType);

	                        // Is this an executable file or a wrapper matching the folder metadata name?
	                        if (strcmp(mimeType, "application/x-vnd.Be-elfexecutable") == 0 ||
	                            strcmp(mimeType, "text/x-source-code") == 0 || // Catch shell script wrappers
	                            strstr(subName, folderName) != nullptr) {

	                            // Check if this specific item contains the vector icon asset
	                            attr_info attrInfo;
								if (subNode.GetAttrInfo("BEOS:ICON", &attrInfo) == B_OK) {
								    bestAppEntry = subEntry;
								    strncpy(bestAppName, subName, B_FILE_NAME_LENGTH);
								    break;
								}
	                            // Backup: Save the first binary we encounter if no custom icon wrapper presents itself
	                            if (bestAppName[0] == '\0') {
	                                bestAppEntry = subEntry;
	                                strncpy(bestAppName, subName, B_FILE_NAME_LENGTH);
	                            }
	                        }
	                    }

	                    // If we found a valid launcher target inside the folder, register it!
	                    if (bestAppName[0] != '\0') {
	                        addSystem(bestAppEntry, static_cast<const char*>(bestAppName), &entry);
	                    } else {
	                        // Fallback: Show the parent folder itself if completely empty of executables
	                        addSystem(entry, static_cast<const char*>(folderName), static_cast<BEntry*>(nullptr));
	                    }
	                }
	            }
	            else {
	                // Top level system preferences and apps (but one that another stands in for)
	                BPath at;
	                if (entry.GetPath(&at) == B_OK && IsReplacedProgram(at.Path())) continue;
	                addSystem(entry, static_cast<const char*>(nullptr), static_cast<BEntry*>(nullptr));
	            }
	        }
	    }
}

// Kept in the settings message of the program that has them (hDesktop's, SnakeTracker's).
static void SaveAppIcons(BMessage& settings) {
    BAutolock lock(gDockedLock);
    for (const auto& icon : gAppIcons) {
        BMessage entry;
        entry.AddString("app", icon.first.c_str());
        entry.AddData("picture", B_RAW_TYPE, icon.second.data.data(), icon.second.data.size(), false);
        settings.AddMessage("app_icon", &entry);
    }
}

static void LoadAppIcons(const BMessage& settings) {
    {
        BAutolock lock(gDockedLock);
        gAppIcons.clear();
    }
    BMessage entry;
    for (int32 i = 0; settings.FindMessage("app_icon", i, &entry) == B_OK; ++i) {
        const char* app = nullptr;
        const void* data = nullptr;
        ssize_t size = 0;
        if (entry.FindString("app", &app) != B_OK || entry.FindData("picture", B_RAW_TYPE, &data, &size) != B_OK || size <= 0)
            continue;
        const uint8* bytes = static_cast<const uint8*>(data);
        SetAppIcon(app, std::vector<uint8>(bytes, bytes + size));
    }
}

static void SaveDockedApps(BMessage& settings) {
    BAutolock lock(gDockedLock);
    for (size_t i = 0; i < gDockedApps.size(); ++i) {
        const DockedApp& app = gDockedApps[i];
        BMessage entry;
        entry.AddString("name", app.name.c_str());
        entry.AddString("path", app.path.c_str());
        entry.AddString("signature", app.signature.c_str());
        for (size_t a = 0; a < app.args.size(); ++a) entry.AddString("arg", app.args[a].c_str());
        entry.AddBool("wine", app.wine);
        entry.AddString("wine_prefix", app.winePrefix.c_str());
        entry.AddString("wine_image", app.wineImage.c_str());
        entry.AddString("wine_cwd", app.wineCwd.c_str());
        entry.AddString("wine_icon", app.wineIcon.c_str());
        settings.AddMessage("docked_app", &entry);
    }
}

static void LoadDockedApps(const BMessage& settings) {
    {
        BAutolock lock(gDockedLock);
        gDockedApps.clear();
    }
    BMessage entry;
    for (int32 i = 0; settings.FindMessage("docked_app", i, &entry) == B_OK; ++i) {
        DockedApp app;
        auto text = [&entry](const char* field) {
            const char* value = nullptr;
            return std::string(entry.FindString(field, &value) == B_OK ? value : "");
        };
        app.name = text("name");
        app.path = text("path");
        app.signature = text("signature");
        const char* arg = nullptr;
        for (int32 a = 0; entry.FindString("arg", a, &arg) == B_OK; ++a) app.args.push_back(arg);
        if (entry.FindBool("wine", &app.wine) != B_OK) app.wine = false;
        app.winePrefix = text("wine_prefix");
        app.wineImage = text("wine_image");
        app.wineCwd = text("wine_cwd");
        app.wineIcon = text("wine_icon");
        if (!app.name.empty() && !app.path.empty()) AddDockedApp(app);
    }
}

#endif

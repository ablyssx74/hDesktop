// The window frames that go with the themes of the Linux build (linux/decor): put in use when a theme is chosen, and the ones
// in use before given back with the default theme. They are drawn by hDesktop's own window decoration for KWin (linux/frames),
// so they are there on Plasma, where that was built and installed.
//
// This file is part of hdesktop_linux.cpp (included there, once, before linux/shell_themes.h).

#ifndef HDESKTOP_LINUX_SHELL_DECOR_H
#define HDESKTOP_LINUX_SHELL_DECOR_H

static const char* const kFramesPlugin = "org.kde.hdesktop.frames";
static const char* const kFramesGroup = "org.kde.kdecoration2";

// the frames that go with a theme, or null
static const char* ThemeFrames(int theme) {
    switch (theme) {
        case kShellXp: return "xp";
        case kShellXpDark: return "xp-dark";
        case kShellEleven: return "11";
        case kShellElevenDark: return "11-dark";
        case kShellQnx: return "qnx";
        case kShellQnxDark: return "qnx-dark";
        case kShellDock: return gSettings.haikuFrames ? "b6+r" : nullptr;      // (the Haiku frames, shipped like the others)
        default: return nullptr;
    }
}

static bool FramesPluginInstalled() {
    std::vector<std::string> folders = {"/usr/lib/qt6/plugins", "/usr/lib64/qt6/plugins", "/usr/local/lib/qt6/plugins",
        "/usr/lib/x86_64-linux-gnu/qt6/plugins", "/usr/lib/aarch64-linux-gnu/qt6/plugins"};
    if (const char* more = g_getenv("QT_PLUGIN_PATH")) {
        gchar** parts = g_strsplit(more, ":", -1);
        for (int i = 0; parts[i] != nullptr; ++i)
            if (parts[i][0] != 0) folders.push_back(parts[i]);
        g_strfreev(parts);
    }
    for (const std::string& folder : folders) {
        const std::string path = folder + "/org.kde.kdecoration3/" + kFramesPlugin + ".so";
        if (g_file_test(path.c_str(), G_FILE_TEST_EXISTS)) return true;
    }
    return false;
}

// where the decoration looks for its themes
static bool FramesThemeInstalled(const char* name) {
    auto there = [name](const char* data) {
        const std::string path = std::string(data) + "/hdesktop/frames/" + name + "/themerc";
        return g_file_test(path.c_str(), G_FILE_TEST_EXISTS) != FALSE;
    };
    if (there(g_get_user_data_dir())) return true;
    for (const char* const* data = g_get_system_data_dirs(); *data != nullptr; ++data)
        if (there(*data)) return true;
    return false;
}

static bool ThemeFramesAvailable(int theme) {
    const char* name = ThemeFrames(theme);
    return name != nullptr && FramesPluginInstalled() && FramesThemeInstalled(name);
}

// KWin's choice of window decoration as the user's own settings have it (empty: not set there).
struct WindowFrames {
    std::string library, theme;
    bool Ours() const { return library == kFramesPlugin; }
};

static WindowFrames ReadWindowFrames() {
    WindowFrames frames;
    const std::string text = ReadFile(std::string(g_get_user_config_dir()) + "/kwinrc");
    const std::string group = std::string("[") + kFramesGroup + "]";
    bool inside = false;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = Trim(text.substr(at, end - at));
        at = end + 1;
        if (!line.empty() && line[0] == '[') inside = line == group;
        else if (inside && line.rfind("library=", 0) == 0) frames.library = line.substr(8);
        else if (inside && line.rfind("theme=", 0) == 0) frames.theme = line.substr(6);
    }
    return frames;
}

static void WriteWindowFrames(const WindowFrames& frames) {
    auto write = [](const char* key, const std::string& value) {
        std::vector<const char*> command = {"kwriteconfig6", "--file", "kwinrc", "--group", kFramesGroup, "--key", key};
        if (value.empty()) command.push_back("--delete");
        command.push_back(value.c_str());
        command.push_back(nullptr);
        g_spawn_sync(nullptr, const_cast<char**>(command.data()), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr);
    };
    write("library", frames.library);
    write("theme", frames.theme);
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus != nullptr) {
        g_dbus_connection_call(bus, "org.kde.KWin", "/KWin", "org.kde.KWin", "reconfigure", nullptr, nullptr,
            G_DBUS_CALL_FLAGS_NO_AUTO_START, 3000, nullptr, nullptr, nullptr);
        g_object_unref(bus);
    }
}

// A theme chosen in the settings (`chosen`) brings its window frames; the default theme brings the Haiku ones (b6+r) unless the
// settings say otherwise. The ones in use until then are remembered, and come back when the Haiku frames are turned off;
// ones chosen by hand in the meantime stay, and are the ones remembered from then on. At the start (not `chosen`) frames are
// only changed if they are a theme's already, or the Haiku frames are asked for and the ones in use are not ours.
static void SwitchWindowFrames(bool chosen) {
    if (!OnKdePlasma()) return;
    const WindowFrames now = ReadWindowFrames();
    if (!chosen && !now.Ours() && !(gSettings.theme == kShellDock && gSettings.haikuFrames)) return;
    if (ThemeFramesAvailable(gSettings.theme)) {
        if (!now.Ours()) {
            gSettings.userFrames = now.library + "|" + now.theme;
            SaveConfiguration();
        }
        const WindowFrames wanted{kFramesPlugin, ThemeFrames(gSettings.theme)};
        if (now.library != wanted.library || now.theme != wanted.theme) WriteWindowFrames(wanted);
    } else if (gSettings.theme == kShellDock && chosen && now.Ours() && !gSettings.haikuFrames) {
        const size_t bar = gSettings.userFrames.find('|');
        WindowFrames before;
        if (bar != std::string::npos)
            before = WindowFrames{gSettings.userFrames.substr(0, bar), gSettings.userFrames.substr(bar + 1)};
        WriteWindowFrames(before);
    }
}

#endif   // HDESKTOP_LINUX_SHELL_DECOR_H

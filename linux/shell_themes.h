// The themes of the Linux build that stand in place of the dock (linux/xp_theme.h, linux/eleven_theme.h): putting them up
// and taking them down, and moving Plasma's panel out of their way.
//
// This file is part of hdesktop_linux.cpp (included there, once, after the themes).

#ifndef HDESKTOP_LINUX_SHELL_THEMES_H
#define HDESKTOP_LINUX_SHELL_THEMES_H

// ---- Plasma's panels -------------------------------------------------------
// A theme's taskbar takes the foot of the screen, where Plasma's panel usually is. While a theme is on, a panel there is
// moved to the top edge and hidden until the pointer touches that edge; "Default" puts it back as it was. What was moved
// is written to the settings first, so that it is also put back after a crash.
static std::string PlasmaScript(const std::string& script, bool wait, std::function<void(bool, const std::string&)> done) {
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus == nullptr) {
        if (done) done(false, std::string());
        return std::string();
    }
    std::string answer;
    if (wait) {
        GVariant* reply = g_dbus_connection_call_sync(bus, "org.kde.plasmashell", "/PlasmaShell", "org.kde.PlasmaShell",
            "evaluateScript", g_variant_new("(s)", script.c_str()), G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NO_AUTO_START,
            3000, nullptr, nullptr);
        if (reply != nullptr) {
            const char* text = nullptr;
            g_variant_get(reply, "(&s)", &text);
            answer = text != nullptr ? text : "";
            g_variant_unref(reply);
        }
        if (done) done(reply != nullptr, answer);
    } else {
        auto* then = new std::function<void(bool, const std::string&)>(std::move(done));
        g_dbus_connection_call(bus, "org.kde.plasmashell", "/PlasmaShell", "org.kde.PlasmaShell", "evaluateScript",
            g_variant_new("(s)", script.c_str()), G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, nullptr,
            [](GObject* source, GAsyncResult* result, gpointer data) {
                auto* then = static_cast<std::function<void(bool, const std::string&)>*>(data);
                GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
                const char* text = nullptr;
                if (reply != nullptr) g_variant_get(reply, "(&s)", &text);
                if (*then) (*then)(reply != nullptr, text != nullptr ? text : "");
                if (reply != nullptr) g_variant_unref(reply);
                delete then;
            }, then);
    }
    g_object_unref(bus);
    return answer;
}

// "id:hiding;..." as a map
static std::map<int, std::string> SavedPanels(const std::string& text) {
    std::map<int, std::string> panels;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find(';', at);
        if (end == std::string::npos) end = text.size();
        const std::string one = text.substr(at, end - at);
        const size_t colon = one.find(':');
        if (colon != std::string::npos) {
            const std::string hiding = one.substr(colon + 1);
            // (these words go into a script: only Plasma's own)
            if (hiding == "none" || hiding == "autohide" || hiding == "dodgewindows" || hiding == "windowsgobelow")
                panels[atoi(one.c_str())] = hiding;
        }
        at = end + 1;
    }
    return panels;
}

static int gPlasmaTries = 0;

static void MovePlasmaPanels() {
    if (!OnKdePlasma() || !ThemedShell()) return;
    // (first only asked which are at the foot, so that they are on record before anything is changed)
    PlasmaScript("var o=[];var p=panels();for(var i=0;i<p.length;++i)if(p[i].location=='bottom')o.push(p[i].id+':'+p[i].hiding);"
        "print(o.join(';'));", false, [](bool answered, const std::string& found) {
        if (!ThemedShell()) return;
        if (!answered) {      // (at login the Plasma shell may not be up yet)
            if (++gPlasmaTries < 30) RunAfter(2000, []() { MovePlasmaPanels(); });
            return;
        }
        std::map<int, std::string> panels = SavedPanels(gSettings.plasmaPanels);
        const std::map<int, std::string> now = SavedPanels(Trim(found));
        if (now.empty()) return;
        std::string ids;
        for (const auto& panel : now) {
            panels[panel.first] = panel.second;
            ids += (ids.empty() ? "" : ",") + std::to_string(panel.first);
        }
        gSettings.plasmaPanels.clear();
        for (const auto& panel : panels) gSettings.plasmaPanels += std::to_string(panel.first) + ":" + panel.second + ";";
        SaveConfiguration();
        PlasmaScript("var m=[" + ids + "];var p=panels();for(var i=0;i<p.length;++i)if(m.indexOf(p[i].id)>=0)"
            "{p[i].location='top';p[i].hiding='autohide';}", false, nullptr);
    });
}

static void RestorePlasmaPanels(bool wait) {
    const std::map<int, std::string> panels = SavedPanels(gSettings.plasmaPanels);
    if (!OnKdePlasma() || panels.empty()) return;
    std::string list;
    for (const auto& panel : panels) list += (list.empty() ? "" : ",") + std::to_string(panel.first) + ":'" + panel.second + "'";
    PlasmaScript("var m={" + list + "};var p=panels();for(var i=0;i<p.length;++i)if(m[p[i].id]!==undefined)"
        "{p[i].location='bottom';p[i].hiding=m[p[i].id];}", wait, [](bool answered, const std::string&) {
        if (!answered) return;      // (kept, for the next start)
        gSettings.plasmaPanels.clear();
        SaveConfiguration();
    });
}

// ---- The theme in place of the dock ----------------------------------------
static void RedrawTheme() {
    if (XpTheme::sBar) XpTheme::sBar->Redraw();
    if (XpTheme::sStart) XpTheme::sStart->Redraw();
    if (QnxTheme::sShelf) QnxTheme::sShelf->Redraw();
}

// Puts up (or takes down) what the settings ask for; called at the start and whenever they change.
static bool ElevenStyle(int theme) { return theme == kShellEleven || theme == kShellElevenDark; }
static bool QnxStyle(int theme) { return theme == kShellQnx || theme == kShellQnxDark; }

// which style's taskbar a theme has
static int StyleOf(int theme) { return theme == kShellDock ? 0 : ElevenStyle(theme) ? 2 : QnxStyle(theme) ? 3 : 1; }

// hDeskbar hides itself while a theme's taskbar is up (it has one of its own): a file in the runtime folder says so, holding the
// process number of this program (hDeskbar checks that it is still running, for a stop that left the file).
static void PublishShellTheme(bool shown) {
    const char* runtime = g_getenv("XDG_RUNTIME_DIR");
    if (runtime == nullptr) return;
    gchar* path = g_build_filename(runtime, "hdesktop-shell-theme", nullptr);
    if (shown) {
        gchar* pid = g_strdup_printf("%d\n", static_cast<int>(getpid()));
        g_file_set_contents(path, pid, -1, nullptr);
        g_free(pid);
    } else {
        unlink(path);
    }
    g_free(path);
}

static void TakeDownTaskbar() {
    if (!XpTheme::sBar) return;
    XpTheme::CloseStartMenu();
    if (QnxTheme::sShelf) {
        QnxTheme::Shelf* shelf = QnxTheme::sShelf.release();
        RunLater([shelf]() { delete shelf; });
    }
    XpTheme::Taskbar* gone = XpTheme::sBar.release();
    gMenus.CloseAll();
    RunLater([gone]() { delete gone; });
    CloseAppDrawer();
}

static void ApplyTheme() {
    static int applied = kShellDock;
    static int framesFor = -1;          // the theme the window frames were last seen to for
    if (framesFor != gSettings.theme) {
        SwitchWindowFrames(framesFor != -1);
        framesFor = gSettings.theme;
    }
    if (ThemedShell()) {
        if (StyleOf(applied) != StyleOf(gSettings.theme)) TakeDownTaskbar();      // (another style's bar)
        if (!XpTheme::sBar) {
            if (ElevenStyle(gSettings.theme)) XpTheme::sBar = std::make_unique<ElevenTheme::Taskbar>();
            else if (QnxStyle(gSettings.theme)) XpTheme::sBar = std::make_unique<QnxTheme::Taskbar>();
            else XpTheme::sBar = std::make_unique<XpTheme::Taskbar>();
            XpTheme::sBar->onClosed = []() {      // (its screen went away)
                XpTheme::sBar.reset();
                RunAfter(500, []() { ApplyTheme(); });
            };
        }
        // (made after the taskbar, so that the shelf ends where that begins)
        if (QnxStyle(gSettings.theme) && !QnxTheme::sShelf) QnxTheme::sShelf = std::make_unique<QnxTheme::Shelf>();
        XpTheme::sBar->ForgetIcons();
        if (applied != gSettings.theme) {
            XpTheme::CloseStartMenu();
            CloseAppDrawer();
        }
        if (applied == kShellDock) {
            gPlasmaTries = 0;
            MovePlasmaPanels();
        }
        RedrawTheme();
        PublishShellTheme(true);
    } else {
        TakeDownTaskbar();
        RestorePlasmaPanels(false);
        PublishShellTheme(false);
    }
    applied = gSettings.theme;
}

// On the way out.
static void LeaveTheme() {
    PublishShellTheme(false);
    XpTheme::sStart.reset();
    QnxTheme::sShelf.reset();
    XpTheme::sBar.reset();
    RestorePlasmaPanels(true);
}

#endif   // HDESKTOP_LINUX_SHELL_THEMES_H

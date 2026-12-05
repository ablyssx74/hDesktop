// The "QNX" themes of the Linux build: in place of the dock, the desktop of QNX Neutrino 6 (Photon): a shelf down the right
// edge of the screen, with the programs in groups that open and close and its panels at the bottom (System Monitor, CD
// Player, World View), and a taskbar along the bottom edge with the Launch button and its cascading menu, a button for every
// program, the tray and the clock. Light, and a dark one. The pictures are hDesktop's own; nothing of QNX's is used.
//
// The layout and the colours are those of shell/qnx_theme.h, the Haiku build's. The taskbar's behaviour (clicks, menus,
// overlays) is that of the XP style's, which this one is made from.
//
// This file is part of hdesktop_linux.cpp (included there, once, after linux/xp_theme.h).

#ifndef HDESKTOP_LINUX_QNX_THEME_H
#define HDESKTOP_LINUX_QNX_THEME_H

namespace QnxTheme {

namespace xp = XpTheme;

static const int kBarHeight = 28, kShelfWidth = 150;
static const double kRow = 24, kHeader = 19, kMenuRow = 22, kMenuGap = 8;

struct Colours {
    RGBA panel, light, dark, edge, well, text, hover, meter, active, blue, current, mini, rim, select, tray, task, pressed;
};

static bool Dark() { return gSettings.theme == kShellQnxDark; }

static Colours Palette() {
    using xp::Rgb;
    static const Colours day = {
        Rgb(214, 214, 214), Rgb(244, 244, 244), Rgb(150, 150, 150), Rgb(70, 70, 70), Rgb(190, 190, 190), Rgb(0, 0, 0),
        Rgb(232, 232, 232), Rgb(175, 196, 175), Rgb(255, 255, 255), Rgb(66, 108, 150), Rgb(96, 140, 184), Rgb(244, 244, 244),
        Rgb(255, 255, 255), Rgb(168, 182, 204), Rgb(104, 118, 138), Rgb(228, 228, 228), Rgb(108, 124, 192)
    };
    static const Colours night = {
        Rgb(52, 54, 58), Rgb(88, 91, 97), Rgb(24, 25, 28), Rgb(6, 6, 8), Rgb(30, 31, 35), Rgb(224, 226, 230),
        Rgb(68, 71, 78), Rgb(58, 112, 74), Rgb(34, 36, 41), Rgb(30, 50, 74), Rgb(54, 92, 134), Rgb(142, 148, 158),
        Rgb(150, 170, 196), Rgb(62, 84, 120), Rgb(78, 90, 108), Rgb(42, 44, 49), Rgb(62, 82, 138)
    };
    return Dark() ? night : day;
}

static HRect Box(double x, double y, double w, double h) {
    return HRect{static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + w), static_cast<float>(y + h)};
}

// the four lines of a box's edge: one colour at the top and left, one at the bottom and right
static void Edges(cairo_t* cr, const HRect& r, RGBA first, RGBA last) {
    xp::Fill(cr, r.left, r.top, r.Width(), 1, first);
    xp::Fill(cr, r.left, r.top, 1, r.Height(), first);
    xp::Fill(cr, r.left, r.bottom - 1, r.Width(), 1, last);
    xp::Fill(cr, r.right - 1, r.top, 1, r.Height(), last);
}

static void Raised(cairo_t* cr, const HRect& r, RGBA fill, bool pressed = false) {
    const Colours c = Palette();
    xp::Fill(cr, r.left, r.top, r.Width(), r.Height(), fill);
    Edges(cr, r, pressed ? c.dark : c.light, pressed ? c.light : c.dark);
}

// The two lines of a recess round an area: shade at the top and left, light at the bottom and right.
static void Recess(cairo_t* cr, const HRect& r) {
    const Colours c = Palette();
    Edges(cr, r, c.dark, c.light);
    const RGBA deep = xp::Toward(c.dark, c.edge, 0.43);
    xp::Fill(cr, r.left + 1, r.top + 1, r.Width() - 2, 1, deep);
    xp::Fill(cr, r.left + 1, r.top + 1, 1, r.Height() - 2, deep);
}

static void Sunken(cairo_t* cr, const HRect& r, RGBA fill) {
    xp::Fill(cr, r.left, r.top, r.Width(), r.Height(), fill);
    Recess(cr, r);
}

static void Text(cairo_t* cr, const std::string& text, double x, double middle, double width, RGBA colour, double size = 12,
    bool bold = false) {
    xp::Text(cr, text, x, middle, width, colour, size, bold, false);
}

static void Triangle(cairo_t* cr, double x1, double y1, double x2, double y2, double x3, double y3) {
    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, x2, y2);
    cairo_line_to(cr, x3, y3);
    cairo_close_path(cr);
    cairo_fill(cr);
}

// The Launch button's picture, hDesktop's own drawing: a ship's compass, `size` pixels across.
static void Compass(cairo_t* cr, double x, double y, double size) {
    cairo_save(cr);
    cairo_translate(cr, x + size / 2, y + size / 2);
    cairo_scale(cr, size / 20.0, size / 20.0);
    cairo_new_path(cr);
    cairo_arc(cr, 0, 0, 9, 0, 2 * M_PI);
    xp::Source(cr, xp::Rgb(40, 62, 100));
    cairo_fill(cr);
    cairo_arc(cr, 0, 0, 7.2, 0, 2 * M_PI);
    xp::Source(cr, xp::Rgb(236, 232, 214));
    cairo_fill(cr);
    for (int i = 0; i < 4; ++i) {       // the short points, then the four long ones, each lit on one side
        cairo_save(cr);
        cairo_rotate(cr, i * M_PI / 2 + M_PI / 4);
        xp::Source(cr, xp::Rgb(130, 136, 150));
        Triangle(cr, 0, -6, 1.4, 0, -1.4, 0);
        cairo_restore(cr);
    }
    for (int i = 0; i < 4; ++i) {
        cairo_save(cr);
        cairo_rotate(cr, i * M_PI / 2);
        xp::Source(cr, i == 0 ? xp::Rgb(224, 76, 56) : xp::Rgb(70, 108, 170));
        Triangle(cr, 0, -9.6, 0, 0, -2.2, -2.2);
        xp::Source(cr, i == 0 ? xp::Rgb(160, 40, 28) : xp::Rgb(30, 52, 96));
        Triangle(cr, 0, -9.6, 2.2, -2.2, 0, 0);
        cairo_restore(cr);
    }
    cairo_arc(cr, 0, 0, 1.5, 0, 2 * M_PI);
    xp::Source(cr, xp::Rgb(230, 190, 70));
    cairo_fill(cr);
    cairo_restore(cr);
}

// (a small icon is made from the 32 pixel picture: themes draw their smallest ones as plain line drawings)
static void SmallIcon(cairo_t* cr, const std::string& name, double x, double y, double scale) {
    xp::Picture(cr, CachedIcon(name, static_cast<int>(std::ceil(32 * std::max(1.0, scale)))).get(), x, y, 16);
}

static bool Has(const AppEntry* e, const char* category) {
    const char* list = e->info != nullptr ? g_desktop_app_info_get_categories(e->info) : nullptr;
    if (list == nullptr) return false;
    const std::string all = ";" + std::string(list) + ";";
    return all.find(";" + std::string(category) + ";") != std::string::npos;
}

// The programs the menus and the shelf show, by name.
static std::vector<const AppEntry*> ProgramList() {
    std::vector<const AppEntry*> programs;
    std::set<std::string> seen;
    for (const auto& e : gApps->Entries())
        if (e->show && seen.insert(e->id).second) programs.push_back(e.get());
    std::sort(programs.begin(), programs.end(),
        [](const AppEntry* a, const AppEntry* b) { return g_utf8_collate(a->name.c_str(), b->name.c_str()) < 0; });
    return programs;
}

// ---- The Launch menu ------------------------------------------------------
// The surface covers the screen above the taskbar, so that it can hold the menu and every submenu, and so that a click
// beside them closes it.
class LaunchMenu : public LayerPanel {
public:
    LaunchMenu() {
        Gather();
        Config cfg;
        cfg.layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
        cfg.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
            | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        cfg.keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
        cfg.nameSpace = "hdesktop-startmenu";
        CreateLayer(cfg);
    }

    void Paint(cairo_t* cr) override {
        Ready();
        const Colours c = Palette();
        for (const Level& level : fLevels) {
            const HRect& f = level.frame;
            cairo_save(cr);
            cairo_rectangle(cr, f.left, f.top, f.Width(), f.Height());
            cairo_clip(cr);
            Raised(cr, f, c.panel);
            double y = f.top + 3 - level.scroll;
            const std::vector<Entry>& entries = *level.entries;
            for (size_t i = 0; i < entries.size(); ++i) {
                const Entry& entry = entries[i];
                if (entry.separator) {
                    xp::Fill(cr, f.left + 4, y + 3, f.Width() - 8, 1, c.dark);
                    xp::Fill(cr, f.left + 4, y + 4, f.Width() - 8, 1, c.light);
                    y += kMenuGap;
                    continue;
                }
                if (static_cast<int>(i) == level.lit) xp::Fill(cr, f.left + 2, y, f.Width() - 4, kMenuRow, c.select);
                if (entry.command == kRestart || entry.command == kShutDown)
                    PowerSign(cr, f.left + 16, y + kMenuRow / 2, entry.command == kRestart);
                else if (entry.command == kSettings)
                    Compass(cr, f.left + 8, y + 3, 16);
                else if (entry.command == kSearch || entry.command == kRun)
                    OwnSign(cr, f.left + 8, y + 3, entry.command == kRun);
                else
                    SmallIcon(cr, entry.icon, f.left + 8, y + 3, scale);
                Text(cr, entry.label, f.left + 30, y + kMenuRow / 2, f.Width() - 46, c.text);
                if (!entry.sub.empty()) {
                    xp::Source(cr, c.text);
                    Triangle(cr, f.right - 11, y + 7, f.right - 6, y + 11, f.right - 11, y + 15);
                }
                y += kMenuRow;
            }
            xp::Source(cr, c.edge);
            cairo_set_line_width(cr, 1);
            cairo_rectangle(cr, f.left + 0.5, f.top + 0.5, f.Width() - 1, f.Height() - 1);
            cairo_stroke(cr);
            cairo_restore(cr);
        }
    }

    void PointerEnter(double x, double y) override { PointerMotion(x, y); }

    void PointerMotion(double x, double y) override {
        Ready();
        const int level = LevelAt(x, y);
        if (level < 0) return;
        const int entry = EntryAt(fLevels[level], y);
        if (entry < 0) return;
        const bool relit = fLevels[level].lit != entry;
        fLevels[level].lit = entry;
        // the submenu of this entry, in place of any that were open further on
        if (fLevels[level].opened != entry) {
            fLevels.resize(level + 1);
            fLevels[level].opened = entry;
            const Entry& chosen = (*fLevels[level].entries)[entry];
            if (!chosen.sub.empty()) {
                const HRect parent = fLevels[level].frame;
                const double wide = WidthOf(chosen.sub), high = std::min(HeightOf(chosen.sub), height - 4.0);
                double left = parent.right - 2;
                if (left + wide > width) left = parent.left - wide + 2;
                const double top = std::max(2.0, std::min(parent.top + TopOf(fLevels[level], entry) - 3, height - high - 2));
                Level next;
                next.entries = &chosen.sub;
                next.frame = Box(left, top, wide, high);
                fLevels.push_back(next);
            }
            Redraw();
        } else if (relit) {
            Redraw();
        }
    }

    void PointerButton(int button, bool pressed, uint32_t) override {
        Ready();
        const double x = gWl.pointerX, y = gWl.pointerY;
        const int level = LevelAt(x, y);
        if (pressed) {
            if (level < 0) Close();      // a click elsewhere
            else fPressed = button == kButtonLeft;
            return;
        }
        if (!fPressed || button != kButtonLeft) return;
        fPressed = false;
        if (level < 0) return;
        const int at = EntryAt(fLevels[level], y);
        if (at >= 0) Choose((*fLevels[level].entries)[at]);
    }

    void PointerAxis(double dy) override {
        Ready();
        const int level = LevelAt(gWl.pointerX, gWl.pointerY);
        if (level < 0) return;
        fLevels.resize(level + 1);
        Level& at = fLevels[level];
        at.opened = at.lit = -1;
        at.scroll = std::clamp(at.scroll - dy * kMenuRow * 3, 0.0, std::max(0.0, HeightOf(*at.entries) - at.frame.Height()));
        Redraw();
    }

    void Key(xkb_keysym_t sym, const std::string&) override {
        if (sym == XKB_KEY_Escape) Close();
    }

private:
    enum Command { kOpen = 0, kSettings, kSearch, kRun, kRestart, kShutDown };

    struct Entry {
        std::string label, icon;
        std::string app;             // a desktop file id to launch ...
        Command command = kOpen;     // ... or something of hDesktop's own
        bool separator = false;
        std::vector<Entry> sub;
    };

    struct Level {
        const std::vector<Entry>* entries = nullptr;
        HRect frame{0, 0, 0, 0};
        int lit = -1, opened = -1;
        double scroll = 0;
    };

    static double HeightOf(const std::vector<Entry>& entries) {
        double high = 6;
        for (const Entry& entry : entries) high += entry.separator ? kMenuGap : kMenuRow;
        return high;
    }

    static double WidthOf(const std::vector<Entry>& entries) {
        double widest = 140;
        for (const Entry& entry : entries) widest = std::max(widest, xp::TextWidth(entry.label, 12, false) + 56);
        return std::ceil(std::min(widest, 360.0));
    }

    static double TopOf(const Level& level, int entry) {
        double y = 3 - level.scroll;
        for (int i = 0; i < entry; ++i) y += (*level.entries)[i].separator ? kMenuGap : kMenuRow;
        return y;
    }

    static int EntryAt(const Level& level, double py) {
        double y = level.frame.top + 3 - level.scroll;
        for (size_t i = 0; i < level.entries->size(); ++i) {
            const double high = (*level.entries)[i].separator ? kMenuGap : kMenuRow;
            if (py >= y && py < y + high) return (*level.entries)[i].separator ? -1 : static_cast<int>(i);
            y += high;
        }
        return -1;
    }

    // the menu under a point, the last opened first
    int LevelAt(double x, double y) const {
        for (int i = static_cast<int>(fLevels.size()) - 1; i >= 0; --i)
            if (fLevels[i].frame.Contains(x, y)) return i;
        return -1;
    }

    // (the first menu stands on the taskbar, whose place is known only once the surface is there)
    void Ready() {
        if (!fLevels.empty() || height <= 0) return;
        Level first;
        first.entries = &fEntries;
        const double high = std::min(HeightOf(fEntries), height - 4.0);
        first.frame = Box(2, height - high, WidthOf(fEntries), high);
        fLevels.push_back(first);
    }

    void Close() { RunLater([]() { xp::CloseStartMenu(); }); }

    void Choose(const Entry& chosen) {
        if (!chosen.sub.empty()) return;
        if (!chosen.app.empty()) {
            if (AppEntry* e = gApps->ById(chosen.app)) LaunchApp(e);
        } else if (chosen.command == kSettings) {
            RunLater([]() { ShowConfigPanel(); });
        } else if (chosen.command == kSearch) {      // the app drawer, where typing searches
            RunLater([]() { if (!AppDrawerOpen()) ToggleAppDrawer(); });
        } else if (chosen.command == kRun) {
            GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
            if (bus != nullptr) {
                g_dbus_connection_call(bus, "org.kde.krunner", "/App", "org.kde.krunner.App", "display", nullptr, nullptr,
                    G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr, nullptr);
                g_object_unref(bus);
            }
        } else if (chosen.command == kRestart || chosen.command == kShutDown) {
            const bool reboot = chosen.command == kRestart;
            RunLater([reboot]() { xp::AskToShutDown(reboot); });
        }
        Close();
    }

    // The pictures of Reboot (an arrow round a circle) and Shutdown (the power sign).
    static void PowerSign(cairo_t* cr, double x, double y, bool reboot) {
        const double turn = M_PI / 180;
        cairo_save(cr);
        xp::Source(cr, reboot ? xp::Rgb(40, 110, 200) : xp::Rgb(200, 44, 32));
        cairo_set_line_width(cr, 2);
        cairo_new_path(cr);
        if (reboot) {
            cairo_arc_negative(cr, x, y, 5, -40 * turn, -325 * turn);
            cairo_stroke(cr);
            Triangle(cr, x + 2, y - 6, x + 7, y - 5, x + 3, y);
        } else {
            cairo_arc_negative(cr, x, y, 5, -125 * turn, -415 * turn);
            cairo_stroke(cr);
            cairo_move_to(cr, x, y - 7); cairo_line_to(cr, x, y - 1);
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    // The pictures of Search (a magnifying glass) and Run (a window with a prompt), in the text's colour: the icon theme's
    // own are line drawings that vanish on one of the two grounds.
    static void OwnSign(cairo_t* cr, double x, double y, bool run) {
        cairo_save(cr);
        xp::Source(cr, Palette().text);
        cairo_set_line_width(cr, 1.5);
        cairo_new_path(cr);
        if (run) {
            cairo_rectangle(cr, x + 1.5, y + 2.5, 13, 11);
            cairo_move_to(cr, x + 4, y + 6); cairo_line_to(cr, x + 7, y + 8.5); cairo_line_to(cr, x + 4, y + 11);
            cairo_move_to(cr, x + 8, y + 11); cairo_line_to(cr, x + 12, y + 11);
        } else {
            cairo_arc(cr, x + 6.5, y + 6.5, 4.5, 0, 2 * M_PI);
            cairo_move_to(cr, x + 10, y + 10); cairo_line_to(cr, x + 14, y + 14);
        }
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    // The programs by what they are, then the system, the settings, and Reboot and Shutdown.
    void Gather() {
        static const struct { const char* title; const char* icon; const char* categories[2]; } kinds[] = {
            {"Accessories", "applications-accessories", {"Utility", nullptr}},
            {"Development", "applications-development", {"Development", nullptr}},
            {"Education", "applications-education", {"Education", "Science"}},
            {"Games", "applications-games", {"Game", nullptr}},
            {"Graphics", "applications-graphics", {"Graphics", nullptr}},
            {"Internet", "applications-internet", {"Network", nullptr}},
            {"Multimedia", "applications-multimedia", {"AudioVideo", "Audio"}},
            {"Office", "applications-office", {"Office", nullptr}},
            {"System", "applications-system", {"System", nullptr}},
            {"Configure", "preferences-system", {"Settings", nullptr}},
            {"Other", "applications-other", {nullptr, nullptr}},
        };
        const int count = static_cast<int>(sizeof(kinds) / sizeof(kinds[0]));
        std::vector<std::vector<Entry>> found(count);
        // (copies: the list of programs may be read anew while the menu is open)
        for (const AppEntry* program : ProgramList()) {
            int kind = count - 1;
            // (a settings module is of the system too: asked first)
            if (Has(program, "Settings")) kind = count - 2;
            else for (int i = 0; i < count - 2; ++i) {
                if ((kinds[i].categories[0] && Has(program, kinds[i].categories[0]))
                    || (kinds[i].categories[1] && Has(program, kinds[i].categories[1]))) {
                    kind = i;
                    break;
                }
            }
            Entry entry;
            entry.label = program->name;
            entry.icon = program->iconName;
            entry.app = program->id;
            found[kind].push_back(entry);
        }
        for (int i = 0; i < count; ++i) {
            if (found[i].empty()) continue;
            Entry folder;
            folder.label = kinds[i].title;
            folder.icon = kinds[i].icon;
            folder.sub = std::move(found[i]);
            fEntries.push_back(std::move(folder));
        }
        Entry line;
        line.separator = true;
        fEntries.push_back(line);
        if (AppEntry* about = xp::FirstEntry({"org.kde.kinfocenter.desktop", "gnome-system-monitor.desktop"})) {
            Entry entry;
            entry.label = "About this system";
            entry.app = about->id;
            entry.icon = about->iconName;
            fEntries.push_back(entry);
        }
        auto own = [this](const char* label, Command command, const char* icon) {
            Entry entry;
            entry.label = label;
            entry.command = command;
            entry.icon = icon;
            fEntries.push_back(entry);
        };
        own("hDesktop settings…", kSettings, "");
        own("Search…", kSearch, "");
        if (OnKdePlasma()) own("Run…", kRun, "");
        fEntries.push_back(line);
        own("Reboot", kRestart, "");
        own("Shutdown", kShutDown, "");
    }

    std::vector<Entry> fEntries;
    std::vector<Level> fLevels;
    bool fPressed = false;
};

// ---- The taskbar ----------------------------------------------------------
class Taskbar : public xp::Taskbar {
public:
    Taskbar() : xp::Taskbar(kBarHeight) {}

    void Paint(cairo_t* cr) override {
        const Colours c = Palette();
        const double w = width;
        const float high = kBarHeight;
        fHits.clear();
        xp::Fill(cr, 0, 0, w, high, c.panel);
        xp::Fill(cr, 0, 0, w, 1, c.edge);
        xp::Fill(cr, 0, 1, w, 1, c.light);

        // the Launch button
        const bool open = xp::sStart != nullptr;
        const HRect launch = Box(2, 3, 83, high - 5);
        Raised(cr, launch, open ? c.active : c.panel, open);
        Compass(cr, 6, 4, 20);
        Text(cr, "Launch", 31, 15, 52, c.text);
        Hit(kHitStart, HRect{0, 0, launch.right, high});

        // the clock and the tray, from the right
        double right = w - 2;
        if (gSettings.showClock) {
            time_t now = time(nullptr);
            struct tm when;
            localtime_r(&now, &when);
            char clock[64] = "";
            strftime(clock, sizeof(clock), gSettings.clock24h ? "%a-%d %H:%M" : "%a-%d %I:%M%p", &when);
            const double wide = std::ceil(xp::TextWidth(clock, 12, false)) + 14;
            const HRect area = Box(w - 2 - wide, 3, wide, high - 5);
            Sunken(cr, area, c.panel);
            Text(cr, clock, area.left + 7, 15, wide, c.text);
            Hit(kHitClock, HRect{area.left, 0, static_cast<float>(w), high});
            right = area.left - 4;
        }
        const std::vector<TrayItem*> tray = gSettings.showSystemTray ? gTray.VisibleItems() : std::vector<TrayItem*>();
        const double volumeW = gSettings.showVolume ? 22 : 0;
        const double groundW = (tray.empty() && volumeW == 0) ? 0 : tray.size() * 21.0 + volumeW + 7;
        IconCache trayIcons;
        if (groundW > 0) {
            const HRect ground = Box(right - groundW, 3, groundW, high - 5);
            Sunken(cr, ground, c.tray);
            double x = ground.left + 3;
            if (volumeW > 0) {
                Speaker(cr, x + 3, 6, xp::Rgb(255, 255, 255));
                Hit(kHitVolume, HRect{static_cast<float>(x), 0, static_cast<float>(x + volumeW), high});
                x += volumeW;
            }
            const int px = static_cast<int>(std::ceil(16 * std::max(1.0, scale)));
            for (TrayItem* it : tray) {
                const std::string key = it->service + it->path;
                xp::Picture(cr, TrayPicture(it, px, trayIcons).get(), x + 3, 6, 16, TrayAlpha(it));
                Hit(kHitTray, HRect{static_cast<float>(x), 0, static_cast<float>(x + 21), high}, key);
                x += 21;
            }
            right = ground.left - 4;
        }
        fTrayIcons.swap(trayIcons);

        // a button for each program
        const std::vector<DockApp*> apps = Programs(false);
        const double from = 91, room = right - 6 - from;
        const double each = apps.empty() ? 0 : std::max(1.0, std::floor(std::min(150.0, room / apps.size())));
        const int px = static_cast<int>(std::ceil(16 * std::max(1.0, scale)));
        IconCache appIcons;
        for (size_t i = 0; i < apps.size(); ++i) {
            DockApp& app = *apps[i];
            const double left = from + i * each, wide = std::max(1.0, each - 2);
            const HRect button = Box(left, 3, wide, high - 5);
            const bool front = app.foreground;
            Sunken(cr, button, front ? c.pressed : c.task);
            if (each >= 24) xp::Picture(cr, ProgramPicture(app, px, appIcons).get(), left + 5, 6, 16, app.minimized ? 0.6 : 1.0);
            if (each >= 50) Text(cr, app.displayName, left + 27, 15, wide - 31, front ? xp::Rgb(255, 255, 255) : c.text);
            const HRect area{button.left, 0, button.right, high};
            Hit(kHitTask, area, app.key);
            NoteIconRect(app, area, 3, kBarHeight - 5);
        }
        fAppIcons.swap(appIcons);
    }

protected:
    std::unique_ptr<LayerPanel> NewStart() override { return std::make_unique<LaunchMenu>(); }
};

// ---- Media players --------------------------------------------------------
// The CD Player's buttons: HaikuSuperMusicThingy is told through its tray menu, as the dock tells it; any other player is
// asked over MPRIS.
static TrayItem* SuperMusic() {
    for (TrayItem* it : gTray.VisibleItems())
        if (ToLower(it->id + " " + it->title).find("supermusic") != std::string::npos) return it;
    return nullptr;
}

static std::string MprisPlayer(GDBusConnection* bus) {
    GVariant* reply = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "ListNames", nullptr, G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
    if (reply == nullptr) return std::string();
    std::string found;
    GVariantIter* names = nullptr;
    g_variant_get(reply, "(as)", &names);
    const char* name = nullptr;
    while (g_variant_iter_next(names, "&s", &name)) {
        // (playerctld only passes on: a player itself is asked)
        if (!g_str_has_prefix(name, "org.mpris.MediaPlayer2.") || strstr(name, "playerctld") != nullptr) continue;
        GVariant* state = g_dbus_connection_call_sync(bus, name, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties",
            "Get", g_variant_new("(ss)", "org.mpris.MediaPlayer2.Player", "PlaybackStatus"), G_VARIANT_TYPE("(v)"),
            G_DBUS_CALL_FLAGS_NONE, 500, nullptr, nullptr);
        bool playing = false;
        if (state != nullptr) {
            GVariant* value = nullptr;
            g_variant_get(state, "(v)", &value);
            playing = g_variant_is_of_type(value, G_VARIANT_TYPE_STRING)
                && strcmp(g_variant_get_string(value, nullptr), "Playing") == 0;
            g_variant_unref(value);
            g_variant_unref(state);
        }
        if (found.empty() || playing) found = name;
        if (playing) break;
    }
    g_variant_iter_free(names);
    g_variant_unref(reply);
    return found;
}

enum PlayerButton { kPlay = 0, kStop, kThird, kRaise };

static void PlayerCommand(PlayerButton what) {
    if (TrayItem* music = SuperMusic()) {
        gTray.FetchMenu(music, [what](std::vector<MenuItem> items) {
            for (const MenuItem& item : items) {
                const std::string label = ToLower(item.label);
                auto has = [&label](const char* word) { return label.find(word) != std::string::npos; };
                const bool mine = what == kPlay ? has("play") || has("pause") : what == kStop ? has("stop")
                    : what == kThird ? has("shuffle") : has("show");
                if (mine && item.action) {
                    item.action();
                    break;
                }
            }
        });
        return;
    }
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus == nullptr) return;
    const std::string player = MprisPlayer(bus);
    if (!player.empty()) {
        const char* method = what == kPlay ? "PlayPause" : what == kStop ? "Stop" : what == kThird ? "Next" : "Raise";
        g_dbus_connection_call(bus, player.c_str(), "/org/mpris/MediaPlayer2",
            what == kRaise ? "org.mpris.MediaPlayer2" : "org.mpris.MediaPlayer2.Player", method, nullptr, nullptr,
            G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr, nullptr);
    } else if (what == kPlay || what == kRaise) {      // none running: one is started
        if (AppEntry* e = xp::FirstEntry({"haikusupermusicthingy.desktop", "HaikuSuperMusicThingy.desktop",
                "org.kde.elisa.desktop", "org.gnome.Music.desktop", "rhythmbox.desktop"})) LaunchApp(e);
    }
    g_object_unref(bus);
}

// ---- The shelf ------------------------------------------------------------
class Shelf : public LayerPanel {
public:
    Shelf() {
        ReadPrograms();
        Sample();
        Config cfg;
        cfg.layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
        cfg.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
            | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        cfg.width = kShelfWidth;
        cfg.keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
        cfg.nameSpace = "hdesktop-shelf";
        CreateLayer(cfg);
        zwlr_layer_surface_v1_set_exclusive_zone(layerSurface, kShelfWidth);
        wl_surface_commit(surface);
        fTimer = g_timeout_add(500, [](gpointer p) -> gboolean {
            auto* self = static_cast<Shelf*>(p);
            self->Sample();
            if (++self->fTicks % 6 == 0) self->ReadPrograms();
            self->Redraw();
            return G_SOURCE_CONTINUE;
        }, this);
    }

    ~Shelf() override {
        if (fTimer) g_source_remove(fTimer);
        if (fHoverTimer) g_source_remove(fHoverTimer);
        gMenus.CloseHover();
    }

    // The programs: the docked ones above, then in groups.
    void ReadPrograms() {
        std::vector<Group> groups;
        Group pinned;
        for (const std::string& id : gSettings.docked)
            if (const AppEntry* e = gApps->ById(id)) pinned.items.push_back(Program{e->id, e->name, e->iconName});
        if (!pinned.items.empty()) groups.push_back(pinned);
        Group programs{"Applications", {}}, settings{"Configure", {}}, games{"Games", {}};
        for (const AppEntry* e : ProgramList()) {
            Group& into = Has(e, "Settings") ? settings : Has(e, "Game") ? games : programs;
            into.items.push_back(Program{e->id, e->name, e->iconName});
        }
        for (Group* group : {&programs, &settings, &games})
            if (!group->items.empty()) groups.push_back(std::move(*group));
        fGroups.swap(groups);
    }

    void Paint(cairo_t* cr) override {
        const Colours c = Palette();
        const double w = width, h = height;
        fHits.clear();
        xp::Fill(cr, 0, 0, w, h, c.panel);

        // the panels at the bottom, whose heights say where the list ends
        const double world = WorldHeight();
        const double player = kHeader + (Closed("CD Player") ? 0 : 30);
        const double monitor = kHeader + (Closed("System Monitor") ? 0 : 4 * 18 + 4);
        const double bottom = std::max(0.0, h - world - player - monitor);
        fListBottom = bottom;

        // the programs, moved by the wheel when there are more than fit
        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, w, bottom);
        cairo_clip(cr);
        double y = 4 - fScroll;
        for (const Group& group : fGroups) {
            if (!group.title.empty()) {
                const bool closed = Closed(group.title);
                Header(cr, y, group.title, closed, bottom);
                y += kHeader;
                if (closed) continue;
            }
            for (const Program& program : group.items) {
                if (y + kRow >= 0 && y < bottom) {
                    const HRect row = Box(1, y, w - 1, kRow);
                    const bool lit = fPointerY < bottom && row.Contains(fPointerX, fPointerY);
                    Raised(cr, row, lit ? c.hover : c.panel);
                    SmallIcon(cr, program.icon, 8, y + 4, scale);
                    Text(cr, program.name, 31, y + 12, w - 37, c.text);
                    Add(kHitItem, Box(1, y, w - 1, std::min(kRow, bottom - y)), program.id);
                }
                y += kRow;
            }
        }
        fContent = y + fScroll + 4;
        cairo_restore(cr);
        // the list is set into the bar: the bar's face round it, and a recess
        xp::Fill(cr, 1, 0, 2, bottom, c.panel);
        xp::Fill(cr, w - 2, 0, 2, bottom, c.panel);
        xp::Fill(cr, 1, 0, w - 1, 2, c.panel);
        xp::Fill(cr, 1, bottom - 3, w - 1, 3, c.panel);
        Recess(cr, Box(3, 2, w - 4, std::max(4.0, bottom - 4)));

        PaintMonitor(cr, bottom);
        PaintPlayer(cr, bottom + monitor);
        PaintWorld(cr, bottom + monitor + player);
        xp::Fill(cr, 0, 0, 1, h, c.edge);
    }

    void PointerEnter(double x, double y) override { PointerMotion(x, y); }

    void PointerMotion(double x, double y) override {
        fPointerX = x;
        fPointerY = y;
        if (fDragging) {
            if (std::abs(x - fPressX) + std::abs(y - fPressY) > 3) fMoved = true;
            Redraw();
            return;
        }
        int meter = -1;
        for (int i = 0; i < 4; ++i)
            if (fMeters[i].Contains(x, y)) meter = i;
        if (meter != fOverMeter) {
            fOverMeter = meter;
            DropTip();
            if (meter >= 0) fHoverTimer = RunAfter(400, [this]() { fHoverTimer = 0; ShowTip(); });
        }
        Redraw();
    }

    void PointerLeave() override {
        fPointerX = fPointerY = -1;
        fOverMeter = -1;
        DropTip();
        Redraw();
    }

    void PointerButton(int button, bool pressed, uint32_t serial) override {
        const double x = gWl.pointerX, y = gWl.pointerY;
        if (!pressed) {
            if (!fDragging || button != kButtonLeft) return;
            fDragging = false;
            const int to = CellAt(x, y);
            if (!fMoved) {
                if (to == fFrom) gWorkspaces.Activate(fFrom);
            } else if (to >= 0 && to != fFrom && !fHeld.empty()) {
                const std::vector<WorkspaceInfo> list = gWorkspaces.List();
                for (const auto& window : WorkspacePopup::GatherWindows(list))
                    if (window.key == fHeld && WorkspacePopup::CanDrag(window)) WorkspacePopup::MoveWindow(window, list[to]);
            }
            Redraw();
            return;
        }
        DropTip();
        xp::CloseStartMenu();
        if (gMenus.IsOpen()) gMenus.CloseAll();
        for (size_t i = fHits.size(); i-- > 0;) {
            const Target hit = fHits[i];
            if (!hit.area.Contains(x, y)) continue;
            // a right click on a program: pin it to the top of the shelf (and the dock of the default theme), or take it off
            if (hit.kind == kHitItem && button == kButtonRight) {
                PinMenu(hit.key, hit.area, serial);
                return;
            }
            if (button != kButtonLeft) return;
            if (hit.kind == kHitHeader) {
                if (gSettings.themeShelfClosed.erase(hit.key) == 0) gSettings.themeShelfClosed.insert(hit.key);
                SaveConfiguration();
                fScroll = 0;
            } else if (hit.kind == kHitItem) {
                if (AppEntry* e = gApps->ById(hit.key)) LaunchApp(e);
            } else if (hit.kind == kHitPlayer) {
                PlayerCommand(static_cast<PlayerButton>(hit.index));
            } else if (hit.kind == kHitCell) {
                // a press on a window there may become a drag; a click goes to the workspace
                fDragging = true;
                fMoved = false;
                fFrom = hit.index;
                fPressX = x;
                fPressY = y;
                fHeld.clear();
                for (const Mini& mini : fMinis)      // (the front one is the last)
                    if (mini.workspace == hit.index && mini.area.Contains(x, y)) {
                        fHeld = mini.key;
                        fHeldArea = mini.area;
                    }
            }
            Redraw();
            return;
        }
    }

    void PointerAxis(double dy) override {
        if (fPointerY >= fListBottom) return;
        fScroll = std::clamp(fScroll + (dy > 0 ? -2 : 2) * kRow, 0.0, std::max(0.0, fContent - fListBottom));
        Redraw();
    }

private:
    struct Program { std::string id, name, icon; };
    struct Group { std::string title; std::vector<Program> items; };      // (no title: the docked ones)
    enum HitKind { kHitHeader, kHitItem, kHitPlayer, kHitCell };
    struct Target { HitKind kind; HRect area; std::string key; int index; };
    struct Mini { std::string key; int workspace; HRect area; };

    void Add(HitKind kind, HRect area, const std::string& key = std::string(), int index = 0) {
        fHits.push_back(Target{kind, area, key, index});
    }

    static bool Closed(const std::string& title) { return gSettings.themeShelfClosed.count(title) != 0; }

    // (`limit`: nothing below it can be clicked)
    void Header(cairo_t* cr, double y, const std::string& title, bool closed, double limit) {
        const Colours c = Palette();
        const HRect row = Box(1, y, width - 1, kHeader);
        Raised(cr, row, c.panel);
        xp::Fill(cr, 7, y + 9, 7, 1, c.text);
        if (closed) xp::Fill(cr, 10, y + 6, 1, 7, c.text);
        Text(cr, title, 19, y + 10, width - 22, c.text, 12, true);
        if (y < limit) Add(kHitHeader, Box(1, y, width - 1, std::min(kHeader, limit - y)), title);
    }

    void PinMenu(const std::string& id, const HRect& row, uint32_t serial) {
        const bool pinned = xp::Taskbar::IsPinned(id);
        MenuItem item;
        item.label = pinned ? "Unpin App" : "Pin App";
        item.iconName = pinned ? "list-remove" : "list-add";
        item.action = [id, pinned]() {
            xp::Taskbar::SetPinned(id, !pinned);
            RunLater([]() { RereadShelf(); });
        };
        PopupAnchor a;
        a.x = 0;
        a.y = static_cast<int>(row.top);
        a.w = static_cast<int>(width);
        a.h = static_cast<int>(std::max(1.0f, row.Height()));
        a.anchor = XDG_POSITIONER_ANCHOR_LEFT;
        a.gravity = XDG_POSITIONER_GRAVITY_LEFT;
        gMenus.Open(layerSurface, a, {item}, serial);
    }

    static void RereadShelf();

    void DropTip() {
        if (fHoverTimer) { g_source_remove(fHoverTimer); fHoverTimer = 0; }
        if (fTip) gMenus.CloseHover();
        fTip = false;
    }

    // what a monitor's bar stands for, told while the pointer rests on its row
    void ShowTip() {
        if (fOverMeter < 0 || gMenus.IsOpen()) return;
        auto size = [](double bytes) {
            char text[32];
            if (bytes >= 1024.0 * 1024.0 * 1024.0) snprintf(text, sizeof(text), "%.1f GiB", bytes / (1024.0 * 1024.0 * 1024.0));
            else snprintf(text, sizeof(text), "%.0f MiB", bytes / (1024.0 * 1024.0));
            return std::string(text);
        };
        std::vector<MenuItem> items;
        const std::string percent = std::to_string(static_cast<int>(fLevel[fOverMeter] * 100 + 0.5)) + "% used";
        if (fOverMeter == 0) {
            items.push_back(MenuItem::Header("CPU: " + percent));
            const unsigned processors = g_get_num_processors();
            items.push_back(MenuItem::Header(std::to_string(processors) + (processors == 1 ? " processor" : " processors")));
        } else if (fOverMeter == 2 && fTotal[2] <= 0) {
            items.push_back(MenuItem::Header("Swap: none set up"));
        } else {
            static const char* const names[4] = {"CPU", "Memory", "Swap", "Disk"};
            items.push_back(MenuItem::Header(std::string(names[fOverMeter]) + ": " + percent));
            items.push_back(MenuItem::Header(size(fUsed[fOverMeter]) + " of " + size(fTotal[fOverMeter])));
            items.push_back(MenuItem::Header(size(std::max(0.0, fTotal[fOverMeter] - fUsed[fOverMeter])) + " free"));
        }
        PopupAnchor a;
        a.x = 0;
        a.y = static_cast<int>(fMeters[fOverMeter].top);
        a.w = static_cast<int>(width);
        a.h = static_cast<int>(std::max(1.0f, fMeters[fOverMeter].Height()));
        a.anchor = XDG_POSITIONER_ANCHOR_LEFT;
        a.gravity = XDG_POSITIONER_GRAVITY_LEFT;
        gMenus.OpenHover(layerSurface, a, std::move(items), false);
        fTip = true;
    }

    void Sample() {
        fLevel[0] = xp::Taskbar::CpuLoad();
        const std::string info = ReadFile("/proc/meminfo");
        auto bytes = [&info](const char* name) {
            const size_t at = info.find(name);
            return at == std::string::npos ? 0.0 : strtod(info.c_str() + at + strlen(name), nullptr) * 1024.0;
        };
        fTotal[1] = bytes("MemTotal:");
        fUsed[1] = fTotal[1] - bytes("MemAvailable:");
        fTotal[2] = bytes("SwapTotal:");
        fUsed[2] = fTotal[2] - bytes("SwapFree:");
        struct statvfs disk;
        if (statvfs("/", &disk) == 0) {
            fTotal[3] = static_cast<double>(disk.f_blocks) * disk.f_frsize;
            fUsed[3] = static_cast<double>(disk.f_blocks - disk.f_bfree) * disk.f_frsize;
        }
        for (int i = 1; i < 4; ++i) fLevel[i] = fTotal[i] > 0 ? std::clamp(fUsed[i] / fTotal[i], 0.0, 1.0) : 0.0;
    }

    void PaintMonitor(cairo_t* cr, double y) {
        const Colours c = Palette();
        const bool closed = Closed("System Monitor");
        Header(cr, y, "System Monitor", closed, height);
        for (HRect& row : fMeters) row = HRect{0, 0, -1, -1};
        if (closed) return;
        y += kHeader + 3;
        for (int i = 0; i < 4; ++i, y += 18) {
            fMeters[i] = Box(1, y - 1, width - 1, 17);
            MeterPicture(cr, i, 7, y + 2);
            const HRect well = Box(26, y + 1, width - 31, 15);
            Sunken(cr, well, c.well);
            if (fLevel[i] > 0.005) xp::Fill(cr, well.left + 2, well.top + 2, std::floor((well.Width() - 4) * fLevel[i]),
                well.Height() - 4, c.meter);
            const std::string share = std::to_string(static_cast<int>(fLevel[i] * 100 + 0.5)) + "%";
            Text(cr, share, well.right - 4 - xp::TextWidth(share, 11, false), y + 8.5, 34, c.text, 11);
        }
    }

    // The pictures beside the system monitor's bars, 13 pixels square: a processor, a memory module, the swap file (a page
    // going to and fro) and a disk.
    static void MeterPicture(cairo_t* cr, int what, double x, double y) {
        const Colours c = Palette();
        auto box = [cr, x, y](double l, double t, double r, double b, RGBA colour) {
            xp::Fill(cr, x + l, y + t, r - l + 1, b - t + 1, colour);
        };
        using xp::Rgb;
        const RGBA ink = c.text, pin = xp::Toward(c.text, c.panel, 0.43), chip = Rgb(70, 74, 84), shine = Rgb(150, 160, 180),
            board = Rgb(62, 128, 82), gold = Rgb(214, 176, 66), metal = Rgb(168, 174, 184), lamp = Rgb(70, 200, 90),
            paper = Rgb(244, 244, 240), arrow = Rgb(54, 104, 190);
        if (what == 0) {
            for (int i = 3; i <= 9; i += 3) {
                box(i, 0, i, 12, pin);
                box(0, i, 12, i, pin);
            }
            box(2, 2, 10, 10, chip);
            box(4, 4, 8, 8, shine);
        } else if (what == 1) {
            box(0, 3, 12, 9, board);
            for (int i = 1; i <= 9; i += 4) box(i, 4, i + 2, 7, chip);
            for (int i = 1; i <= 11; i += 2) box(i, 10, i, 11, gold);
        } else if (what == 2) {
            box(1, 0, 8, 12, ink);
            box(2, 1, 7, 11, paper);
            box(5, 3, 11, 4, arrow);
            box(10, 2, 10, 5, arrow);
            box(5, 8, 11, 9, arrow);
            box(6, 7, 6, 10, arrow);
        } else {
            box(0, 2, 12, 10, ink);
            box(1, 3, 11, 6, metal);
            box(1, 7, 11, 9, chip);
            box(9, 8, 10, 8, lamp);
        }
    }

    void PaintPlayer(cairo_t* cr, double y) {
        const Colours c = Palette();
        const bool closed = Closed("CD Player");
        Header(cr, y, "CD Player", closed, height);
        if (closed) return;
        y += kHeader;
        // (the third button: shuffle for SuperMusicThingy, the next track for another program)
        const bool shuffle = SuperMusic() != nullptr;
        const double wide = std::floor((width - 12) / 4.0);
        for (int i = 0; i < 4; ++i) {
            const HRect button = Box(6 + i * wide, y + 4, wide - 2, 22);
            Raised(cr, button, c.panel);
            const double x = std::floor((button.left + button.right) / 2), m = std::floor((button.top + button.bottom) / 2);
            xp::Source(cr, c.text);
            if (i == kPlay) {
                Triangle(cr, x - 8, m - 5, x - 2, m, x - 8, m + 5);
                cairo_rectangle(cr, x + 1, m - 5, 3, 11);
                cairo_rectangle(cr, x + 6, m - 5, 3, 11);
                cairo_fill(cr);
            } else if (i == kStop) {
                cairo_rectangle(cr, x - 5, m - 5, 11, 11);
                cairo_fill(cr);
            } else if (i == kThird && !shuffle) {
                Triangle(cr, x - 7, m - 5, x - 2, m, x - 7, m + 5);
                Triangle(cr, x - 1, m - 5, x + 4, m, x - 1, m + 5);
                cairo_rectangle(cr, x + 5, m - 5, 3, 11);
                cairo_fill(cr);
            } else if (i == kThird) {
                cairo_set_line_width(cr, 1.2);
                cairo_move_to(cr, x - 7, m - 4); cairo_line_to(cr, x + 5, m + 4);
                cairo_move_to(cr, x - 7, m + 4); cairo_line_to(cr, x + 5, m - 4);
                cairo_stroke(cr);
                Triangle(cr, x + 4, m - 7, x + 8, m - 4, x + 4, m - 1);
                Triangle(cr, x + 4, m + 1, x + 8, m + 4, x + 4, m + 7);
            } else {                  // open the player
                Triangle(cr, x - 6, m + 1, x, m - 6, x + 6, m + 1);
                cairo_rectangle(cr, x - 6, m + 4, 13, 2);
                cairo_fill(cr);
            }
            Add(kHitPlayer, button, std::string(), i);
        }
    }

    // the World View's cells: in a row up to two, else as near to a square as they come
    void Cells(int* count, int* columns, double* wide, double* high) const {
        *count = gWorkspaces.Available() ? gWorkspaces.Count() : 1;
        *columns = *count <= 2 ? 2 : static_cast<int>(std::ceil(std::sqrt(static_cast<double>(*count))));
        int sw, sh;
        ScreenSize(&sw, &sh);
        *wide = std::floor((kShelfWidth - 10.0) / *columns);
        *high = std::floor(*wide * sh / sw);
    }

    static void ScreenSize(int* w, int* h) {
        int x, y;
        WorkspacePopup::ScreenRect(&x, &y, w, h);
    }

    double WorldHeight() const {
        if (Closed("World View")) return kHeader;
        int count, columns;
        double wide, high;
        Cells(&count, &columns, &wide, &high);
        return kHeader + ((count + columns - 1) / columns) * high + 9;
    }

    int CellAt(double x, double y) const {
        for (const Target& t : fHits)
            if (t.kind == kHitCell && t.area.Contains(x, y)) return t.index;
        return -1;
    }

    // The workspaces, small, with the windows that are on them.
    void PaintWorld(cairo_t* cr, double y) {
        const Colours c = Palette();
        const bool closed = Closed("World View");
        Header(cr, y, "World View", closed, height);
        fMinis.clear();
        if (closed) return;
        y += kHeader;
        int count, columns;
        double wide, high;
        Cells(&count, &columns, &wide, &high);
        const std::vector<WorkspaceInfo> list = gWorkspaces.Available() ? gWorkspaces.List() : std::vector<WorkspaceInfo>();
        int sx, sy, sw, sh;
        WorkspacePopup::ScreenRect(&sx, &sy, &sw, &sh);
        const auto windows = WorkspacePopup::GatherWindows(list);
        for (int i = 0; i < static_cast<int>(list.size()); ++i) {
            const HRect cell = Box(5 + (i % columns) * wide, y + 4 + (i / columns) * high, wide, high);
            xp::Fill(cr, cell.left, cell.top, cell.Width(), cell.Height(), list[i].active ? c.current : c.blue);
            for (const auto& window : windows) {
                if (window.minimized || window.gw <= 0 || window.gh <= 0
                    || std::find(window.wss.begin(), window.wss.end(), i) == window.wss.end()) continue;
                if (fDragging && fMoved && window.key == fHeld && i == fFrom) continue;
                const double across = cell.Width() / sw, down = cell.Height() / sh;
                const double l = std::max<double>(cell.left, cell.left + (window.gx - sx) * across),
                    t = std::max<double>(cell.top, cell.top + (window.gy - sy) * down),
                    r = std::min<double>(cell.right, cell.left + (window.gx - sx + window.gw) * across),
                    b = std::min<double>(cell.bottom, cell.top + (window.gy - sy + window.gh) * down);
                if (r - l < 3 || b - t < 3) continue;
                const HRect small = Box(std::floor(l), std::floor(t), std::floor(r - l), std::floor(b - t));
                xp::Fill(cr, small.left, small.top, small.Width(), small.Height(), c.mini);
                Edges(cr, small, c.edge, c.edge);
                fMinis.push_back(Mini{window.key, i, small});
            }
            Edges(cr, cell, list[i].active ? c.rim : c.edge, list[i].active ? c.rim : c.edge);
            Add(kHitCell, cell, std::string(), i);
        }
        // the window being dragged goes with the pointer
        if (fDragging && fMoved && !fHeld.empty()) {
            const HRect held = Box(fHeldArea.left + fPointerX - fPressX, fHeldArea.top + fPointerY - fPressY, fHeldArea.Width(),
                fHeldArea.Height());
            xp::Fill(cr, held.left, held.top, held.Width(), held.Height(), c.mini);
            Edges(cr, held, c.text, c.text);
        }
    }

    std::vector<Group> fGroups;
    std::vector<Target> fHits;
    std::vector<Mini> fMinis;
    HRect fMeters[4];
    double fLevel[4] = {0, 0, 0, 0}, fUsed[4] = {0, 0, 0, 0}, fTotal[4] = {0, 0, 0, 0};
    double fPointerX = -1, fPointerY = -1, fScroll = 0, fContent = 0, fListBottom = 0, fPressX = 0, fPressY = 0;
    bool fDragging = false, fMoved = false, fTip = false;
    int fFrom = -1, fOverMeter = -1, fTicks = 0;
    std::string fHeld;               // the window a drag in the World View holds
    HRect fHeldArea{0, 0, 0, 0};
    guint fTimer = 0, fHoverTimer = 0;
};

static std::unique_ptr<Shelf> sShelf;

void Shelf::RereadShelf() {
    if (!sShelf) return;
    sShelf->ReadPrograms();
    sShelf->Redraw();
}

}   // namespace QnxTheme

#endif   // HDESKTOP_LINUX_QNX_THEME_H

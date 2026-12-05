// The "XP style" themes of the Linux build: in place of the dock, a taskbar in the look of Windows XP along the bottom edge,
// with a Start button, a button for every program, the tray and the clock, and a Start menu in two columns under a name header
// (the favorites and programs of the app drawer, and the first six folders of the home folder), with the power buttons at its
// foot. Light, and a dark one. The pictures are hDesktop's own; nothing of Microsoft's is used.
//
// The layout and the colours are those of shell/xp_theme.h, the Haiku build's, drawn here with cairo on layer-shell surfaces.
// The dock itself stays alive while a theme is on, drawing nothing: it still keeps the list of running programs, which the
// taskbar shows.
//
// This file is part of hdesktop_linux.cpp (included there, once, after the dock engine).

#ifndef HDESKTOP_LINUX_XP_THEME_H
#define HDESKTOP_LINUX_XP_THEME_H

namespace XpTheme {

static const int kBarHeight = 30;

static RGBA Rgb(int r, int g, int b, double a = 1.0) { return RGBA{r / 255.0, g / 255.0, b / 255.0, a}; }

struct Colours {
    RGBA bar[5];                    // the taskbar, from its top edge down (at 0, 8, 22, 82 and 100 %)
    RGBA task[2], active[2];        // a program's button, and the one in front
    RGBA tray[2], trayEdge;
    RGBA header[2], left, right, foot, hover, text, faint, rim;
};

static bool Dark() { return gSettings.theme == kShellXpDark; }

static bool WallpaperSelector(RGBA& colour) {
    if (!gSettings.themeSelectorFollows || !DockWallpaper::sHaveAccent) return false;
    colour = Rgb(DockWallpaper::sAccent.red, DockWallpaper::sAccent.green, DockWallpaper::sAccent.blue);
    return true;
}

static RGBA Toward(RGBA from, RGBA to, double part) {
    return RGBA{from.r + (to.r - from.r) * part, from.g + (to.g - from.g) * part, from.b + (to.b - from.b) * part, 1.0};
}

static Colours Palette() {
    static const Colours light = {
        { Rgb(50, 116, 228), Rgb(96, 164, 250), Rgb(38, 100, 222), Rgb(34, 90, 208), Rgb(20, 58, 156) },
        { Rgb(76, 144, 246), Rgb(48, 106, 228) }, { Rgb(24, 68, 164), Rgb(38, 92, 202) },
        { Rgb(30, 160, 238), Rgb(14, 116, 214) }, Rgb(10, 84, 178),
        { Rgb(236, 242, 253), Rgb(112, 142, 216) }, Rgb(22, 56, 132), Rgb(82, 108, 186), Rgb(106, 136, 208),
        Rgb(56, 122, 224), Rgb(255, 255, 255), Rgb(192, 208, 244), Rgb(40, 78, 170)
    };
    static const Colours dark = {
        { Rgb(52, 52, 55), Rgb(68, 68, 72), Rgb(27, 27, 29), Rgb(14, 14, 15), Rgb(6, 6, 7) },
        { Rgb(64, 64, 68), Rgb(40, 40, 44) }, { Rgb(116, 116, 122), Rgb(72, 72, 78) },
        { Rgb(30, 30, 32), Rgb(12, 12, 13) }, Rgb(58, 58, 62),
        { Rgb(70, 70, 76), Rgb(30, 30, 33) }, Rgb(20, 20, 22), Rgb(36, 36, 40), Rgb(27, 27, 30),
        Rgb(54, 118, 52), Rgb(236, 236, 236), Rgb(150, 150, 158), Rgb(80, 80, 86)
    };
    Colours c = Dark() ? dark : light;
    RGBA accent;
    if (WallpaperSelector(accent)) {
        // (dark enough for the white writing on it)
        const double bright = (0.299 * accent.r + 0.587 * accent.g + 0.114 * accent.b) * 255.0;
        if (bright > 135.0) accent = Toward(accent, Rgb(0, 0, 0), 1.0 - 135.0 / bright);
        c.hover = accent;
        c.active[0] = Toward(accent, Rgb(0, 0, 0), 0.42);
        c.active[1] = Toward(accent, Rgb(0, 0, 0), 0.2);
    }
    return c;
}

// ---- Drawing --------------------------------------------------------------
static void Source(cairo_t* cr, RGBA c) { cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a); }

static void Fill(cairo_t* cr, double x, double y, double w, double h, RGBA c) {
    Source(cr, c);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
}

// A rectangle, rounded or not, filled from one colour at its top to another at its foot.
static void Shade(cairo_t* cr, double x, double y, double w, double h, RGBA top, RGBA foot, double round = 0.0) {
    cairo_pattern_t* p = cairo_pattern_create_linear(0, y, 0, y + h);
    cairo_pattern_add_color_stop_rgba(p, 0, top.r, top.g, top.b, top.a);
    cairo_pattern_add_color_stop_rgba(p, 1, foot.r, foot.g, foot.b, foot.a);
    cairo_set_source(cr, p);
    if (round > 0) RoundedRectPath(cr, x, y, w, h, round);
    else cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
    cairo_pattern_destroy(p);
}

// The taskbar's five-stop gloss.
static void Gloss(cairo_t* cr, double x, double w, const RGBA* stops, int count, const double* at) {
    cairo_pattern_t* p = cairo_pattern_create_linear(0, 0, 0, kBarHeight);
    for (int i = 0; i < count; ++i) cairo_pattern_add_color_stop_rgb(p, at[i], stops[i].r, stops[i].g, stops[i].b);
    cairo_set_source(cr, p);
    cairo_rectangle(cr, x, 0, w, kBarHeight);
    cairo_fill(cr);
    cairo_pattern_destroy(p);
}

static double TextWidth(const std::string& text, double size, bool bold) {
    double w = 0;
    MeasureText(text, size, bold, &w, nullptr);
    return w;
}

// Text centred on a line, ellipsized, with a shadow under it if asked; `slant` leans it as the Start button's is.
static void Text(cairo_t* cr, const std::string& text, double x, double middle, double width, RGBA colour, double size,
    bool bold = false, bool shadow = true, double slant = 0.0) {
    double h = 0;
    MeasureText("Ag", size, bold, nullptr, &h);
    cairo_save(cr);
    cairo_translate(cr, std::floor(x), std::floor(middle - h / 2));
    if (slant != 0.0) {
        cairo_matrix_t lean;
        cairo_matrix_init(&lean, 1, 0, -slant, 1, slant * h, 0);
        cairo_transform(cr, &lean);
    }
    if (shadow) DrawText(cr, text, 1, 1, size, bold, Rgb(0, 0, 0, 110 / 255.0), std::max(1.0, width));
    DrawText(cr, text, 0, 0, size, bold, colour, std::max(1.0, width));
    cairo_restore(cr);
}

static void Picture(cairo_t* cr, cairo_surface_t* s, double x, double y, double size, double alpha = 1.0) {
    if (s == nullptr) return;
    const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    if (w <= 0 || h <= 0) return;
    const double by = size / std::max(w, h);
    cairo_save(cr);
    cairo_translate(cr, x + (size - w * by) / 2, y + (size - h * by) / 2);
    cairo_scale(cr, by, by);
    cairo_set_source_surface(cr, s, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint_with_alpha(cr, alpha);
    cairo_restore(cr);
}

// The Start button's emblem: a leaf, hDesktop's own drawing, `size` pixels across.
static void Emblem(cairo_t* cr, double x, double y, double size) {
    const double s = size / 20.0;
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    cairo_move_to(cr, 3, 17);
    cairo_curve_to(cr, 0, 7, 8, 1, 19, 1);
    cairo_curve_to(cr, 19, 12, 12, 19, 3, 17);
    cairo_close_path(cr);
    Source(cr, Rgb(255, 255, 255));
    cairo_fill(cr);
    Source(cr, Rgb(64, 140, 40));
    cairo_set_line_width(cr, 1.2);
    cairo_move_to(cr, 2, 19); cairo_line_to(cr, 14, 6);
    cairo_move_to(cr, 7, 14); cairo_line_to(cr, 14, 13);
    cairo_move_to(cr, 10, 10); cairo_line_to(cr, 10, 5);
    cairo_stroke(cr);
    cairo_restore(cr);
}

// "Taskbar Background Follows Current Wallpaper": the wallpaper that lies behind a taskbar at the foot of the screen, softly
// blurred, held where white writing reads on it, glossy, and once more in a second shade for the tray's ground.
class WallpaperStrip {
public:
    // `veil` nullptr: the XP style's gloss; else the picture lies under a veil of that colour, of strength `part`.
    explicit WallpaperStrip(int high = kBarHeight) : fHigh(high) {}
    ~WallpaperStrip() { Clear(); }

    // false: not asked for, or the picture is not known.
    bool Update(int width, int screenW, int screenH, const RGBA* veil = nullptr, double part = 0.0) {
        const int pw = DockWallpaper::sWidth, ph = DockWallpaper::sHeight;
        if (!gSettings.themeBarFollows || DockWallpaper::sSerial == 0 || pw < 2 || ph < 2
            || DockWallpaper::sPixels.size() < static_cast<size_t>(pw) * ph * 4 || width < 1 || screenH < fHigh)
            return false;
        if (fBar != nullptr && fSerial == DockWallpaper::sSerial && fTheme == gSettings.theme && fWidth == width) return true;
        Clear();
        fBar = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, fHigh);
        fTray = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, fHigh);
        const bool dark = Dark();
        for (int y = 0; y < fHigh; ++y) {
            // the gloss, from the top edge down: how much lighter or darker a row is
            const float down = static_cast<float>(y) / (fHigh - 1);
            static const float at[5] = {0.0f, 0.08f, 0.22f, 0.82f, 1.0f}, gain[5] = {1.1f, 1.5f, 1.0f, 0.9f, 0.55f};
            int k = 0;
            while (k < 3 && down > at[k + 1]) ++k;
            const float gloss = veil != nullptr ? 1.0f : gain[k] + (gain[k + 1] - gain[k]) * (down - at[k]) / (at[k + 1] - at[k]);
            const float v = std::clamp((screenH - fHigh + y + 0.5f) * ph / screenH - 0.5f, 0.0f, ph - 1.0f);
            const int v0 = static_cast<int>(v), v1 = std::min(ph - 1, v0 + 1);
            uint8_t* bar = cairo_image_surface_get_data(fBar) + y * cairo_image_surface_get_stride(fBar);
            uint8_t* tray = cairo_image_surface_get_data(fTray) + y * cairo_image_surface_get_stride(fTray);
            for (int x = 0; x < width; ++x, bar += 4, tray += 4) {
                const float u = std::clamp((x + 0.5f) * pw / screenW - 0.5f, 0.0f, pw - 1.0f);
                const int u0 = static_cast<int>(u), u1 = std::min(pw - 1, u0 + 1);
                float bgr[3];
                for (int i = 0; i < 3; ++i) {
                    auto p = [&](int px, int py) { return static_cast<float>(DockWallpaper::sPixels[(static_cast<size_t>(py) * pw + px) * 4 + i]); };
                    const float top = p(u0, v0) + (p(u1, v0) - p(u0, v0)) * (u - u0);
                    const float foot = p(u0, v1) + (p(u1, v1) - p(u0, v1)) * (u - u0);
                    bgr[i] = top + (foot - top) * (v - v0);
                }
                if (veil != nullptr) {
                    const float own[3] = {static_cast<float>(veil->b * 255), static_cast<float>(veil->g * 255),
                        static_cast<float>(veil->r * 255)};
                    for (int i = 0; i < 3; ++i) bgr[i] += (own[i] - bgr[i]) * static_cast<float>(part);
                } else {
                    const float light = 0.114f * bgr[0] + 0.587f * bgr[1] + 0.299f * bgr[2];
                    const float most = dark ? 60.0f : 110.0f;
                    if (light > most) for (float& channel : bgr) channel *= most / light;
                    else if (!dark && light < 55.0f) for (float& channel : bgr) channel += 55.0f - light;
                }
                for (int i = 0; i < 3; ++i) {
                    bar[i] = static_cast<uint8_t>(std::min(255.0f, bgr[i] * gloss + 0.5f));
                    tray[i] = static_cast<uint8_t>(std::min(255.0f, bgr[i] * gloss * 0.78f + 0.5f));
                }
                bar[3] = tray[3] = 255;
            }
        }
        cairo_surface_mark_dirty(fBar);
        cairo_surface_mark_dirty(fTray);
        fSerial = DockWallpaper::sSerial;
        fTheme = gSettings.theme;
        fWidth = width;
        return true;
    }

    cairo_surface_t* Bar() const { return fBar; }
    cairo_surface_t* Tray() const { return fTray; }

private:
    void Clear() {
        if (fBar) cairo_surface_destroy(fBar);
        if (fTray) cairo_surface_destroy(fTray);
        fBar = fTray = nullptr;
    }

    cairo_surface_t* fBar = nullptr;
    cairo_surface_t* fTray = nullptr;
    int fHigh, fSerial = 0, fTheme = -1, fWidth = 0;
};

// ---- Things the Start menu opens -----------------------------------------
static AppEntry* FirstEntry(std::initializer_list<const char*> ids) {
    for (const char* id : ids) if (AppEntry* e = gApps->ById(id)) return e;
    return nullptr;
}

static std::string FolderIcon(const std::string& path) {
    GFile* file = g_file_new_for_path(path.c_str());
    GFileInfo* info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_ICON, G_FILE_QUERY_INFO_NONE, nullptr, nullptr);
    std::string name = "folder";
    if (info != nullptr) {
        const std::string found = AppDatabase::IconNameFor(g_file_info_get_icon(info));
        if (!found.empty()) name = found;
        g_object_unref(info);
    }
    g_object_unref(file);
    return name;
}

static std::string UserName() {
    std::string name;
    if (const struct passwd* user = getpwuid(getuid())) {
        name = user->pw_gecos != nullptr ? user->pw_gecos : "";
        if (name.find(',') != std::string::npos) name.resize(name.find(','));
        if (name.empty()) name = user->pw_name;
        if (!name.empty()) name[0] = static_cast<char>(toupper(static_cast<unsigned char>(name[0])));
    }
    return name.empty() ? "User" : name;
}

// The user's own picture, `px` pixels across.
static IconRef UserFace(int px) {
    const std::string places[] = {HomeDir() + "/.face.icon", HomeDir() + "/.face",
        std::string("/var/lib/AccountsService/icons/") + g_get_user_name()};
    for (const std::string& path : places) {
        if (!FileExists(path)) continue;
        if (IconRef face = MakeIconRef(IconTheme::LoadFile(path, px))) return face;
    }
    return CachedIcon("user-identity", px);
}

// Restart and Turn Off ask first: the desktop's own question on KDE, else one of ours.
static void AskToShutDown(bool reboot) {
    auto ours = [reboot]() {
        ShowAlert(reboot ? "Restart" : "Turn Off",
            reboot ? "Restart the computer now?" : "Turn the computer off now?",
            {"Cancel", reboot ? "Restart" : "Turn Off"}, [reboot](int choice) {
                if (choice == 1) RunDetached(reboot ? "systemctl reboot" : "systemctl poweroff");
            }, 0);
    };
    GDBusConnection* bus = OnKdePlasma() ? g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr) : nullptr;
    if (bus == nullptr) {
        ours();
        return;
    }
    auto* fallback = new std::function<void()>(ours);
    g_dbus_connection_call(bus, "org.kde.LogoutPrompt", "/LogoutPrompt", "org.kde.LogoutPrompt",
        reboot ? "promptReboot" : "promptShutDown", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
        [](GObject* source, GAsyncResult* result, gpointer data) {
            auto* fallback = static_cast<std::function<void()>*>(data);
            if (GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr))
                g_variant_unref(reply);
            else
                (*fallback)();
            delete fallback;
        }, fallback);
    g_object_unref(bus);
}

// ---- The Start menu -------------------------------------------------------
static const double kMenuWidth = 400, kHeader = 58, kFoot = 40, kLeft = 210;
static const double kBigRow = 40, kSmallRow = 28;
static const double kMenuHeight = kHeader + kFoot + 8 * kBigRow + 44;

// The surface covers the screen above the taskbar, so that a click beside the menu closes it.
class StartMenu : public LayerPanel {
public:
    StartMenu() {
        Fill();
        Config cfg;
        cfg.layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
        cfg.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
            | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        cfg.keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
        cfg.nameSpace = "hdesktop-startmenu";
        CreateLayer(cfg);
    }

    std::function<void()> close;

    void Paint(cairo_t* cr) override {
        const Colours c = Palette();
        const double w = kMenuWidth, h = MenuHeight();
        cairo_save(cr);
        cairo_translate(cr, 0, MenuTop());
        cairo_rectangle(cr, 0, 0, w, h);
        cairo_clip(cr);
        XpTheme::Fill(cr, 0, 0, w, h, c.left);
        XpTheme::Fill(cr, kLeft, kHeader, w - kLeft, h - kHeader - kFoot, c.right);
        Shade(cr, 0, 0, w, kHeader, c.header[0], c.header[1]);
        XpTheme::Fill(cr, 0, kHeader - 2, w, 2, Rgb(240, 150, 40));
        // the picture, straight on the header, and the name
        Picture(cr, Face(), 14, 13, 32);
        Text(cr, fName, 62, 29, w - 70, Rgb(255, 255, 255), 16, true);
        XpTheme::Fill(cr, 0, h - kFoot, w, kFoot, c.foot);

        const HRect list = ListArea();
        for (size_t i = 0; i < fItems.size(); ++i) {
            const Item& item = fItems[i];
            const HRect a = Area(item);
            if (item.scrolls && (a.bottom <= list.top || a.top >= list.bottom)) continue;
            cairo_save(cr);
            if (item.scrolls) {
                cairo_rectangle(cr, list.left, list.top, list.Width(), list.Height());
                cairo_clip(cr);
            }
            if (item.header) {
                Text(cr, item.label, a.left + 8, a.bottom - 11, a.Width() - 12, c.faint, 11, true, false);
                XpTheme::Fill(cr, a.left + 8, a.bottom - 2, a.Width() - 16, 1, c.faint);
                cairo_restore(cr);
                continue;
            }
            const bool foot = a.top >= h - kFoot;
            const bool big = a.left < kLeft && !foot;
            if (item.line) XpTheme::Fill(cr, a.left + 10, a.top - 5, a.Width() - 20, 1, c.faint);
            if (static_cast<int>(i) == fLit) XpTheme::Fill(cr, a.left, a.top, a.Width(), a.Height(), c.hover);
            if (foot) {
                // Restart: a green square, Turn Off: a red one, with their signs in white
                const bool restart = item.command == kRestart;
                const double sx = a.left + 6, sy = a.top + 5;
                Shade(cr, sx, sy, 22, 22, restart ? Rgb(110, 190, 80) : Rgb(238, 110, 80),
                    restart ? Rgb(46, 124, 34) : Rgb(180, 44, 24), 4);
                PowerSign(cr, sx + 11, sy + 11, restart);
                Text(cr, item.label, sx + 29, a.top + 16, a.Width() - 38, c.text, 12);
            } else if (big) {
                Picture(cr, Icon(item.icon), a.left + 6, a.top + 4, 32);
                Text(cr, item.label, a.left + 46, a.top + 20, a.Width() - 50, c.text, 12);
            } else {
                Picture(cr, Icon(item.icon), a.left + 8, a.top + 4, 20);
                Text(cr, item.label, a.left + 36, a.top + 14, a.Width() - 40, c.text, 12, true);
            }
            cairo_restore(cr);
        }
        if (fHigh > list.Height()) {       // the scroll bar: how far down the list is, and a handle on it
            const HRect t = Thumb();
            Source(cr, fDragging ? Rgb(255, 255, 255) : c.faint);
            RoundedRectPath(cr, t.left, t.top, t.Width(), t.Height(), 3);
            cairo_fill(cr);
        }
        if (fAsked >= 0) {       // a row's own little menu, from a right click
            const bool lit = fAskArea.Contains(fPointerX, fPointerY);
            const HRect& a = fAskArea;
            XpTheme::Fill(cr, a.left, a.top, a.Width(), a.Height(), Dark() ? Rgb(46, 46, 50) : Rgb(252, 252, 248));
            if (lit) XpTheme::Fill(cr, a.left + 2, a.top + 2, a.Width() - 4, a.Height() - 4, c.hover);
            Source(cr, c.rim);
            cairo_set_line_width(cr, 1);
            cairo_rectangle(cr, a.left + 0.5, a.top + 0.5, a.Width() - 1, a.Height() - 1);
            cairo_stroke(cr);
            Text(cr, gSettings.favorites.count(fItems[fAsked].app) != 0 ? "Remove from Favorites" : "Add to Favorites",
                a.left + 12, a.top + a.Height() / 2, a.Width() - 16, lit || Dark() ? Rgb(255, 255, 255) : Rgb(0, 0, 0), 12,
                false, false);
        }
        Source(cr, c.rim);
        cairo_set_line_width(cr, 1);
        cairo_rectangle(cr, 0.5, 0.5, w - 1, h - 1);
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    void PointerEnter(double x, double y) override { PointerMotion(x, y); }

    void PointerMotion(double x, double y) override {
        y -= MenuTop();
        if (fDragging) {      // the handle goes with the pointer, and the list with the handle
            const HRect list = ListArea(), thumb = Thumb();
            const double travel = list.Height() - 4 - thumb.Height();
            if (travel > 0) ScrollTo((y - fGrip - list.top - 2) / travel * (fHigh - list.Height()));
            Redraw();
            return;
        }
        const bool onAsk = fAsked >= 0 && fAskArea.Contains(x, y) != fAskArea.Contains(fPointerX, fPointerY);
        fPointerX = x;
        fPointerY = y;
        const int at = fAsked >= 0 ? fAsked : ItemAt(x, y);
        if (at == fLit && !onAsk) return;
        fLit = at;
        Redraw();
    }

    void PointerLeave() override {
        if (fAsked < 0 && fLit >= 0) { fLit = -1; Redraw(); }
    }

    void PointerButton(int button, bool pressed, uint32_t) override {
        const double x = gWl.pointerX, y = gWl.pointerY - MenuTop();
        if (!pressed) {
            if (fDragging) { fDragging = false; Redraw(); return; }
            if (!fPressed || button != kButtonLeft) return;
            fPressed = false;
            const int at = ItemAt(x, y);
            if (at >= 0) Choose(fItems[at]);
            return;
        }
        if (x < 0 || y < 0 || x >= kMenuWidth) {      // a click elsewhere
            Close();
            return;
        }
        fPointerX = x;
        fPointerY = y;
        if (fAsked >= 0) {
            // a click on the row's menu does what it says, one beside it only puts it away
            const bool chosen = fAskArea.Contains(x, y);
            const std::string app = fItems[fAsked].app;
            fAsked = -1;
            fPressed = false;
            if (chosen) {
                if (gSettings.favorites.erase(app) == 0) gSettings.favorites.insert(app);
                SaveConfiguration();
                FillList();
                fLit = ItemAt(x, y);
            }
            Redraw();
            return;
        }
        const HRect list = ListArea();
        if (button == kButtonLeft && fHigh > list.Height() && list.Contains(x, y) && x >= list.right - 12) {
            // on the scroll bar: the handle is taken where it is, or brought under the pointer first
            const HRect thumb = Thumb();
            fGrip = y >= thumb.top && y <= thumb.bottom ? y - thumb.top : thumb.Height() / 2;
            fDragging = true;
            fLit = -1;
            PointerMotion(x, y + MenuTop());
            return;
        }
        if (button == kButtonRight) {
            const int at = ItemAt(x, y);
            if (at < 0 || !fItems[at].scrolls) return;
            fAsked = fLit = at;
            const double left = std::min(x, kMenuWidth - 181), top = std::min(y, MenuHeight() - 33);
            fAskArea = HRect{static_cast<float>(left), static_cast<float>(top), static_cast<float>(left + 176),
                static_cast<float>(top + 28)};
            Redraw();
            return;
        }
        fPressed = button == kButtonLeft;
    }

    void PointerAxis(double dy) override {
        ScrollTo(fScroll - dy * kBigRow);
        fLit = ItemAt(fPointerX, fPointerY);
        Redraw();
    }

    void Key(xkb_keysym_t sym, const std::string&) override {
        if (sym == XKB_KEY_Escape) Close();
    }

private:
    enum Command { kOpen = 0, kSettings, kSearch, kRun, kRestart, kShutDown };

    struct Item {
        std::string label;
        std::string app;                 // a desktop file id to launch ...
        std::string folder;              // ... or a folder to open ...
        Command command = kOpen;         // ... or something of hDesktop's own
        std::string icon;
        HRect area{0, 0, 0, 0};          // (a row of the list: where it is when the list is not moved)
        bool line = false;               // a separator above it
        bool scrolls = false;            // a row of the left column's list, which the wheel moves
        bool header = false;             // ... the title of a part of it
    };

    double MenuHeight() const { return std::min<double>(kMenuHeight, height > 0 ? height : kMenuHeight); }
    double MenuTop() const { return height - MenuHeight(); }

    // the left column's list, between the header and the foot
    HRect ListArea() const {
        return HRect{2, static_cast<float>(kHeader + 1), static_cast<float>(kLeft - 1), static_cast<float>(MenuHeight() - kFoot - 1)};
    }

    HRect Area(const Item& item) const {
        HRect a = item.area;
        if (item.scrolls) { a.top -= fScroll; a.bottom -= fScroll; }
        else if (item.command == kRestart || item.command == kShutDown) { a.top += MenuHeight(); a.bottom += MenuHeight(); }
        return a;
    }

    HRect Thumb() const {
        const HRect list = ListArea();
        const double track = list.Height() - 4, thumb = std::max(30.0, track * list.Height() / std::max(fHigh, 1.0));
        const double most = std::max(1.0, fHigh - list.Height());
        const double top = list.top + 2 + (track - thumb) * fScroll / most;
        return HRect{list.right - 8, static_cast<float>(top), list.right - 2, static_cast<float>(top + thumb)};
    }

    void ScrollTo(double to) {
        fScroll = std::clamp(to, 0.0, std::max(0.0, fHigh - ListArea().Height()));
        fAsked = -1;
    }

    int ItemAt(double x, double y) const {
        for (size_t i = 0; i < fItems.size(); ++i) {
            const Item& item = fItems[i];
            if (item.header || !Area(item).Contains(x, y) || (item.scrolls && !ListArea().Contains(x, y))) continue;
            return static_cast<int>(i);
        }
        return -1;
    }

    void Close() {
        if (close) {
            auto cb = close;
            RunLater(cb);
        }
    }

    void Choose(const Item& item) {
        if (!item.app.empty()) {
            if (AppEntry* e = gApps->ById(item.app)) LaunchApp(e);
        } else if (!item.folder.empty()) {
            OpenPath(item.folder);
        } else if (item.command == kSettings) {
            RunLater([]() { ShowConfigPanel(); });
        } else if (item.command == kSearch) {      // the app drawer, where typing searches
            RunLater([]() { if (!AppDrawerOpen()) ToggleAppDrawer(); });
        } else if (item.command == kRun) {
            GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
            if (bus != nullptr) {
                g_dbus_connection_call(bus, "org.kde.krunner", "/App", "org.kde.krunner.App", "display", nullptr, nullptr,
                    G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr, nullptr);
                g_object_unref(bus);
            }
        } else if (item.command == kRestart || item.command == kShutDown) {
            const bool reboot = item.command == kRestart;
            RunLater([reboot]() { AskToShutDown(reboot); });
        }
        Close();
    }

    static void PowerSign(cairo_t* cr, double x, double y, bool restart) {
        cairo_save(cr);
        Source(cr, Rgb(255, 255, 255));
        cairo_set_line_width(cr, 2);
        cairo_new_path(cr);
        if (restart) {
            cairo_arc(cr, x, y, 5, -40 * M_PI / 180 + 0.35, -40 * M_PI / 180 + 2 * M_PI - 0.95);
            cairo_stroke(cr);
            cairo_move_to(cr, x + 2, y - 6); cairo_line_to(cr, x + 7, y - 5); cairo_line_to(cr, x + 3, y);
            cairo_close_path(cr);
            cairo_fill(cr);
        } else {
            cairo_arc(cr, x, y, 5, -M_PI / 2 + 0.6, -M_PI / 2 - 0.6 + 2 * M_PI);
            cairo_stroke(cr);
            cairo_move_to(cr, x, y - 7); cairo_line_to(cr, x, y - 1);
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    // (a small one is made from the 32 pixel picture: themes draw their smallest icons as plain line drawings)
    cairo_surface_t* Icon(const std::string& name) {
        return CachedIcon(name, static_cast<int>(std::ceil(32 * std::max(1.0, scale)))).get();
    }

    cairo_surface_t* Face() {
        const int px = static_cast<int>(std::ceil(32 * std::max(1.0, scale)));
        if (fFace == nullptr || fFacePixels != px) {
            fFacePixels = px;
            fFace = UserFace(px);
        }
        return fFace.get();
    }

    // the left column, as the app drawer has it: the favorites first, then the other programs, the wheel moving them (made
    // again when a favorite is added or removed; the list stays where it was moved to)
    void FillList() {
        fItems.erase(std::remove_if(fItems.begin(), fItems.end(), [](const Item& i) { return i.scrolls; }), fItems.end());
        std::vector<const AppEntry*> favorites, others;
        std::set<std::string> seen;
        for (const auto& e : gApps->Entries()) {
            if (!e->show || !seen.insert(e->id).second) continue;
            (gSettings.favorites.count(e->id) != 0 ? favorites : others).push_back(e.get());
        }
        auto byName = [](const AppEntry* a, const AppEntry* b) { return g_utf8_collate(a->name.c_str(), b->name.c_str()) < 0; };
        std::sort(favorites.begin(), favorites.end(), byName);
        std::sort(others.begin(), others.end(), byName);
        double y = kHeader + 2;
        for (int part = 0; part < 2; ++part) {
            const auto& programs = part == 0 ? favorites : others;
            if (programs.empty()) continue;
            Item title;
            title.label = part == 0 ? "Favorites" : "Applications";
            title.header = title.scrolls = true;
            title.area = HRect{2, static_cast<float>(y), static_cast<float>(kLeft - 3), static_cast<float>(y + 22)};
            fItems.push_back(title);
            y += 24;
            for (const AppEntry* program : programs) {
                Item item;
                item.label = program->name;
                item.app = program->id;
                item.icon = program->iconName;
                item.scrolls = true;
                item.area = HRect{2, static_cast<float>(y), static_cast<float>(kLeft - 14), static_cast<float>(y + kBigRow)};
                fItems.push_back(item);
                y += kBigRow;
            }
        }
        fHigh = y - (kHeader + 2);
        fScroll = std::clamp(fScroll, 0.0, std::max(0.0, fHigh - (kMenuHeight - kFoot - 1 - kHeader - 1)));
    }

    void Fill() {
        fName = UserName();
        FillList();

        // the right column: the first six folders of the home folder, then the system
        double y = kHeader + 6;
        auto right = [&](Item item, bool line) {
            if (line) y += 8;
            item.line = line;
            item.area = HRect{static_cast<float>(kLeft + 2), static_cast<float>(y), static_cast<float>(kMenuWidth - 3),
                static_cast<float>(y + kSmallRow)};
            fItems.push_back(item);
            y += kSmallRow;
        };
        auto program = [&](const char* title, std::initializer_list<const char*> ids, bool line) {
            AppEntry* e = FirstEntry(ids);
            if (e == nullptr) return false;
            Item item;
            item.label = title;
            item.app = e->id;
            item.icon = e->iconName;
            right(item, line);
            return true;
        };
        auto own = [&](const char* title, Command command, const char* icon, bool line) {
            Item item;
            item.label = title;
            item.command = command;
            item.icon = icon;
            right(item, line);
        };
        std::vector<std::string> folders;
        if (DIR* d = opendir(HomeDir().c_str())) {
            while (struct dirent* entry = readdir(d)) {
                if (entry->d_name[0] == '.') continue;
                if (g_file_test((HomeDir() + "/" + entry->d_name).c_str(), G_FILE_TEST_IS_DIR)) folders.push_back(entry->d_name);
            }
            closedir(d);
        }
        std::sort(folders.begin(), folders.end(),
            [](const std::string& a, const std::string& b) { return g_utf8_collate(a.c_str(), b.c_str()) < 0; });
        for (size_t i = 0; i < folders.size() && i < 6; ++i) {
            Item item;
            item.label = folders[i];
            item.folder = HomeDir() + "/" + folders[i];
            item.icon = FolderIcon(item.folder);
            right(item, false);
        }
        const bool panel = program("Control Panel", {"systemsettings.desktop", "org.gnome.Settings.desktop",
            "gnome-control-center.desktop", "xfce-settings-manager.desktop"}, true);
        const bool printers = program("Printers", {"kcm_printer_manager.desktop", "system-config-printer.desktop"}, !panel);
        own("hDesktop Settings", kSettings, "preferences-system", !panel && !printers);
        const bool help = program("Help and Support", {"org.kde.khelpcenter.desktop", "yelp.desktop"}, true);
        own("Search", kSearch, "system-search", !help);
        if (OnKdePlasma()) own("Run…", kRun, "system-run", false);

        // the foot: Restart and Turn Off (their heights counted from the menu's foot)
        Item restart, off;
        restart.label = "Restart";
        restart.command = kRestart;
        restart.area = HRect{static_cast<float>(kMenuWidth - 197), static_cast<float>(-kFoot + 4),
            static_cast<float>(kMenuWidth - 108), static_cast<float>(-4)};
        off.label = "Turn Off";
        off.command = kShutDown;
        off.area = HRect{static_cast<float>(kMenuWidth - 103), static_cast<float>(-kFoot + 4),
            static_cast<float>(kMenuWidth - 8), static_cast<float>(-4)};
        fItems.push_back(restart);
        fItems.push_back(off);
    }

    std::vector<Item> fItems;
    IconRef fFace;
    int fFacePixels = 0;
    std::string fName = "User";
    int fLit = -1, fAsked = -1;     // the row under the pointer, and the one whose little menu is open
    HRect fAskArea{0, 0, 0, 0};
    double fPointerX = -1, fPointerY = -1;
    bool fPressed = false, fDragging = false;
    double fGrip = 0;               // where on the scroll bar's handle it is held
    double fScroll = 0, fHigh = 0;  // how far the left column's list is moved, and how high it is
};

static std::unique_ptr<LayerPanel> sStart;     // the theme's Start menu, while it is open

static void CloseStartMenu();

// ---- The taskbar ----------------------------------------------------------
class Taskbar : public LayerPanel {
public:
    explicit Taskbar(int high = kBarHeight) : fBarHigh(high) {
        Config cfg;
        cfg.layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
        cfg.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT
            | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        cfg.height = fBarHigh;
        cfg.keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
        cfg.nameSpace = "hdesktop-taskbar";
        CreateLayer(cfg);
        zwlr_layer_surface_v1_set_exclusive_zone(layerSurface, fBarHigh);
        wl_surface_commit(surface);
    }

    ~Taskbar() override {
        if (fHoverTimer) g_source_remove(fHoverTimer);
        if (fLeaveTimer) g_source_remove(fLeaveTimer);
        gMenus.CloseHover();
    }

    // The pointer is not on the bar (KWin does not always say that it has left it when the Start menu comes up).
    void PointerElsewhere() {
        if (gWl.pointerFocus != this) fOver.clear();
    }

    // (for the other styles' own surfaces: the dock engine is open to this class only)
    static bool IsPinned(const std::string& id) { return DockEngine::IsDocked(id); }

    static void SetPinned(const std::string& id, bool pin) {
        if (gDock == nullptr) return;
        gDock->ChangeDock([id, pin]() {
            auto& docked = gSettings.docked;
            if (!pin) docked.erase(std::remove(docked.begin(), docked.end(), id), docked.end());
            else if (!DockEngine::IsDocked(id)) docked.push_back(id);
        });
    }

    static float CpuLoad() { return gDock != nullptr ? gDock->fCpu.Average() : 0.0f; }

    virtual void ForgetIcons() {
        fAppIcons.clear();
        fTrayIcons.clear();
        fIconRects.clear();
    }

    void Paint(cairo_t* cr) override {
        const Colours c = Palette();
        const double w = width;
        fHits.clear();
        int screenX, screenY, screenW, screenH;
        WorkspacePopup::ScreenRect(&screenX, &screenY, &screenW, &screenH);
        const bool pictured = fStrip.Update(width, screenW, screenH);
        static const double barAt[5] = {0.0, 20 / 255.0, 56 / 255.0, 210 / 255.0, 1.0};
        if (pictured) {
            cairo_set_source_surface(cr, fStrip.Bar(), 0, 0);
            cairo_paint(cr);
        } else {
            Gloss(cr, 0, w, c.bar, 5, barAt);
        }

        // the Start button: square at the screen's edge, round at the other end
        const double startW = 97;
        const bool open = sStart != nullptr;
        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, startW + 1, kBarHeight);
        cairo_clip(cr);
        Shade(cr, -14, 0, startW + 14, kBarHeight, open ? Rgb(44, 112, 40) : Rgb(104, 190, 92),
            open ? Rgb(36, 92, 32) : Rgb(38, 116, 34), 11);
        Shade(cr, 0, 2, startW - 8, 10, open ? Rgb(60, 130, 54) : Rgb(128, 208, 112),
            open ? Rgb(48, 118, 44) : Rgb(70, 160, 60), 5);
        cairo_restore(cr);
        Emblem(cr, 9, 5, 20);
        Text(cr, "start", 35, 15, 60, Rgb(255, 255, 255), 17, true, true, 0.22);
        Hit(kHitStart, HRect{0, 0, static_cast<float>(startW), kBarHeight});

        // the clock, the tray and the widgets, from the right, on one ground
        time_t now = time(nullptr);
        struct tm when;
        localtime_r(&now, &when);
        char clock[32] = "";
        if (gSettings.showClock) strftime(clock, sizeof(clock), gSettings.clock24h ? "%H:%M" : "%l:%M %p", &when);
        const char* shown = clock[0] == ' ' ? clock + 1 : clock;
        const double clockW = gSettings.showClock ? std::ceil(TextWidth(shown, 11, false)) + 16 : 4;
        const std::vector<TrayItem*> tray = gSettings.showSystemTray ? gTray.VisibleItems() : std::vector<TrayItem*>();
        const double trayW = tray.empty() ? 0 : tray.size() * 21.0 + 5;
        const double volumeW = gSettings.showVolume ? 22 : 0;
        const double cpuW = gSettings.showCpuGraph ? 46 : 0;
        const int desks = gSettings.workspaceSwitcher && gWorkspaces.Available() ? gWorkspaces.Count() : 0;
        const double deskW = desks > 1 ? desks * 15.0 + 6 : 0;
        const double clockX = w - clockW;
        const double groundX = clockX - trayW - volumeW - cpuW - deskW - 8;
        {
            // (its top edge is the taskbar's own, so that it does not seem to stand up from it)
            if (pictured) {
                cairo_set_source_surface(cr, fStrip.Tray(), 0, 0);
                cairo_rectangle(cr, groundX, 0, w - groundX, kBarHeight);
                cairo_fill(cr);
            } else {
                const RGBA stops[4] = {c.bar[0], c.bar[1], c.tray[0], c.tray[1]};
                static const double at[4] = {0.0, 20 / 255.0, 56 / 255.0, 1.0};
                Gloss(cr, groundX, w - groundX, stops, 4, at);
            }
            XpTheme::Fill(cr, groundX, 4, 1, kBarHeight - 4, c.trayEdge);
        }
        if (gSettings.showClock) {
            Text(cr, shown, clockX + 8, 15, clockW, Rgb(255, 255, 255), 11);
            Hit(kHitClock, HRect{static_cast<float>(clockX), 0, static_cast<float>(w), kBarHeight});
        }
        double x = clockX - trayW;
        const int px = static_cast<int>(std::ceil(16 * std::max(1.0, scale)));
        std::map<std::string, std::pair<std::string, IconRef>> trayIcons;
        for (TrayItem* it : tray) {
            const std::string key = it->service + it->path;
            Picture(cr, TrayPicture(it, px, trayIcons).get(), x + 5, 7, 16, TrayAlpha(it));
            Hit(kHitTray, HRect{static_cast<float>(x + 2), 0, static_cast<float>(x + 23), kBarHeight}, key);
            x += 21;
        }
        fTrayIcons.swap(trayIcons);
        x = clockX - trayW;
        if (volumeW > 0) {
            x -= volumeW;
            Speaker(cr, x + 3, 7, Rgb(255, 255, 255));
            Hit(kHitVolume, HRect{static_cast<float>(x), 0, static_cast<float>(x + volumeW), kBarHeight});
        }
        if (cpuW > 0) {
            x -= cpuW;
            CpuGraph(cr, x + 3, 7, cpuW - 8, 16, Rgb(8, 10, 14, 0.9), Rgb(90, 230, 110));
            Hit(kHitCpu, HRect{static_cast<float>(x), 0, static_cast<float>(x + cpuW), kBarHeight});
        }
        if (deskW > 0) {
            x -= deskW;
            const int active = gWorkspaces.ActiveIndex();
            for (int i = 0; i < desks; ++i) {
                const double left = x + 3 + i * 15.0;
                XpTheme::Fill(cr, left, 9, 13, 12, i == active ? Rgb(255, 255, 255, 0.9) : Rgb(0, 0, 0, 0.35));
                Source(cr, Rgb(255, 255, 255, 0.55));
                cairo_set_line_width(cr, 1);
                cairo_rectangle(cr, left + 0.5, 9.5, 12, 11);
                cairo_stroke(cr);
                Hit(kHitDesk, HRect{static_cast<float>(left - 1), 0, static_cast<float>(left + 14), kBarHeight},
                    std::string(), i);
            }
        }

        // a button for each program
        std::vector<DockApp*> apps;
        if (gDock != nullptr) {
            for (DockApp& app : gDock->fApps)
                if (!app.closing && !app.waiting && !app.windows.empty()) apps.push_back(&app);
        }
        const double from = startW + 8, room = groundX - 10 - from;
        const double each = apps.empty() ? 0 : std::floor(std::min(164.0, room / apps.size()));
        std::map<std::string, std::pair<std::string, IconRef>> appIcons;
        for (size_t i = 0; i < apps.size(); ++i) {
            DockApp& app = *apps[i];
            const double left = from + i * each, bw = std::max(1.0, each - 3);
            const bool front = app.foreground;
            RGBA ignored;
            const bool ownAccent = front && WallpaperSelector(ignored);
            if (!pictured || ownAccent) Shade(cr, left, 3, bw, kBarHeight - 5, front ? c.active[0] : c.task[0],
                front ? c.active[1] : c.task[1], 3);
            if (pictured && !ownAccent) {     // glass over the wallpaper
                Source(cr, front ? Rgb(0, 0, 0, 110 / 255.0) : Rgb(255, 255, 255, 36 / 255.0));
                RoundedRectPath(cr, left, 3, bw, kBarHeight - 5, 3);
                cairo_fill(cr);
            }
            XpTheme::Fill(cr, left + 3, 3, std::max(0.0, bw - 6), 1, Rgb(255, 255, 255, (front ? 20 : 70) / 255.0));
            Source(cr, Rgb(0, 0, 0, 90 / 255.0));
            cairo_set_line_width(cr, 1);
            RoundedRectPath(cr, left + 0.5, 3.5, std::max(1.0, bw - 1), kBarHeight - 6, 3);
            cairo_stroke(cr);

            const IconRef picture = ProgramPicture(app, px, appIcons);
            if (each >= 24) Picture(cr, picture.get(), left + 6, 7, 16, app.minimized ? 0.6 : 1.0);
            if (each >= 50) {
                Text(cr, app.displayName, left + 28, 15, bw - 34, Rgb(255, 255, 255), 11, front);
            }
            const HRect area{static_cast<float>(left), 0, static_cast<float>(left + bw), kBarHeight};
            Hit(kHitTask, area, app.key);
            NoteIconRect(app, area, 3, kBarHeight - 5);
        }
        fAppIcons.swap(appIcons);
    }

    void PointerEnter(double x, double y) override { PointerMotion(x, y); }

    void PointerMotion(double x, double y) override {
        fX = x;
        fY = y;
        const Target* target = At(x, y);
        const std::string over = target != nullptr ? Name(*target) : std::string();
        if (over == fOver) return;
        fOver = over;
        if (fHoverTimer) { g_source_remove(fHoverTimer); fHoverTimer = 0; }
        if (!fShown.empty() && over != fShown) ScheduleLeave();
        if (over.empty() || over == fShown || sStart != nullptr) return;
        fHoverTimer = RunAfter(350, [this]() { fHoverTimer = 0; ShowHover(); });
    }

    void PointerLeave() override {
        fOver.clear();
        fX = fY = -1;
        if (fHoverTimer) { g_source_remove(fHoverTimer); fHoverTimer = 0; }
        if (!fShown.empty()) ScheduleLeave();
    }

    void PointerButton(int button, bool pressed, uint32_t serial) override {
        if (!pressed) return;
        const double x = gWl.pointerX, y = gWl.pointerY;
        const Target* found = At(x, y);
        HideHover();
        if (fHoverTimer) { g_source_remove(fHoverTimer); fHoverTimer = 0; }
        const Target target = found != nullptr ? *found : Target{kHitNothing, HRect{static_cast<float>(x), 0,
            static_cast<float>(x + 1), static_cast<float>(fBarHigh)}, std::string(), 0};
        if (target.kind == kHitStart) {
            if (button == kButtonLeft) ToggleStart();
            else if (button == kButtonRight) OwnMenu(target.area, serial);
            return;
        }
        CloseStartMenu();
        const bool justClosed = NowMs() - gMenus.LastClosedAt() < 150;
        switch (target.kind) {
            case kHitTask:
                ClickTask(target, button, serial, justClosed);
                break;
            case kHitTray:
                for (TrayItem* it : gTray.VisibleItems()) {
                    if (it->service + it->path != target.key) continue;
                    // Output-local coordinates, the best a Wayland client can offer.
                    int sx, sy, sw, sh;
                    WorkspacePopup::ScreenRect(&sx, &sy, &sw, &sh);
                    const HRect area = target.area;
                    if (button == kButtonRight && justClosed) break;
                    DockEngine::TrayItemClick(it, button, static_cast<int>((area.left + area.right) / 2), sh - fBarHigh,
                        [this, area, serial](std::vector<MenuItem> items) { OpenMenu(area, std::move(items), serial); });
                    break;
                }
                break;
            case kHitClock:
                if (button == kButtonLeft) LaunchCommand(ClockCommand());
                break;
            case kHitVolume:
                if (button == kButtonLeft) LaunchCommand(MixerCommand());
                else if (button == kButtonMiddle) gVolume.SetMuted(!gVolume.muted);
                break;
            case kHitCpu:
                if (button != kButtonMiddle && !justClosed) OpenMenu(target.area, gDock->CpuMenuItems(), serial);
                break;
            case kHitDesk:
                if (button == kButtonLeft) {
                    gWorkspaces.Activate(target.index);
                } else if (button == kButtonRight) {
                    if (WorkspacePopupOpen()) CloseWorkspacePopup();
                    else if (!justClosed && NowMs() - gWsPopupClosedAt > 150) {
                        gMenus.CloseAll();
                        OpenWorkspacePopup(layerSurface, Above(target.area), serial);
                    }
                }
                break;
            default:
                if (button == kButtonRight && !justClosed) OwnMenu(target.area, serial);
                break;
        }
    }

    void PointerAxis(double dy) override {
        const Target* target = At(fX, fY);
        if (target == nullptr) return;
        const int step = static_cast<int>(dy);
        if (target->kind == kHitVolume) {
            gVolume.SetLevel(gVolume.level + step * 0.02f);
        } else if (target->kind == kHitDesk) {
            gWorkspaces.Activate(std::clamp(gWorkspaces.ActiveIndex() - step, 0, gWorkspaces.Count() - 1));
        } else if (target->kind == kHitTray) {
            for (TrayItem* it : gTray.VisibleItems())
                if (it->service + it->path == target->key) gTray.Scroll(it, -step * 120);
        }
        Redraw();
    }

    void ToggleStart() {
        if (sStart != nullptr) {
            CloseStartMenu();
            return;
        }
        gMenus.CloseAll();
        HideHover();
        CloseAppDrawer();
        sStart = NewStart();
        sStart->onClosed = []() { CloseStartMenu(); };
        Redraw();
    }

protected:
    virtual std::unique_ptr<LayerPanel> NewStart() {
        auto menu = std::make_unique<StartMenu>();
        menu->close = []() { CloseStartMenu(); };
        return menu;
    }

    // what resting on the Start button says; empty: nothing
    virtual std::string StartTip() const { return std::string(); }

    // (the dock engine is open to this class only, not to those made from it)
    static std::vector<DockApp*> Programs(bool docked) {
        std::vector<DockApp*> apps;
        if (gDock != nullptr)
            for (DockApp& app : gDock->fApps)
                if (!app.closing && (docked || (!app.waiting && !app.windows.empty()))) apps.push_back(&app);
        return apps;
    }

    static void ScreenSize(int* w, int* h) {
        int x, y;
        WorkspacePopup::ScreenRect(&x, &y, w, h);
    }

    using IconCache = std::map<std::string, std::pair<std::string, IconRef>>;

    // A program's picture, kept from the last painting if it still holds; `kept` gathers those of this one.
    IconRef ProgramPicture(DockApp& app, int px, IconCache& kept) {
        const std::string stamp = std::to_string(px) + "@" + app.appId + "@" + (app.entry ? app.entry->iconName : std::string())
            + "@" + DockEngine::ChosenIcon(app) + "@" + (app.windows.empty() ? std::string() : app.windows.front()->themedIcon);
        auto found = fAppIcons.find(app.key);
        const IconRef picture = found != fAppIcons.end() && found->second.first == stamp
            ? found->second.second : MakeIconRef(DockEngine::AppSurface(app, px));
        kept[app.key] = std::make_pair(stamp, picture);
        return picture;
    }

    IconRef TrayPicture(TrayItem* it, int px, IconCache& kept) {
        const std::string key = it->service + it->path;
        const std::string stamp = std::to_string(it->revision) + "@" + std::to_string(px);
        auto found = fTrayIcons.find(key);
        const IconRef picture = found != fTrayIcons.end() && found->second.first == stamp
            ? found->second.second : MakeIconRef(DockEngine::TraySurface(it, px));
        kept[key] = std::make_pair(stamp, picture);
        return picture;
    }

    static double TrayAlpha(const TrayItem* it) {
        return it->status == "NeedsAttention" ? 0.6 + 0.4 * std::abs(std::sin(NowMs() / 300.0)) : 1.0;
    }

    // (so that a window is minimized into its button)
    void NoteIconRect(DockApp& app, const HRect& area, int top, int high) {
        const int left = static_cast<int>(area.left), wide = static_cast<int>(area.Width());
        const std::string rect = std::to_string(left) + "," + std::to_string(wide) + "," + std::to_string(app.windows.size());
        if (fIconRects[app.key] == rect) return;
        fIconRects[app.key] = rect;
        for (Toplevel* t : app.windows) gToplevels.SetIconRect(t, surface, left, top, wide, high);
    }

    enum HitKind { kHitNothing, kHitStart, kHitTask, kHitTray, kHitClock, kHitVolume, kHitCpu, kHitDesk };
    struct Target {
        HitKind kind;
        HRect area;
        std::string key;      // the program's, or the tray item's
        int index;
    };

    void Hit(HitKind kind, HRect area, const std::string& key = std::string(), int index = 0) {
        fHits.push_back(Target{kind, area, key, index});
    }

    const Target* At(double x, double y) const {
        for (const Target& t : fHits) if (t.area.Contains(x, y)) return &t;
        return nullptr;
    }

    static std::string Name(const Target& t) { return std::to_string(t.kind) + ":" + t.key + ":" + std::to_string(t.index); }

    static PopupAnchor Above(const HRect& b) {
        PopupAnchor a;
        a.x = static_cast<int>(b.left);
        a.w = static_cast<int>(std::max(1.0f, b.Width()));
        a.y = 0;
        a.h = 1;
        a.anchor = XDG_POSITIONER_ANCHOR_TOP;
        a.gravity = XDG_POSITIONER_GRAVITY_TOP;
        a.offsetY = -2;
        return a;
    }

    void OpenMenu(const HRect& b, std::vector<MenuItem> items, uint32_t serial) {
        gMenus.Open(layerSurface, Above(b), std::move(items), serial);
    }

    void OwnMenu(const HRect& b, uint32_t serial) {
        CloseStartMenu();
        OpenMenu(b, gDock->LeafMenuItems(), serial);
    }

    static DockApp* App(const std::string& key) {
        if (gDock != nullptr)
            for (DockApp& app : gDock->fApps) if (app.key == key && !app.closing) return &app;
        return nullptr;
    }

    void ClickTask(const Target& target, int button, uint32_t serial, bool justClosed) {
        DockApp* app = App(target.key);
        if (app == nullptr) return;
        if (button == kButtonRight) {
            if (!justClosed) OpenMenu(target.area, gDock->AppMenuItems(*app), serial);
        } else if (app->windows.empty()) {       // a docked program that is not running, or the file manager without a window
            if (button != kButtonLeft) return;
            if (app->waiting) gDock->StartDockedApp(*app);
            else if (app->tracker) OpenPath(HomeDir());
        } else if (button == kButtonLeft) {
            if (app->foreground && !app->minimized) for (Toplevel* t : app->windows) gToplevels.Minimize(t);
            else gDock->ActivateApp(*app);
        } else if (button == kButtonMiddle) {
            for (Toplevel* t : app->windows) gToplevels.Close(t);
        }
    }

    // Resting on a program's button lists its windows' titles over it; on the clock, the volume or the CPU graph, it says
    // what they show.
    void ShowHover() {
        const Target* target = At(fX, fY);
        if (target == nullptr || gMenus.IsOpen() || sStart != nullptr) return;
        std::vector<MenuItem> items;
        DockApp* app = nullptr;
        bool previews = false;
        if (target->kind == kHitStart) {
            if (!StartTip().empty()) items.push_back(MenuItem::Header(StartTip()));
        } else if (target->kind == kHitTask && App(target->key) != nullptr && App(target->key)->windows.empty()) {
            items.push_back(MenuItem::Header(App(target->key)->displayName));
        } else if (target->kind == kHitTask) {
            app = App(target->key);
            if (app == nullptr || DockEngine::ShownWindows(*app) == 0) return;
            previews = DockEngine::PreviewsOn();
            items = gDock->WindowListItems(*app, previews);
        } else if (target->kind == kHitClock) {
            time_t now = time(nullptr);
            char date[96];
            strftime(date, sizeof(date), "%A, %e %B %Y", localtime(&now));
            items.push_back(MenuItem::Header(date));
        } else if (target->kind == kHitVolume) {
            items.push_back(MenuItem::Header(gVolume.muted ? std::string("Muted")
                : "Volume: " + std::to_string(std::lround(gVolume.level * 100)) + "%"));
        } else if (target->kind == kHitCpu) {
            items.push_back(MenuItem::Header("CPU: " + std::to_string(static_cast<int>(gDock->fCpu.Average() * 100.0f)) + "%"));
        } else if (target->kind == kHitTray) {
            for (TrayItem* it : gTray.VisibleItems())
                if (it->service + it->path == target->key && !it->title.empty()) items.push_back(MenuItem::Header(it->title));
        }
        if (items.empty()) return;
        gMenus.OpenHover(layerSurface, Above(target->area), std::move(items), true);
        fShown = Name(*target);
        if (previews && gMenus.HoverOpen()) {
            const std::string key = app->key;
            gPreviews.onUpdated = [key](bool) {
                if (DockApp* shown = App(key)) gMenus.UpdateHover(gDock->WindowListItems(*shown, DockEngine::PreviewsOn()));
            };
            DockEngine::RequestPreviews(*app);
        }
    }

    void HideHover() {
        if (fLeaveTimer) { g_source_remove(fLeaveTimer); fLeaveTimer = 0; }
        if (!fShown.empty()) gMenus.CloseHover();
        fShown.clear();
    }

    // The overlay stays while the pointer is on its button or on it, and goes a moment after it has left both.
    void ScheduleLeave() {
        if (fLeaveTimer) return;
        fLeaveTimer = RunAfter(300, [this]() {
            fLeaveTimer = 0;
            if (fOver == fShown) return;
            if (gMenus.PointerInHover()) { ScheduleLeave(); return; }
            gMenus.CloseHover();
            fShown.clear();
            // (it may have come to rest on another button meanwhile)
            if (!fOver.empty() && fHoverTimer == 0) ShowHover();
        });
    }

    static void Speaker(cairo_t* cr, double x, double y, RGBA colour) {
        cairo_save(cr);
        cairo_translate(cr, x, y);
        Source(cr, colour);
        cairo_move_to(cr, 1, 5.5); cairo_line_to(cr, 4, 5.5); cairo_line_to(cr, 8, 2); cairo_line_to(cr, 8, 14);
        cairo_line_to(cr, 4, 10.5); cairo_line_to(cr, 1, 10.5);
        cairo_close_path(cr);
        cairo_fill(cr);
        cairo_set_line_width(cr, 1.4);
        if (gVolume.muted) {
            cairo_move_to(cr, 10, 5.5); cairo_line_to(cr, 15, 10.5);
            cairo_move_to(cr, 15, 5.5); cairo_line_to(cr, 10, 10.5);
            cairo_stroke(cr);
        } else {
            for (int i = 0; i < 3; ++i) {
                if (gVolume.level <= i / 3.0f + 0.001f) break;
                cairo_new_sub_path(cr);
                cairo_arc(cr, 8, 8, 2.6 + i * 2.6, -0.8, 0.8);
                cairo_stroke(cr);
            }
        }
        cairo_restore(cr);
    }

    void CpuGraph(cairo_t* cr, double x, double y, double w, double h, RGBA ground, RGBA bar) {
        XpTheme::Fill(cr, x, y, w, h, ground);
        const std::vector<float>& loads = gDock->fCpu.coreLoads;
        if (loads.empty()) return;
        const int bars = std::min<int>(static_cast<int>(w / 2), loads.size());
        if (fCpuShown.size() != loads.size()) fCpuShown.assign(loads.size(), 0.0f);
        const double each = (w - 2) / bars;
        for (int i = 0; i < bars; ++i) {
            fCpuShown[i] = fCpuShown[i] * 0.4f + loads[i] * 0.6f;
            const double high = std::max(1.0, fCpuShown[i] * (h - 2));
            XpTheme::Fill(cr, x + 1 + i * each, y + h - 1 - high, std::max(1.0, each - 0.5), high, bar);
        }
    }

    std::vector<Target> fHits;
    IconCache fAppIcons, fTrayIcons;
    std::string fOver;          // what the pointer is on
    const int fBarHigh;

private:
    std::map<std::string, std::string> fIconRects;
    std::vector<float> fCpuShown;
    WallpaperStrip fStrip;      // the taskbar's background when it follows the wallpaper
    std::string fShown;         // what the overlay is up for
    double fX = -1, fY = -1;
    guint fHoverTimer = 0, fLeaveTimer = 0;
};

static std::unique_ptr<Taskbar> sBar;

static void CloseStartMenu() {
    if (!sStart) return;
    LayerPanel* gone = sStart.release();
    RunLater([gone]() { delete gone; });
    if (sBar) {
        sBar->PointerElsewhere();
        sBar->Redraw();
    }
}

}   // namespace XpTheme

#endif   // HDESKTOP_LINUX_XP_THEME_H

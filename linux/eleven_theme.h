// The "11 style" themes of the Linux build: in place of the dock, a taskbar in the look of Windows 11 along the bottom edge,
// with the Start button and the programs' icons in its middle, the tray and the clock at its right, and a Start menu in the
// middle of the screen with a search line, the app drawer's favorites as "Pinned" (a right click pins or unpins a program),
// recent documents and a foot with the power buttons. Light, and a dark one. The pictures are hDesktop's own; nothing of
// Microsoft's is used.
//
// The layout and the colours are those of shell/eleven_theme.h, the Haiku build's. The taskbar's behaviour (clicks, menus,
// overlays) is that of the XP style's, which this one is made from.
//
// This file is part of hdesktop_linux.cpp (included there, once, after linux/xp_theme.h).

#ifndef HDESKTOP_LINUX_ELEVEN_THEME_H
#define HDESKTOP_LINUX_ELEVEN_THEME_H

namespace ElevenTheme {

namespace xp = XpTheme;

static const int kBarHeight = 48;

struct Colours {
    RGBA bar, barLine, hover, front, accent, dot, tray;             // the taskbar
    RGBA panel, field, foot, rim, line, text, faint, tile;          // the Start menu
};

static bool Dark() { return gSettings.theme == kShellElevenDark; }

static Colours Own() {
    using xp::Rgb;
    static const Colours light = {
        Rgb(236, 240, 246), Rgb(208, 214, 224), Rgb(250, 251, 253), Rgb(255, 255, 255), Rgb(0, 103, 192),
        Rgb(140, 146, 156), Rgb(220, 226, 236),
        Rgb(242, 245, 250), Rgb(255, 255, 255), Rgb(231, 235, 242), Rgb(198, 204, 214), Rgb(216, 221, 230),
        Rgb(24, 26, 30), Rgb(104, 108, 118), Rgb(255, 255, 255)
    };
    static const Colours dark = {
        Rgb(28, 30, 36), Rgb(52, 55, 64), Rgb(50, 53, 62), Rgb(60, 63, 74), Rgb(88, 190, 255),
        Rgb(140, 144, 156), Rgb(58, 64, 78),
        Rgb(37, 39, 46), Rgb(27, 29, 34), Rgb(29, 31, 37), Rgb(72, 75, 86), Rgb(62, 65, 75),
        Rgb(238, 240, 244), Rgb(160, 164, 174), Rgb(55, 58, 68)
    };
    return Dark() ? dark : light;
}

// The theme's colours, with the wallpaper's for what is selected or in front when the theme says so.
static Colours Palette() {
    Colours c = Own();
    RGBA accent;
    if (xp::WallpaperSelector(accent)) {
        const bool dark = Dark();
        const double bright = (0.299 * accent.r + 0.587 * accent.g + 0.114 * accent.b) * 255.0;
        if (!dark && bright > 120.0) accent = xp::Toward(accent, xp::Rgb(0, 0, 0), 1.0 - 120.0 / bright);
        if (dark && bright < 160.0) accent = xp::Toward(accent, xp::Rgb(255, 255, 255), (160.0 - bright) / (255.0 - bright));
        c.accent = accent;
        c.tile = xp::Toward(c.panel, accent, dark ? 0.34 : 0.24);
        c.hover = xp::Toward(c.bar, accent, dark ? 0.26 : 0.2);
        c.front = xp::Toward(c.bar, accent, dark ? 0.44 : 0.36);
    }
    return c;
}

static void Rounded(cairo_t* cr, double x, double y, double w, double h, double r, RGBA colour) {
    xp::Source(cr, colour);
    RoundedRectPath(cr, x, y, w, h, r);
    cairo_fill(cr);
}

static void Rim(cairo_t* cr, double x, double y, double w, double h, double r, RGBA colour) {
    xp::Source(cr, colour);
    cairo_set_line_width(cr, 1);
    RoundedRectPath(cr, x + 0.5, y + 0.5, w - 1, h - 1, r);
    cairo_stroke(cr);
}

// Text on a line, from x (align 0), about x (1) or up to x (2); no shadow.
static void Text(cairo_t* cr, const std::string& text, double x, double middle, double width, RGBA colour, double size,
    bool bold = false, int align = 0) {
    const double wide = std::min(width, xp::TextWidth(text, size, bold));
    if (align == 1) x -= wide / 2;
    else if (align == 2) x -= wide;
    xp::Text(cr, text, x, middle, std::ceil(wide) + 1, colour, size, bold, false);
}

// The Start button's emblem: a blue leaf on its side, hDesktop's own drawing, `size` pixels across.
static void Emblem(cairo_t* cr, double x, double y, double size) {
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, size / 24.0, size / 24.0);
    cairo_move_to(cr, 2, 22);
    cairo_curve_to(cr, 0, 8, 9, 1, 23, 1);
    cairo_curve_to(cr, 23, 15, 16, 24, 2, 22);
    cairo_close_path(cr);
    cairo_pattern_t* blue = cairo_pattern_create_linear(2, 22, 22, 2);
    cairo_pattern_add_color_stop_rgb(blue, 0, 0, 92 / 255.0, 200 / 255.0);
    cairo_pattern_add_color_stop_rgb(blue, 1, 80 / 255.0, 200 / 255.0, 1);
    cairo_set_source(cr, blue);
    cairo_fill(cr);
    cairo_pattern_destroy(blue);
    xp::Source(cr, xp::Rgb(232, 248, 255));
    cairo_set_line_width(cr, 1.6);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, 4, 20); cairo_line_to(cr, 17, 7);
    cairo_move_to(cr, 9, 15); cairo_line_to(cr, 17, 15);
    cairo_move_to(cr, 12, 12); cairo_line_to(cr, 12, 5);
    cairo_stroke(cr);
    cairo_restore(cr);
}

// On the light ground a tray picture that is only white or light grey (a dark desktop theme's line drawings) is made dark.
static IconRef Darkened(const IconRef& picture) {
    cairo_surface_t* s = picture.get();
    if (s == nullptr || cairo_image_surface_get_format(s) != CAIRO_FORMAT_ARGB32) return picture;
    const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s),
        stride = cairo_image_surface_get_stride(s);
    cairo_surface_flush(s);
    const uint8_t* data = cairo_image_surface_get_data(s);
    int seen = 0, pale = 0;
    for (int y = 0; y < h; ++y) {
        const uint8_t* p = data + y * stride;
        for (int x = 0; x < w; ++x, p += 4) {
            if (p[3] < 64) continue;
            const int low = std::min({p[0], p[1], p[2]}) * 255 / p[3], high = std::max({p[0], p[1], p[2]}) * 255 / p[3];
            ++seen;
            if (low >= 150 && high - low <= 40) ++pale;
        }
    }
    if (seen == 0 || pale * 100 < seen * 92) return picture;
    cairo_surface_t* dark = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t* cr = cairo_create(dark);
    xp::Source(cr, xp::Rgb(26, 30, 36));
    cairo_mask_surface(cr, s, 0, 0);
    cairo_destroy(cr);
    return MakeIconRef(dark);
}

// ---- The Start menu -------------------------------------------------------
static const double kMenuWidth = 600, kMenuHeight = 620, kFoot = 62, kCorner = 10, kMenuAlpha = 242 / 255.0;

// The surface covers the screen above the taskbar, so that a click beside the menu closes it.
class StartMenu : public LayerPanel {
public:
    StartMenu() {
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
        const double w = kMenuWidth, h = High();
        cairo_save(cr);
        cairo_translate(cr, Left(), Top());
        RoundedRectPath(cr, 0, 0, w, h, kCorner);
        cairo_clip(cr);
        // the background lets the screen behind it show through a little; what is drawn on it stays solid
        RGBA panel = c.panel, foot = c.foot;
        panel.a = foot.a = kMenuAlpha;
        xp::Fill(cr, 0, 0, w, h - kFoot, panel);
        xp::Fill(cr, 0, h - kFoot, w, kFoot, foot);
        xp::Fill(cr, 0, h - kFoot, w, 1, c.line);

        // the search line
        const double fx = 32, fy = 24, fw = w - 64, fh = 35;
        Rounded(cr, fx, fy, fw, fh, 6, c.field);
        Rim(cr, fx, fy, fw, fh, 6, c.rim);
        xp::Fill(cr, fx + 4, fy + fh - 2, fw - 8, 2, c.accent);
        xp::Source(cr, c.faint);
        cairo_set_line_width(cr, 1.6);
        cairo_new_path(cr);
        cairo_arc(cr, fx + 17, fy + 16, 5, 0, 2 * M_PI);
        cairo_move_to(cr, fx + 21, fy + 20);
        cairo_line_to(cr, fx + 25, fy + 24);
        cairo_stroke(cr);
        if (fSearch.empty()) Text(cr, "Type to search programs", fx + 34, fy + 17, 400, c.faint, 13);
        else Text(cr, fSearch + "|", fx + 34, fy + 17, fw - 44, c.text, 13);

        const bool listed = fAll || !fSearch.empty();
        Text(cr, !fSearch.empty() ? "Search results" : fAll ? "All programs" : "Pinned", 44, 88, 300, c.text, 14, true);
        if (!listed && fRecentShown) Text(cr, "Recommended", 44, fRecentTitle - 4, 300, c.text, 14, true);
        if (!listed && fPinned.empty())
            Text(cr, "Nothing pinned yet: right-click a program in All programs.", 44, 136, 500, c.faint, 12);
        if (listed && fListedCount == 0) Text(cr, "Nothing found.", 44, 126, 300, c.faint, 12);

        for (size_t i = 0; i < fShown.size(); ++i) {
            const Item& item = fShown[i];
            const HRect& a = item.area;
            const double middle = (a.left + a.right) / 2;
            const bool lit = static_cast<int>(i) == fLit || (static_cast<int>(i) == fChosen && !fSearch.empty());
            if (item.command == kAll || item.command == kBack) {
                Rounded(cr, a.left, a.top, a.Width(), a.Height(), 5, lit ? c.field : Own().tile);
                Rim(cr, a.left, a.top, a.Width(), a.Height(), 5, c.rim);
                Text(cr, item.label, middle, a.top + a.Height() / 2, a.Width() - 8, c.text, 12, false, 1);
                continue;
            }
            if (lit) Rounded(cr, a.left, a.top, a.Width(), a.Height(), 6, c.tile);
            if (a.top >= h - kFoot) {      // the foot
                if (item.command == kUser) {
                    xp::Picture(cr, Face(), a.left + 8, a.top + 3, 32);
                    Text(cr, item.label, a.left + 50, a.top + 19, 200, c.text, 13);
                } else {
                    Sign(cr, a.left + 19, a.top + 19, item.command, c.text);
                }
            } else if (item.tile) {                  // a tile of the grid
                xp::Picture(cr, Icon(item.icon), middle - 16, a.top + 10, 32);
                Text(cr, item.label, middle, a.top + 57, a.Width() - 6, c.text, 12, false, 1);
            } else if (item.under.empty()) {         // a row
                xp::Picture(cr, Icon(item.icon), a.left + 8, a.top + 5.5, 24);
                Text(cr, item.label, a.left + 42, a.top + a.Height() / 2, a.Width() - 48, c.text, 13);
            } else {
                xp::Picture(cr, Icon(item.icon), a.left + 8, a.top + 7, 24);
                Text(cr, item.label, a.left + 42, a.top + 12, a.Width() - 48, c.text, 12);
                Text(cr, item.under, a.left + 42, a.top + 28, a.Width() - 48, c.faint, 10.5);
            }
        }
        if (fMostScroll > 0) {       // the scroll bar
            Rounded(cr, fTrack.left + 4, fTrack.top, fTrack.Width() - 8, fTrack.Height(), 2, c.line);
            const HRect t = Thumb();
            Rounded(cr, t.left, t.top, t.Width(), t.Height(), 4, fDragging ? c.accent : c.faint);
        }
        if (fAsked >= 0) {           // a program's own little menu, from a right click
            const HRect& a = fAskArea;
            Rounded(cr, a.left, a.top, a.Width(), a.Height(), 6, c.field);
            if (a.Contains(fPointerX, fPointerY)) Rounded(cr, a.left + 3, a.top + 3, a.Width() - 6, a.Height() - 6, 4, c.tile);
            Rim(cr, a.left, a.top, a.Width(), a.Height(), 6, c.rim);
            Text(cr, gSettings.favorites.count(fShown[fAsked].app) != 0 ? "Unpin App" : "Pin App", a.left + 14,
                a.top + a.Height() / 2, a.Width() - 20, c.text, 13);
        }
        Rim(cr, 0, 0, w, h, kCorner, c.rim);
        cairo_restore(cr);
    }

    void PointerEnter(double x, double y) override { PointerMotion(x, y); }

    void PointerMotion(double x, double y) override {
        Ready();
        x -= Left();
        y -= Top();
        if (fDragging) {      // the handle goes with the pointer, and the list with the handle
            const double travel = fTrack.Height() - Thumb().Height();
            if (travel > 0) ScrollTo(static_cast<int>(std::floor((y - fGrip - fTrack.top) / travel * fMostScroll + 0.5)));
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
        Ready();
        const double x = gWl.pointerX - Left(), y = gWl.pointerY - Top();
        if (!pressed) {
            if (fDragging) { fDragging = false; Redraw(); return; }
            if (!fPressed || button != kButtonLeft) return;
            fPressed = false;
            const int at = ItemAt(x, y);
            if (at >= 0) Choose(at);
            return;
        }
        if (x < 0 || y < 0 || x >= kMenuWidth || y >= High()) {      // a click elsewhere
            Close();
            return;
        }
        fPointerX = x;
        fPointerY = y;
        if (fAsked >= 0) {
            // a click on the program's little menu does what it says, one beside it only puts it away
            const bool chosen = fAskArea.Contains(x, y);
            const std::string app = fShown[fAsked].app;
            fAsked = -1;
            fPressed = false;
            if (chosen) {
                if (gSettings.favorites.erase(app) == 0) gSettings.favorites.insert(app);
                SaveConfiguration();
                FillPinned();
                Layout();
                fLit = ItemAt(x, y);
            }
            Redraw();
            return;
        }
        HRect bar = fTrack;
        bar.left -= 4;
        bar.right += 4;
        if (button == kButtonLeft && fMostScroll > 0 && bar.Contains(x, y)) {
            // on the scroll bar: the handle is taken where it is, or brought under the pointer first
            const HRect thumb = Thumb();
            fGrip = y >= thumb.top && y <= thumb.bottom ? y - thumb.top : thumb.Height() / 2;
            fDragging = true;
            fLit = -1;
            PointerMotion(x + Left(), y + Top());
            return;
        }
        if (button == kButtonRight) {
            const int at = ItemAt(x, y);
            if (at < 0 || !fShown[at].pinnable) return;
            fAsked = fLit = at;
            const double left = std::min(x, kMenuWidth - 141), top = std::min(y, High() - 39);
            fAskArea = Box(left, top, 133, 32);
            Redraw();
            return;
        }
        fPressed = button == kButtonLeft;
    }

    void PointerAxis(double dy) override {
        Ready();
        if (dy == 0 || fMostScroll == 0) return;
        ScrollTo(fScroll + (dy > 0 ? -1 : 1));
        fLit = ItemAt(fPointerX, fPointerY);
        Redraw();
    }

    void Key(xkb_keysym_t sym, const std::string& utf8) override {
        Ready();
        if (sym == XKB_KEY_Escape) {
            Close();
            return;
        }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (!fSearch.empty() && fListedCount > 0 && fChosen < static_cast<int>(fShown.size())) Choose(fChosen);
            return;
        }
        if (sym == XKB_KEY_Up || sym == XKB_KEY_Down) {
            fChosen = std::clamp(fChosen + (sym == XKB_KEY_Up ? -1 : 1), 0, std::max(0, fListedCount - 1));
        } else if (sym == XKB_KEY_BackSpace) {
            while (!fSearch.empty() && (fSearch.back() & 0xc0) == 0x80) fSearch.pop_back();
            if (!fSearch.empty()) fSearch.pop_back();
            fChosen = fScroll = 0;
        } else if (!utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 32 && utf8[0] != 127 && fSearch.size() < 64
            && !(fSearch.empty() && utf8[0] == ' ')) {
            fSearch += utf8;
            fChosen = fScroll = 0;
        } else {
            return;
        }
        fAsked = fLit = -1;
        Layout();
        Redraw();
    }

private:
    enum Command { kOpen = 0, kAll, kBack, kUser, kSettings, kRestart, kShutDown };

    struct Item {
        std::string label, under;
        std::string app;                  // a desktop file id to launch ...
        std::string file;                 // ... or a document to open ...
        Command command = kOpen;          // ... or something of the menu's own
        std::string icon;
        HRect area{0, 0, 0, 0};
        bool tile = false;                // in the grid of pinned programs
        bool pinnable = false;            // a program, which a right click pins or unpins
    };

    static HRect Box(double x, double y, double w, double h) {
        return HRect{static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + w), static_cast<float>(y + h)};
    }

    double High() const { return std::min(kMenuHeight, height > 40 ? height - 20.0 : kMenuHeight); }
    double Left() const { return std::floor((width - kMenuWidth) / 2); }
    double Top() const { return height - 12 - High(); }

    // (the places depend on how high the screen lets the menu be, which is known only once the surface is there)
    void Ready() { if (fLaid != High()) Layout(); }

    HRect Thumb() const {
        const double all = fRows + fMostScroll;
        const double high = std::max(30.0, fTrack.Height() * fRows / std::max(all, 1.0));
        const double top = fTrack.top + (fTrack.Height() - high) * fScroll / std::max(fMostScroll, 1);
        return Box(fTrack.left + 2, top, fTrack.Width() - 4, high);
    }

    void ScrollTo(int row) {
        row = std::clamp(row, 0, fMostScroll);
        if (row == fScroll) return;
        fScroll = row;
        fAsked = fLit = -1;
        Layout();
    }

    int ItemAt(double x, double y) const {
        for (size_t i = 0; i < fShown.size(); ++i)
            if (fShown[i].area.Contains(x, y)) return static_cast<int>(i);
        return -1;
    }

    void Close() { RunLater([]() { xp::CloseStartMenu(); }); }

    void Choose(int at) {
        const Item item = fShown[at];
        if (item.command == kAll || item.command == kBack) {
            fAll = item.command == kAll;
            fScroll = 0;
            fAsked = fLit = -1;
            Layout();
            Redraw();
            return;
        }
        if (item.command == kUser) return;
        if (!item.app.empty()) {
            if (AppEntry* e = gApps->ById(item.app)) LaunchApp(e);
        } else if (!item.file.empty()) {
            OpenPath(item.file);
        } else if (item.command == kSettings) {
            RunLater([]() { ShowConfigPanel(); });
        } else if (item.command == kRestart || item.command == kShutDown) {
            const bool reboot = item.command == kRestart;
            RunLater([reboot]() { xp::AskToShutDown(reboot); });
        }
        Close();
    }

    static void Sign(cairo_t* cr, double x, double y, Command command, RGBA colour) {
        const double turn = M_PI / 180;
        cairo_save(cr);
        xp::Source(cr, colour);
        cairo_set_line_width(cr, 1.6);
        cairo_new_path(cr);
        if (command == kRestart) {
            cairo_arc_negative(cr, x, y, 7, -40 * turn, -325 * turn);
            cairo_stroke(cr);
            cairo_move_to(cr, x + 3, y - 9); cairo_line_to(cr, x + 9, y - 7); cairo_line_to(cr, x + 4, y - 1);
            cairo_close_path(cr);
            cairo_fill(cr);
        } else if (command == kShutDown) {
            cairo_arc_negative(cr, x, y, 7, -125 * turn, -415 * turn);
            cairo_stroke(cr);
            cairo_move_to(cr, x, y - 9); cairo_line_to(cr, x, y - 1);
            cairo_stroke(cr);
        } else {          // settings: a gear
            cairo_arc(cr, x, y, 5.5, 0, 2 * M_PI);
            cairo_new_sub_path(cr);
            cairo_arc(cr, x, y, 2, 0, 2 * M_PI);
            for (int i = 0; i < 8; ++i) {
                const double a = i * M_PI / 4;
                cairo_move_to(cr, x + 6 * cos(a), y + 6 * sin(a));
                cairo_line_to(cr, x + 9 * cos(a), y + 9 * sin(a));
            }
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    cairo_surface_t* Icon(const std::string& name) {
        return CachedIcon(name, static_cast<int>(std::ceil(32 * std::max(1.0, scale)))).get();
    }

    cairo_surface_t* Face() {
        const int px = static_cast<int>(std::ceil(32 * std::max(1.0, scale)));
        if (fFace == nullptr || fFacePixels != px) {
            fFacePixels = px;
            fFace = xp::UserFace(px);
        }
        return fFace.get();
    }

    static Item Program(const AppEntry* e) {
        Item item;
        item.app = e->id;
        item.label = e->name;
        item.icon = e->iconName;
        item.pinnable = true;
        return item;
    }

    // "Pinned": the app drawer's favorites.
    void FillPinned() {
        fPinned.clear();
        for (const Item& item : fPrograms)
            if (gSettings.favorites.count(item.app) != 0) fPinned.push_back(item);
    }

    // "Recommended": the documents opened lately, as the desktop keeps them.
    void FillRecent() {
        GBookmarkFile* list = g_bookmark_file_new();
        const std::string where = std::string(g_get_user_data_dir()) + "/recently-used.xbel";
        if (g_bookmark_file_load_from_file(list, where.c_str(), nullptr)) {
            gsize count = 0;
            char** uris = g_bookmark_file_get_uris(list, &count);
            std::vector<std::pair<gint64, std::string>> found;
            for (gsize i = 0; i < count; ++i) {
                GDateTime* when = g_bookmark_file_get_modified_date_time(list, uris[i], nullptr);
                char* path = g_filename_from_uri(uris[i], nullptr, nullptr);
                if (when != nullptr && path != nullptr) found.emplace_back(g_date_time_to_unix(when), path);
                g_free(path);
            }
            g_strfreev(uris);
            std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            std::set<std::string> seen;
            for (const auto& one : found) {
                const std::string& path = one.second;
                if (fRecent.size() >= 6) break;
                if (!g_file_test(path.c_str(), G_FILE_TEST_IS_REGULAR) || !seen.insert(path).second) continue;
                const size_t slash = path.rfind('/');
                Item item;
                item.file = path;
                item.label = path.substr(slash + 1);
                item.under = slash == 0 ? "/" : path.substr(0, slash);
                if (item.under.compare(0, HomeDir().size(), HomeDir()) == 0) item.under = "~" + item.under.substr(HomeDir().size());
                item.icon = xp::FolderIcon(path);       // (a file's own, too)
                fRecent.push_back(item);
            }
        }
        g_bookmark_file_free(list);
    }

    void Gather() {
        fName = xp::UserName();
        // (copies: the list of programs may be read anew while the menu is open)
        std::set<std::string> seen;
        for (const auto& e : gApps->Entries())
            if (e->show && seen.insert(e->id).second) fPrograms.push_back(Program(e.get()));
        std::sort(fPrograms.begin(), fPrograms.end(),
            [](const Item& a, const Item& b) { return g_utf8_collate(a.label.c_str(), b.label.c_str()) < 0; });
        FillPinned();
        FillRecent();
    }

    static std::string Folded(const std::string& text) {
        char* folded = g_utf8_casefold(text.c_str(), -1);
        std::string result = folded != nullptr ? folded : "";
        g_free(folded);
        return result;
    }

    // The things shown now and their places: the pinned grid and the recent documents, or a list.
    void Layout() {
        const double w = kMenuWidth, h = High();
        fLaid = h;
        fShown.clear();
        fRecentShown = false;
        fListedCount = 0;
        const double bottom = h - kFoot - 8;
        auto pill = [&](const char* label, Command command) {
            Item item;
            item.label = label;
            item.command = command;
            item.area = Box(w - 150, 76, 110, 25);
            return item;
        };
        if (!fAll && fSearch.empty()) {
            const int columns = 6;
            const double each = std::floor((w - 64) / columns), high = 82;
            const int total = (static_cast<int>(fPinned.size()) + columns - 1) / columns;
            fRows = 3;
            fMostScroll = std::max(0, total - fRows);
            fScroll = std::min(fScroll, fMostScroll);
            fTrack = Box(w - 24, 108, 12, fRows * high - 6);
            const int first = fScroll * columns;
            const int count = std::min(static_cast<int>(fPinned.size()) - first, columns * fRows);
            for (int i = 0; i < count; ++i) {
                Item item = fPinned[first + i];
                item.tile = true;
                item.area = Box(32 + (i % columns) * each, 108 + (i / columns) * high, each - 5, high - 5);
                fShown.push_back(item);
            }
            fRecentTitle = 108 + std::clamp(total, 1, 3) * high + 26;
            const double half = std::floor((w - 64) / 2);
            for (size_t i = 0; i < fRecent.size(); ++i) {
                Item item = fRecent[i];
                const double y = fRecentTitle + 12 + (i / 2) * 42.0;
                if (y + 38 > bottom) break;
                item.area = Box(32 + (i % 2) * half, y, half - 6, 39);
                fShown.push_back(item);
                fRecentShown = true;
            }
            fShown.push_back(pill("All programs  >", kAll));
        } else {
            const std::string wanted = Folded(fSearch);
            std::vector<const Item*> found;
            for (const Item& item : fPrograms)
                if (wanted.empty() || Folded(item.label).find(wanted) != std::string::npos) found.push_back(&item);
            // the names that begin with what was typed come first, so that Enter takes the likeliest
            std::stable_partition(found.begin(), found.end(),
                [&wanted](const Item* item) { return Folded(item->label).compare(0, wanted.size(), wanted) == 0; });
            const int columns = 2;
            fRows = std::max(1, static_cast<int>((bottom - 108) / 38));
            const int total = (static_cast<int>(found.size()) + columns - 1) / columns;
            fMostScroll = std::max(0, total - fRows);
            fScroll = std::min(fScroll, fMostScroll);
            fTrack = Box(w - 24, 108, 12, fRows * 38.0 - 4);
            const double half = std::floor((w - 64) / columns);
            for (size_t i = static_cast<size_t>(fScroll) * columns; i < found.size(); ++i) {
                const int place = static_cast<int>(i) - fScroll * columns;
                if (place / columns >= fRows) break;
                Item item = *found[i];
                item.area = Box(32 + (place % columns) * half, 108 + (place / columns) * 38.0, half - 6, 35);
                fShown.push_back(item);
                ++fListedCount;
            }
            if (fSearch.empty()) fShown.push_back(pill("<  Back", kBack));
            else fChosen = std::clamp(fChosen, 0, std::max(0, fListedCount - 1));
        }
        // the foot: who it is, and the settings and power buttons
        const double top = h - kFoot + 12;
        Item who;
        who.command = kUser;
        who.label = fName;
        who.area = Box(36, top, 214, 39);
        fShown.push_back(who);
        const Command buttons[] = {kSettings, kRestart, kShutDown};
        for (int i = 0; i < 3; ++i) {
            Item item;
            item.command = buttons[i];
            item.area = Box(w - 36 - (3 - i) * 44.0, top, 39, 39);
            fShown.push_back(item);
        }
        if (fLit >= static_cast<int>(fShown.size())) fLit = -1;
    }

    std::vector<Item> fPrograms, fPinned, fRecent, fShown;
    IconRef fFace;
    int fFacePixels = 0;
    std::string fSearch, fName = "User";
    double fRecentTitle = 0, fLaid = -1, fGrip = 0, fPointerX = -1, fPointerY = -1;
    bool fAll = false, fPressed = false, fDragging = false, fRecentShown = false;
    int fScroll = 0, fMostScroll = 0, fRows = 1, fListedCount = 0;
    int fLit = -1, fChosen = 0, fAsked = -1;     // under the pointer, chosen with the keys, with its little menu open
    HRect fAskArea{0, 0, 0, 0}, fTrack{0, 0, 0, 0};
};

// ---- The taskbar ----------------------------------------------------------
class Taskbar : public xp::Taskbar {
public:
    Taskbar() : xp::Taskbar(kBarHeight), fStrip(kBarHeight) {}

    void Paint(cairo_t* cr) override {
        const Colours c = Palette();
        const double w = width;
        const float high = kBarHeight;
        fHits.clear();
        int screenW, screenH;
        ScreenSize(&screenW, &screenH);
        const RGBA veil = Own().bar;
        // (a stronger veil than the Haiku build's on the light bar: over a dark picture its grey marks could not be seen)
        const bool pictured = fStrip.Update(width, screenW, screenH, &veil, Dark() ? 0.55 : 0.72);
        if (pictured) {
            cairo_set_source_surface(cr, fStrip.Bar(), 0, 0);
            cairo_paint(cr);
        } else {
            xp::Fill(cr, 0, 0, w, high, c.bar);
        }
        xp::Fill(cr, 0, 0, w, 1, c.barLine);

        // the clock, in two lines, at the right end
        double clockW = 8;
        if (gSettings.showClock) {
            time_t now = time(nullptr);
            struct tm when;
            localtime_r(&now, &when);
            char hour[32] = "", date[32];
            strftime(hour, sizeof(hour), gSettings.clock24h ? "%H:%M" : "%l:%M %p", &when);
            snprintf(date, sizeof(date), "%d/%d/%d", when.tm_mon + 1, when.tm_mday, when.tm_year + 1900);
            const char* time = hour[0] == ' ' ? hour + 1 : hour;
            clockW = std::ceil(std::max(xp::TextWidth(time, 12, false), xp::TextWidth(date, 12, false))) + 24;
            Text(cr, time, w - 12, 16, clockW, c.text, 12, false, 2);
            Text(cr, date, w - 12, 33, clockW, c.text, 12, false, 2);
            Hit(kHitClock, HRect{static_cast<float>(w - clockW), 0, static_cast<float>(w), high});
        }

        // the tray and the volume, on a ground of their own
        const std::vector<TrayItem*> tray = gSettings.showSystemTray ? gTray.VisibleItems() : std::vector<TrayItem*>();
        const double volumeW = gSettings.showVolume ? 24 : 0;
        const double groundW = (tray.empty() && volumeW == 0) ? 0 : tray.size() * 23.0 + volumeW + 8;
        double right = w - clockW - 2;
        const double groundX = right - groundW;
        IconCache trayIcons;
        if (groundW > 0) {
            RGBA ground = c.tray;
            if (pictured) ground.a = 140 / 255.0;      // (see-through, so that the wallpaper goes on under it)
            Rounded(cr, groundX, 10, groundW, high - 20, 6, ground);
            double x = groundX + 4;
            if (volumeW > 0) {
                Speaker(cr, x + 4, 16, c.text);
                Hit(kHitVolume, HRect{static_cast<float>(x), 0, static_cast<float>(x + volumeW), high});
                x += volumeW;
            }
            const int px = static_cast<int>(std::ceil(16 * std::max(1.0, scale)));
            for (TrayItem* it : tray) {
                const std::string key = it->service + it->path;
                IconRef picture = TrayPicture(it, px, trayIcons);
                if (!Dark()) picture = Darkened(picture);
                xp::Picture(cr, picture.get(), x + 3.5, 16, 16, TrayAlpha(it));
                Hit(kHitTray, HRect{static_cast<float>(x), 0, static_cast<float>(x + 23), high}, key);
                x += 23;
            }
            right = groundX - 4;
        }
        fTrayIcons.swap(trayIcons);

        // the widgets
        if (gSettings.showCpuGraph) {
            right -= 50;
            CpuGraph(cr, right + 4, 14, 40, 20, xp::Rgb(22, 22, 30, 0.88), xp::Rgb(170, 122, 245));
            Hit(kHitCpu, HRect{static_cast<float>(right), 0, static_cast<float>(right + 50), high});
        }
        const int desks = gSettings.workspaceSwitcher && gWorkspaces.Available() ? gWorkspaces.Count() : 0;
        if (desks > 1) {
            right -= desks * 18.0 + 8;
            const int active = gWorkspaces.ActiveIndex();
            for (int i = 0; i < desks; ++i) {
                const double left = right + 5 + i * 18.0;
                RGBA idle = c.dot;
                idle.a = 0.4;
                Rounded(cr, left, 17, 15, 14, 3, i == active ? c.accent : idle);
                Hit(kHitDesk, HRect{static_cast<float>(left - 1.5), 0, static_cast<float>(left + 16.5), high}, std::string(), i);
            }
        }

        // the Start button and the programs, in the middle (further left when the tray needs the room)
        const std::vector<DockApp*> apps = Programs(true);
        const double count = apps.size() + 1.0;
        const double each = std::max(1.0, std::floor(std::min(46.0, (right - 16) / count)));
        double x = std::floor((w - count * each) / 2);
        x = std::max(8.0, std::min(x, right - 8 - count * each));
        const HRect start{static_cast<float>(x), 0, static_cast<float>(x + each - 3), high};
        if (xp::sStart != nullptr || fOver == Name(Target{kHitStart, start, std::string(), 0}))
            Rounded(cr, x, 4, each - 3, high - 8, 6, c.hover);
        Emblem(cr, std::floor(x + (each - 3) / 2) - 12, 12, 24);
        Hit(kHitStart, start);
        x += each;
        const int px = static_cast<int>(std::ceil(26 * std::max(1.0, scale)));
        IconCache appIcons;
        for (DockApp* app : apps) {
            const HRect area{static_cast<float>(x), 0, static_cast<float>(x + each - 3), high};
            const bool running = !app->windows.empty(), front = running && app->foreground;
            if (front) Rounded(cr, x, 4, each - 3, high - 8, 6, c.front);
            else if (fOver == Name(Target{kHitTask, area, app->key, 0})) Rounded(cr, x, 4, each - 3, high - 8, 6, c.hover);
            const double size = std::max(1.0, std::min(26.0, each - 8)), middle = std::floor(x + (each - 3) / 2);
            xp::Picture(cr, ProgramPicture(*app, px, appIcons).get(), middle - std::floor(size / 2), 12, size);
            if (running) {       // a mark under it, longer and coloured for the one in front
                const double half = front ? 8 : 3;
                Rounded(cr, middle - half, high - 8, 2 * half, 3, 1.5, front ? c.accent : c.dot);
            }
            Hit(kHitTask, area, app->key);
            NoteIconRect(*app, area, 4, kBarHeight - 8);
            x += each;
        }
        fAppIcons.swap(appIcons);
    }

    // (what is under the pointer is lit)
    void PointerMotion(double x, double y) override {
        const std::string before = fOver;
        xp::Taskbar::PointerMotion(x, y);
        if (fOver != before) Redraw();
    }

    void PointerLeave() override {
        xp::Taskbar::PointerLeave();
        Redraw();
    }

protected:
    std::unique_ptr<LayerPanel> NewStart() override { return std::make_unique<StartMenu>(); }
    std::string StartTip() const override { return "Start"; }

private:
    xp::WallpaperStrip fStrip;      // the taskbar's background when it follows the wallpaper
};

}   // namespace ElevenTheme

#endif   // HDESKTOP_LINUX_ELEVEN_THEME_H

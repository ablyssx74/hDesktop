// The "XP style" themes: in place of the dock, a taskbar in the look of Windows XP along the bottom edge, with a Start
// button, a button for every program, the tray and the clock, and a Start menu in two columns under a name header (the
// favorites and programs of the app drawer, and the first six folders of the home folder), with the power buttons at its foot. Light, and a dark one. The pictures are hDesktop's own; nothing of Microsoft's is used.
//
// This file is part of hdesktop.cpp (included there, once, after qnx_theme.h, whose taskbar and menus it builds on).
#ifndef HDESKTOP_XP_THEME_H
#define HDESKTOP_XP_THEME_H

namespace qnx {

struct XpColours {
    rgb_color bar[5];                    // the taskbar, from its top edge down (at 0, 8, 22, 82 and 100 %)
    rgb_color task[2], active[2];        // a program's button, and the one in front
    rgb_color tray[2], trayEdge;
    rgb_color header[2], left, right, foot, hover, text, faint, rim;
};

static const XpColours kXpLight = {
    { { 50, 116, 228, 255 }, { 96, 164, 250, 255 }, { 38, 100, 222, 255 }, { 34, 90, 208, 255 }, { 20, 58, 156, 255 } },
    { { 76, 144, 246, 255 }, { 48, 106, 228, 255 } }, { { 24, 68, 164, 255 }, { 38, 92, 202, 255 } },
    { { 30, 160, 238, 255 }, { 14, 116, 214, 255 } }, { 10, 84, 178, 255 },
    { { 236, 242, 253, 255 }, { 112, 142, 216, 255 } }, { 22, 56, 132, 255 }, { 82, 108, 186, 255 }, { 106, 136, 208, 255 },
    { 56, 122, 224, 255 }, { 255, 255, 255, 255 }, { 192, 208, 244, 255 }, { 40, 78, 170, 255 }
};

static const XpColours kXpDark = {
    { { 52, 52, 55, 255 }, { 68, 68, 72, 255 }, { 27, 27, 29, 255 }, { 14, 14, 15, 255 }, { 6, 6, 7, 255 } },
    { { 64, 64, 68, 255 }, { 40, 40, 44, 255 } }, { { 116, 116, 122, 255 }, { 72, 72, 78, 255 } },
    { { 30, 30, 32, 255 }, { 12, 12, 13, 255 } }, { 58, 58, 62, 255 },
    { { 70, 70, 76, 255 }, { 30, 30, 33, 255 } }, { 20, 20, 22, 255 }, { 36, 36, 40, 255 }, { 27, 27, 30, 255 },
    { 54, 118, 52, 255 }, { 236, 236, 236, 255 }, { 150, 150, 158, 255 }, { 80, 80, 86, 255 }
};

// The 11 style's own taskbar colour (eleven_theme.h, which comes after this file, has the rest of its colours).
struct ElevenColoursBase { rgb_color bar; };
static inline ElevenColoursBase ElevenBar(bool dark) {
    return dark ? ElevenColoursBase{ { 28, 30, 36, 255 } } : ElevenColoursBase{ { 236, 240, 246, 255 } };
}

// A colour mixed towards another, `part` of the way.
static inline rgb_color Toward(rgb_color from, rgb_color to, float part) {
    return rgb_color{ static_cast<uint8>(from.red + (to.red - from.red) * part + 0.5f),
        static_cast<uint8>(from.green + (to.green - from.green) * part + 0.5f),
        static_cast<uint8>(from.blue + (to.blue - from.blue) * part + 0.5f), 255 };
}

static inline float Brightness(rgb_color c) { return 0.299f * c.red + 0.587f * c.green + 0.114f * c.blue; }

// The wallpaper's colour, when the theme's selector is to follow it and the picture has one.
static inline bool WallpaperSelector(rgb_color& colour) {
    if (!TaskbarThemeHas(kThemeSelectorPlain) || !gHaveWallpaperAccent) return false;
    colour = gWallpaperAccent;
    colour.alpha = 255;
    return true;
}

static XpColours XpPalette() {
    XpColours c = gTheme == kThemeXpDark ? kXpDark : kXpLight;
    rgb_color accent;
    if (WallpaperSelector(accent)) {
        const rgb_color black = { 0, 0, 0, 255 };
        // (dark enough for the white writing on it)
        if (Brightness(accent) > 135.0f) accent = Toward(accent, black, 1.0f - 135.0f / Brightness(accent));
        c.hover = accent;
        c.active[0] = Toward(accent, black, 0.42f);
        c.active[1] = Toward(accent, black, 0.2f);
    }
    return c;
}

// "Taskbar Background Follows Current Wallpaper": the wallpaper that lies behind a taskbar at the foot of the screen,
// softly blurred, made to suit the style, and once more in a second shade for the tray's ground.
class WallpaperStrip {
public:
    // false: not asked for, or the picture is not made yet.
    bool Update(BRect bounds) {
        if (!TaskbarThemeHas(kThemeBarPlain)) return false;
        const int32 serial = atomic_get(const_cast<int32*>(&gDockBackdropSerial));
        const int width = bounds.IntegerWidth() + 1, height = bounds.IntegerHeight() + 1;
        if (serial == 0) return false;
        if (fBar != nullptr && serial == fSerial && gTheme == fTheme && fBar->Bounds() == bounds.OffsetToCopy(B_ORIGIN))
            return true;
        BAutolock lock(gDockBackdropLock);
        const int pw = gDockBackdrop.width, ph = gDockBackdrop.height;
        if (pw < 2 || ph < 2 || gDockBackdrop.plain.size() < static_cast<size_t>(pw) * ph * 4) return false;
        const BRect screen = WallpaperFrame();
        const float screenW = screen.Width() + 1.0f, screenH = screen.Height() + 1.0f;
        fBar.reset(new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGB32));
        fTray.reset(new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGB32));
        const bool xp = IsXpTheme(gTheme), dark = gTheme == kThemeXpDark || gTheme == kThemeElevenDark;
        const ElevenColoursBase eleven = ElevenBar(dark);
        for (int y = 0; y < height; ++y) {
            // the XP style's gloss, from the top edge down: how much lighter or darker a row is
            const float down = height > 1 ? static_cast<float>(y) / (height - 1) : 0.0f;
            static const float at[5] = { 0.0f, 0.08f, 0.22f, 0.82f, 1.0f }, gain[5] = { 1.1f, 1.5f, 1.0f, 0.9f, 0.55f };
            int k = 0;
            while (k < 3 && down > at[k + 1]) ++k;
            const float gloss = gain[k] + (gain[k + 1] - gain[k]) * (down - at[k]) / (at[k + 1] - at[k]);
            const float v = std::max(0.0f, std::min(ph - 1.0f, (screenH - height + y + 0.5f) * ph / screenH - 0.5f));
            const int v0 = static_cast<int>(v), v1 = std::min(ph - 1, v0 + 1);
            uint8* bar = static_cast<uint8*>(fBar->Bits()) + y * fBar->BytesPerRow();
            uint8* tray = static_cast<uint8*>(fTray->Bits()) + y * fTray->BytesPerRow();
            for (int x = 0; x < width; ++x, bar += 4, tray += 4) {
                const float u = std::max(0.0f, std::min(pw - 1.0f, (PrimaryLeft() + x + 0.5f) * pw / screenW - 0.5f));
                const int u0 = static_cast<int>(u), u1 = std::min(pw - 1, u0 + 1);
                float bgr[3];
                for (int i = 0; i < 3; ++i) {
                    auto p = [&](int px, int py) { return static_cast<float>(gDockBackdrop.plain[(py * pw + px) * 4 + i]); };
                    const float top = p(u0, v0) + (p(u1, v0) - p(u0, v0)) * (u - u0);
                    const float foot = p(u0, v1) + (p(u1, v1) - p(u0, v1)) * (u - u0);
                    bgr[i] = top + (foot - top) * (v - v0);
                }
                float shade = 1.0f;
                if (xp) {      // held where white writing reads on it, and glossy
                    const float light = 0.114f * bgr[0] + 0.587f * bgr[1] + 0.299f * bgr[2];
                    const float most = dark ? 60.0f : 110.0f;
                    if (light > most) for (float& channel : bgr) channel *= most / light;
                    else if (!dark && light < 55.0f) for (float& channel : bgr) channel += 55.0f - light;
                    shade = gloss;
                } else {       // under a veil of the style's own bar colour, light or dark
                    const float veil = dark ? 0.55f : 0.5f;
                    const float own[3] = { static_cast<float>(eleven.bar.blue), static_cast<float>(eleven.bar.green),
                        static_cast<float>(eleven.bar.red) };
                    for (int i = 0; i < 3; ++i) bgr[i] += (own[i] - bgr[i]) * veil;
                }
                for (int i = 0; i < 3; ++i) {
                    bar[i] = static_cast<uint8>(std::min(255.0f, bgr[i] * shade + 0.5f));
                    tray[i] = static_cast<uint8>(std::min(255.0f, bgr[i] * shade * 0.78f + 0.5f));
                }
                bar[3] = tray[3] = 255;
            }
        }
        fSerial = serial;
        fTheme = gTheme;
        return true;
    }

    const BBitmap* Bar() const { return fBar.get(); }
    const BBitmap* Tray() const { return fTray.get(); }

private:
    std::unique_ptr<BBitmap> fBar, fTray;
    int32 fSerial = 0, fTheme = -1;
};

// A rectangle, rounded or not, filled from one colour at its top to another at its foot.
static void XpFill(BView* v, BRect r, rgb_color top, rgb_color foot, float round = 0.0f) {
    BGradientLinear gradient(r.left, r.top, r.left, r.bottom);
    gradient.AddColor(top, 0.0f);
    gradient.AddColor(foot, 255.0f);
    if (round > 0.0f) v->FillRoundRect(r, round, round, gradient);
    else v->FillRect(r, gradient);
}

// Text with a shadow under it.
static void XpText(BView* v, const char* text, float x, float baseline, float width, rgb_color colour, float size,
    bool bold = false, bool shadow = true, float shear = 90.0f) {
    BFont font(bold ? be_bold_font : be_plain_font);
    font.SetSize(size);
    font.SetShear(shear);
    v->SetFont(&font);
    BString shown(text);
    font.TruncateString(&shown, B_TRUNCATE_END, width);
    v->SetDrawingMode(B_OP_OVER);
    if (shadow) {
        v->SetHighColor(rgb_color{ 0, 0, 0, 255 });
        v->SetDrawingMode(B_OP_ALPHA);
        v->SetBlendingMode(B_CONSTANT_ALPHA, B_ALPHA_OVERLAY);
        v->SetHighColor(rgb_color{ 0, 0, 0, 110 });
        v->DrawString(shown.String(), BPoint(std::floor(x) + 1, std::floor(baseline) + 1));
        v->SetDrawingMode(B_OP_OVER);
    }
    v->SetHighColor(colour);
    v->DrawString(shown.String(), BPoint(std::floor(x), std::floor(baseline)));
    v->SetDrawingMode(B_OP_COPY);
}

// The Start button's emblem: a leaf, hDesktop's own drawing, `size` pixels across.
static void XpEmblem(BView* v, BPoint at, float size) {
    const float s = size / 20.0f;
    auto p = [&](float x, float y) { return BPoint(at.x + x * s, at.y + y * s); };
    v->SetDrawingMode(B_OP_OVER);
    v->SetFlags(v->Flags() | B_SUBPIXEL_PRECISE);
    v->MovePenTo(B_ORIGIN);
    BShape leaf;
    leaf.MoveTo(p(3, 17));
    BPoint upper[3] = { p(0, 7), p(8, 1), p(19, 1) };
    leaf.BezierTo(upper);
    BPoint lower[3] = { p(19, 12), p(12, 19), p(3, 17) };
    leaf.BezierTo(lower);
    leaf.Close();
    v->SetHighColor(rgb_color{ 255, 255, 255, 255 });
    v->FillShape(&leaf);
    v->SetPenSize(1.2f * s);
    v->SetHighColor(rgb_color{ 64, 140, 40, 255 });
    v->StrokeLine(p(2, 19), p(14, 6));
    v->StrokeLine(p(7, 14), p(14, 13));
    v->StrokeLine(p(10, 10), p(10, 5));
    v->SetPenSize(1.0f);
    v->SetDrawingMode(B_OP_COPY);
}

// -------------------------------------------------------------------------
// The Start menu
// -------------------------------------------------------------------------
#ifdef HD_VITRUVIAN
static const float kXpFoot = 72.0f;       // two rows of buttons
#else
static const float kXpFoot = 40.0f;
#endif
static const float kXpMenuWidth = 400.0f, kXpHeader = 58.0f, kXpLeft = 210.0f;
static const float kXpBigRow = 40.0f, kXpSmallRow = 28.0f;
static BMessenger gXpStart;
static bigtime_t gXpStartClosed = 0;

struct XpItem {
    std::string label;
    std::string program;             // a file or folder to open ...
    uint32 command = 0;              // ... or a message for the taskbar
    bool line = false;               // a separator above it
    BBitmap* icon = nullptr;
    BRect area;
    bool scrolls = false;            // a row of the left column's list, which the wheel moves
    bool header = false;             // ... the title of a part of it
    bool looked = false;             // ... whose picture has been asked for (when it first shows)
};

class XpStartView : public BufferedView {
public:
    XpStartView(BRect frame, const BMessenger& taskbar) : BufferedView(frame, "xp_start"), fTaskbar(taskbar) { Fill(); }
    ~XpStartView() override { for (XpItem& item : fItems) delete item.icon; }

    void AttachedToWindow() override {
        SetEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
        fOpened = system_time();
    }

    void Paint(BView* v) override {
        const XpColours& c = XpPalette();
        const BRect b = Bounds();
        v->SetHighColor(c.left);
        v->FillRect(b);
        v->SetHighColor(c.right);
        v->FillRect(BRect(kXpLeft, kXpHeader, b.right, b.bottom - kXpFoot));
        XpFill(v, BRect(0, 0, b.right, kXpHeader - 1), c.header[0], c.header[1]);
        v->SetHighColor(rgb_color{ 240, 150, 40, 255 });
        v->FillRect(BRect(0, kXpHeader - 2, b.right, kXpHeader - 1));
        // the picture, straight on the header, and the name
        Icon(v, fFace, BPoint(14, 13), 32.0f);
        XpText(v, fName.c_str(), 62, 35, b.right - 70, rgb_color{ 255, 255, 255, 255 }, 16.0f, true);
        v->SetHighColor(c.foot);
        v->FillRect(BRect(0, b.bottom - kXpFoot + 1, b.right, b.bottom));

        const BRect list = ListArea();
        BRegion inList(list), whole(b);
        for (size_t i = 0; i < fItems.size(); ++i) {
            XpItem& item = fItems[i];
            if (item.scrolls && !item.area.Intersects(list)) continue;
            v->ConstrainClippingRegion(item.scrolls ? &inList : &whole);
            if (item.header) {
                XpText(v, item.label.c_str(), item.area.left + 8, item.area.bottom - 6, item.area.Width() - 12, c.faint, 11.0f,
                    true, false);
                v->SetHighColor(c.faint);
                v->StrokeLine(BPoint(item.area.left + 8, item.area.bottom - 1), BPoint(item.area.right - 8, item.area.bottom - 1));
                continue;
            }
            if (item.scrolls && !item.looked) {
                item.looked = true;
                item.icon = FileIcon(item.program, 32);
            }
            const bool lit = static_cast<int32>(i) == fLit;
            const bool foot = item.area.top >= b.bottom - kXpFoot;
            const bool big = item.area.left < kXpLeft && !foot;
            if (item.line) {
                v->SetHighColor(c.faint);
                v->SetDrawingMode(B_OP_COPY);
                v->StrokeLine(BPoint(item.area.left + 10, item.area.top - 4), BPoint(item.area.right - 10, item.area.top - 4));
            }
            if (lit) {
                v->SetHighColor(c.hover);
                v->FillRect(item.area);
            }
            if (foot) {
                // Restart: a green square, Turn Off: a red one, Lock and Log Off: orange, Suspend: blue; signs in white
                const bool restart = item.command == 'qxrb';
                const bool session = item.command == 'qxlk' || item.command == 'qxlo' || item.command == 'qxsp';
                const BRect square(item.area.left + 6, item.area.top + 5, item.area.left + 27, item.area.top + 26);
                const bool blue = item.command == 'qxsp';
                XpFill(v, square, blue ? rgb_color{ 110, 160, 230, 255 } : session ? rgb_color{ 245, 180, 70, 255 }
                        : restart ? rgb_color{ 110, 190, 80, 255 } : rgb_color{ 238, 110, 80, 255 },
                    blue ? rgb_color{ 40, 90, 170, 255 } : session ? rgb_color{ 196, 120, 20, 255 }
                        : restart ? rgb_color{ 46, 124, 34, 255 } : rgb_color{ 180, 44, 24, 255 }, 4);
                if (session)
                    SessionSign(v, BPoint(square.left + 10.5f, square.top + 10.5f), item.command, 6.0f,
                        rgb_color{ 255, 255, 255, 255 });
                else
                    PowerSign(v, BPoint(square.left + 10.5f, square.top + 10.5f), restart);
                XpText(v, item.label.c_str(), square.right + 7, item.area.top + 20, item.area.Width() - 38, c.text, 12.0f);
            } else if (big) {
                Icon(v, item.icon, BPoint(item.area.left + 6, item.area.top + 4), 32.0f);
                XpText(v, item.label.c_str(), item.area.left + 46, item.area.top + 25, item.area.Width() - 50, c.text, 12.0f);
            } else {
                Icon(v, item.icon, BPoint(item.area.left + 8, item.area.top + 4), 20.0f);
                XpText(v, item.label.c_str(), item.area.left + 36, item.area.top + 19, item.area.Width() - 40, c.text, 12.0f, true);
            }
        }
        v->ConstrainClippingRegion(&whole);
        v->SetDrawingMode(B_OP_COPY);
        if (fHigh > list.Height()) {       // the scroll bar: how far down the list is, and a handle on it
            v->SetHighColor(fDragging ? rgb_color{ 255, 255, 255, 255 } : c.faint);
            v->FillRoundRect(Thumb(), 3, 3);
        }
        if (fAsked >= 0) {       // a row's own little menu, from a right click
            const bool lit = fAskArea.Contains(fPointer);
            v->SetHighColor(gTheme == kThemeXpDark ? rgb_color{ 46, 46, 50, 255 } : rgb_color{ 252, 252, 248, 255 });
            v->FillRect(fAskArea);
            if (lit) {
                v->SetHighColor(c.hover);
                v->FillRect(fAskArea.InsetByCopy(2, 2));
            }
            v->SetHighColor(c.rim);
            v->StrokeRect(fAskArea);
            XpText(v, gFavoritePaths.count(fItems[fAsked].program) != 0 ? "Remove from Favorites" : "Add to Favorites",
                fAskArea.left + 12, fAskArea.top + 18, fAskArea.Width() - 16,
                lit || gTheme == kThemeXpDark ? rgb_color{ 255, 255, 255, 255 } : rgb_color{ 0, 0, 0, 255 }, 12.0f, false, false);
        }
        v->SetHighColor(c.rim);
        v->StrokeRect(b);
    }

    void MessageReceived(BMessage* message) override {
        float turn = 0;
        if (message->what != B_MOUSE_WHEEL_CHANGED) {
            BufferedView::MessageReceived(message);
            return;
        }
        if (message->FindFloat("be:wheel_delta_y", &turn) != B_OK) return;
        const float to = fScroll + turn * kXpBigRow;
        const float most = std::max(0.0f, fHigh - ListArea().Height());
        if ((to <= 0 && fScroll == 0) || (to >= most && fScroll == most)) return;
        if (to == fScroll) return;
        ScrollTo(to);
        BPoint where;
        uint32 buttons = 0;
        GetMouse(&where, &buttons, false);
        fLit = ItemAt(where);
        Redraw();
    }

    void MouseMoved(BPoint where, uint32, const BMessage*) override {
        if (fDragging) {      // the handle goes with the pointer, and the list with the handle
            const BRect list = ListArea(), thumb = Thumb();
            const float travel = list.Height() - 4 - thumb.Height();
            if (travel > 0) ScrollTo((where.y - fGrip - list.top - 2) / travel * (fHigh - list.Height()));
            Redraw();
            return;
        }
        const bool onAsk = fAsked >= 0 && (fAskArea.Contains(where) != fAskArea.Contains(fPointer));
        fPointer = where;
        const int32 at = fAsked >= 0 ? fAsked : ItemAt(where);
        if (at == fLit && !onAsk) return;
        fLit = at;
        Redraw();
    }

    void MouseDown(BPoint where) override {
        if (!Bounds().Contains(where)) {      // a click elsewhere
            Close();
            return;
        }
        int32 buttons = 0;
        if (Window()->CurrentMessage() != nullptr) Window()->CurrentMessage()->FindInt32("buttons", &buttons);
        fPointer = where;
        if (fAsked >= 0) {
            // a click on the row's menu does what it says, one beside it only puts it away
            const bool chosen = fAskArea.Contains(where);
            const std::string program = fItems[fAsked].program;
            fAsked = -1;
            fPressed = false;
            fIgnoreRelease = true;
            if (chosen) {
                if (gFavoritePaths.erase(program) == 0) gFavoritePaths.insert(program);
                SaveConfiguration();
                FillList();
                fLit = ItemAt(where);
            }
            Redraw();
            return;
        }
        const BRect list = ListArea();
        if ((buttons & B_PRIMARY_MOUSE_BUTTON) != 0 && fHigh > list.Height() && list.Contains(where)
            && where.x >= list.right - 12) {
            // on the scroll bar: the handle is taken where it is, or brought under the pointer first
            const BRect thumb = Thumb();
            fGrip = where.y >= thumb.top && where.y <= thumb.bottom ? where.y - thumb.top : thumb.Height() / 2;
            fDragging = true;
            fIgnoreRelease = true;
            fLit = -1;
            MouseMoved(where, 0, nullptr);
            return;
        }
        const int32 at = ItemAt(where);
        if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0) {
            fIgnoreRelease = true;
            if (at < 0 || !fItems[at].scrolls) return;
            fAsked = fLit = at;
            const float left = std::min(where.x, Bounds().right - 180), top = std::min(where.y, Bounds().bottom - 32);
            fAskArea.Set(left, top, left + 176, top + 27);
            Redraw();
            return;
        }
        fPressed = true;
        fIgnoreRelease = false;
    }

    void MouseUp(BPoint where) override {
        if (fDragging) {
            fDragging = false;
            fIgnoreRelease = false;
            Redraw();
            return;
        }
        if (fIgnoreRelease) {         // (the end of a right click, or of one on a row's menu)
            fIgnoreRelease = false;
            return;
        }
        // (the release of the click that opened the menu chooses nothing)
        if (!fPressed && system_time() - fOpened < 400000) return;
        fPressed = false;
        const int32 at = ItemAt(where);
        if (at < 0) return;
        const XpItem& item = fItems[at];
        if (!item.program.empty()) {
            entry_ref ref;
            BEntry entry(item.program.c_str(), true);
            if (entry.GetRef(&ref) == B_OK) be_roster->Launch(&ref);
        } else if (item.command != 0) {
            fTaskbar.SendMessage(item.command);
        }
        Close();
    }

private:
    // the left column's list, between the header and the foot
    BRect ListArea() const { return BRect(2, kXpHeader + 1, kXpLeft - 1, Bounds().bottom - kXpFoot - 1); }

    // the scroll bar's handle
    BRect Thumb() const {
        const BRect list = ListArea();
        const float track = list.Height() - 4, thumb = std::max(30.0f, track * list.Height() / std::max(fHigh, 1.0f));
        const float most = std::max(1.0f, fHigh - list.Height());
        const float top = list.top + 2 + (track - thumb) * fScroll / most;
        return BRect(list.right - 8, top, list.right - 2, top + thumb);
    }

    void ScrollTo(float to) {
        to = std::max(0.0f, std::min(std::max(0.0f, fHigh - ListArea().Height()), to));
        fAsked = -1;
        for (XpItem& item : fItems)
            if (item.scrolls) item.area.OffsetBy(0, fScroll - to);
        fScroll = to;
    }

    int32 ItemAt(BPoint where) const {
        for (size_t i = 0; i < fItems.size(); ++i) {
            const XpItem& item = fItems[i];
            if (item.header || !item.area.Contains(where) || (item.scrolls && !ListArea().Contains(where))) continue;
            return static_cast<int32>(i);
        }
        return -1;
    }

    void Close() {
        gXpStartClosed = system_time();
        Window()->PostMessage(B_QUIT_REQUESTED);
    }

    static void PowerSign(BView* v, BPoint middle, bool restart) {
        v->SetDrawingMode(B_OP_OVER);
        v->SetFlags(v->Flags() | B_SUBPIXEL_PRECISE);
        v->SetPenSize(2.0f);
        v->SetHighColor(rgb_color{ 255, 255, 255, 255 });
        if (restart) {
            v->StrokeArc(middle, 5.0f, 5.0f, 40.0f, 285.0f);
            v->FillTriangle(middle + BPoint(2, -6), middle + BPoint(7, -5), middle + BPoint(3, 0));
        } else {
            v->StrokeArc(middle, 5.0f, 5.0f, 125.0f, 290.0f);
            v->StrokeLine(middle + BPoint(0, -7), middle + BPoint(0, -1));
        }
        v->SetPenSize(1.0f);
        v->SetDrawingMode(B_OP_COPY);
    }

    static BBitmap* FileIcon(const std::string& path, int size) {
        if (BBitmap* chosen = ChosenProgramIcon(path, size)) return chosen;     // (the icon the user chose for it)
        entry_ref ref;
        BEntry entry(path.c_str(), true);
        if (entry.GetRef(&ref) != B_OK) return nullptr;
        BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
        if (BNodeInfo::GetTrackerIcon(&ref, bitmap, static_cast<icon_size>(size)) != B_OK) {
            delete bitmap;
            return nullptr;
        }
        return bitmap;
    }

    // the left column, as the app drawer has it: the favorites first, then the other programs, the wheel moving them (made
    // again when a favorite is added or removed; the list stays where it was moved to)
    void FillList() {
        for (size_t i = fItems.size(); i-- > 0;) {
            if (!fItems[i].scrolls) continue;
            delete fItems[i].icon;
            fItems.erase(fItems.begin() + i);
        }
        std::vector<std::pair<std::string, std::string> > favorites, others;     // name and file
        std::set<std::string> seen;
        ForEachProgram([&](BEntry& entry, const char* name, BEntry*) {
            BPath path;
            char own[B_FILE_NAME_LENGTH];
            if (entry.GetPath(&path) != B_OK || entry.GetName(own) != B_OK || !seen.insert(path.Path()).second) return;
            const std::pair<std::string, std::string> program(name != nullptr ? name : own, path.Path());
            (gFavoritePaths.count(path.Path()) != 0 ? favorites : others).push_back(program);
        });
        auto byName = [](const std::pair<std::string, std::string>& a, const std::pair<std::string, std::string>& b) {
            return strcasecmp(a.first.c_str(), b.first.c_str()) < 0;
        };
        std::sort(favorites.begin(), favorites.end(), byName);
        std::sort(others.begin(), others.end(), byName);
        float y = kXpHeader + 2;
        for (int part = 0; part < 2; ++part) {
            const auto& programs = part == 0 ? favorites : others;
            if (programs.empty()) continue;
            XpItem title;
            title.label = part == 0 ? "Favorites" : "Applications";
            title.header = title.scrolls = true;
            title.area.Set(2, y, kXpLeft - 3, y + 21);
            fItems.push_back(title);
            y += 24;
            for (const auto& program : programs) {
                XpItem item;
                item.label = program.first;
                item.program = program.second;
                item.scrolls = true;
                item.area.Set(2, y, kXpLeft - 14, y + kXpBigRow - 1);
                fItems.push_back(item);
                y += kXpBigRow;
            }
        }
        fHigh = y - (kXpHeader + 2);
        const float to = std::min(fScroll, std::max(0.0f, fHigh - ListArea().Height()));
        fScroll = to;
        for (XpItem& item : fItems)
            if (item.scrolls) item.area.OffsetBy(0, -to);
    }

    void Fill() {
        const struct passwd* user = getpwuid(getuid());
        if (user != nullptr) {
            fName = user->pw_gecos != nullptr && user->pw_gecos[0] != '\0' && strcmp(user->pw_gecos, "Yourself") != 0
                ? user->pw_gecos : user->pw_name;
            if (!fName.empty()) fName[0] = static_cast<char>(toupper(static_cast<unsigned char>(fName[0])));
        }
        fFace = fIcons.OfFile(HdPath("/boot/home"));
        BBitmap* about = FileIcon(HdPath("/boot/system/apps/AboutSystem"), 32);
        if (about != nullptr) {
            fFaceBig.reset(about);
            fFace = about;
        }
        const float bottom = Bounds().bottom - kXpFoot;
        FillList();

        // the right column: the first six folders of the home folder, then the system
        float y = kXpHeader + 6;
        auto right = [&](const char* title, const std::string& path, const std::string& icon, bool line, uint32 command = 0) {
            if (command == 0 && !BEntry(path.c_str(), true).Exists()) return;
            if (line) y += 8;
            XpItem item;
            item.label = title;
            item.program = command == 0 ? path : std::string();
            item.command = command;
            item.line = line;
            item.icon = FileIcon(icon.empty() ? path : icon, 32);
            item.area.Set(kXpLeft + 2, y, Bounds().right - 3, y + kXpSmallRow - 1);
            fItems.push_back(item);
            y += kXpSmallRow;
        };
        std::vector<std::string> folders;
        BDirectory home(HdPath("/boot/home"));
        BEntry entry;
        while (home.GetNextEntry(&entry) == B_OK) {
            char name[B_FILE_NAME_LENGTH];
            if (entry.GetName(name) == B_OK && name[0] != '.' && BEntry((std::string(HdPath("/boot/home/")) + name).c_str(), true).IsDirectory())
                folders.push_back(name);
        }
        std::sort(folders.begin(), folders.end(),
            [](const std::string& a, const std::string& b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
        for (size_t i = 0; i < folders.size() && i < 6; ++i)
            right(folders[i].c_str(), HdPath("/boot/home/") + folders[i], "", false);
        right("Control Panel", HdPath("/boot/system/data/deskbar/menu/Preferences"), "", true);
        right("Printers", HdPath("/boot/system/preferences/Printers"), "", false);
        right(SHELL_NAME " Settings", "", SHELL_APP_PATH, false, 'qxcf');
        right("Help and Support", HdPath("/boot/system/documentation/userguide/en/contents.html"), "", true);
        right("Search", HdPath("/boot/system/apps/TextSearch"), "", false);
        right("Run" B_UTF8_ELLIPSIS, HdPath("/boot/system/apps/Terminal"), "", false);

        // the foot: Lock, Log Off and Suspend above Restart and Turn Off
        float row = bottom + 5;
#ifdef HD_VITRUVIAN
        const struct { const char* label; uint32 command; float left; } session[] = { { "Lock", 'qxlk', 290 },
            { "Log Off", 'qxlo', 196 }, { "Suspend", 'qxsp', 102 } };
        for (const auto& one : session) {
            if (one.command == 'qxsp' && !HdCanSuspend()) continue;
            XpItem item;
            item.label = one.label;
            item.command = one.command;
            item.area.Set(Bounds().right - one.left, row, Bounds().right - one.left + 88, row + 31);
            fItems.push_back(item);
        }
        row += 32;
#endif
        XpItem restart, off;
        restart.label = "Restart";
        restart.command = 'qxrb';
        restart.area.Set(Bounds().right - 196, row, Bounds().right - 108, row + 31);
        off.label = "Turn Off";
        off.command = 'qxsd';
        off.area.Set(Bounds().right - 102, row, Bounds().right - 8, row + 31);
        fItems.push_back(restart);
        fItems.push_back(off);
    }

    BMessenger fTaskbar;
    IconStore fIcons;
    std::vector<XpItem> fItems;
    std::unique_ptr<BBitmap> fFaceBig;
    const BBitmap* fFace = nullptr;
    std::string fName = "User";
    int32 fLit = -1, fAsked = -1;     // the row under the pointer, and the one whose little menu is open
    BRect fAskArea;
    BPoint fPointer = BPoint(-1, -1);
    bool fIgnoreRelease = false, fDragging = false;
    float fGrip = 0;           // where on the scroll bar's handle it is held
    float fScroll = 0, fHigh = 0;     // how far the left column's list is moved, and how high it is
    bigtime_t fOpened = 0;
    bool fPressed = false;
};

static void CloseXpStartMenu() {
    if (gXpStart.IsValid()) gXpStart.SendMessage(B_QUIT_REQUESTED);
    gXpStart = BMessenger();
}

// -------------------------------------------------------------------------
// The taskbar
// -------------------------------------------------------------------------
class XpTaskbarView : public TaskbarView {
public:
    explicit XpTaskbarView(BRect frame) : TaskbarView(frame) {}

    void Paint(BView* v) override {
        const XpColours& c = XpPalette();
        const BRect b = Bounds();
        BGradientLinear bar(0, 0, 0, b.bottom);
        const float stops[5] = { 0.0f, 20.0f, 56.0f, 210.0f, 255.0f };
        for (int i = 0; i < 5; ++i) bar.AddColor(c.bar[i], stops[i]);
        const bool pictured = fStrip.Update(b);
        if (pictured) v->DrawBitmap(fStrip.Bar(), b.LeftTop());
        else v->FillRect(b, bar);

        // the Start button: square at the screen's edge, round at the other end
        fLaunch.Set(0, 0, 97, b.bottom);
        const bool open = gXpStart.IsValid();
        XpFill(v, BRect(-14, 0, fLaunch.right, b.bottom), open ? rgb_color{ 44, 112, 40, 255 } : rgb_color{ 104, 190, 92, 255 },
            open ? rgb_color{ 36, 92, 32, 255 } : rgb_color{ 38, 116, 34, 255 }, 11);
        XpFill(v, BRect(0, 2, fLaunch.right - 8, 11), open ? rgb_color{ 60, 130, 54, 255 } : rgb_color{ 128, 208, 112, 255 },
            open ? rgb_color{ 48, 118, 44, 255 } : rgb_color{ 70, 160, 60, 255 }, 5);
        XpEmblem(v, BPoint(9, 5), 20.0f);
        XpText(v, "start", 35, 21, 60, rgb_color{ 255, 255, 255, 255 }, 17.0f, true, true, 103.0f);

        // the clock and the tray, from the right
        time_t now = time(nullptr);
        struct tm when;
        localtime_r(&now, &when);
        char clock[32];
        strftime(clock, sizeof(clock), "%l:%M %p", &when);
        const char* shown = clock[0] == ' ' ? clock + 1 : clock;
        BFont font(be_plain_font);
        font.SetSize(11.0f);
        const float clockWidth = std::ceil(font.StringWidth(shown)) + 16;
        fClock.Set(b.right - clockWidth, 0, b.right, b.bottom);
        const float widgets = fWidgets.Width(b.bottom - 7);
        fWidgetRoom = widgets;
        TrayGround(v, BRect(fClock.left - 2, 0, b.right, b.bottom));
        float trayRight = PaintTray(v, fClock.left - 2);
        // the widgets, on the same ground, left of the tray's items
        if (widgets > 0)
            trayRight = fWidgets.Paint(v, this, trayRight, b.bottom + 1, b.bottom - 7) - 2;
        XpText(v, shown, fClock.left + 8, 19, clockWidth, rgb_color{ 255, 255, 255, 255 }, 11.0f);

        // a button for each program
        const float from = fLaunch.right + 8, room = trayRight - 10 - from;
        const float width = fTasks.empty() ? 0 : std::floor(std::min(164.0f, room / fTasks.size()));
        for (size_t i = 0; i < fTasks.size(); ++i) {
            const Task& task = fTasks[i];
            const BRect button(from + i * width, 3, from + (i + 1) * width - 3, b.bottom - 2);
            rgb_color ignored;
            if (!pictured || (task.active && WallpaperSelector(ignored)))
                XpFill(v, button, task.active ? c.active[0] : c.task[0], task.active ? c.active[1] : c.task[1], 3);
            v->SetDrawingMode(B_OP_ALPHA);
            v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            if (pictured && !(task.active && WallpaperSelector(ignored))) {     // glass over the wallpaper
                v->SetHighColor(task.active ? rgb_color{ 0, 0, 0, 110 } : rgb_color{ 255, 255, 255, 36 });
                v->FillRoundRect(button, 3, 3);
            }
            v->SetHighColor(rgb_color{ 255, 255, 255, static_cast<uint8>(task.active ? 20 : 70) });
            v->StrokeLine(BPoint(button.left + 3, button.top), BPoint(button.right - 3, button.top));
            v->SetHighColor(rgb_color{ 0, 0, 0, 90 });
            v->StrokeRoundRect(button, 3, 3);
            v->SetDrawingMode(B_OP_COPY);
            if (width >= 24) {
                Icon(v, task.icon, BPoint(button.left + 6, 7));
                fWidgets.PaintLoad(v, BRect(button.left + 6, 7, button.left + 21, 22), task.team);
            }
            if (width >= 50)
                XpText(v, task.name.c_str(), button.left + 28, 19, button.Width() - 34, rgb_color{ 255, 255, 255, 255 }, 11.0f,
                    task.active);
        }
        fTaskFrom = from;
        fTaskWidth = width;
    }

protected:
    // the notification area runs on from where it starts to the screen's edge
    void TrayGround(BView* v, BRect area) override {
        const XpColours& c = XpPalette();
        const BRect ground(area.left - 4 - fWidgetRoom, 0, Bounds().right, Bounds().bottom);
        // (its top edge is the taskbar's own, so that it does not seem to stand up from it)
        BGradientLinear fill(0, 0, 0, ground.bottom);
        fill.AddColor(c.bar[0], 0.0f);
        fill.AddColor(c.bar[1], 20.0f);
        fill.AddColor(c.tray[0], 56.0f);
        fill.AddColor(c.tray[1], 255.0f);
        if (fStrip.Update(Bounds())) v->DrawBitmap(fStrip.Tray(), ground, ground);
        else v->FillRect(ground, fill);
        v->SetHighColor(c.trayEdge);
        v->StrokeLine(ground.LeftTop() + BPoint(0, 4), ground.LeftBottom());
    }

    // The Start button opens the menu, and closes it again.
    void OpenLaunchMenu() override {
        if (gXpStart.IsValid()) {
            CloseXpStartMenu();
            Redraw();
            return;
        }
        if (system_time() - gXpStartClosed < 250000 || system_time() - gMenuClosed < 250000) return;
        CloseMenu();
        const BRect bar = Window()->Frame();
        const float height = kXpHeader + kXpFoot + 8 * kXpBigRow + 44;
        const BRect screen = PrimaryFrame();
        const float top = std::max(screen.top, bar.top - height);
        const BRect frame(bar.left, top, bar.left + kXpMenuWidth - 1, bar.top - 1);
        BWindow* window = MenuRoot::NewWindow(frame);
        window->SetTitle(SHELL_NAME " start menu");
        window->AddChild(new XpStartView(frame.OffsetToCopy(B_ORIGIN), BMessenger(this)));
        gXpStart = BMessenger(window);
        window->Show();
        Redraw();
    }

private:
    float fWidgetRoom = 0;      // how much further left the tray's ground starts, for the widgets
    WallpaperStrip fStrip;      // the taskbar's background when it follows the wallpaper
};

static BView* NewXpTaskbar(BRect frame) { return new XpTaskbarView(frame); }

} // namespace qnx

#endif // HDESKTOP_XP_THEME_H

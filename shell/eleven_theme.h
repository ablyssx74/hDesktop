// The "11 style" themes: in place of the dock, a taskbar in the look of Windows 11 along the bottom edge, with the Start
// button and the programs' icons in its middle, the tray and the clock at its right, and a Start menu in the middle of the
// screen with a search line, the app drawer's favorites as "Pinned" (a right click pins or unpins a program), recent
// documents and a foot with the power buttons. Light, and a
// dark one. The pictures are hDesktop's own; nothing of Microsoft's is used.
//
// This file is part of hdesktop.cpp (included there, once, after qnx_theme.h, whose taskbar and menus it builds on).
#ifndef HDESKTOP_ELEVEN_THEME_H
#define HDESKTOP_ELEVEN_THEME_H

namespace qnx {

struct ElevenColours {
    rgb_color bar, barLine, hover, front, accent, dot, tray;         // the taskbar
    rgb_color panel, field, foot, rim, line, text, faint, tile;      // the Start menu
};

static const ElevenColours kElevenLight = {
    { 236, 240, 246, 255 }, { 208, 214, 224, 255 }, { 250, 251, 253, 255 }, { 255, 255, 255, 255 }, { 0, 103, 192, 255 },
    { 140, 146, 156, 255 }, { 220, 226, 236, 255 },
    { 242, 245, 250, 255 }, { 255, 255, 255, 255 }, { 231, 235, 242, 255 }, { 198, 204, 214, 255 }, { 216, 221, 230, 255 },
    { 24, 26, 30, 255 }, { 104, 108, 118, 255 }, { 255, 255, 255, 255 }
};

static const ElevenColours kElevenDark = {
    { 28, 30, 36, 255 }, { 52, 55, 64, 255 }, { 50, 53, 62, 255 }, { 60, 63, 74, 255 }, { 88, 190, 255, 255 },
    { 140, 144, 156, 255 }, { 58, 64, 78, 255 },
    { 37, 39, 46, 255 }, { 27, 29, 34, 255 }, { 29, 31, 37, 255 }, { 72, 75, 86, 255 }, { 62, 65, 75, 255 },
    { 238, 240, 244, 255 }, { 160, 164, 174, 255 }, { 55, 58, 68, 255 }
};

static const ElevenColours& ElevenOwn() { return gTheme == kThemeElevenDark ? kElevenDark : kElevenLight; }

// The theme's colours, with the wallpaper's for what is selected or in front when the theme says so.
static ElevenColours ElevenPalette() {
    ElevenColours c = ElevenOwn();
    rgb_color accent;
    if (WallpaperSelector(accent)) {
        const bool dark = gTheme == kThemeElevenDark;
        const float light = Brightness(accent);
        if (!dark && light > 120.0f) accent = Toward(accent, rgb_color{ 0, 0, 0, 255 }, 1.0f - 120.0f / light);
        if (dark && light < 160.0f) accent = Toward(accent, rgb_color{ 255, 255, 255, 255 }, (160.0f - light) / (255.0f - light));
        c.accent = accent;
        c.tile = Toward(c.panel, accent, dark ? 0.34f : 0.24f);
        c.hover = Toward(c.bar, accent, dark ? 0.26f : 0.2f);
        c.front = Toward(c.bar, accent, dark ? 0.44f : 0.36f);
    }
    return c;
}

// The Start button's emblem: a blue leaf on its side, hDesktop's own drawing, `size` pixels across.
static void ElevenEmblem(BView* v, BPoint at, float size) {
    const float s = size / 24.0f;
    auto p = [&](float x, float y) { return BPoint(at.x + x * s, at.y + y * s); };
    v->SetDrawingMode(B_OP_OVER);
    v->SetFlags(v->Flags() | B_SUBPIXEL_PRECISE);
    v->MovePenTo(B_ORIGIN);
    BShape leaf;
    leaf.MoveTo(p(2, 22));
    BPoint upper[3] = { p(0, 8), p(9, 1), p(23, 1) };
    leaf.BezierTo(upper);
    BPoint lower[3] = { p(23, 15), p(16, 24), p(2, 22) };
    leaf.BezierTo(lower);
    leaf.Close();
    BGradientLinear blue(p(2, 22).x, p(2, 22).y, p(22, 2).x, p(22, 2).y);
    blue.AddColor(rgb_color{ 0, 92, 200, 255 }, 0.0f);
    blue.AddColor(rgb_color{ 80, 200, 255, 255 }, 255.0f);
    v->FillShape(&leaf, blue);
    v->SetPenSize(1.6f * s);
    v->SetHighColor(rgb_color{ 232, 248, 255, 255 });
    v->StrokeLine(p(4, 20), p(17, 7));
    v->StrokeLine(p(9, 15), p(17, 15));
    v->StrokeLine(p(12, 12), p(12, 5));
    v->SetPenSize(1.0f);
    v->SetDrawingMode(B_OP_COPY);
}

static void ElevenText(BView* v, const char* text, float x, float baseline, float width, rgb_color colour, float size,
    bool bold = false, int align = 0) {      // align 0: from x, 1: about x, 2: up to x
    BFont font(bold ? be_bold_font : be_plain_font);
    font.SetSize(size);
    v->SetFont(&font);
    BString shown(text);
    font.TruncateString(&shown, B_TRUNCATE_END, width);
    const float wide = font.StringWidth(shown.String());
    if (align == 1) x -= wide / 2;
    else if (align == 2) x -= wide;
    v->SetDrawingMode(B_OP_OVER);
    v->SetHighColor(colour);
    v->DrawString(shown.String(), BPoint(std::floor(x), std::floor(baseline)));
    v->SetDrawingMode(B_OP_COPY);
}

// A file's own icon at a size (the caller's to delete).
static BBitmap* ElevenFileIcon(const std::string& path, int size) {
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

// -------------------------------------------------------------------------
// The Start menu
// -------------------------------------------------------------------------
static const float kElevenMenuWidth = 600.0f, kElevenMenuHeight = 620.0f, kElevenFoot = 62.0f;
static const int kElevenCorner = 10;          // the Start menu's corners' radius
static const int kElevenMenuAlpha = 224;      // its background on a composited desktop: 12 % see-through
static BMessenger gElevenStart;
static bigtime_t gElevenStartClosed = 0;

struct ElevenItem {
    std::string label, under;
    std::string program;          // a file or folder to open ...
    uint32 command = 0;           // ... or something of the menu's own or the taskbar's
    const BBitmap* icon = nullptr;
    BRect area;
    bool app = false;             // a program, which a right click pins or unpins
};

class ElevenStartView : public BufferedView {
public:
    ElevenStartView(BRect frame, const BMessenger& taskbar, BBitmap* behind, bool seeThrough)
        : BufferedView(frame, "eleven_start"), fTaskbar(taskbar), fBehind(behind), fSeeThrough(seeThrough) {
        Gather();
    }
    ~ElevenStartView() override {
        for (auto& icon : fIcons) delete icon.second;
    }

    void AttachedToWindow() override {
        SetEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
        MakeFocus(true);
        fOpened = system_time();
        Layout();
    }

    void Paint(BView* v) override {
        const ElevenColours& c = ElevenPalette();
        const BRect b = Bounds();
        v->SetHighColor(c.panel);
        v->FillRect(b);
        v->SetHighColor(c.foot);
        v->FillRect(BRect(0, b.bottom - kElevenFoot, b.right, b.bottom));
        v->SetHighColor(c.line);
        v->StrokeLine(BPoint(0, b.bottom - kElevenFoot), BPoint(b.right, b.bottom - kElevenFoot));
        v->SetHighColor(c.rim);
        v->StrokeRect(b);
        Corners(v, c);
        v->SetFlags(v->Flags() | B_SUBPIXEL_PRECISE);

        // the search line
        const BRect field(32, 24, b.right - 32, 58);
        v->SetHighColor(c.field);
        v->FillRoundRect(field, 6, 6);
        v->SetHighColor(c.rim);
        v->StrokeRoundRect(field, 6, 6);
        v->SetHighColor(c.accent);
        v->StrokeLine(BPoint(field.left + 4, field.bottom), BPoint(field.right - 4, field.bottom));
        v->SetPenSize(1.6f);
        v->SetHighColor(c.faint);
        v->StrokeEllipse(BPoint(field.left + 17, field.top + 16), 5, 5);
        v->StrokeLine(BPoint(field.left + 21, field.top + 20), BPoint(field.left + 25, field.top + 24));
        v->SetPenSize(1.0f);
        if (fSearch.empty()) {
            ElevenText(v, "Type to search programs", field.left + 34, field.top + 22, 400, c.faint, 12.0f);
        } else {
            ElevenText(v, (fSearch + "|").c_str(), field.left + 34, field.top + 22, field.Width() - 44, c.text, 12.0f);
        }

        const bool listed = fAll || !fSearch.empty();
        ElevenText(v, !fSearch.empty() ? "Search results" : fAll ? "All programs" : "Pinned", 44, 92, 300, c.text, 13.0f, true);
        if (!fAll && fSearch.empty() && !fRecentShown.empty())
            ElevenText(v, "Recommended", 44, fRecentTitle, 300, c.text, 13.0f, true);
        if (!listed && fPinned.empty())
            ElevenText(v, "Nothing pinned yet: right-click a program in All programs.", 44, 140, 500, c.faint, 12.0f);
        if (listed && fShown.empty()) ElevenText(v, "Nothing found.", 44, 130, 300, c.faint, 12.0f);

        for (size_t i = 0; i < fShown.size(); ++i) {
            const ElevenItem& item = fShown[i];
            const bool lit = static_cast<int32>(i) == fLit || (static_cast<int32>(i) == fChosen && !fSearch.empty());
            const bool pill = item.command == 'elal' || item.command == 'elbk';
            if (pill) {
                v->SetHighColor(lit ? c.field : ElevenOwn().tile);
                v->FillRoundRect(item.area, 5, 5);
                v->SetHighColor(c.rim);
                v->StrokeRoundRect(item.area, 5, 5);
                ElevenText(v, item.label.c_str(), (item.area.left + item.area.right) / 2, item.area.top + 17, item.area.Width() - 8,
                    c.text, 11.0f, false, 1);
                continue;
            }
            if (lit) {
                v->SetHighColor(c.tile);
                v->FillRoundRect(item.area, 6, 6);
            }
            if (item.area.top >= b.bottom - kElevenFoot) {      // the foot
                if (item.command == 'eusr') {
                    Icon(v, item.icon, BPoint(item.area.left + 8, item.area.top + 3), 32.0f);
                    ElevenText(v, item.label.c_str(), item.area.left + 50, item.area.top + 24, 200, c.text, 12.0f);
                } else {
                    Sign(v, BPoint(item.area.left + 19, item.area.top + 19), item.command, c.text);
                }
            } else if (item.under.empty() && !listed) {            // a tile of the grid
                Icon(v, item.icon, BPoint((item.area.left + item.area.right) / 2 - 16, item.area.top + 10), 32.0f);
                ElevenText(v, item.label.c_str(), (item.area.left + item.area.right) / 2, item.area.top + 62, item.area.Width() - 6,
                    c.text, 11.0f, false, 1);
            } else {                                               // a row
                Icon(v, item.icon, BPoint(item.area.left + 8, item.area.top + 6), 24.0f);
                if (item.under.empty()) {
                    ElevenText(v, item.label.c_str(), item.area.left + 42, item.area.top + 23, item.area.Width() - 48, c.text, 12.0f);
                } else {
                    ElevenText(v, item.label.c_str(), item.area.left + 42, item.area.top + 16, item.area.Width() - 48, c.text, 11.0f);
                    ElevenText(v, item.under.c_str(), item.area.left + 42, item.area.top + 30, item.area.Width() - 48, c.faint, 10.0f);
                }
            }
        }
        if (fMostScroll > 0) {       // the scroll bar
            v->SetHighColor(c.line);
            v->FillRoundRect(BRect(fTrack.left + 4, fTrack.top, fTrack.right - 4, fTrack.bottom), 2, 2);
            v->SetHighColor(fDragging ? c.accent : c.faint);
            v->FillRoundRect(Thumb(), 4, 4);
        }
        if (fAsked >= 0) {           // a program's own little menu, from a right click
            v->SetHighColor(c.field);
            v->FillRoundRect(fAskArea, 6, 6);
            if (fAskArea.Contains(fPointer)) {
                v->SetHighColor(c.tile);
                v->FillRoundRect(fAskArea.InsetByCopy(3, 3), 4, 4);
            }
            v->SetHighColor(c.rim);
            v->StrokeRoundRect(fAskArea, 6, 6);
            ElevenText(v, gFavoritePaths.count(fShown[fAsked].program) != 0 ? "Unpin App" : "Pin App", fAskArea.left + 14,
                fAskArea.top + 20, fAskArea.Width() - 20, c.text, 12.0f);
        }
    }

    void MouseMoved(BPoint where, uint32, const BMessage*) override {
        if (fDragging) {      // the handle goes with the pointer, and the list with the handle
            const float travel = fTrack.Height() - Thumb().Height();
            if (travel > 0) ScrollTo(static_cast<int>(std::floor((where.y - fGrip - fTrack.top) / travel * fMostScroll + 0.5f)));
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
            // a click on the program's little menu does what it says, one beside it only puts it away
            const bool chosen = fAskArea.Contains(where);
            const std::string program = fShown[fAsked].program;
            fAsked = -1;
            fPressed = false;
            fIgnoreRelease = true;
            if (chosen) {
                if (gFavoritePaths.erase(program) == 0) gFavoritePaths.insert(program);
                SaveConfiguration();
                FillPinned();
                Layout();
                fLit = ItemAt(where);
            }
            Redraw();
            return;
        }
        if ((buttons & B_PRIMARY_MOUSE_BUTTON) != 0 && fMostScroll > 0
            && fTrack.InsetByCopy(-4, 0).Contains(where)) {
            // on the scroll bar: the handle is taken where it is, or brought under the pointer first
            const BRect thumb = Thumb();
            fGrip = where.y >= thumb.top && where.y <= thumb.bottom ? where.y - thumb.top : thumb.Height() / 2;
            fDragging = true;
            fIgnoreRelease = true;
            fLit = -1;
            MouseMoved(where, 0, nullptr);
            return;
        }
        if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0) {
            fIgnoreRelease = true;
            const int32 at = ItemAt(where);
            if (at < 0 || !fShown[at].app) return;
            fAsked = fLit = at;
            const float left = std::min(where.x, Bounds().right - 140), top = std::min(where.y, Bounds().bottom - 38);
            fAskArea.Set(left, top, left + 132, top + 31);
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
        if (fIgnoreRelease) {         // (the end of a right click, or of one on the little menu)
            fIgnoreRelease = false;
            return;
        }
        // (the release of the click that opened the menu chooses nothing)
        if (!fPressed && system_time() - fOpened < 400000) return;
        fPressed = false;
        const int32 at = ItemAt(where);
        if (at >= 0) Choose(at);
    }

    void KeyDown(const char* bytes, int32 count) override {
        if (count < 1) return;
        if (bytes[0] == B_ESCAPE) {
            Close();
            return;
        }
        if (bytes[0] == B_ENTER) {
            if (!fSearch.empty() && fChosen >= 0 && fChosen < static_cast<int32>(fShown.size())) Choose(fChosen);
            return;
        }
        if (bytes[0] == B_UP_ARROW || bytes[0] == B_DOWN_ARROW) {
            const int32 last = static_cast<int32>(fShown.size()) - 1;
            fChosen = std::max((int32)0, std::min(last, fChosen + (bytes[0] == B_UP_ARROW ? -1 : 1)));
        } else if (bytes[0] == B_BACKSPACE) {
            while (!fSearch.empty() && (fSearch.back() & 0xc0) == 0x80) fSearch.pop_back();
            if (!fSearch.empty()) fSearch.pop_back();
            fChosen = 0;
            fScroll = 0;
        } else if (static_cast<unsigned char>(bytes[0]) >= 32 && fSearch.size() < 64 && !(fSearch.empty() && bytes[0] == ' ')) {
            fSearch.append(bytes, count);
            fChosen = 0;
            fScroll = 0;
        } else {
            return;
        }
        fAsked = -1;
        Layout();
        Redraw();
    }

    void MessageReceived(BMessage* message) override {
        float turn = 0;
        if (message->what == B_MOUSE_WHEEL_CHANGED && message->FindFloat("be:wheel_delta_y", &turn) == B_OK) {
            if (turn != 0 && fMostScroll > 0) {
                ScrollTo(fScroll + (turn > 0 ? 1 : -1));
                Redraw();
            }
            return;
        }
        BufferedView::MessageReceived(message);
    }

    // On a composited desktop the menu's background lets the screen behind it show through. What is drawn on it stays
    // solid: a pixel is the more opaque the further its color is from the background's, so that the soft edges of text and
    // icons get no outline. The corners are cut out. (The alpha is not premultiplied, as for the app drawer's panel.)
    void Finish(BBitmap& picture) override {
        if (!fSeeThrough) return;
        const ElevenColours& c = ElevenPalette();
        const int width = picture.Bounds().IntegerWidth() + 1, height = picture.Bounds().IntegerHeight() + 1;
        const int foot = static_cast<int>(picture.Bounds().bottom - kElevenFoot);
        const int round = kElevenCorner, full = 64;      // (this far from the background's color is solid)
        for (int y = 0; y < height; ++y) {
            uint8* p = static_cast<uint8*>(picture.Bits()) + y * picture.BytesPerRow();
            const rgb_color panel = y >= foot ? c.foot : c.panel;
            const int cornerY = std::min(y, height - 1 - y);
            for (int x = 0; x < width; ++x, p += 4) {
                const int cornerX = std::min(x, width - 1 - x);
                if (cornerX < round && cornerY < round) {
                    const float distance = hypotf(round - cornerX - 0.5f, round - cornerY - 0.5f);
                    const float inside = std::max(0.0f, std::min(1.0f, round - distance + 0.5f));
                    const float rim = std::max(0.0f, std::min(1.0f, distance - (round - 1.5f)));
                    p[0] = static_cast<uint8>(panel.blue * (1 - rim) + c.rim.blue * rim + 0.5f);
                    p[1] = static_cast<uint8>(panel.green * (1 - rim) + c.rim.green * rim + 0.5f);
                    p[2] = static_cast<uint8>(panel.red * (1 - rim) + c.rim.red * rim + 0.5f);
                    p[3] = static_cast<uint8>((kElevenMenuAlpha + (255 - kElevenMenuAlpha) * rim) * inside + 0.5f);
                    continue;
                }
                const int far = std::min(full, std::max(std::abs(p[0] - panel.blue),
                    std::max(std::abs(p[1] - panel.green), std::abs(p[2] - panel.red))));
                p[3] = static_cast<uint8>(kElevenMenuAlpha + (255 - kElevenMenuAlpha) * far / full);
            }
        }
    }

    // the scroll bar's handle
    BRect Thumb() const {
        const float all = static_cast<float>(fRows + fMostScroll);
        const float high = std::max(30.0f, fTrack.Height() * fRows / std::max(all, 1.0f));
        const float top = fTrack.top + (fTrack.Height() - high) * fScroll / std::max(fMostScroll, 1);
        return BRect(fTrack.left + 2, top, fTrack.right - 2, top + high);
    }

    void ScrollTo(int row) {
        row = std::max(0, std::min(fMostScroll, row));
        if (row == fScroll) return;
        fScroll = row;
        fAsked = -1;
        fLit = -1;
        Layout();
    }

    int32 ItemAt(BPoint where) const {
        for (size_t i = 0; i < fShown.size(); ++i)
            if (fShown[i].area.Contains(where)) return static_cast<int32>(i);
        return -1;
    }

    void Close() {
        gElevenStartClosed = system_time();
        Window()->PostMessage(B_QUIT_REQUESTED);
    }

    void Choose(int32 at) {
        const ElevenItem item = fShown[at];
        if (item.command == 'elal' || item.command == 'elbk') {
            fAll = item.command == 'elal';
            fScroll = 0;
            fAsked = -1;
            fLit = -1;
            Layout();
            Redraw();
            return;
        }
        if (item.command == 'eusr') return;
        if (!item.program.empty()) {
            entry_ref ref;
            BEntry entry(item.program.c_str(), true);
            if (entry.GetRef(&ref) == B_OK) be_roster->Launch(&ref);
        } else if (item.command != 0) {
            fTaskbar.SendMessage(item.command);
        }
        Close();
    }

    // Round corners: over each corner the screen as it was behind it, with the panel and its rim blended into it, pixel by
    // pixel (the server's own round shapes leave coloured fringes against a picture).
    void Corners(BView* v, const ElevenColours& c) {
        if (fBehind == nullptr) return;
        const int width = Bounds().IntegerWidth() + 1, height = Bounds().IntegerHeight() + 1, round = kElevenCorner;
        for (int corner = 0; corner < 4; ++corner) {
            for (int j = 0; j < round; ++j) {
                for (int i = 0; i < round; ++i) {
                    const int x = (corner & 1) ? width - 1 - i : i, y = (corner & 2) ? height - 1 - j : j;
                    if (x > fBehind->Bounds().IntegerWidth() || y > fBehind->Bounds().IntegerHeight()) continue;
                    const float distance = hypotf(round - i - 0.5f, round - j - 0.5f);
                    const float inside = std::max(0.0f, std::min(1.0f, round - distance + 0.5f));
                    const float rim = std::max(0.0f, std::min(1.0f, distance - (round - 1.5f)));
                    const uint8* behind = static_cast<const uint8*>(fBehind->Bits()) + y * fBehind->BytesPerRow() + x * 4;
                    const rgb_color panel = (corner & 2) ? c.foot : c.panel;
                    auto mix = [&](uint8 under, uint8 fill, uint8 line) {
                        return static_cast<uint8>(under * (1 - inside) + (fill * (1 - rim) + line * rim) * inside + 0.5f);
                    };
                    v->SetHighColor(mix(behind[2], panel.red, c.rim.red), mix(behind[1], panel.green, c.rim.green),
                        mix(behind[0], panel.blue, c.rim.blue));
                    v->FillRect(BRect(x, y, x, y));
                }
            }
        }
    }

    static void Sign(BView* v, BPoint middle, uint32 command, rgb_color colour) {
        v->SetDrawingMode(B_OP_OVER);
        v->SetPenSize(1.6f);
        v->SetHighColor(colour);
        if (command == 'qxrb') {
            v->StrokeArc(middle, 7.0f, 7.0f, 40.0f, 285.0f);
            v->FillTriangle(middle + BPoint(3, -9), middle + BPoint(9, -7), middle + BPoint(4, -1));
        } else if (command == 'qxsd') {
            v->StrokeArc(middle, 7.0f, 7.0f, 125.0f, 290.0f);
            v->StrokeLine(middle + BPoint(0, -9), middle + BPoint(0, -1));
        } else if (command == 'qxlk' || command == 'qxlo' || command == 'qxsp') {
            SessionSign(v, middle, command, 8.0f, colour);
            return;
        } else {          // settings: a gear
            v->StrokeEllipse(middle, 5.5f, 5.5f);
            v->StrokeEllipse(middle, 2.0f, 2.0f);
            for (int i = 0; i < 8; ++i) {
                const float a = i * 0.785398f;
                v->StrokeLine(middle + BPoint(6 * cosf(a), 6 * sinf(a)), middle + BPoint(9 * cosf(a), 9 * sinf(a)));
            }
        }
        v->SetPenSize(1.0f);
        v->SetDrawingMode(B_OP_COPY);
    }

    const BBitmap* Kept(const std::string& path) {
        auto found = fIcons.find(path);
        if (found != fIcons.end()) return found->second;
        return fIcons[path] = ElevenFileIcon(path, 32);
    }

    ElevenItem Program(const std::string& path) {
        ElevenItem item;
        item.program = path;
        item.label = path.substr(path.rfind('/') + 1);
        item.icon = Kept(path);
        return item;
    }

    // "Pinned": the app drawer's favorites.
    void FillPinned() {
        fPinned.clear();
        for (const auto& program : fPrograms) {
            if (gFavoritePaths.count(program.second) == 0) continue;
            ElevenItem item = Program(program.second);
            item.label = program.first;
            item.app = true;
            fPinned.push_back(item);
        }
    }

    // What the menu can show: the pinned programs, every program, the recent documents.
    void Gather() {
        const struct passwd* user = getpwuid(getuid());
        if (user != nullptr) {
            fName = user->pw_gecos != nullptr && user->pw_gecos[0] != '\0' && strcmp(user->pw_gecos, "Yourself") != 0
                ? user->pw_gecos : user->pw_name;
            if (!fName.empty()) fName[0] = static_cast<char>(toupper(static_cast<unsigned char>(fName[0])));
        }
        // every program, as the app drawer lists them (so that pinning is the drawer's "favorite")
        std::set<std::string> paths;
        ForEachProgram([&](BEntry& entry, const char* name, BEntry*) {
            BPath path;
            char own[B_FILE_NAME_LENGTH];
            if (entry.GetPath(&path) != B_OK || entry.GetName(own) != B_OK || !paths.insert(path.Path()).second) return;
            fPrograms.push_back(std::make_pair(std::string(name != nullptr ? name : own), std::string(path.Path())));
        });
        std::sort(fPrograms.begin(), fPrograms.end(),
            [](const std::pair<std::string, std::string>& a, const std::pair<std::string, std::string>& b) {
                return strcasecmp(a.first.c_str(), b.first.c_str()) < 0;
            });
        FillPinned();
        BMessage recent;
        be_roster->GetRecentDocuments(&recent, 12);
        entry_ref ref;
        std::set<std::string> seen;
        for (int32 i = 0; recent.FindRef("refs", i, &ref) == B_OK && fRecent.size() < 6; ++i) {
            BEntry entry(&ref, true);
            BPath path;
            if (!entry.Exists() || entry.IsDirectory() || entry.GetPath(&path) != B_OK || !seen.insert(path.Path()).second) continue;
            ElevenItem item = Program(path.Path());
            BPath parent;
            item.under = path.GetParent(&parent) == B_OK ? parent.Path() : "";
            fRecent.push_back(item);
        }
    }

    // The things shown now and their places: the pinned grid and the recent documents, or a list.
    void Layout() {
        const BRect b = Bounds();
        fShown.clear();
        const float bottom = b.bottom - kElevenFoot - 8;
        if (!fAll && fSearch.empty()) {
            ElevenItem all;
            all.label = "All programs  >";
            all.command = 'elal';
            all.area.Set(b.right - 150, 76, b.right - 40, 100);
            fShown.push_back(all);
            const int columns = 6;
            const float width = std::floor((b.right - 64) / columns), height = 82.0f;
            const int total = (static_cast<int>(fPinned.size()) + columns - 1) / columns;
            fMostScroll = std::max(0, total - 3);
            fScroll = std::min(fScroll, fMostScroll);
            fRows = 3;
            fTrack.Set(b.right - 24, 108, b.right - 12, 108 + 3 * height - 6);
            const int first = fScroll * columns;
            const int count = std::min(static_cast<int>(fPinned.size()) - first, columns * 3);
            for (int i = 0; i < count; ++i) {
                ElevenItem item = fPinned[first + i];
                const float x = 32 + (i % columns) * width, y = 108 + (i / columns) * height;
                item.area.Set(x, y, x + width - 5, y + height - 5);
                fShown.push_back(item);
            }
            fRecentTitle = 108 + std::max(1, std::min(total, 3)) * height + 26;
            fRecentShown.clear();
            const float half = std::floor((b.right - 64) / 2);
            for (size_t i = 0; i < fRecent.size(); ++i) {
                ElevenItem item = fRecent[i];
                const float x = 32 + (i % 2) * half, y = fRecentTitle + 12 + (i / 2) * 42.0f;
                if (y + 38 > bottom) break;
                item.area.Set(x, y, x + half - 6, y + 38);
                fShown.push_back(item);
                fRecentShown.push_back(item.label);
            }
        } else {
            std::string wanted = fSearch;
            for (char& c : wanted) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            std::vector<std::pair<std::string, std::string> > found;
            for (const auto& program : fPrograms) {
                std::string name = program.first;
                for (char& c : name) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
                if (wanted.empty() || name.find(wanted) != std::string::npos) found.push_back(program);
            }
            // the names that begin with what was typed come first, so that Enter takes the likeliest
            std::stable_partition(found.begin(), found.end(), [&wanted](const std::pair<std::string, std::string>& program) {
                return strncasecmp(program.first.c_str(), wanted.c_str(), wanted.size()) == 0;
            });
            if (fSearch.empty()) {
                ElevenItem back;
                back.label = "<  Back";
                back.command = 'elbk';
                back.area.Set(b.right - 150, 76, b.right - 40, 100);
                fShown.push_back(back);
            }
            const int columns = 2;
            const int rows = static_cast<int>((bottom - 108) / 38);
            const int total = (static_cast<int>(found.size()) + columns - 1) / columns;
            fMostScroll = std::max(0, total - rows);
            fScroll = std::min(fScroll, fMostScroll);
            fRows = rows;
            fTrack.Set(b.right - 24, 108, b.right - 12, 108 + rows * 38.0f - 4);
            const float half = std::floor((b.right - 64) / columns);
            for (size_t i = fScroll * columns; i < found.size(); ++i) {
                const int place = static_cast<int>(i) - fScroll * columns;
                if (place / columns >= rows) break;
                ElevenItem item = Program(found[i].second);
                item.label = found[i].first;
                item.app = true;
                const float x = 32 + (place % columns) * half, y = 108 + (place / columns) * 38.0f;
                item.area.Set(x, y, x + half - 6, y + 35);
                fShown.push_back(item);
            }
            if (!fSearch.empty()) fChosen = std::max((int32)0, std::min(fChosen, static_cast<int32>(fShown.size()) - 1));
        }
        // the foot: who it is, and the settings and power buttons
        const float top = b.bottom - kElevenFoot + 12;
        ElevenItem who;
        who.command = 'eusr';
        who.label = fName;
        who.icon = Kept(HdPath("/boot/system/apps/AboutSystem"));
        who.area.Set(36, top, 250, top + 38);
        fShown.push_back(who);
        std::vector<uint32> buttons = { 'qxcf' };
#ifdef HD_VITRUVIAN
        buttons.push_back('qxlk');
        buttons.push_back('qxlo');
        if (HdCanSuspend()) buttons.push_back('qxsp');
#endif
        buttons.push_back('qxrb');
        buttons.push_back('qxsd');
        const int count = buttons.size();
        for (int i = 0; i < count; ++i) {
            ElevenItem button;
            button.command = buttons[i];
            const float x = b.right - 36 - (count - i) * 44.0f;
            button.area.Set(x, top, x + 38, top + 38);
            fShown.push_back(button);
        }
        if (fLit >= static_cast<int32>(fShown.size())) fLit = -1;
    }

    BMessenger fTaskbar;
    std::unique_ptr<BBitmap> fBehind;      // the screen behind the menu, for its corners (without a compositor)
    bool fSeeThrough;
    std::map<std::string, BBitmap*> fIcons;
    std::vector<ElevenItem> fPinned, fRecent, fShown;
    std::vector<std::pair<std::string, std::string> > fPrograms;
    std::vector<std::string> fRecentShown;
    std::string fSearch, fName = "User";
    float fRecentTitle = 0;
    bool fAll = false, fPressed = false;
    int fScroll = 0, fMostScroll = 0;
    int32 fLit = -1, fChosen = 0;
    int32 fAsked = -1;       // the program whose little menu is open
    BRect fAskArea, fTrack;  // ... and where; the scroll bar's way
    BPoint fPointer = BPoint(-1, -1);
    bool fDragging = false, fIgnoreRelease = false;
    float fGrip = 0;         // where on the scroll bar's handle it is held
    int fRows = 1;           // how many rows show at once
    bigtime_t fOpened = 0;
};

static void CloseElevenStartMenu() {
    if (gElevenStart.IsValid()) gElevenStart.SendMessage(B_QUIT_REQUESTED);
    gElevenStart = BMessenger();
}

// -------------------------------------------------------------------------
// The taskbar
// -------------------------------------------------------------------------
class ElevenTaskbarView : public TaskbarView {
public:
    explicit ElevenTaskbarView(BRect frame) : TaskbarView(frame) {}

    void Paint(BView* v) override {
        const ElevenColours& c = ElevenPalette();
        const BRect b = Bounds();
        v->SetHighColor(c.bar);
        if (fStrip.Update(b)) v->DrawBitmap(fStrip.Bar(), b.LeftTop());
        else v->FillRect(b);
        v->SetHighColor(c.barLine);
        v->StrokeLine(BPoint(0, 0), BPoint(b.right, 0));
        v->SetFlags(v->Flags() | B_SUBPIXEL_PRECISE);

        // the clock and the tray, from the right
        time_t now = time(nullptr);
        struct tm when;
        localtime_r(&now, &when);
        char hour[32], date[32];
        strftime(hour, sizeof(hour), "%l:%M %p", &when);
        snprintf(date, sizeof(date), "%d/%d/%d", when.tm_mon + 1, when.tm_mday, when.tm_year + 1900);
        BFont font(be_plain_font);
        font.SetSize(11.0f);
        const float clockWidth = std::ceil(std::max(font.StringWidth(hour), font.StringWidth(date))) + 24;
        fClock.Set(b.right - clockWidth, 1, b.right, b.bottom);
        ElevenText(v, hour[0] == ' ' ? hour + 1 : hour, b.right - 12, 21, clockWidth, c.text, 11.0f, false, 2);
        ElevenText(v, date, b.right - 12, 37, clockWidth, c.text, 11.0f, false, 2);
        float trayRight = PaintTray(v, fClock.left - 4);
        if (fWidgets.Width(28) > 0)
            trayRight = fWidgets.Paint(v, this, trayRight - 2, b.bottom + 1, 28.0f);

        // the Start button and the programs, in the middle (further left when the tray needs the room)
        MakeEntries();
        const float count = fEntries.size() + 1.0f;
        const float width = std::floor(std::min(46.0f, (trayRight - 16) / count));
        float x = std::floor((b.right - count * width) / 2);
        x = std::max(8.0f, std::min(x, trayRight - 8 - count * width));
        fLaunch.Set(x, 4, x + width - 3, b.bottom - 4);
        if (gElevenStart.IsValid() || fHover == 0) Tile(v, fLaunch, c.hover);
        ElevenEmblem(v, BPoint(std::floor((fLaunch.left + fLaunch.right) / 2) - 12, 12), 24.0f);
        x += width;
        for (size_t i = 0; i < fEntries.size(); ++i, x += width) {
            Entry& entry = fEntries[i];
            entry.area.Set(x, 4, x + width - 3, b.bottom - 4);
            if (entry.active) Tile(v, entry.area, c.front);
            else if (fHover == static_cast<int32>(i) + 1) Tile(v, entry.area, c.hover);
            const float size = std::min(26.0f, width - 8);
            const float middle = std::floor((entry.area.left + entry.area.right) / 2);
            Icon(v, entry.icon, BPoint(middle - std::floor(size / 2), 12), size);
            if (entry.team >= 0)
                fWidgets.PaintLoad(v, BRect(middle - std::floor(size / 2), 12, middle + std::floor(size / 2) - 1, 11 + size),
                    entry.team);
            if (entry.team >= 0) {       // running: a mark under it, longer and coloured for the one in front
                const float half = entry.active ? 8.0f : 3.0f;
                v->SetHighColor(entry.active ? c.accent : c.dot);
                v->FillRoundRect(BRect(middle - half, b.bottom - 8, middle + half, b.bottom - 6), 1.5f, 1.5f);
            }
        }
    }

    void MouseMoved(BPoint where, uint32 transit, const BMessage*) override {
        int32 hover = -1;
        const char* name = nullptr;
        if (transit != B_EXITED_VIEW && transit != B_OUTSIDE_VIEW) {
            if (fLaunch.Contains(where)) {
                hover = 0;
                name = "Start";
            }
            for (size_t i = 0; i < fEntries.size(); ++i) {
                if (!fEntries[i].area.Contains(where)) continue;
                hover = static_cast<int32>(i) + 1;
                name = fEntries[i].name.c_str();
            }
        }
        if (hover == fHover) return;
        fHover = hover;
        // (a running program's title overlay, when on, stands in for the tip with its name)
        if (hover > 0 && WidgetOn(kWidgetTitles) && fEntries[hover - 1].team >= 0) name = nullptr;
        SetToolTip(name);
        Redraw();
    }

    void MouseDown(BPoint where) override {
        int32 buttons = 0;
        if (Window()->CurrentMessage() != nullptr) Window()->CurrentMessage()->FindInt32("buttons", &buttons);
        const BPoint screen = ConvertToScreen(where);
        DismissTitles();
        if (fWidgets.Click(this, where, buttons)) return;
        if (fLaunch.Contains(where)) {
            OpenLaunchMenu();
            return;
        }
        if (fClock.Contains(where)) {      // the Deskbar clock's calendar and menu
            Forward(kDeskbarClockItemId, buttons, ConvertToScreen(BPoint(fClock.left + fClock.Width() / 2, 0)), 0);
            return;
        }
        for (const TrayPicture& item : fTray) {
            if (!item.area.Contains(where)) continue;
            Forward(item.id, buttons, screen, 0);
            return;
        }
        for (const Entry& found : fEntries) {
            if (!found.area.Contains(where)) continue;
            const Entry entry = found;
            if (entry.team < 0) {
                LaunchDockedApp(entry.docked);
            } else if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0) {
                MenuEntry close;
                close.label = "Close " + entry.name;
                close.command = 'qxcl';
                close.value = entry.team;
                close.icon = entry.icon;
                OpenMenu(std::vector<MenuEntry>(1, close), screen.x, Window()->Frame().top, BMessenger(this), &fIcons);
            } else if (entry.team == FrontmostUserWindowTeam()) {
                do_minimize_team(BRect(), entry.team, false);
            } else {
                BringTaskForward(entry.team);
            }
            return;
        }
    }

protected:
    team_id TaskAt(BPoint where, BRect& button) override {
        for (const Entry& entry : fEntries) {
            if (!entry.area.Contains(where)) continue;
            button = entry.area;
            return entry.team;
        }
        return -1;
    }

    // (the tray's pictures get a ground of their own)
    void TrayGround(BView* v, BRect area) override {
        const BRect ground(area.left, 10, area.right, Bounds().bottom - 10);
        if (fStrip.Update(Bounds())) {     // see-through, so that the wallpaper goes on under it
            rgb_color colour = ElevenPalette().tray;
            colour.alpha = 140;
            v->SetDrawingMode(B_OP_ALPHA);
            v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            v->SetHighColor(colour);
            v->FillRoundRect(ground, 6, 6);
            v->SetDrawingMode(B_OP_COPY);
        } else {
            v->SetHighColor(ElevenPalette().tray);
            v->FillRoundRect(ground, 6, 6);
        }
    }

    // On the light ground the white writing of an item (a temperature, say: such items are wider than they are high) is
    // made dark. Pictures of icon size are left as they are, white parts and all.
    void TrayColours(BBitmap& picture) override {
        const int width = picture.Bounds().IntegerWidth() + 1, height = picture.Bounds().IntegerHeight() + 1;
        if (gTheme != kThemeEleven || width * 2 < height * 3) return;
        for (int y = 0; y < height; ++y) {
            uint8* p = static_cast<uint8*>(picture.Bits()) + y * picture.BytesPerRow();
            for (int x = 0; x < width; ++x, p += 4) {
                const int low = std::min(p[0], std::min(p[1], p[2])), high = std::max(p[0], std::max(p[1], p[2]));
                if (p[3] == 0 || low < 150 || high - low > 40) continue;      // (not white or light grey)
                p[0] = 36;
                p[1] = 30;
                p[2] = 26;
            }
        }
    }

    void OpenLaunchMenu() override {
        if (gElevenStart.IsValid()) {
            CloseElevenStartMenu();
            Redraw();
            return;
        }
        if (system_time() - gElevenStartClosed < 250000) return;
        CloseMenu();
        const BRect screen = PrimaryFrame();
        const BRect bar = Window()->Frame();
        const float height = std::min(kElevenMenuHeight, bar.top - screen.top - 20);
        const float left = std::floor((screen.left + screen.right - kElevenMenuWidth) / 2);
        BRect frame(left, bar.top - 12 - height, left + kElevenMenuWidth - 1, bar.top - 13);
        const bool seeThrough = gCompositor;
        BBitmap* behind = nullptr;
        if (!seeThrough) BScreen(B_MAIN_SCREEN_ID).GetBitmap(&behind, false, &frame);
        // (a window like any other, so that it can be typed into)
        BWindow* window = new BWindow(frame, SHELL_NAME " start menu", B_NO_BORDER_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,
            B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE | B_WILL_ACCEPT_FIRST_CLICK
                | (seeThrough ? hdTransparentPopupFlag() : 0u));
        window->AddChild(new ElevenStartView(frame.OffsetToCopy(B_ORIGIN), BMessenger(this), behind, seeThrough));
        gElevenStart = BMessenger(window);
        window->Show();
        be_roster->ActivateApp(be_app->Team());
        window->Activate();
        Redraw();
    }

private:
    struct Entry {
        team_id team = -1;          // -1: a docked app that is not running
        std::string name;
        const BBitmap* icon = nullptr;
        DockedApp docked;
        bool active = false;
        BRect area;
    };

    // The docked apps in their order, running or not, then the other running programs.
    void MakeEntries() {
        std::vector<DockedApp> docked;
        {
            BAutolock lock(gDockedLock);
            docked = gDockedApps;
        }
        std::vector<Entry> entries;
        std::vector<bool> used(fTasks.size(), false);
        for (const DockedApp& app : docked) {
            Entry entry;
            entry.docked = app;
            entry.name = DockedLabel(app);
            for (size_t i = 0; i < fTasks.size(); ++i) {
                if (used[i] || fTasks[i].key != app.Key()) continue;
                used[i] = true;
                entry.team = fTasks[i].team;
                entry.active = fTasks[i].active;
                break;
            }
            entry.icon = fIcons.OfApp(app.Key(), app.path, app.wineIcon);
            entries.push_back(entry);
        }
        for (size_t i = 0; i < fTasks.size(); ++i) {
            if (used[i]) continue;
            Entry entry;
            entry.team = fTasks[i].team;
            entry.name = fTasks[i].name;
            entry.icon = fTasks[i].icon;
            entry.active = fTasks[i].active;
            entries.push_back(entry);
        }
        fEntries.swap(entries);
    }

    static void Tile(BView* v, BRect area, rgb_color colour) {
        v->SetHighColor(colour);
        v->FillRoundRect(area, 6, 6);
    }

    std::vector<Entry> fEntries;
    int32 fHover = -1;
    WallpaperStrip fStrip;      // the taskbar's background when it follows the wallpaper
};

static BView* NewElevenTaskbar(BRect frame) { return new ElevenTaskbarView(frame); }

} // namespace qnx

#endif // HDESKTOP_ELEVEN_THEME_H

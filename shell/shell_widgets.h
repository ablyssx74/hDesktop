// The widgets the XP style and 11 style taskbars can carry (Config > Themes, kept for each theme): a CPU indicator, eyes
// that follow the pointer, a workspace switcher, and a bar on each program's button for the processor time it uses (the
// QNX themes have the eyes and the bars). The title overlays, a list of a program's windows, are in qnx_theme.h.
//
// This file is part of hdesktop.cpp (included there, once, after qnx_theme.h and before the themes that use it).
#ifndef HDESKTOP_SHELL_WIDGETS_H
#define HDESKTOP_SHELL_WIDGETS_H

namespace qnx {

static const uint32 kMsgEyesTick = 'qxey';
static const float kWidgetGap = 8.0f, kEyesWide = 42.0f;
// the colours of the dock's own CPU graph and workspace switcher, which these are
static const rgb_color kDockCapsule = { 8, 8, 13, 255 }, kDockAccent = { 146, 38, 252, 255 },
    kDockTile = { 56, 56, 66, 255 }, kDockTileHover = { 115, 115, 128, 255 };

// (the title overlays are on unless they are switched off: their bit says so the other way round)
static bool WidgetOn(int32 widget) {
    return widget == kWidgetTitles ? (gThemeWidgets[gTheme] & widget) == 0 : (gThemeWidgets[gTheme] & widget) != 0;
}

// The system's CPU indicator and workspace switcher (the theme's drop-downs).
static bool NativeCpu() {
    return WidgetOn(kWidgetCpu) && (gThemeWidgets[gTheme] & kWidgetCpuOwn) == 0 && !gProcessControllerMissing;
}
static bool NativeSwitcher() {
    return WidgetOn(kWidgetWorkspaces) && (gThemeWidgets[gTheme] & kWidgetWorkspacesOwn) == 0;
}
static bool NativeWorldView() {     // (the QNX themes' World View, from the same kind of drop-down)
    return IsQnxTheme(gTheme) && (gThemeWidgets[gTheme] & kWidgetWorkspacesOwn) == 0;
}

// The switcher's menu has "Remove replicant": the theme then shows hDesktop's own, as the dock does.
static filter_result ThemeWorkspacesRemoveFilter(BMessage*, BHandler**, BMessageFilter*) {
    gThemeWidgets[gTheme] |= kWidgetWorkspacesOwn;
    SaveConfiguration();
    return B_SKIP_MESSAGE;
}

class ShellWidgets {
public:
    // Puts one of the system's views at its place in the taskbar (or the shelf), or takes it away (no place). At another place it is made
    // anew: app_server draws only a newly uncovered edge of a workspaces view that changes.
    // True when it made one.
    static bool Host(BView* parent, BView*& child, BRect place, bool switcher) {
        if (child != nullptr && (!place.IsValid() || child->Frame() != place)) {
            child->RemoveSelf();
            delete child;
            child = nullptr;
        }
        if (child != nullptr || !place.IsValid()) return false;
        const BRect bounds = place.OffsetToCopy(B_ORIGIN);
        child = switcher ? MakeSystemWorkspacesView(bounds) : MakeProcessControllerView(bounds);
        if (child == nullptr) {
            gProcessControllerMissing = true;     // (hDesktop's own graph shows then)
            return false;
        }
        child->SetResizingMode(B_FOLLOW_NONE);
        child->MoveTo(place.LeftTop());
        child->ResizeTo(place.Width(), place.Height());
        parent->AddChild(child);
        return true;
    }

    // Asked twice a second: the processors' load, and each program's.
    void Sample(const std::vector<team_id>& teams) {
        const bigtime_t now = system_time();
        system_info info;
        if (fSampled != 0 && now - fSampled < 400000) return;
        const bigtime_t span = fSampled == 0 ? 0 : now - fSampled;
        fSampled = now;
        if (get_system_info(&info) == B_OK && info.cpu_count > 0) {
            std::vector<cpu_info> cpus(info.cpu_count);
            if (get_cpu_info(0, info.cpu_count, cpus.data()) == B_OK) {
                const size_t count = std::min<size_t>(info.cpu_count, 40);
                if (fCoreActive.size() != count) {
                    fCoreActive.assign(count, 0);
                    fLoad.assign(count, 0.0f);
                    fShown.assign(count, 0.0f);
                }
                for (size_t i = 0; i < count; ++i) {
                    if (span > 0)
                        fLoad[i] = std::max(0.0f, std::min(1.0f, static_cast<float>(cpus[i].active_time - fCoreActive[i]) / span));
                    fCoreActive[i] = cpus[i].active_time;
                }
            }
        }
        std::map<team_id, bigtime_t> times;
        std::map<team_id, float> loads;
        if (WidgetOn(kWidgetAppCpu)) {
            for (team_id team : teams) {
                team_usage_info usage;
                if (get_team_usage_info(team, B_TEAM_USAGE_SELF, &usage) != B_OK) continue;
                const bigtime_t total = usage.user_time + usage.kernel_time;
                times[team] = total;
                const auto before = fTimes.find(team);
                if (before != fTimes.end() && span > 0 && total > before->second)
                    loads[team] = std::min(1.0f, static_cast<float>(total - before->second) / span);
            }
        }
        fTimes.swap(times);
        fLoads.swap(loads);
    }

    // The room the widgets switched on take, side by side.
    float Width(float high) const {
        float width = 0;
        if (WidgetOn(kWidgetEyes)) width += kEyesWide + kWidgetGap;
        if (WidgetOn(kWidgetCpu)) width += CpuWidth(high) + kWidgetGap;
        if (WidgetOn(kWidgetWorkspaces)) width += SwitcherWidth(high) + kWidgetGap;
        return width;
    }

    // Draws them from `right` leftwards, in a taskbar `bar` high with `high` of it to use; returns where they start.
    // `view` is the taskbar's own, for where the eyes are on the screen.
    float Paint(BView* v, BView* view, float right, float bar, float high) {
        const float top = std::floor((bar - high) / 2);
        fEyes = fCpu = fSwitcher = fCpuPlace = fSwitcherPlace = BRect();
        fCells.clear();
        if (WidgetOn(kWidgetEyes)) {
            right -= kEyesWide + kWidgetGap;
            fEyes.Set(right + kWidgetGap / 2, top, right + kWidgetGap / 2 + kEyesWide - 1, top + high - 1);
            PaintEyes(v, view);
        }
        // (the system's are views of their own, put into these places by Tick(): nothing to draw for them here)
        if (WidgetOn(kWidgetCpu)) {
            const float width = CpuWidth(high);
            right -= width + kWidgetGap;
            const BRect place(std::floor(right + kWidgetGap / 2), top, std::floor(right + kWidgetGap / 2) + width - 1,
                top + high - 1);
            if (NativeCpu()) fCpuPlace = place;
            else {
                fCpu = place;
                PaintCpu(v);
            }
        }
        if (WidgetOn(kWidgetWorkspaces)) {
            const float width = SwitcherWidth(high);
            right -= width + kWidgetGap;
            const BRect place(std::floor(right + kWidgetGap / 2), top, std::floor(right + kWidgetGap / 2) + width - 1,
                top + high - 1);
            if (NativeSwitcher()) fSwitcherPlace = place;
            else {
                fSwitcher = place;
                PaintSwitcher(v);
            }
        }
        return right;
    }

    // Often: the eyes follow the pointer, the graph's bars glide to their new heights, the tile under the pointer lights.
    // True when `area` is to be drawn again.
    bool Tick(BView* view, BRect& area) {
        BPoint where;
        uint32 buttons = 0;
        view->GetMouse(&where, &buttons, false);
        // (never while a button is held: a window may be being dragged from workspace to workspace in the switcher)
        if (buttons == 0) {
            Host(view, fCpuView, NativeCpu() ? fCpuPlace : BRect(), false);
            if (Host(view, fSwitcherView, NativeSwitcher() ? fSwitcherPlace : BRect(), true)) fPatched = 0;
        }
        // the bar is left out of the system's switcher, as the dock is of the one in its tray
        if (fSwitcherView != nullptr && system_time() - fPatched > 200000) {
            fPatched = system_time();
            ReadWorkspaceContents(view->Window()->Frame());
            ApplyWorkspacePatches(fSwitcherView, fSwitcherView->Bounds());
        }
        bool changed = false;
        auto add = [&area, &changed](BRect r) {
            area = changed ? area | r : r;
            changed = true;
        };
        if (WidgetOn(kWidgetCpu) && !NativeCpu() && fCpu.IsValid()) {
            bool moving = false;
            for (size_t i = 0; i < fShown.size(); ++i) {
                const float next = fShown[i] * 0.82f + fLoad[i] * 0.18f;
                if (std::fabs(next - fShown[i]) > 0.004f) moving = true;
                fShown[i] = next;
            }
            if (moving) add(fCpu);
            // (how much of the processors is used, while the pointer rests on the graph)
            const bool there = fCpu.Contains(where);
            if (there) {
                float sum = 0;
                for (float load : fLoad) sum += load;
                BString tip;
                tip.SetToFormat("CPU: %d%%", static_cast<int>(sum * 100.0f / std::max<size_t>(fLoad.size(), 1) + 0.5f));
                view->SetToolTip(tip.String());
            } else if (fTipped) {
                view->SetToolTip(static_cast<const char*>(nullptr));
            }
            fTipped = there;
        } else if (fTipped) {
            view->SetToolTip(static_cast<const char*>(nullptr));
            fTipped = false;
        }
        if (WidgetOn(kWidgetWorkspaces) && !NativeSwitcher() && fSwitcher.IsValid()) {
            const int32 over = CellAt(where), shown = current_workspace();
            if (over != fOverCell || shown != fShownWorkspace) add(fSwitcher);
            fOverCell = over;
            fShownWorkspace = shown;
        }
        if (WidgetOn(kWidgetEyes) && fEyes.IsValid()) {
            const BPoint screen = view->ConvertToScreen(where);
            if (screen != fPointer) add(fEyes);
            fPointer = screen;
        }
        return changed;
    }

    // A click, as on the dock: on the CPU graph it opens the CPU menu; on a workspace it goes there, and with the second
    // button it opens the dock's large view of the workspaces, where windows are dragged between them.
    bool Click(BView* view, BPoint where, int32 buttons) {
        const int32 cell = CellAt(where);
        if (fSwitcher.IsValid() && fSwitcher.Contains(where)) {
            if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0) {
                if (gActiveWorkspacePreview != nullptr) {
                    if (gActiveWorkspacePreview->Lock()) gActiveWorkspacePreview->Quit();
                } else {
                    const BPoint anchor((fSwitcher.left + fSwitcher.right) / 2, 0);
                    gActiveWorkspacePreview = new WorkspacePreviewWindow(view->ConvertToScreen(anchor));
                    gActiveWorkspacePreview->Show();
                }
            } else if (cell >= 0) {
                activate_workspace(cell);
            }
            return true;
        }
        if (fCpu.IsValid() && fCpu.Contains(where)) {
            if (fCpuMenu.IsValid()) return true;
            const BRect bar = view->Window()->Frame();
            CpuMenuArgs* args = new CpuMenuArgs();
            args->engine = nullptr;
            args->winX = 0;
            args->winY = static_cast<int32>(bar.top) - 96;
            args->mouseX = static_cast<int32>(view->ConvertToScreen(where).x);
            args->mouseY = static_cast<int32>(bar.top);
            args->currentDockH = 400.0f;
            fCpuMenu = BMessenger(new AsyncCpuMenuRunner(args));
            return true;
        }
        return fEyes.IsValid() && fEyes.Contains(where);
    }

    // A program's load, a slim bar at the lower right of its button's picture.
    void PaintLoad(BView* v, BRect icon, team_id team) const {
        if (!WidgetOn(kWidgetAppCpu)) return;
        const auto found = fLoads.find(team);
        if (found == fLoads.end() || found->second <= 0.005f) return;
        const float tall = std::max(3.0f, std::floor(icon.Height() * 0.75f * found->second));
        const BRect pill(icon.right - 2, icon.bottom - tall, icon.right + 2, icon.bottom);
        v->SetHighColor(rgb_color{ 8, 40, 8, 255 });
        v->FillRect(pill.InsetByCopy(-1, -1));
        v->SetHighColor(Heat(found->second));
        v->FillRect(pill);
    }

private:
    static rgb_color Heat(float load) {
        if (load >= 0.85f) return rgb_color{ 255, 70, 50, 255 };
        if (load >= 0.6f) return rgb_color{ 255, 208, 32, 255 };
        return rgb_color{ 60, 220, 70, 255 };
    }

    // The eyes are worked out pixel by pixel into a picture of their own (the server's round shapes get coloured edges
    // from its smoothing for flat panels).
    void PaintEyes(BView* v, BView* view) const {
        const int width = fEyes.IntegerWidth() + 1, height = fEyes.IntegerHeight() + 1;
        BBitmap picture(BRect(0, 0, width - 1, height - 1), B_RGBA32);
        if (picture.InitCheck() != B_OK) return;
        const float radiusY = height / 2.0f - 0.5f, radiusX = std::min(width / 4.0f - 1.5f, radiusY * 0.85f);
        const float pupil = std::max(2.5f, radiusY * 0.34f);
        BPoint middle[2], look[2];
        for (int eye = 0; eye < 2; ++eye) {
            middle[eye].Set(width * (eye == 0 ? 0.27f : 0.73f), height / 2.0f);
            // the pupil goes towards the pointer, as far as the eye lets it
            const BPoint onScreen = view->ConvertToScreen(fEyes.LeftTop() + middle[eye]);
            const float reachX = std::max(0.1f, radiusX - pupil - 1.0f), reachY = std::max(0.1f, radiusY - pupil - 1.0f);
            float dx = fPointer.x - onScreen.x, dy = fPointer.y - onScreen.y;
            const float far = std::sqrt((dx / reachX) * (dx / reachX) + (dy / reachY) * (dy / reachY));
            if (far > 1.0f) {
                dx /= far;
                dy /= far;
            }
            look[eye] = middle[eye] + BPoint(dx, dy);
        }
        const int samples = 4;
        for (int y = 0; y < height; ++y) {
            uint8* out = static_cast<uint8*>(picture.Bits()) + y * picture.BytesPerRow();
            for (int x = 0; x < width; ++x, out += 4) {
                int covered = 0, shade = 0;
                for (int j = 0; j < samples; ++j) {
                    for (int i = 0; i < samples; ++i) {
                        const float px = x + (i + 0.5f) / samples, py = y + (j + 0.5f) / samples;
                        for (int eye = 0; eye < 2; ++eye) {
                            const float ex = px - middle[eye].x, ey = py - middle[eye].y;
                            if (hypotf(ex / radiusX, ey / radiusY) > 1.0f) continue;
                            const bool rim = hypotf(ex / (radiusX - 1.1f), ey / (radiusY - 1.1f)) > 1.0f;
                            const bool dark = rim || hypotf(px - look[eye].x, py - look[eye].y) <= pupil;
                            ++covered;
                            shade += dark ? 30 : 255;
                            break;
                        }
                    }
                }
                const uint8 grey = covered > 0 ? static_cast<uint8>(shade / covered) : 0;
                out[0] = out[1] = out[2] = grey;
                out[3] = static_cast<uint8>(covered * 255 / (samples * samples));
            }
        }
        v->SetDrawingMode(B_OP_ALPHA);
        v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        v->DrawBitmap(&picture, fEyes.LeftTop());
        v->SetDrawingMode(B_OP_COPY);
        v->Sync();
    }

    // as wide as the dock makes them in its tray, for their height there of 16
    float CpuWidth(float high) const {
        if (NativeCpu()) return FittedProcessControllerWidth(std::floor(ProcessControllerBaseWidth() * high / 16.0f), high - 1) ;
        return std::max(44.0f, std::min(100.0f, std::max<size_t>(fLoad.size(), 4) * 4.0f + 4));
    }

    // The dock's CPU graph: a dark capsule with a purple bar for every processor.
    void PaintCpu(BView* v) const {
        v->SetHighColor(kDockCapsule);
        v->FillRoundRect(fCpu, 4, 4);
        if (fShown.empty()) return;
        const float step = (fCpu.Width() + 1 - 1.5f) / fShown.size();
        v->SetHighColor(kDockAccent);
        for (size_t i = 0; i < fShown.size(); ++i) {
            const float left = std::floor(fCpu.left + 1.5f + i * step);
            const float right = std::max(left, std::floor(fCpu.left + (i + 1) * step) - 1);
            const float tall = std::floor(fShown[i] * (fCpu.Height() - 2) + 0.5f);
            if (tall >= 1) v->FillRect(BRect(left, fCpu.bottom - 1 - tall, right, fCpu.bottom - 1));
        }
    }

    // the dock's grid: about as many columns as rows
    static void Grid(int32& columns, int32& rows, int32& count) {
        count = std::max((int32)1, count_workspaces());
        columns = std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<float>(count)))));
        rows = std::max(1, static_cast<int>(std::ceil(static_cast<float>(count) / columns)));
    }

    float SwitcherWidth(float high) const {
        if (NativeSwitcher()) return std::floor(SystemWorkspacesBaseWidth() * high / 16.0f);
        int32 columns, rows, count;
        Grid(columns, rows, count);
        const float tile = std::max(10.0f, std::floor((high - 3 * (rows + 1)) / rows * 1.6f));
        return std::max(36.0f, columns * tile + 3 * (columns + 1));
    }

    int32 CellAt(BPoint where) const {
        for (size_t i = 0; i < fCells.size(); ++i)
            if (fCells[i].InsetByCopy(-1, -1).Contains(where)) return static_cast<int32>(i);
        return -1;
    }

    // The dock's workspace switcher: a dark capsule of tiles, the one shown in purple.
    void PaintSwitcher(BView* v) {
        v->SetHighColor(kDockCapsule);
        v->FillRoundRect(fSwitcher, 4, 4);
        int32 columns, rows, count;
        Grid(columns, rows, count);
        const float gap = rows > 2 ? 2.0f : 3.0f;
        const float wide = (fSwitcher.Width() + 1 - gap * (columns + 1)) / columns;
        const float high = (fSwitcher.Height() + 1 - gap * (rows + 1)) / rows;
        const int32 shown = current_workspace();
        for (int32 i = 0; i < count; ++i) {
            const float left = std::floor(fSwitcher.left + gap + (i % columns) * (wide + gap));
            const float top = std::floor(fSwitcher.top + gap + (i / columns) * (high + gap));
            const BRect cell(left, top, left + std::floor(wide) - 1, top + std::max(1.0f, std::floor(high)) - 1);
            fCells.push_back(cell);
            v->SetHighColor(i == shown ? kDockAccent : i == fOverCell ? kDockTileHover : kDockTile);
            v->FillRect(cell);
        }
    }

    std::vector<float> fLoad, fShown;          // every processor's load, and the height of its bar as it glides there
    std::vector<bigtime_t> fCoreActive;
    std::map<team_id, bigtime_t> fTimes;
    std::map<team_id, float> fLoads;
    std::vector<BRect> fCells;
    BRect fEyes, fCpu, fSwitcher;
    BRect fCpuPlace, fSwitcherPlace;       // where the system's go
    BView* fCpuView = nullptr;             // and they themselves (the taskbar's children, which delete them with it)
    BView* fSwitcherView = nullptr;
    bigtime_t fPatched = 0;
    BPoint fPointer;
    BMessenger fCpuMenu;                   // the CPU menu while it is open
    int32 fOverCell = -1, fShownWorkspace = -1;
    bool fTipped = false;
    bigtime_t fSampled = 0;
};

} // namespace qnx

#endif // HDESKTOP_SHELL_WIDGETS_H

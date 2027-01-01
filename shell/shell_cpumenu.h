// The menu of the CPU graph (a right click on it, or on the system tray's ProcessController): "Quit an application", the memory
// in use (live), the threads and the CPU use of each program (live; a program's threads can be given another priority or be
// killed), and "Power saving". Shared by hDesktop (its dock and its theme taskbars) and SnakeTracker's Deskbar.
//
// Needs of its host, declared before this file: ShellCpuMenuBegin(BMenu*, BPoint) (lets the look of its menus take it over;
// before the menu is shown at that point), ShellCpuMenuLevel(BMenu*) (a submenu is about to show) and ShellCpuMenuDone(void* engine) (the menu has closed; `engine` is what the host put in CpuMenuArgs).
#ifndef SHELL_CPUMENU_H
#define SHELL_CPUMENU_H

#include <Bitmap.h>
#include <Entry.h>
#include <Menu.h>
#include <MenuItem.h>
#include <NodeInfo.h>
#include <PopUpMenu.h>
#include <Alert.h>
#include <Autolock.h>
#include <Locker.h>
#include <Region.h>
#include <Window.h>
#include <OS.h>
#include <image.h>

#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include <cstring>
#include <cstdio>
#include <String.h>
#include <AppFileInfo.h>
#include <Mime.h>

// =========================================================================
// MEMORY USAGE ROWS, THE WAY PROCESSCONTROLLER'S MEMORY USAGE MENU HAS THEM
// =========================================================================
// One row for the system ("System resources & caches...": what is in use and what is cached, as a share of the physical
// memory) and one for every team: its icon and name, the memory it has written to and all the memory it has, and a bar
// of the two (written: dark blue, the rest: light blue, the share of the system's memory in use that nobody has: white).
static const rgb_color kMemKernelBlue = {20, 20, 231, 255};
static const rgb_color kMemLavender = {193, 122, 255, 255};

// A number of KiB the way Haiku's string_for_size() writes it: "923.98 MiB", "1.58 GiB".
static void FormatKiB(int64 kib, char* out, size_t size) {
    double value = static_cast<double>(kib) * 1024.0;
    static const char* const units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        unit++;
    }
    if (unit == 0) std::snprintf(out, size, "%d B", static_cast<int>(value));
    else std::snprintf(out, size, "%.2f %s", value, units[unit]);
}

// What ProcessController calls get_team_name_and_icon(): the name a row shows and its 16x16 icon (the caller owns it).
static void TeamNameAndIcon(const team_info& teamInfo, BString& name, BBitmap** icon) {
    char args[sizeof(teamInfo.args)];
    std::strncpy(args, teamInfo.args, sizeof(args));
    args[sizeof(args) - 1] = '\0';
    for (int len = static_cast<int>(std::strlen(args)) - 1; len >= 0 && args[len] == ' '; len--) args[len] = '\0';

    bool nameFromArgs = false;
    bool tryTrackerIcon = true;
    app_info info;
    if (be_roster->GetRunningAppInfo(teamInfo.team, &info) != B_OK) {
        nameFromArgs = true;
        if (teamInfo.team == B_SYSTEM_TEAM) {
            // the kernel: its name and icon are the kernel image's
            system_info systemInfo;
            get_system_info(&systemInfo);
            BPath kernelPath;
            find_directory(B_BEOS_SYSTEM_DIRECTORY, &kernelPath);
            kernelPath.Append(systemInfo.kernel_name);
            get_ref_for_path(kernelPath.Path(), &info.ref);
        } else {
            tryTrackerIcon = BPrivate::get_app_ref(teamInfo.team, &info.ref) == B_OK;
        }
    }
    name = nameFromArgs ? args : info.ref.name;

    *icon = nullptr;
    BBitmap* bitmap = new BBitmap(BRect(0, 0, 15, 15), B_RGBA32);
    if (!tryTrackerIcon || BNodeInfo::GetTrackerIcon(&info.ref, bitmap, B_MINI_ICON) != B_OK) {
        BMimeType genericApp(B_APP_MIME_TYPE);
        if (genericApp.GetIcon(bitmap, B_MINI_ICON) != B_OK) {
            delete bitmap;
            return;
        }
    }
    *icon = bitmap;
}

#ifdef HD_VITRUVIAN
// The same name without the icon, for the lists of teams. Here a team's own name is Linux's ("ksoftirqd/0",
// "kworker/0:1-events"), of which the part after the last slash says nothing.
static void TeamRowName(const team_info& teamInfo, char* name, size_t size) {
    app_info info;
    if (be_roster->GetRunningAppInfo(teamInfo.team, &info) == B_OK) {
        strlcpy(name, info.ref.name, size);
        return;
    }
    strlcpy(name, teamInfo.args, size);
    for (size_t len = std::strlen(name); len > 0 && name[len - 1] == ' '; len--) name[len - 1] = '\0';
}
#endif

#ifdef HD_VITRUVIAN
// Linux's own threads of the kernel ("[kworker/R-rcu_gp]", "[migration/0]"): about two hundred of them, which never run a program and
// would fill the lists before the first real program.
static bool IsKernelThreadTeam(const team_info& teamInfo) {
    if (teamInfo.args[0] != '[') return false;
    // (asked of the roster once for each: there are hundreds, and the menus look again several times a second)
    static std::map<team_id, std::string> known;
    static BLocker lock;
    BAutolock locked(lock);
    auto found = known.find(teamInfo.team);
    if (found != known.end() && found->second == teamInfo.args) return true;
    app_info info;
    if (be_roster->GetRunningAppInfo(teamInfo.team, &info) == B_OK) return false;
    known[teamInfo.team] = teamInfo.args;
    return true;
}

// A Linux program has no areas to read: what it holds in memory is in /proc (statm: pages of all, in RAM, shared).
static bool LinuxTeamMemory(team_id team, int64* all, int64* written) {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/statm", static_cast<int>(team));
    FILE* file = std::fopen(path, "r");
    if (file == nullptr) return false;
    long size = 0, resident = 0, shared = 0;
    const int count = std::fscanf(file, "%ld %ld %ld", &size, &resident, &shared);
    std::fclose(file);
    if (count < 3) return false;
    *all = static_cast<int64>(resident) * B_PAGE_SIZE;
    *written = static_cast<int64>(resident > shared ? resident - shared : 0) * B_PAGE_SIZE;
    return true;
}
#endif

struct CpuMenuArgs {
    void* engine;       // (the host's: handed back to ShellCpuMenuDone)
    int32 winX;
    int32 winY;
    int32 mouseX;
    int32 mouseY;
    float currentDockH;
};

// The live menus (memory, threads) change their numbers while they are open. On a composited desktop (RenkuOS) a see-through
// menu must not be drawn again by invalidating it: app_server clears what is invalidated and the compositor can put that on
// the screen before the program has drawn it, so the menu flashes. So only the rows that changed are drawn, straight into the
// menu and each in a layer: background and content reach the window in one piece. Without a compositor, as before.
// Not in a layer on V\OS: in a list scrolled far down, its app_server then left the bars of every row out of the picture
// (the numbers stayed) until they were drawn again.
static void RedrawMenuRow(BMenu* menu, const BRect& frame, const std::function<void()>& drawItem) {
    if (menu->Window() == nullptr || menu->Window()->IsHidden()) return;   // not open yet: it is drawn as it opens
    BRect row(menu->Bounds().left, frame.top, menu->Bounds().right, frame.bottom);
    if (!gCompositor) {
        menu->Invalidate(row);
        return;
    }
    BRegion clip(row);
    // the menu's corners stay as they are: their part transparent pixels would add up when painted over themselves
    const BRect all = menu->Bounds();
    const float side = floorf(frame.Height() / 2.0f) + 1.0f;
    clip.Exclude(BRect(all.left, all.top, all.left + side, all.top + side));
    clip.Exclude(BRect(all.right - side, all.top, all.right, all.top + side));
    clip.Exclude(BRect(all.left, all.bottom - side, all.left + side, all.bottom));
    clip.Exclude(BRect(all.right - side, all.bottom - side, all.right, all.bottom));
    menu->PushState();
    menu->ConstrainClippingRegion(&clip);
#ifndef HD_VITRUVIAN
    menu->BeginLayer(255);
#endif
    BRect background = all;
    be_control_look->DrawMenuBackground(menu, background, row, ui_color(B_MENU_BACKGROUND_COLOR));
    drawItem();
#ifndef HD_VITRUVIAN
    menu->EndLayer();
#endif
    menu->PopState();
}

// true when a menu taller than the screen has moved since the last look. Looking at every program takes a while and holds the
// menu's window, and scrolling waits for that: so a list that is moving is left as it is until it stops.
static bool Scrolled(BMenu* menu, float& last) {
    const float top = menu->Bounds().top;
    const bool moved = top != last;
    last = top;
    return moved;
}

// A menu's first Draw() after its items changed only lays it out and asks to be drawn again, leaving what was cleared for this
// update empty on the screen. Called with an empty area first, that pass is out of the way and the menu is drawn at once.
#define HD_DRAW_MENU_AT_ONCE \
    virtual void Draw(BRect updateRect) override { \
        BMenu::Draw(BRect(0, 0, -1, -1)); \
        BMenu::Draw(updateRect); \
    }

// The parts the system row and the team rows share: the icon, the label, the numbers and the frame of the bar.
class BMemoryRowItem : public BMenuItem {
public:
    BMemoryRowItem(const char* label, BBitmap* icon) : BMenuItem(label, nullptr), fIcon(icon) {}
    virtual ~BMemoryRowItem() override { delete fIcon; }
    void Redraw() { if (Menu() != nullptr) RedrawMenuRow(Menu(), Frame(), [this]() { Draw(); }); }

protected:
    static const int kBarWidth = 100;

    // What a row shows of its numbers: the two texts and where the bar's two pieces end, to the pixel. A row is drawn again
    // only when this differs: the memory in use changes all the time, and drawing every row for it flickers up the whole list.
    static std::string Shown(int64 firstKiB, int64 secondKiB, int64 ofKiB) {
        char first[32], second[32], all[96];
        FormatKiB(firstKiB, first, sizeof(first));
        FormatKiB(secondKiB, second, sizeof(second));
        const double pixels = ofKiB > 0 ? static_cast<double>(kBarWidth - 2) / ofKiB : 0.0;
        std::snprintf(all, sizeof(all), "%s|%s|%ld|%ld", first, second, std::lround(firstKiB * pixels),
            std::lround(secondKiB * pixels));
        return all;
    }

    // Room for two numbers like "95.37 MiB" and a gap (ProcessController's gMemoryTextWidth)
    static float NumbersWidth(BMenu* menu) {
        char widest[32];
        FormatKiB(97656, widest, sizeof(widest));
        return 2.0f * menu->StringWidth(widest) + 32.0f;
    }

    virtual void GetContentSize(float* width, float* height) override {
        BMenuItem::GetContentSize(width, height);
        if (*height < 16.0f) *height = 16.0f;
        BFont font;
        Menu()->GetFont(&font);
        *width += ceilf(be_control_look->DefaultLabelSpacing() * 3.3f) + 20.0f + kBarWidth + font.Size() + NumbersWidth(Menu());
    }

    BRect BarRect(const BRect& frame, const BFont& font) const {
        font_height metrics;
        font.GetHeight(&metrics);
        const float barHeight = metrics.ascent;
        return BRect(frame.right - font.Size() - kBarWidth, frame.top + (frame.Height() - barHeight) / 2.0f,
            frame.right - font.Size(), frame.top + (frame.Height() + barHeight) / 2.0f);
    }

    rgb_color Lit(const rgb_color& color) const {
        return IsSelected() ? tint_color(color, B_HIGHLIGHT_BACKGROUND_TINT) : color;
    }

    // The bar's frame, and the inside of it ready to be filled (returned)
    BRect DrawBarFrame(BMenu* menu, const BRect& bar) const {
        menu->SetHighColor(Lit(tint_color(ui_color(B_PANEL_BACKGROUND_COLOR), B_HIGHLIGHT_BACKGROUND_TINT)));
        menu->StrokeRect(bar);
        BRect inside = bar;
        inside.InsetBy(1, 1);
        return inside;
    }

    // Three pieces across the bar: up to `first` in the first color, up to `second` in the second, the rest white.
    void FillBar(BMenu* menu, const BRect& inside, double first, double second, const rgb_color& firstColor,
        const rgb_color& secondColor) const {
        double mid1 = std::min<double>(inside.right, inside.left + (inside.right - inside.left) * first);
        double mid2 = std::min<double>(inside.right, inside.left + (inside.right - inside.left) * second);
        BRect part = inside;
        part.right = static_cast<float>(mid1);
        if (part.left < part.right) {
            menu->SetHighColor(Lit(firstColor));
            menu->FillRect(part);
        }
        part.left = static_cast<float>(mid1);
        part.right = static_cast<float>(mid2);
        if (part.left < part.right) {
            menu->SetHighColor(Lit(secondColor));
            menu->FillRect(part);
        }
        part.left = static_cast<float>(mid2);
        part.right = inside.right;
        if (part.left < part.right) {
            menu->SetHighColor(Lit(rgb_color{255, 255, 255, 255}));
            menu->FillRect(part);
        }
    }

    // The two numbers left of the bar: the first in the middle of their room, the second against the bar.
    void DrawNumbers(BMenu* menu, const BRect& bar, const BFont& font, int64 firstKiB, int64 secondKiB) const {
        menu->SetHighColor(IsSelected() ? ui_color(B_MENU_SELECTED_ITEM_TEXT_COLOR) : ui_color(B_MENU_ITEM_TEXT_COLOR));
        char text[32];
        const float margin = font.Size();
        const float edge = bar.left + 1.0f;
        FormatKiB(firstKiB, text, sizeof(text));
        menu->DrawString(text, BPoint(edge - margin - NumbersWidth(menu) / 2.0f - menu->StringWidth(text), bar.bottom));
        FormatKiB(secondKiB, text, sizeof(text));
        menu->DrawString(text, BPoint(edge - margin - menu->StringWidth(text), bar.bottom));
    }

    virtual void DrawBar(BMenu* menu, const BRect& bar, const BFont& font) = 0;

    virtual void DrawContent() override {
        BMenu* menu = Menu();
        if (menu == nullptr) return;
        BFont font;
        menu->GetFont(&font);
        BRect frame = Frame();
        BPoint where = ContentLocation();
        if (fIcon != nullptr) {
            menu->SetDrawingMode(B_OP_ALPHA);
            menu->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            menu->DrawBitmapAsync(fIcon, BPoint(where.x, frame.top + (frame.Height() - 15.0f) / 2.0f));
            menu->SetDrawingMode(B_OP_COPY);
        }
        DrawBar(menu, BarRect(frame, font), font);
        where.x += ceilf(be_control_look->DefaultLabelSpacing() * 3.3f);
        menu->SetHighColor(IsSelected() ? ui_color(B_MENU_SELECTED_ITEM_TEXT_COLOR) : ui_color(B_MENU_ITEM_TEXT_COLOR));
        menu->MovePenTo(where);
        BMenuItem::DrawContent();
    }

    BBitmap* fIcon;
};


// "System resources & caches...": in use (the number in the middle) and cached (against the bar), the bar the share of the
// physical memory that is cached (dark blue), in use besides that (lavender), and free (white).
class BSystemMemoryRowItem : public BMemoryRowItem {
public:
    BSystemMemoryRowItem() : BMemoryRowItem("System resources & caches...", nullptr) {
        Update();
    }

    // true when what is drawn changed
    bool Update() {
        system_info info;
        if (get_system_info(&info) != B_OK) return false;
        int64 physical = static_cast<int64>(info.max_pages) * B_PAGE_SIZE / 1024;
        int64 committed = static_cast<int64>(info.used_pages) * B_PAGE_SIZE / 1024;
        int64 cached = static_cast<int64>(info.cached_pages) * B_PAGE_SIZE / 1024;
        bool changed = Shown(committed, cached, physical) != Shown(fCommitted, fCached, fPhysical);
        fPhysical = physical;
        fCommitted = committed;
        fCached = cached;
        return changed;
    }

protected:
    virtual void DrawBar(BMenu* menu, const BRect& bar, const BFont& font) override {
        BRect inside = DrawBarFrame(menu, bar);
        if (fPhysical > 0) {
            FillBar(menu, inside, static_cast<double>(fCached) / fPhysical, static_cast<double>(fCommitted) / fPhysical,
                kMemKernelBlue, kMemLavender);
        }
        DrawNumbers(menu, bar, font, fCommitted, fCached);
    }

private:
    int64 fPhysical = 0, fCommitted = 0, fCached = 0;
};


// One team: what it has written to (RAM in writable areas) and all the RAM it has, drawn against the memory in use.
class BTeamMemoryRowItem : public BMemoryRowItem {
public:
    BTeamMemoryRowItem(const char* label, team_id team, BBitmap* icon)
        : BMemoryRowItem(label, icon), fTeam(team), fIsAppServer(std::strcmp(label, "app_server") == 0) {}

    team_id Team() const { return fTeam; }

    // Looks at the team's areas again. false when the team is gone; `changed` tells whether what is drawn changed.
    bool Update(int64 committedKiB, bool* changed) {
        area_info area;
        ssize_t cookie = 0;
        int64 all = 0, written = 0;
        bool exists = false;
        while (get_next_area_info(fTeam, &cookie, &area) == B_OK) {
            exists = true;
            all += area.ram_size;
            if (fIsAppServer && std::strncmp(area.name, "a:", 2) == 0) continue;   // the clients' bitmaps
            uint32 protection = area.protection;
            if (fTeam == B_SYSTEM_TEAM && (protection & B_KERNEL_WRITE_AREA) != 0) protection |= B_WRITE_AREA;
            if ((protection & B_WRITE_AREA) != 0) written += area.ram_size;
        }
#ifdef HD_VITRUVIAN
        if (!exists && fTeam != B_SYSTEM_TEAM && LinuxTeamMemory(fTeam, &all, &written)) exists = true;
#endif
        if (fTeam == B_SYSTEM_TEAM) {
            system_info info;
            if (get_system_info(&info) == B_OK) written -= static_cast<int64>(info.block_cache_pages) * B_PAGE_SIZE;
        } else if (!exists) {
            team_info teamInfo;
            if (get_team_info(fTeam, &teamInfo) != B_OK) return false;
        }
        *changed = Shown(written / 1024, all / 1024, committedKiB) != Shown(fWritten, fAll, fCommitted);
        fWritten = written / 1024;
        fAll = all / 1024;
        fCommitted = committedKiB;
        return true;
    }

protected:
    virtual void DrawBar(BMenu* menu, const BRect& bar, const BFont& font) override {
        BRect inside = DrawBarFrame(menu, bar);
        if (fCommitted > 0) {
            FillBar(menu, inside, static_cast<double>(fWritten) / fCommitted, static_cast<double>(fAll) / fCommitted,
                kMemKernelBlue, tint_color(kMemKernelBlue, B_LIGHTEN_2_TINT));
        }
        DrawNumbers(menu, bar, font, fWritten, fAll);
    }

private:
    team_id fTeam;
    bool fIsAppServer;
    int64 fWritten = 0, fAll = 0, fCommitted = 0;
};


// =========================================================================
// CUSTOM RENDERING LAYER: LIVE COLORED CPU PERFORMANCE GRAPH BAR + ICONS
// =========================================================================
class BCpuBarMenuItem : public BMenuItem {
public:
    BCpuBarMenuItem(const char* label, BMessage* message, double cpuPercent, BBitmap* icon = nullptr)
        : BMenuItem(label, message), fCpuPercent(cpuPercent), fIcon(icon), fText(label) {}

    // Cascading row (a team whose threads open in a submenu); the label is the submenu's name.
    BCpuBarMenuItem(BMenu* submenu, double cpuPercent, BBitmap* icon = nullptr)
        : BMenuItem(submenu), fCpuPercent(cpuPercent), fIcon(icon), fText(submenu->Name()) {}

    virtual ~BCpuBarMenuItem() override {
        delete fIcon; // Safely release bitmap memory when item is removed
    }

    // true when what is drawn changed. (The text is not set as the item's label: SetLabel() lays out and invalidates the whole menu.)
    bool UpdateMetrics(double newPercent, const char* newText) {
        const bool changed = fText != newText || std::lround(newPercent * 10.0) != std::lround(fCpuPercent * 10.0);
        fCpuPercent = newPercent;
        fText = newText;
        return changed;
    }

    void Redraw() { if (Menu() != nullptr) RedrawMenuRow(Menu(), Frame(), [this]() { Draw(); }); }

protected:
    virtual void GetContentSize(float* width, float* height) override {
        BMenuItem::GetContentSize(width, height);
        *width = 340.0f; // Expand width parameter slightly to house the icon space cleanly
        *height = 18.0f;
    }

    virtual void DrawContent() override {
        BMenu* menu = Menu();
        if (!menu) return;

        BRect bounds = Frame();
        float itemHeight = bounds.Height();

        font_height fh;
        menu->GetFontHeight(&fh);
        float fontBaseline = bounds.top + (itemHeight - (fh.ascent + fh.descent)) / 2.0f + fh.ascent;

        // 1. Define our absolute, left-aligned column grid positions (offset to accommodate the icon)
        float iconColumnLeft = bounds.left + 5.0f;
        float nameColumnLeft = bounds.left + 25.0f;   // Shifted right by 20 pixels for clear layout padding
        float textColumnLeft = bounds.left + 200.0f;
        float barColumnLeft = bounds.left + 250.0f;
        float barWidth = 80.0f;

        // 2. Draw the application icon graphic if it was successfully resolved
        if (fIcon) {
            float graphicTop = bounds.top + (itemHeight - 16.0f) / 2.0f;
            menu->SetDrawingMode(B_OP_ALPHA);
            menu->DrawBitmapAsync(fIcon, BPoint(iconColumnLeft, graphicTop));
            menu->SetDrawingMode(B_OP_COPY);
        }

        // 3. Render the Process Name string (clipped before the percentage column)
        BString name(fText);
        menu->TruncateString(&name, B_TRUNCATE_END, textColumnLeft - nameColumnLeft - 8.0f);
        menu->MovePenTo(nameColumnLeft, fontBaseline);
        menu->DrawString(name.String());

        // 4. Format and render the numeric percentage string
        char pctStr[16];
        std::snprintf(pctStr, sizeof(pctStr), "%3.1f%%", fCpuPercent);
        menu->MovePenTo(textColumnLeft, fontBaseline);
        menu->DrawString(pctStr);

        // 5. Render the graphical performance loading bar container
        float barHeight = 10.0f;
        float barTop = bounds.top + (itemHeight - barHeight) / 2.0f;
        BRect barTrack(barColumnLeft, barTop, barColumnLeft + barWidth, barTop + barHeight);

        double clampedPercent = (fCpuPercent < 0.0) ? 0.0 : (fCpuPercent > 100.0) ? 100.0 : fCpuPercent;
        BRect fillCap(barColumnLeft, barTop, barColumnLeft + (barWidth * (clampedPercent / 100.0)), barTop + barHeight);

        menu->SetHighColor(45, 45, 45);
        menu->FillRect(barTrack);

        if (fCpuPercent > 75.0) {
            menu->SetHighColor(50, 205, 50);    // Neon Green
        } else if (fCpuPercent > 35.0) {
            menu->SetHighColor(255, 140, 0);   // Dark Orange
        } else {
            menu->SetHighColor(50, 205, 50);    // Neon Green
        }

        if (fillCap.Width() > 0) {
            menu->FillRect(fillCap);
        }

        menu->SetHighColor(90, 90, 90);
        menu->StrokeRect(barTrack);

        menu->SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));
    }

private:
    double fCpuPercent;
    BBitmap* fIcon;
    BString fText;
};



// =========================================================================
// LIVE-PULSING SUBSYSTEM: THE MEMORY USAGE MENU (ProcessController's: the system, then every team)
// =========================================================================
class BLiveMemoryMenu : public BMenu {
public:
    // Own SetFont, so the vtable asks for nothing of BMenu's: a newer BMenu names its own SetFont, which an older libbe (RenkuOS) does not have.
    void SetFont(const BFont* font, uint32 mask = B_FONT_ALL) override { BView::SetFont(font, mask); }
    BLiveMemoryMenu(const char* title) : BMenu(title) {
        SetFlags(Flags() | B_PULSE_NEEDED);
        BView::SetFont(be_plain_font);   // (BView's: a newer BMenu names its own SetFont, which an older libbe does not have)
        // filled before it is first shown, so that the window is the right size from the start
        AddItem(new BSystemMemoryRowItem());
        Refresh(false);
    }

    virtual void AttachedToWindow() override {
        BMenu::AttachedToWindow();
        Window()->SetPulseRate(1000000);   // the numbers move once a second
        Refresh(false);   // (the menu is drawn as it opens)
        ShellCpuMenuLevel(this);
    }

    virtual void Pulse() override {
        BMenu::Pulse();
        if (!Scrolled(this, fScrollTop)) Refresh(true);
    }

    HD_DRAW_MENU_AT_ONCE

private:
    float fScrollTop = 0.0f;

    void Refresh(bool attached) {
        system_info info;
        if (get_system_info(&info) != B_OK) return;
        const int64 committedKiB = static_cast<int64>(info.used_pages) * B_PAGE_SIZE / 1024;

        BSystemMemoryRowItem* system = dynamic_cast<BSystemMemoryRowItem*>(ItemAt(0));
        if (system != nullptr && system->Update() && attached) system->Redraw();

        // teams that are gone, and the numbers of those that are not
        for (int32 i = CountItems() - 1; i >= 1; i--) {
            BTeamMemoryRowItem* row = dynamic_cast<BTeamMemoryRowItem*>(ItemAt(i));
            if (row == nullptr) continue;
            bool changed = false;
            if (!row->Update(committedKiB, &changed)) {
                RemoveItem(row);
                delete row;
            } else if (changed && attached) {
                row->Redraw();
            }
        }

        // teams that are new
        team_info teamInfo;
        int32 cookie = 0;
        while (get_next_team_info(&cookie, &teamInfo) == B_OK) {
#ifdef HD_VITRUVIAN
            if (IsKernelThreadTeam(teamInfo)) continue;
#endif
            bool known = false;
            for (int32 i = 1; i < CountItems() && !known; i++) {
                BTeamMemoryRowItem* row = dynamic_cast<BTeamMemoryRowItem*>(ItemAt(i));
                known = row != nullptr && row->Team() == teamInfo.team;
            }
            if (known) continue;
            BString name;
            BBitmap* icon = nullptr;
            TeamNameAndIcon(teamInfo, name, &icon);
            BTeamMemoryRowItem* row = new BTeamMemoryRowItem(name.String(), teamInfo.team, icon);
            bool changed = false;
            if (row->Update(committedKiB, &changed)) AddItem(row);
            else delete row;
        }
    }
};


// =========================================================================
// THREAD PRIORITY SUBMENU (ProcessController's PriorityMenu)
// One thread's priority levels, current one checked (a non-standard value
// shows as "Custom priority [N]" in its sorted place). Picking a level sends
// 'tpri' (thread id + priority); the CPU menu runner calls
// set_thread_priority() -- no confirmation, same as ProcessController.
// =========================================================================
class BThreadPriorityMenu : public BMenu {
public:
    // Own SetFont, so the vtable asks for nothing of BMenu's: a newer BMenu names its own SetFont, which an older libbe (RenkuOS) does not have.
    void SetFont(const BFont* font, uint32 mask = B_FONT_ALL) override { BView::SetFont(font, mask); }
    BThreadPriorityMenu(const char* label, thread_id thread)
        : BMenu(label), fThread(thread) {
        _Build(); // sized correctly before its first open
    }

    void SetThread(thread_id thread) {
        if (thread == fThread) return;
        fThread = thread;
        _Build();
    }

    virtual void AttachedToWindow() override {
        _Build(); // the priority may have changed since the menu was built
        BMenu::AttachedToWindow();
        ShellCpuMenuLevel(this);
    }

private:
    void _Build() {
        static const struct { const char* name; int32 priority; } kLevels[] = {
            {"Idle priority", B_IDLE_PRIORITY},
            {"Lowest active priority", B_LOWEST_ACTIVE_PRIORITY},
            {"Low priority", B_LOW_PRIORITY},
            {"Normal priority", B_NORMAL_PRIORITY},
            {"Display priority", B_DISPLAY_PRIORITY},
            {"Urgent display priority", B_URGENT_DISPLAY_PRIORITY},
            {"Real-time display priority", B_REAL_TIME_DISPLAY_PRIORITY},
            {"Urgent priority", B_URGENT_PRIORITY},
            {"Real-time priority", B_REAL_TIME_PRIORITY},
        };
        RemoveItems(0, CountItems(), true);

        int32 current = -1;
        thread_info info;
        if (get_thread_info(fThread, &info) == B_OK) current = info.priority;

        bool customAdded = false;
        for (const auto& level : kLevels) {
            if (!customAdded && current >= 0 && current < level.priority) {
                // Not one of the named levels: show it where it sorts
                bool named = false;
                for (const auto& l : kLevels) named = named || l.priority == current;
                if (!named) {
                    char label[48];
                    std::snprintf(label, sizeof(label), "Custom priority [%d]", static_cast<int>(current));
                    _AddLevel(label, current, true);
                }
                customAdded = true;
            }
            char label[64];
            std::snprintf(label, sizeof(label), "%s [%d]", level.name, static_cast<int>(level.priority));
            _AddLevel(label, level.priority, level.priority == current);
        }
        if (!customAdded && current > B_REAL_TIME_PRIORITY) {
            char label[48];
            std::snprintf(label, sizeof(label), "Custom priority [%d]", static_cast<int>(current));
            _AddLevel(label, current, true);
        }
        if (current < 0) {
            // The thread is gone: nothing left to change
            for (int32 i = 0; i < CountItems(); i++) ItemAt(i)->SetEnabled(false);
        }
    }

    void _AddLevel(const char* label, int32 priority, bool marked) {
        BMessage* msg = new BMessage('tpri');
        msg->AddInt32("thread", fThread);
        msg->AddInt32("priority", priority);
        BMenuItem* item = new BMenuItem(label, msg);
        item->SetMarked(marked);
        AddItem(item);
    }

    thread_id fThread;
};

// =========================================================================
// LIVE-PULSING SUBSYSTEM: ONE TEAM'S THREADS (PROCESSCONTROLLER-STYLE CASCADE)
// Row 0 force-kills the whole team ('kthr'); every thread row below the
// separator opens that thread's priority submenu (BThreadPriorityMenu).
// Single threads can't be killed from here: that almost always leaves the
// app hung or crashed, and ProcessController doesn't offer it either.
// =========================================================================
class BTeamThreadsMenu : public BMenu {
public:
    // Own SetFont, so the vtable asks for nothing of BMenu's: a newer BMenu names its own SetFont, which an older libbe (RenkuOS) does not have.
    void SetFont(const BFont* font, uint32 mask = B_FONT_ALL) override { BView::SetFont(font, mask); }
    BTeamThreadsMenu(team_id team, const char* name)
        : BMenu(name), fTeam(-1), fLastUpdateTime(0) {
        SetFlags(Flags() | B_PULSE_NEEDED);

        system_info sysInfo;
        fCpuCount = (get_system_info(&sysInfo) == B_OK) ? sysInfo.cpu_count : 1;
        if (fCpuCount < 1) fCpuCount = 1;

        SetTeam(team, name);
    }

    // Point this submenu at another team (the parent list reuses rows by index).
    void SetTeam(team_id team, const char* name) {
        if (team == fTeam) return;
        fTeam = team;

        RemoveItems(0, CountItems(), true);
        fThreadHistory.clear();

        BMessage* killTeamMsg = new BMessage('kthr');
        killTeamMsg->AddInt32("target_thread", team);
        killTeamMsg->AddString("target_name", name);

        char killLabel[160];
        std::snprintf(killLabel, sizeof(killLabel), "Force Kill \xE2\x80\x9C%s\xE2\x80\x9D\xE2\x80\xA6", name);
        AddItem(new BMenuItem(killLabel, killTeamMsg));
        AddSeparatorItem();

        // Populate right away so the menu window is sized correctly when it opens
        fLastUpdateTime = system_time();
        _RefreshThreads();
    }

    virtual void AttachedToWindow() override {
        BMenu::AttachedToWindow();
        Window()->SetPulseRate(500000); // Pulse every half second
        ShellCpuMenuLevel(this);
    }

    virtual void Pulse() override {
        BMenu::Pulse();
        // Rows are reused by index: hold still while a priority submenu is
        // open, or it could end up pointing at another thread.
        for (int32 i = 0; i < CountItems(); i++) {
            BMenu* sub = ItemAt(i)->Submenu();
            if (sub != nullptr && sub->Window() != nullptr) return;
        }
        _RefreshThreads();
    }

    HD_DRAW_MENU_AT_ONCE

private:
    enum { kFirstThreadRow = 2, kMaxThreadRows = 60 };

    void _RefreshThreads() {
        bigtime_t currentTime = system_time();
        bigtime_t totalTimeDelta = (currentTime - fLastUpdateTime) * fCpuCount;
        fLastUpdateTime = currentTime;

        std::map<thread_id, bigtime_t> nextHistory;
        int32 index = kFirstThreadRow;

        // Threads stay in the kernel's (creation) order so rows don't jump under the cursor
        thread_info thInfo;
        int32 thCookie = 0;
        while (get_next_thread_info(fTeam, &thCookie, &thInfo) == B_OK) {
            bigtime_t threadTime = thInfo.user_time + thInfo.kernel_time;

            double cpu = 0.0;
            auto history = fThreadHistory.find(thInfo.thread);
            if (history != fThreadHistory.end() && totalTimeDelta > 0 && threadTime >= history->second) {
                cpu = (static_cast<double>(threadTime - history->second) /
                       static_cast<double>(totalTimeDelta)) * 100.0;
            }
            nextHistory[thInfo.thread] = threadTime;

            if (index >= kFirstThreadRow + kMaxThreadRows) continue; // still sample, just don't list

            char rowText[B_OS_NAME_LENGTH + 24];
            std::snprintf(rowText, sizeof(rowText), "%s (%d)", thInfo.name, static_cast<int>(thInfo.thread));

            BCpuBarMenuItem* item = dynamic_cast<BCpuBarMenuItem*>(ItemAt(index));
            if (item) {
                if (item->UpdateMetrics(cpu, rowText)) item->Redraw();
                BThreadPriorityMenu* priorities = dynamic_cast<BThreadPriorityMenu*>(item->Submenu());
                if (priorities) priorities->SetThread(thInfo.thread);
            } else {
                // Drop a stale "no threads" placeholder before appending real rows
                if (ItemAt(index) != nullptr) delete RemoveItem(index);

                AddItem(new BCpuBarMenuItem(new BThreadPriorityMenu(rowText, thInfo.thread), cpu), index);
            }
            index++;
        }
        fThreadHistory.swap(nextHistory);

        if (index == kFirstThreadRow) {
            // The team has exited (or can't be read): leave a single disabled note
            if (ItemAt(index) == nullptr) {
                BMenuItem* none = new BMenuItem("No threads (team has exited)", nullptr);
                none->SetEnabled(false);
                AddItem(none, index);
            }
            index++;
        }

        // Trim rows for threads that have exited
        while (CountItems() > index) {
            delete RemoveItem(index);
        }
    }

    team_id fTeam;
    int32 fCpuCount;
    bigtime_t fLastUpdateTime;
    std::map<thread_id, bigtime_t> fThreadHistory;
};


class BRealtimeCpuMenu : public BMenu {
public:
    // Own SetFont, so the vtable asks for nothing of BMenu's: a newer BMenu names its own SetFont, which an older libbe (RenkuOS) does not have.
    void SetFont(const BFont* font, uint32 mask = B_FONT_ALL) override { BView::SetFont(font, mask); }
    BRealtimeCpuMenu(const char* title) : BMenu(title) {
        SetFlags(Flags() | B_PULSE_NEEDED);

        system_info sysInfo;
        fCpuCount = (get_system_info(&sysInfo) == B_OK) ? sysInfo.cpu_count : 1;
        if (fCpuCount < 1) fCpuCount = 1;

        // Initialize our rolling tracking anchor time
        fLastUpdateTime = system_time();

        // =========================================================================
        // CRITICAL FIRST SWIPE FIX: POPULATE ALL TEAMS IMMEDIATELY ON CREATION!
        // This ensures the Haiku Window Layout Server sizes the menu correctly at launch.
        // =========================================================================
        team_info tInfo;
        int32 teamCookie = 0;
        int32 index = 0;

        while (get_next_team_info(&teamCookie, &tInfo) == B_OK) {
            if (tInfo.team <= 0 || std::strlen(tInfo.name) == 0) continue;
#ifdef HD_VITRUVIAN
            if (IsKernelThreadTeam(tInfo)) continue;
#endif

#ifdef HD_VITRUVIAN
            char cleanName[128];
            TeamRowName(tInfo, cleanName, sizeof(cleanName));
#else
            char cleanName[B_OS_NAME_LENGTH];
            const char* lastSlash = std::strrchr(tInfo.name, '/');
            std::strncpy(cleanName, lastSlash ? lastSlash + 1 : tInfo.name, sizeof(cleanName));
#endif

            // Extract the tracker icon asset for the layout size framework on launch
            BBitmap* processIcon = nullptr;
            image_info imgInfo;
            int32 imgCookie = 0;
            if (get_next_image_info(tInfo.team, &imgCookie, &imgInfo) == B_OK) {
                BEntry appEntry(imgInfo.name);
                if (appEntry.Exists()) {
                    entry_ref ref;
                    if (appEntry.GetRef(&ref) == B_OK) {
                        BRect iconBounds(0, 0, 15, 15);
                        BBitmap* tempIcon = new BBitmap(iconBounds, B_RGBA32);
                        if (BNodeInfo::GetTrackerIcon(&ref, tempIcon, B_MINI_ICON) == B_OK) {
                            processIcon = tempIcon;
                        } else {
                            delete tempIcon;
                        }
                    }
                }
            }

            thread_info thInfo;
            int32 thCookie = 0;
            bigtime_t currentTeamTotalTime = 0;
            while (get_next_thread_info(tInfo.team, &thCookie, &thInfo) == B_OK) {
                currentTeamTotalTime += thInfo.user_time + thInfo.kernel_time;
            }

            fProcessHistoryMap[tInfo.team].mainThreadId = 0;
            fProcessHistoryMap[tInfo.team].lastTimeSample = currentTeamTotalTime;

            // Each team row cascades into its live thread list (Force Kill sits at the top of it).
            // Pass the icon to initialize item sizes perfectly on swipe one
            AddItem(new BCpuBarMenuItem(new BTeamThreadsMenu(tInfo.team, cleanName), 0.0, processIcon));

            index++;
#ifndef HD_VITRUVIAN   // (the kernel's threads are left out: the programs fit)
            if (index >= 45) break;
#endif
        }

    }


    virtual void AttachedToWindow() override {
        BMenu::AttachedToWindow();
        Window()->SetPulseRate(1000000); // once a second, as ProcessController: a look at every program is not free
        ShellCpuMenuLevel(this);
    }

    virtual void Pulse() override;
    HD_DRAW_MENU_AT_ONCE

private:
    int32 fCpuCount;
    bigtime_t fLastUpdateTime;
    float fScrollTop = 0.0f;

    // Persistent cache structure to measure metrics across separate pulses
    struct CachedProcessState {
        thread_id mainThreadId;
        bigtime_t lastTimeSample;
    };
    std::map<team_id, CachedProcessState> fProcessHistoryMap;
#ifdef HD_VITRUVIAN
    std::map<team_id, std::string> fTeamNames;
#endif
};


void BRealtimeCpuMenu::Pulse() {
    BMenu::Pulse();
    if (Scrolled(this, fScrollTop)) return;

    // Compute global time differences since the absolute last frame slice
    bigtime_t currentTime = system_time();
    bigtime_t totalTimeDelta = (currentTime - fLastUpdateTime) * fCpuCount;
    fLastUpdateTime = currentTime; // Roll anchor forward

    // Local snapshot buffer for this specific layout pass
    struct DisplayElement {
        team_id teamId;
        double calculatedCpu;
        char name[128];
    };
    std::vector<DisplayElement> currentPassList;

    team_info tInfo;
    int32 teamCookie = 0;

    // 2. Iterate across the flat system team table directly to capture ALL running apps
    while (get_next_team_info(&teamCookie, &tInfo) == B_OK) {
        if (tInfo.team <= 0 || std::strlen(tInfo.name) == 0) continue;
#ifdef HD_VITRUVIAN
        if (IsKernelThreadTeam(tInfo)) continue;
#endif

        DisplayElement element;
        element.teamId = tInfo.team;
        element.calculatedCpu = 0.0; // Default fallback for newly discovered processes

#ifdef HD_VITRUVIAN
        // (asked once for each team: it is a question to the roster)
        std::string& known = fTeamNames[tInfo.team];
        if (known.empty()) {
            TeamRowName(tInfo, element.name, sizeof(element.name));
            known = element.name;
        }
        strlcpy(element.name, known.c_str(), sizeof(element.name));
#else
        const char* lastSlash = std::strrchr(tInfo.name, '/');
        std::strncpy(element.name, lastSlash ? lastSlash + 1 : tInfo.name, sizeof(element.name));
#endif

        // Loop through ALL threads belonging to this team and sum their runtimes
        thread_info thInfo;
        int32 thCookie = 0;
        bigtime_t currentTeamTotalTime = 0;

        while (get_next_thread_info(tInfo.team, &thCookie, &thInfo) == B_OK) {
            currentTeamTotalTime += thInfo.user_time + thInfo.kernel_time;
        }

        // Compute performance deltas against team histories
        if (fProcessHistoryMap.find(tInfo.team) != fProcessHistoryMap.end()) {
            bigtime_t oldTimeSample = fProcessHistoryMap[tInfo.team].lastTimeSample;
            if (totalTimeDelta > 0 && currentTeamTotalTime >= oldTimeSample) {
                element.calculatedCpu = (static_cast<double>(currentTeamTotalTime - oldTimeSample) /
                                         static_cast<double>(totalTimeDelta)) * 100.0;
            }
        }

        // Cache this team's total aggregated time for the next pulse calculation
        fProcessHistoryMap[tInfo.team].mainThreadId = 0;
        fProcessHistoryMap[tInfo.team].lastTimeSample = currentTeamTotalTime;

        // FIXED: Always include the running process immediately so it never gets dropped!
        currentPassList.push_back(element);
    }

    // 3. Purge history map records for applications that exited entirely
    auto mapIter = fProcessHistoryMap.begin();
    while (mapIter != fProcessHistoryMap.end()) {
        bool stillExists = false;
        for (const auto& live : currentPassList) {
            if (live.teamId == mapIter->first) {
                stillExists = true;
                break;
            }
        }
        if (!stillExists) {
#ifdef HD_VITRUVIAN
            fTeamNames.erase(mapIter->first);
#endif
            mapIter = fProcessHistoryMap.erase(mapIter);
        } else {
            ++mapIter;
        }
    }

    // Rows are reused by index, so hold the list still while one of the thread
    // submenus is open -- otherwise the open submenu could be pointed at another team.
    for (int32 i = 0; i < CountItems(); i++) {
        BMenu* sub = ItemAt(i)->Submenu();
        if (sub != nullptr && sub->Window() != nullptr) return;
    }

    // 4. Update existing graphical bars or create new ones complete with system icons!
    int32 index = 0;
    for (const auto& entry : currentPassList) {
        char rowText[sizeof(entry.name)];
        std::snprintf(rowText, sizeof(rowText), "%s", entry.name);

        BCpuBarMenuItem* item = dynamic_cast<BCpuBarMenuItem*>(ItemAt(index));
        if (item) {
            if (item->UpdateMetrics(entry.calculatedCpu, rowText)) item->Redraw();
            BTeamThreadsMenu* threads = dynamic_cast<BTeamThreadsMenu*>(item->Submenu());
            if (threads) {
                threads->SetTeam(entry.teamId, entry.name);
            }
        } else {
            // Locate and extract the dynamic system icon for this newly listed process team
            BBitmap* processIcon = nullptr;
            image_info imgInfo;
            int32 imgCookie = 0;

            if (get_next_image_info(entry.teamId, &imgCookie, &imgInfo) == B_OK) {
                BEntry appEntry(imgInfo.name);
                if (appEntry.Exists()) {
                    entry_ref ref;
                    if (appEntry.GetRef(&ref) == B_OK) {
                        BRect iconBounds(0, 0, 15, 15);
                        BBitmap* tempIcon = new BBitmap(iconBounds, B_RGBA32);

                        if (BNodeInfo::GetTrackerIcon(&ref, tempIcon, B_MINI_ICON) == B_OK) {
                            processIcon = tempIcon; // Successfully grabbed the icon asset!
                        } else {
                            delete tempIcon;
                        }
                    }
                }
            }

            AddItem(new BCpuBarMenuItem(new BTeamThreadsMenu(entry.teamId, entry.name),
                entry.calculatedCpu, processIcon));
        }

        index++;
#ifndef HD_VITRUVIAN   // (the first 45 here are all Linux's kernel threads: the programs would never be listed)
        if (index >= 45) break;
#endif
    }


    // Trim trailing elements smoothly
    while (CountItems() > index) {
        delete RemoveItem(index);
    }
}


// =========================================================================
// CUSTOM RENDERING LAYER: QUIT APPLICATION SUBMENU ITEMS (ICON ALIGNED)
// =========================================================================
class BIconMenuItem : public BMenuItem {
public:
    // Overload 1: For Cascading Submenus (Teams)
    BIconMenuItem(BMenu* submenu, BBitmap* icon = nullptr)
        : BMenuItem(submenu), fIcon(icon) {}

    // Overload 2: For Standard Action Items (Quit Processes)
    BIconMenuItem(const char* label, BMessage* message, BBitmap* icon = nullptr)
        : BMenuItem(label, message), fIcon(icon) {}

    virtual ~BIconMenuItem() override {
        delete fIcon; // Safely release bitmap memory upon closure
    }

protected:
    virtual void GetContentSize(float* width, float* height) override {
        BMenuItem::GetContentSize(width, height);
        // Force uniform structural row boundaries matching our design standards
        *width = 240.0f;
        *height = 18.0f;
    }

    virtual void DrawContent() override {
        BMenu* menu = Menu();
        if (!menu) return;

        BRect bounds = Frame();
        float itemHeight = bounds.Height();

        // 1. Calculate font metrics for perfect vertical centering inside the row box
        font_height fh;
        menu->GetFontHeight(&fh);
        float fontBaseline = bounds.top + (itemHeight - (fh.ascent + fh.descent)) / 2.0f + fh.ascent;

        // 2. Define clear absolute column grids for your elements
        float iconColumnLeft = bounds.left + 5.0f;
        float nameColumnLeft = bounds.left + 25.0f; // Left padding gap to separate text from icons

        // 3. Render the application binary icon graphic (perfectly centered vertically)
        if (fIcon) {
            float graphicTop = bounds.top + (itemHeight - 16.0f) / 2.0f;
            menu->SetDrawingMode(B_OP_ALPHA);
            menu->DrawBitmap(fIcon, BPoint(iconColumnLeft, graphicTop));
            menu->SetDrawingMode(B_OP_COPY);
        }

        // 4. FIXED: Render the process text label manually.
        // Skipping BMenuItem::DrawContent completely prevents Haiku from shifting our text unaligned!
        menu->SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));
        menu->MovePenTo(nameColumnLeft, fontBaseline);
        menu->DrawString(Label());
    }

private:
    BBitmap* fIcon;
};




// Streamlined structural definition block
// A plain submenu that takes its own picture of the screen as it opens ("Quit an application").
class BCpuSubMenu : public BMenu {
public:
    // Own SetFont, so the vtable asks for nothing of BMenu's: a newer BMenu names its own SetFont, which an older libbe (RenkuOS) does not have.
    void SetFont(const BFont* font, uint32 mask = B_FONT_ALL) override { BView::SetFont(font, mask); }
    explicit BCpuSubMenu(const char* title) : BMenu(title) {}
    virtual void AttachedToWindow() override {
        BMenu::AttachedToWindow();
        ShellCpuMenuLevel(this);
    }
};

class AsyncCpuMenuRunner : public BWindow {
public:
    AsyncCpuMenuRunner(CpuMenuArgs* args)
        : BWindow(BRect(-50, -50, -10, -10), "AsyncCpuMenuLooper", B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL, 0),
          fArgs(args)
    {
        BView* dummyView = new BView(Bounds(), "dummy", B_FOLLOW_ALL, B_WILL_DRAW);
        AddChild(dummyView);

        Run();
        PostMessage(MSG_LAUNCH_MENU);
    }

    virtual void MessageReceived(BMessage* message) override {
        switch (message->what) {
            case MSG_LAUNCH_MENU:
                _DisplayCPUGraphMenu(); // Will be resolved downstream
                Quit();
                break;
            default:
                BWindow::MessageReceived(message);
                break;
        }
    }

private:
    enum { MSG_LAUNCH_MENU = 'lmnc' };
    void _DisplayCPUGraphMenu(); // Declaration only!

    CpuMenuArgs* fArgs;
};

inline void AsyncCpuMenuRunner::_DisplayCPUGraphMenu() {
    // 1. Create the base context menu shell container.
    BPopUpMenu* pcMenu = new BPopUpMenu("CPUGraphContext", false, false);
    pcMenu->SetRadioMode(false);

    // =========================================================================
    // DYNAMIC SUBMENU 1: QUIT AN APPLICATION (RESTORED WITH ROBUST ICON TRACKING)
    // =========================================================================
    BMenu* quitAppMenu = new BCpuSubMenu("Quit an application");

    team_info teamInfo;
    int32 cookie = 0;
    bool addedApps = false;

    while (get_next_team_info(&cookie, &teamInfo) == B_OK) {
        std::string fullArgs(teamInfo.args);

        size_t lastSlash = fullArgs.find_last_of('/');
        std::string appName = (lastSlash != std::string::npos) ? fullArgs.substr(lastSlash + 1) : fullArgs;

        size_t firstSpace = appName.find_first_of(" \t\r\n");
        if (firstSpace != std::string::npos) {
            appName = appName.substr(0, firstSpace);
        }

#ifdef HD_VITRUVIAN
        app_info running;
        if (be_roster->GetRunningAppInfo(teamInfo.team, &running) != B_OK) continue;
        appName = running.ref.name;
#endif
        if (appName.empty() || teamInfo.team == 1 || appName == "kernel") {
            continue;
        }

        // Keep core servers isolated from unexpected/accidental close clicks
        if (appName == "app_server" || appName == "input_server" ||
            appName == "registrar"  ||
            appName == "syslog_daemon") {
            continue;
        }

        // Initialize the messaging payload parameters
        BMessage* killMsg = new BMessage('kill');
        killMsg->AddInt32("target_team", teamInfo.team);
        killMsg->AddString("target_name", appName.c_str());

        BBitmap* miniIcon = nullptr;

        // Extract system vector/bitmap graphics via image structures
        image_info imgInfo;
        int32 imgCookie = 0;

        if (get_next_image_info(teamInfo.team, &imgCookie, &imgInfo) == B_OK) {
            BEntry appEntry(imgInfo.name);
            if (appEntry.Exists()) {
                entry_ref ref;
                if (appEntry.GetRef(&ref) == B_OK) {
                    BRect iconBounds(0, 0, 15, 15);
                    BBitmap* tempIcon = new BBitmap(iconBounds, B_RGBA32);

                    if (BNodeInfo::GetTrackerIcon(&ref, tempIcon, B_MINI_ICON) == B_OK) {
                        miniIcon = tempIcon;
                    } else {
                        delete tempIcon;
                    }
                }
            }
        }

        // Use your custom subclass to bind the application icon alongside its label
        BIconMenuItem* processItem = new BIconMenuItem(appName.c_str(), killMsg, miniIcon);
        quitAppMenu->AddItem(processItem);
        addedApps = true;
    }

    if (!addedApps) {
        BMenuItem* emptyItem = new BMenuItem("No system applications running", nullptr);
        emptyItem->SetEnabled(false);
        quitAppMenu->AddItem(emptyItem);
    }

    pcMenu->AddItem(quitAppMenu);

    // =========================================================================
    // DYNAMIC SUBMENU 2 & 3: MEMORY AND LIVE-THREAD RECYCLERS
    // =========================================================================
    BLiveMemoryMenu* memUsageMenu = new BLiveMemoryMenu("Memory usage");
    pcMenu->AddItem(memUsageMenu);

    BRealtimeCpuMenu* threadCpuMenu = new BRealtimeCpuMenu("Threads and CPU usage");
    pcMenu->AddItem(threadCpuMenu);

    // =========================================================================
    // CORE NATIVE UTILITIES & MISC ACTIONS
    // =========================================================================
    pcMenu->AddItem(new BMenuItem("Power saving", new BMessage('pwrS')));

    // =========================================================================
    // POSITION CALCULATIONS AND SYNCHRONOUS RUNNER INVOKATION
    // =========================================================================
    float anchoredMenuX = static_cast<float>(fArgs->winX + fArgs->mouseX) - 45.0f;
    if (anchoredMenuX < PrimaryLeft()) anchoredMenuX = PrimaryLeft() + 5.0f;

    // SMART ADJUSTMENT: Calculate layout normalization metrics boundary limit tracker
    float maxExpectedHeight = 164.0f;
    float structuralOffset = maxExpectedHeight - fArgs->currentDockH;
    if (structuralOffset < 0.0f) structuralOffset = 0.0f; // Clamp shield protection

    // FIX: Push it lower down the screen boundary context as your dock container shrivels
    float anchoredMenuY = static_cast<float>(fArgs->winY) + structuralOffset - 5.0f;
    BPoint screenClickPoint(anchoredMenuX, anchoredMenuY);

    // Notice we use Go(..., false, false) intentionally here!
    // Since this method runs exclusively within our separate worker looper window thread,
    // blocking synchronously here is completely safe and won't lock your main SDL loop.
    // With SnakeTracker's look in all programs, the menu is drawn in the pill look (the raised lit row, the rounded corners) only when
    // the control look has the screen behind it; the Tracker icon's menu hands it over, and so does this one now.
    ShellCpuMenuBegin(pcMenu, screenClickPoint);
    BMenuItem* chosenAction = pcMenu->Go(screenClickPoint, false, false);

    // FIX: Release the safety shield flag instantly when the menu collapses or a selection finishes
    ShellCpuMenuDone(fArgs != nullptr ? fArgs->engine : nullptr);

    // =========================================================================
    // ROUTING AND SIGNAL HANDLING MATRIX (WITH MODAL CONFIRMATION ALERTS)
    // =========================================================================

    if (chosenAction != nullptr) {
        BMessage* actionMsg = chosenAction->Message();
        if (actionMsg != nullptr) {
            switch (actionMsg->what) {
                case 'kthr': {
                    team_id targetTeam = -1;
                    const char* thName = "Unknown";

                    if (actionMsg->FindInt32("target_thread", &targetTeam) == B_OK) {
                        actionMsg->FindString("target_name", &thName);

                        char alertText[256];
                        std::snprintf(alertText, sizeof(alertText),
                            "Are you sure you want to force terminate the process '%s' (Team ID: %d)?\n\n"
                            "Unsaved progress inside this application will be lost.", thName, targetTeam);

                        BAlert* confirmationBox = new BAlert("Force Terminate", alertText,
                            "Cancel", "Force Kill", nullptr,
                            B_WIDTH_AS_USUAL, B_WARNING_ALERT);

                        confirmationBox->SetShortcut(0, B_ESCAPE);

                        // =========================================================================
                        // CENTER ON SCREEN FIX
                        // =========================================================================
                        confirmationBox->CenterOnScreen(); // Automatically calculates center bounds

                        int32 userChoice = confirmationBox->Go();

                        if (userChoice == 1) {
                            kill_team(targetTeam);
                        }
                    }
                    break;
                }

                case 'tpri': {
                    // A thread's new priority from BThreadPriorityMenu
                    thread_id targetThread = -1;
                    int32 priority = -1;
                    if (actionMsg->FindInt32("thread", &targetThread) == B_OK
                        && actionMsg->FindInt32("priority", &priority) == B_OK) {
                        set_thread_priority(targetThread, priority);
                    }
                    break;
                }

                case 'kill': {
                    team_id targetTeam = -1;
                    const char* appName = "Unknown";

                    if (actionMsg->FindInt32("target_team", &targetTeam) == B_OK) {
                        actionMsg->FindString("target_name", &appName);

                        char alertText[256];
                        std::snprintf(alertText, sizeof(alertText),
                            "Do you want to close '%s' smoothly?\n\n"
                            "This will send a standard quit request to the application loop layer.", appName);

                        BAlert* confirmationBox = new BAlert("Close Application", alertText,
                            "Cancel", "Close App", nullptr,
                            B_WIDTH_AS_USUAL, B_INFO_ALERT);

                        confirmationBox->SetShortcut(0, B_ESCAPE);

                        // =========================================================================
                        // CENTER ON SCREEN FIX
                        // =========================================================================
                        confirmationBox->CenterOnScreen(); // Automatically calculates center bounds

                        int32 userChoice = confirmationBox->Go();

                        if (userChoice == 1) {
                            BMessenger appTarget(nullptr, targetTeam);
                            if (appTarget.IsValid()) {
                                appTarget.SendMessage(B_QUIT_REQUESTED);
                            } else {
                                kill_team(targetTeam);
                            }
                        }
                    }
                    break;
                }


                case 'pwrS': {
                        std::system(HdPath("/boot/system/apps/PowerStatus --toggle &"));
                    break;
                }

                default:
                    break;
            }
        }
    }


    // Release the active menu latch safety shield on your engine instance before exiting
    ShellCpuMenuDone(fArgs->engine);   // (none: opened from a theme's taskbar)

    // Clean up our instances inside our thread bubble
    delete pcMenu;
    delete fArgs;
}

#endif

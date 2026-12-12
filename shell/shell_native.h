// The system's own applets in a taskbar: the workspace switcher and ProcessController, made by their programs' own code (loaded
// as add-ons, as the Deskbar loads them), so that they draw, switch, and have their menus as they do in the Deskbar. Shared by
// hDesktop (its dock's tray and the theme taskbars) and SnakeTracker's Deskbar.
#ifndef SHELL_NATIVE_H
#define SHELL_NATIVE_H

#include <Application.h>
#include <Bitmap.h>
#include <Roster.h>
#include <String.h>
#include <WindowInfo.h>
#include <InterfacePrivate.h>
#include <FindDirectory.h>
#include <Path.h>
#include <Screen.h>
#include <View.h>
#include <image.h>
#include <InterfaceDefs.h>
#include <OS.h>

#include <algorithm>
#include <cmath>

// The system's workspace switcher in the tray: a row high, as wide as its grid of screens makes it.
static float SystemWorkspacesBaseWidth() {
    const int count = std::max(1, static_cast<int>(count_workspaces()));
    const int cols = std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<float>(count)))));
    const int rows = std::max(1, (count + cols - 1) / cols);
    const BRect screen = BScreen(B_MAIN_SCREEN_ID).Frame();
    const float aspect = (screen.Width() + 1.0f) / std::max(1.0f, screen.Height() + 1.0f);
    return std::max(24.0f, std::min(72.0f, 16.0f * aspect * cols / rows));
}

static float FittedProcessControllerWidth(float width, float height);

// ProcessController's own rule for its width in a tray 16 high: a bar for each processor, and one for the memory.
static float ProcessControllerBaseWidth() {
    system_info info;
    if (get_system_info(&info) != B_OK) return 24.0f;
    int width = info.cpu_count > 4 ? static_cast<int>(info.cpu_count) : 4;
    if (info.cpu_count <= 16) width *= 2;
    return std::max(16.0f, std::min(72.0f, width + 8.0f));
}

// Haiku's own ProcessController and Workspaces programs, loaded as add-ons (instantiate_deskbar_item), as the Deskbar loads
// them. On a 32-bit Haiku hDesktop is built with gcc 13 (the secondary architecture) while those two are gcc 2 programs: their
// type information (__ti7BWindow) and libstdc++.r4.so are not there for hDesktop, which cannot load them ("Troubles relocating",
// "Missing library"). The 32-bit package therefore carries builds of their own source with gcc 13 in hDesktop's data folder
// (hDesktopProcessController, hDesktopWorkspaces); those are tried first, then the system's.
static bool LoadTrayAddOn(const char* path, BView* (**instantiate)(float, float), bool** inDeskbar) {
    BEntry entry(path, true);
    if (!entry.Exists() || !entry.IsFile()) return false;
    const image_id image = load_add_on(path);
    if (image < 0) return false;
    if (get_image_symbol(image, "instantiate_deskbar_item", B_SYMBOL_TYPE_TEXT, reinterpret_cast<void**>(instantiate)) != B_OK) {
        *instantiate = nullptr;
        unload_add_on(image);
        return false;
    }
    if (inDeskbar != nullptr
        && get_image_symbol(image, "gInDeskbar", B_SYMBOL_TYPE_DATA, reinterpret_cast<void**>(inDeskbar)) != B_OK)
        *inDeskbar = nullptr;
    return true;
}

// hDesktop's own build first (in its data folders), then the system's app of that name.
static bool LoadTrayAddOnNamed(const char* ownName, const char* systemApp, BView* (**instantiate)(float, float),
        bool** inDeskbar) {
    for (directory_which which : { B_USER_NONPACKAGED_DATA_DIRECTORY, B_USER_DATA_DIRECTORY,
            B_SYSTEM_NONPACKAGED_DATA_DIRECTORY, B_SYSTEM_DATA_DIRECTORY }) {
        BPath path;
        if (find_directory(which, &path) == B_OK && path.Append("hdesktop") == B_OK && path.Append(ownName) == B_OK
            && LoadTrayAddOn(path.Path(), instantiate, inDeskbar))
            return true;
    }
    BPath path;
    return find_directory(B_SYSTEM_APPS_DIRECTORY, &path) == B_OK && path.Append(systemApp) == B_OK
        && LoadTrayAddOn(path.Path(), instantiate, inDeskbar);
}

// The window that holds the system's workspace switcher over its place in the dock's tray. The view in it is the very one the
// Deskbar's item is, made by the Workspaces app's own code (loaded as an add-on, as the Deskbar loads it): app_server draws
// the workspaces into it and switches them and moves windows on clicks and drags, and the view itself has the right-click
// menu and switches workspaces with the mouse wheel when "Switch on mouse wheel" is set. If it cannot be loaded, a plain view
// with the flag that makes app_server draw into it stands in: no menu and no wheel then.
static const uint32 kSystemWorkspacesViewFlag = 0x40000000UL;

static BView* MakeSystemWorkspacesView(BRect bounds) {
    static BView* (*instantiate)(float, float) = nullptr;
    static bigtime_t lastTry = 0;
    // (a failed load is tried again now and then, not on every call: each failure is a line in the system log)
    if (instantiate == nullptr && (lastTry == 0 || system_time() - lastTry > 30000000)) {
        lastTry = system_time();
        LoadTrayAddOnNamed("hDesktopWorkspaces", "Workspaces", &instantiate, nullptr);
    }
    BView* view = instantiate != nullptr ? instantiate(bounds.Width() + 1.0f, bounds.Height() + 1.0f) : nullptr;
    if (view == nullptr) {
        view = new BView(bounds, "workspaces", B_FOLLOW_ALL, kSystemWorkspacesViewFlag | B_FRAME_EVENTS);
        view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
        return view;
    }
    // (app_server draws the grid between the workspaces in the view's own color, white unless set: the theme's panel color,
    // which it follows when the theme changes)
    view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
    view->SetResizingMode(B_FOLLOW_ALL);
    view->MoveTo(bounds.LeftTop());
    view->ResizeTo(bounds.Width(), bounds.Height());
    return view;
}

// ProcessController's view, from its app as the Deskbar loads it: it draws its bars, and has its menu. Its "Live in the
// Deskbar" is about the Deskbar's own item, so it is left out of this one's menu (the add-on's gInDeskbar says that it is the
// Deskbar's item; with it off the entry is not offered).
static BView* MakeProcessControllerView(BRect bounds);

// The widest ProcessController's view can be drawn at, no wider than `width`: its bars are whole pixels wide.
static float FittedProcessControllerWidth(float width, float height) {
    system_info info;
    const int cpus = (get_system_info(&info) == B_OK && info.cpu_count > 0) ? static_cast<int>(info.cpu_count) : 1;
    const float memory = std::floor((height + 1.0f) / 8.0f);
    // (its own rules: a pixel between the bars when each has more than three pixels, and the widest bars that fit)
    for (int gap = 1; gap >= 0; --gap) {
        const float bar = std::floor((width - 1.0f - memory - gap * cpus) / cpus);
        if (bar < 1.0f) continue;
        const float needed = 1.0f + cpus * (bar + gap) - gap + memory + 2.0f;
        if (needed <= width && (((needed + 1.0f) / cpus > 3.0f) == (gap == 1))) return needed;
    }
    return width;
}

// The dark ground ProcessController's view stands on, like the dock's other small tiles. The view is made to be drawn at one
// size: between its full drawings it only paints what changed, and its bars are whole pixels wide. So when the dock zooms,
// it is given the largest width that its bars fill exactly (it works its layout out of its size), centred, and drawn anew.
class ProcessControllerGround : public BView {
public:
    ProcessControllerGround(BRect frame, BView* view) : BView(frame, "ground", B_FOLLOW_ALL, B_FRAME_EVENTS), fView(view) {
        SetViewColor(kGround);
        view->SetResizingMode(B_FOLLOW_NONE);
        AddChild(view);
    }
    void AllAttached() override { Fit(); }
    void FrameResized(float, float) override { Fit(); }
private:
    void Fit() {
        const float width = Bounds().Width(), height = Bounds().Height();
        const float fitted = FittedProcessControllerWidth(width, height);
        fView->MoveTo(std::floor((width - fitted) / 2.0f), 0.0f);
        fView->ResizeTo(fitted, height);
        // (it asks for no ground of its own when it has a parent: cleared here, nothing of the earlier size stays)
        fView->SetViewColor(kGround);
        fView->Invalidate();
    }
    static constexpr rgb_color kGround = {24, 24, 28, 255};
    BView* fView;
};

static BView* MakeProcessControllerView(BRect bounds) {
    static BView* (*instantiate)(float, float) = nullptr;
    static bool* inDeskbar = nullptr;
    static bigtime_t lastTry = 0;
    if (instantiate == nullptr && (lastTry == 0 || system_time() - lastTry > 30000000)) {
        lastTry = system_time();
        LoadTrayAddOnNamed("hDesktopProcessController", "ProcessController", &instantiate, &inDeskbar);
    }
    BView* view = instantiate != nullptr ? instantiate(bounds.Width() + 1.0f, bounds.Height() + 1.0f) : nullptr;
    if (view == nullptr) return nullptr;
    if (inDeskbar != nullptr) *inDeskbar = false;
    return new ProcessControllerGround(bounds, view);
}

// =========================================================================
// app_server draws every window into a workspaces view, the dock's too (a white strip along an edge of each workspace), and
// the Deskbar's wherever it is. A program cannot ask to be left out, so over each of them a patch is laid, which shows what would be there without the dock:
// the workspace's colour, and the parts of other windows that reach into it, drawn as app_server draws them.
struct WorkspaceMiniWindow {
    BRect frame, tab;
    rgb_color frameColor, tabColor;
    BString title;
    bool operator==(const WorkspaceMiniWindow& other) const {
        return frame == other.frame && tab == other.tab && frameColor == other.frameColor && tabColor == other.tabColor
            && title == other.title;
    }
};

struct WorkspacePatchLook {
    int32 workspace = 0;
    BRect place;                               // in the switcher's view
    rgb_color background = { 0, 0, 0, 255 };
    rgb_color fill = { 255, 255, 255, 255 };   // a window's
    std::vector<WorkspaceMiniWindow> windows;  // the back one first
    bool operator==(const WorkspacePatchLook& other) const {
        return workspace == other.workspace && place == other.place && background == other.background && fill == other.fill
            && windows == other.windows;
    }
};

class WorkspacePatchView : public BView {
public:
    WorkspacePatchView(const WorkspacePatchLook& look)
        : BView(look.place, "hdesktop dock patch", B_FOLLOW_NONE, B_WILL_DRAW), fLook(look) {
        SetViewColor(look.background);
    }

    void SetLook(const WorkspacePatchLook& look) {
        if (look == fLook) return;
        fLook = look;
        MoveTo(look.place.LeftTop());
        ResizeTo(look.place.Width(), look.place.Height());
        SetViewColor(look.background);
        Invalidate();
    }

    virtual void Draw(BRect) {
        SetHighColor(fLook.background);
        FillRect(Bounds());
        const BPoint origin = fLook.place.LeftTop();
        BFont font(be_plain_font);
        font.SetSize(std::min(font.Size(), std::ceil(std::max(8.0f,
            std::min(Parent()->Bounds().Height(), Parent()->Bounds().Width()) / 15.0f))));
        SetFont(&font);
        font_height height;
        font.GetHeight(&height);
        const float textHeight = std::ceil(height.ascent) + std::ceil(height.descent);
        for (const WorkspaceMiniWindow& window : fLook.windows) {
            const BRect frame = window.frame.OffsetByCopy(-origin.x, -origin.y);
            if (window.tab.IsValid()) {
                SetHighColor(window.tabColor);
                FillRect(window.tab.OffsetByCopy(-origin.x, -origin.y));
            }
            SetHighColor(window.frameColor);
            StrokeRect(frame);
            SetHighColor(fLook.fill);
            FillRect(frame.InsetByCopy(1.0f, 1.0f));
            BString title(window.title);
            font.TruncateString(&title, B_TRUNCATE_END, frame.Width() - 6.0f);
            if (title.Length() > 0 && textHeight < frame.Height() - 2.0f) {
                SetHighColor(tint_color(fLook.fill, B_DARKEN_4_TINT));
                SetLowColor(fLook.fill);
                DrawString(title.String(), BPoint(rintf(frame.left + (frame.Width() - font.StringWidth(title.String())) / 2.0f),
                    rintf(frame.top + (frame.Height() - textHeight) / 2.0f + height.ascent)));
            }
        }
    }

    // A click on the patch is a click on its workspace; the menu and the wheel stay the switcher's.
    virtual void MouseDown(BPoint where) {
        int32 buttons = 0;
        if (Window()->CurrentMessage() != nullptr) Window()->CurrentMessage()->FindInt32("buttons", &buttons);
        if ((buttons & B_PRIMARY_MOUSE_BUTTON) != 0) activate_workspace(fLook.workspace);
        else if (Parent() != nullptr) Parent()->MouseDown(ConvertToParent(where));
    }

    virtual void MessageReceived(BMessage* message) {
        if (message->what == B_MOUSE_WHEEL_CHANGED && Parent() != nullptr) Parent()->MessageReceived(message);
        else BView::MessageReceived(message);
    }

private:
    WorkspacePatchLook fLook;
};

// A window's frame in a workspace's cell, with app_server's own arithmetic.
static BRect WorkspaceMiniFrame(const BRect& cell, const BRect& screen, const BRect& window) {
    const float across = cell.Width() / screen.Width(), down = cell.Height() / screen.Height();
    BRect frame(window.left * across, window.top * down, window.right * across, window.bottom * down);
    frame.OffsetTo(rintf(frame.left + cell.left), rintf(frame.top + cell.top));
    frame.right = rintf(frame.right);
    frame.bottom = rintf(frame.bottom);
    return frame;
}

// What the patches are made from: how the dock and the windows of each workspace are now.
struct WorkspaceContents {
    rgb_color color;
    std::vector<client_window_info> windows;   // the shown ones but those to cover, the front one first
    std::vector<BString> titles;
    std::vector<BRect> covered;                // where the dock's window and the Deskbar's are
};
static std::vector<WorkspaceContents> gWorkspaceContents;
static BRect gWorkspaceDockFrame, gWorkspaceScreenFrame;
static uint32 gWorkspaceColumns = 0, gWorkspaceRows = 0;

static void ReadWorkspaceContents(const BRect& dock, const BRect& second = BRect()) {
    gWorkspaceContents.clear();
    gWorkspaceDockFrame = dock;
    gWorkspaceColumns = gWorkspaceRows = 0;
    BPrivate::get_workspaces_layout(&gWorkspaceColumns, &gWorkspaceRows);
    const team_id own = be_app->Team();
    const team_id deskbar = be_roster->TeamFor("application/x-vnd.Be-TSKB");
    BScreen screen(B_MAIN_SCREEN_ID);
    gWorkspaceScreenFrame = screen.Frame();
    for (int32 i = 0; i < static_cast<int32>(gWorkspaceColumns * gWorkspaceRows) && i < count_workspaces(); ++i) {
        WorkspaceContents contents;
        contents.color = screen.DesktopColor(i);
        if (dock.IsValid()) contents.covered.push_back(dock);
        if (second.IsValid()) contents.covered.push_back(second);
        int32* tokens = nullptr;
        int32 count = 0;
        BPrivate::get_window_order(i, &tokens, &count);
        for (int32 w = 0; tokens != nullptr && w < count; ++w) {
            client_window_info* info = get_window_info(tokens[w]);
            if (info == nullptr) continue;
            const BRect frame(info->window_left, info->window_top, info->window_right, info->window_bottom);
            const bool shown = info->feel != 1024 && !info->is_mini && info->show_hide_level <= 0;
            // (the dock's own windows: its window, and those it holds over it)
            const bool ours = info->team == own && (dock.Contains(frame) || second.Contains(frame));
            // (the Deskbar's own window, hidden in a corner or in full view)
            const bool bar = info->team == deskbar && strcmp(info->name, "Deskbar") == 0;
            if (shown && bar) contents.covered.push_back(frame);
            if (shown && !ours && !bar) {
                contents.windows.push_back(*info);
                contents.titles.push_back(info->name);
            }
            free(info);
        }
        free(tokens);
        gWorkspaceContents.push_back(contents);
    }
}

// The patches a switcher of that size needs, one for each workspace in which the dock's window shows.
static std::vector<WorkspacePatchLook> WorkspacePatchLooks(const BRect& bounds) {
    std::vector<WorkspacePatchLook> looks;
    const int32 columns = gWorkspaceColumns, rows = gWorkspaceRows;
    if (columns == 0 || rows == 0) return looks;
    const int32 current = current_workspace();
    const int32 width = bounds.IntegerWidth() / columns;
    const int32 height = bounds.IntegerHeight() / rows;
    const BRect screenFrame = gWorkspaceScreenFrame;
    for (int32 i = 0; i < static_cast<int32>(gWorkspaceContents.size()); ++i) {
        const int32 column = i % columns, row = i / columns;
        BRect cell(column * width, row * height, (column + 1) * width, (row + 1) * height);
        if (column == columns - 1) cell.right = bounds.right;
        if (row == rows - 1) cell.bottom = bounds.bottom;
        cell.InsetBy(1.0f, 1.0f);

        for (const BRect& covered : gWorkspaceContents[i].covered) {
            WorkspacePatchLook look;
            look.workspace = i;
            look.place = WorkspaceMiniFrame(cell, screenFrame, covered) & cell;
            if (!look.place.IsValid()) continue;
            const bool active = i == current;
            auto shade = [active](rgb_color color) { return active ? color : tint_color(color, B_DARKEN_2_TINT); };
            look.background = shade(gWorkspaceContents[i].color);
            look.fill = shade(rgb_color{ 255, 255, 255, 255 });

            // Other windows are drawn into the patch on the current workspace only: only there is it known where they are.
            // On the others app_server draws a window at the place it keeps for that workspace, which a program cannot ask
            // for (a window dragged there in the switcher showed a second box below it, where it had been before).
            bool front = true;
            for (size_t w = 0; active && w < gWorkspaceContents[i].windows.size(); ++w) {
                const client_window_info& info = gWorkspaceContents[i].windows[w];
                const BRect frame(info.window_left, info.window_top, info.window_right, info.window_bottom);
                const bool focus = active && front && info.feel == B_NORMAL_WINDOW_FEEL;
                if (focus) front = false;
                WorkspaceMiniWindow window;
                window.frame = WorkspaceMiniFrame(cell, screenFrame, frame);
                if (info.tab_height > 1.0f)
                    window.tab = WorkspaceMiniFrame(cell, screenFrame, BRect(frame.left, frame.top - info.tab_height,
                        frame.left + frame.Width() / 3.0f, frame.top - 1.0f)) & cell;
                if (window.frame.Intersects(look.place) || (window.tab.IsValid() && window.tab.Intersects(look.place))) {
                    window.frame = window.frame & cell;
                    window.frameColor = shade(ui_color(focus ? B_WINDOW_BORDER_COLOR : B_WINDOW_INACTIVE_BORDER_COLOR));
                    window.tabColor = shade(ui_color(focus ? B_WINDOW_TAB_COLOR : B_WINDOW_INACTIVE_TAB_COLOR));
                    window.title = gWorkspaceContents[i].titles[w];
                    look.windows.insert(look.windows.begin(), window);
                }
            }
            looks.push_back(look);
        }
    }
    return looks;
}

// Puts the patches for a switcher of that size over it (its window locked).
static void ApplyWorkspacePatches(BView* switcher, const BRect& bounds) {
    if (switcher == nullptr) return;
    const std::vector<WorkspacePatchLook> looks = WorkspacePatchLooks(bounds);
    std::vector<WorkspacePatchView*> patches;
    for (int32 i = 0; i < switcher->CountChildren(); ++i)
        if (WorkspacePatchView* patch = dynamic_cast<WorkspacePatchView*>(switcher->ChildAt(i))) patches.push_back(patch);
    for (size_t i = 0; i < looks.size(); ++i) {
        if (i < patches.size()) patches[i]->SetLook(looks[i]);
        else switcher->AddChild(new WorkspacePatchView(looks[i]));
    }
    for (size_t i = looks.size(); i < patches.size(); ++i) {
        patches[i]->RemoveSelf();
        delete patches[i];
    }
}

#endif

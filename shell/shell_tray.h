// The Deskbar's tray items seen from outside: which app file is behind each, and a click sent to the real item, by way of the
// Deskbar's scripting. Works in any program (hDesktop's, SnakeTracker's Deskbar). Needs of its host: gDockLocation and
// kDockLocationTop (where the bar is: the calendar opens on the far side of it).
#ifndef SHELL_TRAY_H
#define SHELL_TRAY_H

#include <Deskbar.h>
#include <Message.h>
#include <Messenger.h>
#include <Screen.h>

#include <algorithm>
#include <map>
#include <stdlib.h>
#include <string>
#include <vector>

#include "tray_helper.h"

// A tray item's picture: B_RGBA32 rows (the pixels as 0xAARRGGBB), width x height.
struct LiveTrayPicture {
    int32 width;
    int32 height;
    std::vector<uint32> pixels;
};

static const char* const kDeskbarClockViewName = "_deskbar_tv_";
static const int32 kDeskbarClockItemId = -2;

// =============================================================================
// Tray items of the Deskbar: which app file is behind each one, and a click sent to the real item
// =============================================================================
// A tray item is a replicant view in the Deskbar's team. The Deskbar tells only its name (BDeskbar), but the app files that
// it loaded for its items are in its team's images (the add-on images that are not system add-ons), and the item views
// are in its window's view tree, where they can be sent a mouse click that makes the item open its own menu.

static std::vector<std::pair<int32, std::string> > QueryDeskbarItems() {
    std::vector<std::pair<int32, std::string> > items;
    BDeskbar deskbar;
    for (int32 id = 0; id < 150; ++id) {
        const char* name = nullptr;
        if (deskbar.GetItemInfo(id, &name) == B_OK && name != nullptr && name[0] != '\0')
            items.push_back(std::make_pair(id, std::string(name)));
        free(const_cast<char*>(name));   // (GetItemInfo gives a copy that is ours)
    }
    return items;   // in id order
}

// A host whose windows ask for the items while the Deskbar is its own program must not make them wait for it (a program that is
// quitting no longer answers): it gives a list that another thread keeps, with this.
static bool (*gDeskbarItemsFromHost)(std::vector<std::pair<int32, std::string> >&) = nullptr;

static std::vector<std::pair<int32, std::string> > AllDeskbarItems() {
    std::vector<std::pair<int32, std::string> > items;
    if (gDeskbarItemsFromHost != nullptr && gDeskbarItemsFromHost(items)) return items;
    return QueryDeskbarItems();
}

// item id -> the app file whose code runs that item. An image whose file name is the item's name is taken for it; the
// items that are left get the images that are left in the order they were loaded, when there are as many of each.
static std::map<int32, std::string> TrayItemAppFiles() {
    std::map<int32, std::string> result;
    BMessenger deskbar("application/x-vnd.be-tskb");
    if (!deskbar.IsValid()) return result;

    std::vector<std::string> images;
    image_info info;
    int32 cookie = 0;
    while (get_next_image_info(deskbar.Team(), &cookie, &info) == B_OK) {
        if (info.type != B_ADD_ON_IMAGE) continue;
        std::string path(info.name);
        if (path.find("/add-ons/") != std::string::npos) continue;   // catalogs, control looks and the like
        images.push_back(path);
    }

    std::vector<std::pair<int32, std::string> > items = AllDeskbarItems();
    std::vector<bool> imageUsed(images.size(), false);
    std::vector<size_t> leftItems;
    for (size_t i = 0; i < items.size(); ++i) {
        bool found = false;
        for (size_t k = 0; k < images.size() && !found; ++k) {
            if (imageUsed[k]) continue;
            size_t slash = images[k].rfind('/');
            std::string base = (slash == std::string::npos) ? images[k] : images[k].substr(slash + 1);
            if (strcasecmp(base.c_str(), items[i].second.c_str()) == 0) {
                result[items[i].first] = images[k];
                imageUsed[k] = true;
                found = true;
            }
        }
        if (!found) leftItems.push_back(i);
    }
    // An item's name is often its app's name with something added or taken away (WorkspaceNumberView, WebWatch2,
    // USBDeskbarView for WorkspaceNumber, WebWatch, USBDeskbar): an image whose file name and the item's name start the
    // same way (the longest such) is taken for it.
    {
        std::vector<size_t> stillLeft;
        for (size_t n = 0; n < leftItems.size(); ++n) {
            std::string item(items[leftItems[n]].second);
            for (size_t c = 0; c < item.size(); ++c) item[c] = (char)tolower((unsigned char)item[c]);
            int best = -1;
            size_t bestLength = 0;
            for (size_t k = 0; k < images.size(); ++k) {
                if (imageUsed[k]) continue;
                size_t slash = images[k].rfind('/');
                std::string base = (slash == std::string::npos) ? images[k] : images[k].substr(slash + 1);
                for (size_t c = 0; c < base.size(); ++c) base[c] = (char)tolower((unsigned char)base[c]);
                const size_t length = std::min(base.size(), item.size());
                if (length < 4 || base.compare(0, length, item, 0, length) != 0) continue;
                if (length > bestLength) { bestLength = length; best = (int)k; }
            }
            if (best >= 0) {
                result[items[leftItems[n]].first] = images[best];
                imageUsed[best] = true;
            } else {
                stillLeft.push_back(leftItems[n]);
            }
        }
        leftItems.swap(stillLeft);
    }
    std::vector<size_t> leftImages;
    for (size_t k = 0; k < images.size(); ++k) if (!imageUsed[k]) leftImages.push_back(k);
    // (one item and one image left: they belong together; with more, the order they were loaded in says nothing sure:
    // the volume item runs from /boot/system/bin/desklink and an app's own item can be loaded before it)
    if (leftItems.size() == 1 && leftImages.size() == 1)
        result[items[leftItems[0]].first] = images[leftImages[0]];
    return result;
}

static void DeskbarSpecifiers(BMessage& message, const char* property, const std::vector<int32>& path) {
    if (property != nullptr) message.AddSpecifier(property);
    for (int i = (int)path.size() - 1; i >= 0; --i) message.AddSpecifier("View", path[i]);
    message.AddSpecifier("Window", "Deskbar");
}

static bool DeskbarGet(const BMessenger& deskbar, const char* property, const std::vector<int32>& path, BMessage& reply) {
    BMessage request(B_GET_PROPERTY);
    DeskbarSpecifiers(request, property, path);
    if (deskbar.SendMessage(&request, &reply, 1000000, 1000000) != B_OK) return false;
    int32 error = 0;
    return reply.FindInt32("error", &error) != B_OK || error == 0;
}

static int32 DeskbarChildCount(const BMessenger& deskbar, const std::vector<int32>& path) {
    BMessage request(B_COUNT_PROPERTIES), reply;
    DeskbarSpecifiers(request, "View", path);
    if (deskbar.SendMessage(&request, &reply, 1000000, 1000000) != B_OK) return 0;
    int32 count = 0;
    reply.FindInt32("result", &count);
    return count;
}

// The view in the Deskbar's window that holds the tray items: it has one child for each item (plus perhaps the clock),
// and its children are small.
static bool FindDeskbarTrayView(const BMessenger& deskbar, int32 itemCount, std::vector<int32>& path, int32& childCount, int depth = 0) {
    int32 n = DeskbarChildCount(deskbar, path);
    for (int32 i = 0; i < n; ++i) {
        path.push_back(i);
        int32 kids = DeskbarChildCount(deskbar, path);
        if (kids >= itemCount && kids <= itemCount + 2 && depth >= 1) {
            bool small = true;
            for (int32 k = 0; k < kids && small; ++k) {
                std::vector<int32> child(path);
                child.push_back(k);
                BMessage reply;
                BRect frame;
                if (!DeskbarGet(deskbar, "Frame", child, reply) || reply.FindRect("result", &frame) != B_OK
                    || frame.Height() > 40)
                    small = false;
                else if (frame.Width() > 80) {
                    // (the clock grows far past an item with seconds, the day and the time zone)
                    BMessage nameReply;
                    const char* viewName = nullptr;
                    small = DeskbarGet(deskbar, "InternalName", child, nameReply)
                        && nameReply.FindString("result", &viewName) == B_OK && strcmp(viewName, "_deskbar_tv_") == 0;
                }
            }
            if (small) { childCount = kids; return true; }
        }
        if (depth < 4 && FindDeskbarTrayView(deskbar, itemCount, path, childCount, depth + 1)) return true;
        path.pop_back();
    }
    return false;
}

// Sends the click to the tray item of the Deskbar item `itemId`, so that the item shows its own menu at the screen point.
// `button`: 1 primary, 2 secondary, 4 tertiary (B_MOUSE_DOWN buttons).
static status_t ForwardClickToTrayItem(int32 itemId, int32 buttons, float screenX, float screenY, int32 wheel = 0) {
    BMessenger deskbar("application/x-vnd.be-tskb");
    if (!deskbar.IsValid()) return B_ERROR;

    std::vector<std::pair<int32, std::string> > items = AllDeskbarItems();
    int32 rank = -1;
    for (size_t i = 0; i < items.size(); ++i) if (items[i].first == itemId) rank = (int32)i;
    const bool clock = itemId == kDeskbarClockItemId;   // not an item of the Deskbar's list, but a view of its tray
    if (rank < 0 && !clock) return B_ENTRY_NOT_FOUND;

    std::vector<int32> trayPath;
    int32 trayChildren = 0;
    if (!FindDeskbarTrayView(deskbar, (int32)items.size(), trayPath, trayChildren)) return B_ENTRY_NOT_FOUND;
    std::vector<int32> itemPath(trayPath);
    // the item's view has the item's name (the order of the views need not be the order of the ids); failing that, by order
    int32 child = clock ? -1 : trayChildren - (int32)items.size() + rank;   // a clock in front of the items takes the first child
    const std::string wanted = clock ? std::string(kDeskbarClockViewName) : items[rank].second;
    for (int32 k = 0; k < trayChildren; ++k) {
        std::vector<int32> candidate(trayPath);
        candidate.push_back(k);
        BMessage nameReply;
        const char* viewName = nullptr;
        if (DeskbarGet(deskbar, "InternalName", candidate, nameReply) && nameReply.FindString("result", &viewName) == B_OK
            && wanted == viewName) { child = k; break; }
    }
    if (child < 0) return B_ENTRY_NOT_FOUND;
    // The wheel goes by way of the tray helper, which keeps the item's own tool tip from popping up beside the dock's.
    if (buttons == 0) {
        BMessage find(B_GET_PROPERTY), found;
        find.AddSpecifier("Messenger");
        find.AddSpecifier("View", HDESKTOP_TRAY_HELPER_NAME);
        DeskbarSpecifiers(find, nullptr, trayPath);
        BMessenger helper;
        if (deskbar.SendMessage(&find, &found, 1000000, 1000000) == B_OK && found.FindMessenger("result", &helper) == B_OK
            && helper.IsValid()) {
            BMessage turn(kTrayHelperWheel);
            turn.AddString("name", wanted.c_str());
            turn.AddInt32("notches", wheel);
            return helper.SendMessage(&turn);
        }
    }
    itemPath.push_back(child);

    // the item's origin on the screen: the window's, plus the frames of the views down to the item
    BMessage reply;
    BRect windowFrame;
    if (!DeskbarGet(deskbar, "Frame", std::vector<int32>(), reply) || reply.FindRect("result", &windowFrame) != B_OK)
        return B_ERROR;
    BPoint origin(windowFrame.left, windowFrame.top);
    for (size_t depth = 1; depth <= itemPath.size(); ++depth) {
        std::vector<int32> sub(itemPath.begin(), itemPath.begin() + depth);
        BMessage frameReply;
        BRect frame;
        if (!DeskbarGet(deskbar, "Frame", sub, frameReply) || frameReply.FindRect("result", &frame) != B_OK) return B_ERROR;
        origin.x += frame.left;
        origin.y += frame.top;
    }

    BMessage messengerReply;
    BMessenger target;
    if (!DeskbarGet(deskbar, "Messenger", itemPath, messengerReply)
        || messengerReply.FindMessenger("result", &target) != B_OK || !target.IsValid())
        return B_ERROR;

    // "be:view_where" is the point that the view's MouseDown() gets, in the view's own coordinates; an item that opens
    // its menu at ConvertToScreen(point) then opens it at the screen point.
    BPoint inView(screenX - origin.x, screenY - origin.y);
    BPoint inWindow(screenX - windowFrame.left, screenY - windowFrame.top);

    // The wheel (buttons 0, "wheel" notches, positive away from the user): one message a notch, as the mouse sends them.
    if (buttons == 0) {
        for (int32 i = 0; i < std::min(abs(wheel), static_cast<int32>(20)); ++i) {
            BMessage turn(B_MOUSE_WHEEL_CHANGED);
            turn.AddInt64("when", system_time());
            turn.AddPoint("where", inWindow);
            turn.AddPoint("be:view_where", inView);
            turn.AddFloat("be:wheel_delta_x", 0.0f);
            turn.AddFloat("be:wheel_delta_y", wheel > 0 ? -1.0f : 1.0f);
            target.SendMessage(&turn);
        }
        return B_OK;
    }

    BMessage down(B_MOUSE_DOWN);
    down.AddInt64("when", system_time());
    down.AddPoint("where", inWindow);
    down.AddPoint("be:view_where", inView);
    down.AddInt32("buttons", buttons);
    down.AddInt32("modifiers", 0);
    down.AddInt32("clicks", 1);
    status_t result = target.SendMessage(&down);
    if (result != B_OK) return result;
    snooze(60000);
    BMessage up(B_MOUSE_UP);
    up.AddInt64("when", system_time());
    up.AddPoint("where", inWindow);
    up.AddPoint("be:view_where", inView);
    up.AddInt32("buttons", 0);
    up.AddInt32("modifiers", 0);
    target.SendMessage(&up);
    return B_OK;
}

// The calendar the Deskbar's clock opens shows at the Deskbar; after a click that came from the dock it is brought to the
// dock, centred on x, its near edge at y.
static void BringClockCalendar(float x, float y, bigtime_t wait) {
    static int32 sLatest = 0;
    const int32 mine = atomic_add(&sLatest, 1) + 1;
    BMessenger deskbar("application/x-vnd.be-tskb");
    const BRect screen = PrimaryFrame();
    const bigtime_t until = system_time() + wait;
    while (system_time() < until && atomic_get(&sLatest) == mine) {
        snooze(100000);
        BMessage count(B_COUNT_PROPERTIES), counted;
        count.AddSpecifier("Window");
        int32 windows = 0;
        if (deskbar.SendMessage(&count, &counted, 500000, 500000) != B_OK || counted.FindInt32("result", &windows) != B_OK)
            continue;
        for (int32 i = windows - 1; i >= 0; --i) {
            // (the calendar: a window without a title, with the calendar view in it)
            BMessage ask(B_GET_PROPERTY), answer;
            ask.AddSpecifier("Title");
            ask.AddSpecifier("Window", i);
            const char* title = nullptr;
            if (deskbar.SendMessage(&ask, &answer, 500000, 500000) != B_OK || answer.FindString("result", &title) != B_OK
                || title[0] != '\0') continue;
            BMessage look(B_GET_PROPERTY), looked;
            look.AddSpecifier("Frame");
            look.AddSpecifier("Window", i);
            BRect frame;
            if (deskbar.SendMessage(&look, &looked, 500000, 500000) != B_OK || looked.FindRect("result", &frame) != B_OK
                || frame.Width() < 100.0f || frame.Height() < 80.0f || frame.Width() > 600.0f) continue;
            const float left = std::max(screen.left + 5.0f,
                std::min(screen.right - frame.Width() - 5.0f, x - frame.Width() / 2.0f));
            const float top = gDockLocation == kDockLocationTop ? y : y - frame.Height();
            BMessage move(B_SET_PROPERTY), moved;
            move.AddSpecifier("Frame");
            move.AddSpecifier("Window", i);
            move.AddRect("data", BRect(left, top, left + frame.Width(), top + frame.Height()));
            deskbar.SendMessage(&move, &moved, 500000, 500000);
            return;
        }
    }
}

// Takes the tray's background color out of a picture: an item that paints it would be a light box on the dock. The pixels
// of that color become see-through, and the ones next to them (the soft edges of text) lose their share of it.
static void RemoveTrayBackground(LiveTrayPicture& picture, const int32* backs, int32 backCount) {
    if (picture.pixels.empty() || (picture.pixels[0] >> 24) != 0xff) return;   // nothing painted behind it
    const uint32 corner = picture.pixels[0] & 0x00ffffff;
    const int back[3] = { (int)((corner >> 16) & 0xff), (int)((corner >> 8) & 0xff), (int)(corner & 0xff) };
    bool isBackground = false;
    for (int32 i = 0; i < backCount; ++i) {
        const int32 c = backs[i];
        if (abs(((c >> 16) & 0xff) - back[0]) <= 4 && abs(((c >> 8) & 0xff) - back[1]) <= 4 && abs((c & 0xff) - back[2]) <= 4)
            isBackground = true;
    }
    if (!isBackground) return;

    const int32 width = picture.width, height = picture.height;
    std::vector<uint8_t> mask(picture.pixels.size(), 0);
    for (size_t i = 0; i < picture.pixels.size(); ++i) {
        const uint32 p = picture.pixels[i];
        if (abs((int)((p >> 16) & 0xff) - back[0]) <= 3 && abs((int)((p >> 8) & 0xff) - back[1]) <= 3
            && abs((int)(p & 0xff) - back[2]) <= 3)
            mask[i] = 1;
    }
    std::vector<uint32> result(picture.pixels);
    for (int32 y = 0; y < height; ++y) {
        for (int32 x = 0; x < width; ++x) {
            const size_t index = (size_t)y * width + x;
            if (mask[index]) { result[index] = 0; continue; }
            bool atEdge = false;
            for (int dy = -2; dy <= 2 && !atEdge; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const int32 nx = x + dx, ny = y + dy;
                    if (nx >= 0 && ny >= 0 && nx < width && ny < height && mask[(size_t)ny * width + nx]) { atEdge = true; break; }
                }
            }
            if (!atEdge) continue;
            // "color to alpha": the least opaque color that gives this pixel when laid over the background
            const uint32 p = picture.pixels[index];
            const int value[3] = { (int)((p >> 16) & 0xff), (int)((p >> 8) & 0xff), (int)(p & 0xff) };
            float alpha = 0.0f;
            for (int c = 0; c < 3; ++c) {
                float a = 0.0f;
                if (value[c] > back[c]) a = (value[c] - back[c]) / (float)(255 - back[c]);
                else if (value[c] < back[c]) a = (back[c] - value[c]) / (float)back[c];
                alpha = std::max(alpha, a);
            }
            if (alpha <= 0.02f) { result[index] = 0; continue; }
            uint32 out = (uint32)((p >> 24) * alpha + 0.5f) << 24;
            for (int c = 0; c < 3; ++c) {
                const int straight = std::max(0, std::min(255, (int)(back[c] + (value[c] - back[c]) / alpha + 0.5f)));
                out |= (uint32)straight << (16 - 8 * c);
            }
            result[index] = out;
        }
    }
    picture.pixels.swap(result);
}

#endif

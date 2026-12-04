// The ocean theme ("Animated Desktop"): in place of the Deskbar, a wooden pier along the bottom of the screen. The menu is a
// ship's wheel, each running program a boat moored at the pier with its icon on the sail (the one in front lifted and lit), and
// the tray and the clock are by a lighthouse. It is a taskbar of the themes, as the XP style's is: what a click does is theirs.
#ifndef HDESKTOP_OCEAN_THEME_H
#define HDESKTOP_OCEAN_THEME_H

#include <GradientLinear.h>

#include <array>

namespace qnx {

class OceanTaskbarView : public TaskbarView {
public:
    explicit OceanTaskbarView(BRect frame) : TaskbarView(frame) {}

    void Paint(BView* v) override {
        const BRect b = Bounds();
        v->SetDrawingMode(B_OP_COPY);
        BGradientLinear sea(0, 0, 0, b.bottom);
        sea.AddColor(rgb_color{ 92, 170, 206, 255 }, 0.0f);
        sea.AddColor(rgb_color{ 30, 116, 160, 255 }, 120.0f);
        sea.AddColor(rgb_color{ 8, 54, 86, 255 }, 255.0f);
        v->FillRect(b, sea);
        v->SetDrawingMode(B_OP_ALPHA);
        v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        v->SetHighColor(235, 250, 255, 190);
        v->StrokeLine(BPoint(0, 0), BPoint(b.right, 0));
        Waves(v, 6, 52, 90);

        // the clock, on a sign beside the lighthouse
        time_t now = time(nullptr);
        struct tm when;
        localtime_r(&now, &when);
        char clock[32], date[32];
        strftime(clock, sizeof(clock), "%l:%M %p", &when);
        strftime(date, sizeof(date), "%a %e %b", &when);
        const char* shown = clock[0] == ' ' ? clock + 1 : clock;
        const float house = b.right - 40;
        fClock.Set(house - 128, 14, house - 32, 52);
        Plate(v, fClock, 7);
        Words(v, shown, (fClock.left + fClock.right) / 2, 31, 90, 14.0f, true, rgb_color{ 255, 236, 170, 255 });
        Words(v, date, (fClock.left + fClock.right) / 2, 46, 90, 10.5f, false, rgb_color{ 255, 255, 255, 255 });

        // the pier
        Pier(v, b);
        Lighthouse(v, house, b);

        // the tray, left of the sign
        const float trayRight = PaintTray(v, fClock.left - 10);
        v->SetDrawingMode(B_OP_ALPHA);
        v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);

        // the menu: a ship's wheel
        fLaunch.Set(4, 12, 84, b.bottom);
        Wheel(v, BPoint(44, 52), gOpenMenu.IsValid());
        Words(v, "Menu", 44, b.bottom - 8, 76, 12.0f, true, rgb_color{ 255, 255, 255, 255 });

        // a boat for each program
        const float from = fLaunch.right + 10, room = trayRight - 14 - from;
        const float width = fTasks.empty() ? 0 : std::floor(std::min(128.0f, room / fTasks.size()));
        for (size_t i = 0; i < fTasks.size(); ++i) {
            const Task& task = fTasks[i];
            const float middle = from + (i + 0.5f) * width;
            Boat(v, task, middle, std::min(width - 6.0f, 96.0f), static_cast<int>(i));
            if (width >= 40)
                Words(v, task.name.c_str(), middle, b.bottom - 8, width - 8, 12.0f, task.active,
                    task.active ? rgb_color{ 255, 232, 140, 255 } : rgb_color{ 255, 255, 255, 255 });
        }
        Waves(v, b.bottom - 4, 8, 60);
        v->SetDrawingMode(B_OP_COPY);
        fTaskFrom = from;
        fTaskWidth = width;
    }

protected:
    // the tray's items stand on a dark plate over the water
    void TrayGround(BView* v, BRect area) override {
        const float middle = std::floor((Bounds().Height() - 15) / 2) + 7;
        v->SetDrawingMode(B_OP_ALPHA);
        v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        Plate(v, BRect(area.left - 3, middle - 15, area.right + 3, middle + 15), 15);
        v->SetDrawingMode(B_OP_COPY);
    }

private:
    static void Plate(BView* v, BRect r, float round) {
        v->SetHighColor(6, 38, 62, 205);
        v->FillRoundRect(r, round, round);
        v->SetHighColor(160, 220, 240, 220);
        v->SetPenSize(1.5f);
        v->StrokeRoundRect(r, round, round);
        v->SetPenSize(1.0f);
    }

    static void Words(BView* v, const char* text, float middle, float baseline, float width, float size, bool bold,
        rgb_color color) {
        BFont font(bold ? be_bold_font : be_plain_font);
        font.SetSize(size);
        v->SetFont(&font);
        BString shown(text);
        font.TruncateString(&shown, B_TRUNCATE_END, width);
        const float x = std::floor(middle - font.StringWidth(shown.String()) / 2);
        v->SetDrawingMode(B_OP_ALPHA);
        v->SetHighColor(0, 18, 32, 170);
        v->DrawString(shown.String(), BPoint(x + 1, baseline + 1));
        v->SetHighColor(color);
        v->DrawString(shown.String(), BPoint(x, baseline));
    }

    static void Waves(BView* v, float y, float step, uint8 strength) {
        for (int row = 0; row < 2; ++row) {
            v->SetHighColor(214, 242, 252, static_cast<uint8>(strength - row * 25));
            for (float x = row * 23.0f; x < v->Bounds().right; x += step + 46) {
                const float at = y + row * 9 + std::fmod(x * 0.13f, 5.0f);
                v->StrokeBezier(std::array<BPoint, 4>{ BPoint(x, at), BPoint(x + 6, at - 3), BPoint(x + 12, at - 3),
                    BPoint(x + 18, at) }.data());
            }
        }
    }

    // the planks along the bar, on posts that stand in the water
    static void Pier(BView* v, BRect b) {
        const float top = 62, bottom = 80;
        for (float x = 20; x < b.right; x += 118) {
            v->SetHighColor(66, 40, 20, 255);
            v->FillRect(BRect(x, bottom - 2, x + 11, b.bottom));
            v->SetHighColor(226, 248, 255, 120);
            v->StrokeEllipse(BPoint(x + 5, b.bottom - 5), 13, 2.5f);
        }
        v->SetDrawingMode(B_OP_COPY);
        BGradientLinear wood(0, top, 0, bottom);
        wood.AddColor(rgb_color{ 196, 144, 92, 255 }, 0.0f);
        wood.AddColor(rgb_color{ 110, 70, 40, 255 }, 255.0f);
        v->FillRect(BRect(0, top, b.right, bottom), wood);
        v->SetDrawingMode(B_OP_ALPHA);
        v->SetHighColor(70, 42, 20, 255);
        for (float x = 31; x < b.right; x += 37) v->StrokeLine(BPoint(x, top + 1), BPoint(x, bottom - 1));
        v->SetHighColor(58, 34, 16, 255);
        v->StrokeLine(BPoint(0, bottom), BPoint(b.right, bottom));
        v->SetHighColor(238, 198, 144, 255);
        v->StrokeLine(BPoint(0, top), BPoint(b.right, top));
        v->SetHighColor(0, 20, 34, 90);
        v->FillRect(BRect(0, bottom + 1, b.right, bottom + 3));
    }

    static void Wheel(BView* v, BPoint at, bool open) {
        v->SetPenSize(5.0f);
        v->SetHighColor(open ? rgb_color{ 226, 176, 92, 255 } : rgb_color{ 134, 84, 44, 255 });
        const float turn = open ? 0.39f : 0.0f;
        for (int k = 0; k < 8; ++k) {
            const float a = k * 0.7854f + turn;
            v->StrokeLine(at, BPoint(at.x + std::cos(a) * 31, at.y + std::sin(a) * 31));
            v->FillEllipse(BPoint(at.x + std::cos(a) * 31, at.y + std::sin(a) * 31), 3.5f, 3.5f);
        }
        v->SetPenSize(6.0f);
        v->SetHighColor(204, 148, 90, 255);
        v->StrokeEllipse(at, 21, 21);
        v->SetPenSize(1.5f);
        v->SetHighColor(74, 42, 18, 255);
        v->StrokeEllipse(at, 24, 24);
        v->StrokeEllipse(at, 18, 18);
        v->SetPenSize(1.0f);
        v->SetHighColor(236, 196, 108, 255);
        v->FillEllipse(at, 7, 7);
        v->SetHighColor(74, 42, 18, 255);
        v->StrokeEllipse(at, 7, 7);
    }

    static void Boat(BView* v, const Task& task, float middle, float wide, int number) {
        static const rgb_color sails[6] = { { 150, 210, 240, 255 }, { 170, 230, 180, 255 }, { 255, 216, 130, 255 },
            { 246, 176, 176, 255 }, { 210, 190, 246, 255 }, { 244, 240, 226, 255 } };
        size_t hash = 0;
        for (const char c : task.name) hash = hash * 31 + static_cast<unsigned char>(c);
        const rgb_color sail = sails[hash % 6];
        const float lift = task.active ? -5.0f : (number % 2) * 1.0f;
        const float half = wide / 2, deck = 51 + lift;
        if (task.active) {
            v->SetHighColor(255, 232, 130, 90);
            v->FillEllipse(BPoint(middle, 62), half + 12, 10);
            v->SetHighColor(255, 240, 170, 130);
            v->FillEllipse(BPoint(middle, 63), half + 2, 5);
        }
        // the mast, its pennant and the sail
        v->SetPenSize(2.5f);
        v->SetHighColor(74, 44, 20, 255);
        v->StrokeLine(BPoint(middle, deck), BPoint(middle, 4 + lift));
        v->SetPenSize(1.0f);
        v->SetHighColor(task.active ? rgb_color{ 255, 206, 60, 255 } : rgb_color{ 224, 80, 66, 255 });
        v->FillTriangle(BPoint(middle + 1, 4 + lift), BPoint(middle + 13, 7 + lift), BPoint(middle + 1, 10 + lift));
        const float s = std::min(22.0f, half - 6);
        const BPoint cloth[6] = { BPoint(middle - s + 3, 11 + lift), BPoint(middle + s - 3, 11 + lift),
            BPoint(middle + s + 3, 27 + lift), BPoint(middle + s, 45 + lift), BPoint(middle - s, 45 + lift),
            BPoint(middle - s - 3, 27 + lift) };
        v->SetHighColor(sail);
        v->FillPolygon(cloth, 6);
        v->SetHighColor(24, 60, 82, 255);
        v->StrokePolygon(cloth, 6);
        // the hull
        const BPoint hull[4] = { BPoint(middle - half, deck), BPoint(middle + half, deck), BPoint(middle + half * 0.68f, 64 + lift),
            BPoint(middle - half * 0.7f, 64 + lift) };
        v->SetHighColor(150, 62, 46, 255);
        v->FillPolygon(hull, 4);
        v->SetHighColor(246, 218, 160, 255);
        v->SetPenSize(2.0f);
        v->StrokeLine(BPoint(middle - half * 0.9f, deck + 4), BPoint(middle + half * 0.9f, deck + 4));
        v->SetPenSize(1.0f);
        v->SetHighColor(54, 20, 12, 255);
        v->StrokePolygon(hull, 4);
        v->SetHighColor(232, 250, 255, 170);
        v->StrokeEllipse(BPoint(middle, 65 + lift), half * 0.84f, 2.5f);
        if (task.icon != nullptr) {
            v->SetDrawingMode(B_OP_ALPHA);
            v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            v->DrawBitmap(task.icon, task.icon->Bounds(), BRect(middle - 12, 16 + lift, middle + 11, 39 + lift),
                B_FILTER_BITMAP_BILINEAR);
        }
    }

    // at the screen's right end, with its beam out over the water
    static void Lighthouse(BView* v, float x, BRect b) {
        v->SetHighColor(255, 244, 170, 50);
        v->FillTriangle(BPoint(x - 2, 17), BPoint(x - 150, 0), BPoint(x - 150, 30));
        const BPoint tower[4] = { BPoint(x - 22, b.bottom), BPoint(x - 12, 28), BPoint(x + 12, 28), BPoint(x + 22, b.bottom) };
        v->SetHighColor(244, 240, 232, 255);
        v->FillPolygon(tower, 4);
        v->SetHighColor(216, 70, 58, 255);
        for (const float y : { 40.0f, 66.0f }) {
            const float up = 12 + (y - 28) * 0.14f, down = 12 + (y + 11 - 28) * 0.14f;
            const BPoint band[4] = { BPoint(x - up, y), BPoint(x + up, y), BPoint(x + down, y + 11), BPoint(x - down, y + 11) };
            v->FillPolygon(band, 4);
        }
        v->SetHighColor(48, 62, 72, 255);
        v->StrokePolygon(tower, 4);
        v->SetHighColor(255, 228, 110, 255);
        v->FillRect(BRect(x - 9, 12, x + 9, 27));
        v->SetHighColor(48, 62, 72, 255);
        v->StrokeRect(BRect(x - 9, 12, x + 9, 27));
        v->SetHighColor(216, 70, 58, 255);
        v->FillTriangle(BPoint(x - 14, 12), BPoint(x, 2), BPoint(x + 14, 12));
    }
};

static BView* NewOceanTaskbar(BRect frame) { return new OceanTaskbarView(frame); }

} // namespace qnx

#endif // HDESKTOP_OCEAN_THEME_H

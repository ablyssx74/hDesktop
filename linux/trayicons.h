// Sharp tray icons from small pictures.
// A tray item that comes with no icon name only hands over a small picture (a Windows program's under Wine has 16 pixels
// of icon in 20), which looks blocky once the dock enlarges it. When large artwork that looks like the picture is at hand
// (an icon of the program, an .ico file next to it, an icon of the theme), that is drawn instead; a badge the program put
// in a corner of its picture is kept. Without such artwork the picture is enlarged more smoothly.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib.h>

namespace trayicons {

using Surface = std::shared_ptr<cairo_surface_t>;

inline Surface Wrap(cairo_surface_t* s) {
    if (s == nullptr) return nullptr;
    return Surface(s, [](cairo_surface_t* p) { cairo_surface_destroy(p); });
}

inline Surface NewSurface(int w, int h) { return Wrap(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h)); }

inline uint32_t* Row(cairo_surface_t* s, int y) {
    return reinterpret_cast<uint32_t*>(cairo_image_surface_get_data(s) + y * cairo_image_surface_get_stride(s));
}

// ---- Windows icons ----------------------------------------------------------

// One picture of an icon, as the bytes of a file gdk-pixbuf reads (a PNG, or an .ico holding only this picture).
struct IconPicture {
    int width = 0, bits = 0;
    std::vector<uint8_t> file;
};
using IconSet = std::vector<IconPicture>;    // the sizes of one icon

inline IconPicture MakePicture(const uint8_t* entry, const uint8_t* image, size_t length) {
    IconPicture picture;
    picture.width = entry[0] ? entry[0] : 256;
    picture.bits = entry[6] | (entry[7] << 8);
    if (length > 8 && memcmp(image, "\x89PNG", 4) == 0) {
        picture.file.assign(image, image + length);
        return picture;
    }
    const uint8_t header[6] = {0, 0, 1, 0, 1, 0};    // a bitmap: give it the header of an .ico file
    picture.file.assign(header, header + 6);
    picture.file.insert(picture.file.end(), entry, entry + 8);
    for (int i = 0; i < 4; ++i) picture.file.push_back((length >> (8 * i)) & 0xff);
    const uint8_t offset[4] = {22, 0, 0, 0};
    picture.file.insert(picture.file.end(), offset, offset + 4);
    picture.file.insert(picture.file.end(), image, image + length);
    return picture;
}

// The icons of an .ico file (one) or of a Windows program's resources (in their order, the first is the program's).
inline std::vector<IconSet> ReadIcons(const uint8_t* data, uint64_t size, size_t most = 48) {
    std::vector<IconSet> icons;
    auto fits = [size](uint64_t at, uint64_t count) { return at <= size && count <= size - at; };
    auto word = [&](uint64_t at) -> uint32_t { return fits(at, 2) ? data[at] | (data[at + 1] << 8) : 0; };
    auto dword = [&](uint64_t at) -> uint32_t { return word(at) | (word(at + 2) << 16); };
    if (word(0) == 0 && word(2) == 1) {                            // an .ico file
        IconSet set;
        for (uint32_t i = 0; i < word(4) && i < 64; ++i) {
            const uint64_t e = 6 + i * 16;
            if (!fits(e, 16)) break;
            const uint32_t length = dword(e + 8), at = dword(e + 12);
            if (length != 0 && fits(at, length)) set.push_back(MakePicture(data + e, data + at, length));
        }
        if (!set.empty()) icons.push_back(std::move(set));
        return icons;
    }
    if (word(0) != 0x5a4d) return icons;
    const uint64_t pe = dword(0x3c);
    if (dword(pe) != 0x4550) return icons;
    const uint32_t sections = word(pe + 6), optionalSize = word(pe + 20);
    const uint64_t optional = pe + 24;
    const uint32_t resourceRva = dword(optional + (word(optional) == 0x20b ? 112 : 96) + 2 * 8);
    auto offsetOf = [&](uint32_t rva) -> uint64_t {
        for (uint32_t i = 0; i < sections; ++i) {
            const uint64_t s = optional + optionalSize + i * 40;
            const uint32_t address = dword(s + 12), raw = dword(s + 16);
            if (rva >= address && rva - address < raw) return static_cast<uint64_t>(dword(s + 20)) + (rva - address);
        }
        return 0;
    };
    const uint64_t root = resourceRva ? offsetOf(resourceRva) : 0;
    if (root == 0) return icons;
    auto count = [&](uint64_t directory) -> uint32_t { return word(directory + 12) + word(directory + 14); };
    // the entry of a resource directory with this id, or the one at a position when id < 0
    auto entry = [&](uint64_t directory, int id, uint32_t position = 0) -> uint32_t {
        for (uint32_t i = 0; i < count(directory); ++i) {
            const uint64_t e = directory + 16 + i * 8;
            if (!fits(e, 8)) break;
            if (id < 0 ? i == position : dword(e) == static_cast<uint32_t>(id)) return dword(e + 4);
        }
        return 0;
    };
    // the bytes behind a directory entry of a name (its first language)
    auto bytes = [&](uint32_t next, uint64_t& at, uint32_t& length) -> bool {
        if (!(next & 0x80000000u)) return false;
        next = entry(root + (next & 0x7fffffffu), -1);
        if (next == 0 || (next & 0x80000000u)) return false;
        at = offsetOf(dword(root + next));
        length = dword(root + next + 4);
        return at != 0 && length != 0 && fits(at, length);
    };
    const uint32_t groups = entry(root, 14), images = entry(root, 3);     // RT_GROUP_ICON, RT_ICON
    if (!(groups & 0x80000000u) || !(images & 0x80000000u)) return icons;
    const uint64_t groupDirectory = root + (groups & 0x7fffffffu);
    for (uint32_t g = 0; g < count(groupDirectory) && icons.size() < most; ++g) {
        uint64_t group = 0;
        uint32_t groupLength = 0;
        if (!bytes(entry(groupDirectory, -1, g), group, groupLength)) continue;
        IconSet set;
        for (uint32_t i = 0; i < word(group + 4) && i < 64 && 6 + (i + 1) * 14 <= groupLength; ++i) {
            const uint64_t e = group + 6 + i * 14;
            uint64_t image = 0;
            uint32_t length = 0;
            if (bytes(entry(root + (images & 0x7fffffffu), static_cast<int>(word(e + 12))), image, length))
                set.push_back(MakePicture(data + e, data + image, length));
        }
        if (!set.empty()) icons.push_back(std::move(set));
    }
    return icons;
}

inline std::vector<IconSet> ReadIconFile(const std::string& path) {
    GMappedFile* file = g_mapped_file_new(path.c_str(), FALSE, nullptr);
    if (file == nullptr) return {};
    std::vector<IconSet> icons = ReadIcons(reinterpret_cast<const uint8_t*>(g_mapped_file_get_contents(file)),
        g_mapped_file_get_length(file));
    g_mapped_file_unref(file);
    return icons;
}

// The largest, most colorful picture of an icon.
inline const IconPicture* Largest(const IconSet& set) {
    const IconPicture* best = nullptr;
    for (const IconPicture& p : set)
        if (best == nullptr || p.width * 64 + p.bits > best->width * 64 + best->bits) best = &p;
    return best;
}

inline Surface Decode(const std::vector<uint8_t>& file) {
    GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
    bool good = gdk_pixbuf_loader_write(loader, file.data(), file.size(), nullptr);
    good = gdk_pixbuf_loader_close(loader, nullptr) && good;
    GdkPixbuf* pb = good ? gdk_pixbuf_loader_get_pixbuf(loader) : nullptr;
    Surface result;
    if (pb != nullptr) {
        const int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
        const int stride = gdk_pixbuf_get_rowstride(pb), n = gdk_pixbuf_get_n_channels(pb);
        const bool alpha = gdk_pixbuf_get_has_alpha(pb);
        const guchar* px = gdk_pixbuf_get_pixels(pb);
        result = NewSurface(w, h);
        for (int y = 0; y < h; ++y) {
            const guchar* s = px + y * stride;
            uint32_t* d = Row(result.get(), y);
            for (int x = 0; x < w; ++x, s += n) {
                const uint32_t a = alpha ? s[3] : 255;
                d[x] = (a << 24) | ((s[0] * a / 255) << 16) | ((s[1] * a / 255) << 8) | (s[2] * a / 255);
            }
        }
        cairo_surface_mark_dirty(result.get());
    }
    g_object_unref(loader);
    return result;
}

// ---- Comparing pictures -----------------------------------------------------

struct Box { int x = 0, y = 0, w = 0, h = 0; };

// The part of a picture that shows something.
inline Box Content(cairo_surface_t* s) {
    cairo_surface_flush(s);
    const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    int left = w, top = h, right = -1, bottom = -1;
    for (int y = 0; y < h; ++y) {
        const uint32_t* row = Row(s, y);
        for (int x = 0; x < w; ++x) {
            if ((row[x] >> 24) <= 40) continue;
            left = std::min(left, x); right = std::max(right, x);
            top = std::min(top, y); bottom = std::max(bottom, y);
        }
    }
    if (right < 0) return Box();
    return Box{left, top, right - left + 1, bottom - top + 1};
}

constexpr int kGrid = 16;
using Sample = std::vector<float>;    // kGrid x kGrid premultiplied ARGB, 0..1

// A part of a picture averaged down (or spread) to the comparing grid.
inline Sample Take(cairo_surface_t* s, const Box& box) {
    Sample out(kGrid * kGrid * 4, 0.0f);
    if (box.w <= 0 || box.h <= 0) return out;
    const double stepX = static_cast<double>(box.w) / kGrid, stepY = static_cast<double>(box.h) / kGrid;
    for (int gy = 0; gy < kGrid; ++gy) {
        const double y0 = box.y + gy * stepY, y1 = y0 + stepY;
        for (int gx = 0; gx < kGrid; ++gx) {
            const double x0 = box.x + gx * stepX, x1 = x0 + stepX;
            double sum[4] = {0, 0, 0, 0}, area = 0;
            for (int y = static_cast<int>(y0); y < std::ceil(y1 - 1e-9); ++y) {
                const uint32_t* row = Row(s, y);
                const double ky = std::min<double>(y1, y + 1) - std::max<double>(y0, y);
                for (int x = static_cast<int>(x0); x < std::ceil(x1 - 1e-9); ++x) {
                    const double k = ky * (std::min<double>(x1, x + 1) - std::max<double>(x0, x));
                    for (int c = 0; c < 4; ++c) sum[c] += k * ((row[x] >> (24 - 8 * c)) & 0xff);
                    area += k;
                }
            }
            for (int c = 0; c < 4 && area > 0; ++c) out[(gy * kGrid + gx) * 4 + c] = static_cast<float>(sum[c] / area / 255.0);
        }
    }
    return out;
}

// Large artwork with the samples it is known by (its own, and those of the small sizes drawn by hand for it).
struct Artwork {
    Surface large;
    Box box;
    std::vector<Sample> samples;
};

// A sample softened, so that pictures drawn by hand and pictures scaled down are told apart by their shapes and colors
// rather than by single pixels.
inline Sample Soften(const Sample& s) {
    Sample out(s.size(), 0.0f);
    for (int y = 0; y < kGrid; ++y) {
        for (int x = 0; x < kGrid; ++x) {
            for (int c = 0; c < 4; ++c) {
                float sum = 0, weight = 0;
                for (int j = -1; j <= 1; ++j) {
                    for (int i = -1; i <= 1; ++i) {
                        const int u = x + i, v = y + j;
                        if (u < 0 || v < 0 || u >= kGrid || v >= kGrid) continue;
                        const float k = (i ? 1 : 2) * (j ? 1 : 2);
                        sum += k * s[(v * kGrid + u) * 4 + c];
                        weight += k;
                    }
                }
                out[(y * kGrid + x) * 4 + c] = sum / weight;
            }
        }
    }
    return out;
}

inline Sample Shape(cairo_surface_t* s, const Box& box) { return Soften(Take(s, box)); }

// A picture made small the rough way, taking single pixels: some programs make their tray pictures so.
inline Surface Pick(cairo_surface_t* s, int n) {
    cairo_surface_flush(s);
    const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    Surface out = NewSurface(n, n);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) Row(out.get(), y)[x] = Row(s, y * h / n)[x * w / n];
    cairo_surface_mark_dirty(out.get());
    return out;
}

inline void AddSamples(Artwork& art, cairo_surface_t* picture) {
    const Box box = Content(picture);
    if (box.w <= 0) return;
    art.samples.push_back(Shape(picture, box));
    if (cairo_image_surface_get_width(picture) <= 16) return;
    const Surface picked = Pick(picture, 16);
    const Box pickedBox = Content(picked.get());
    if (pickedBox.w > 0) art.samples.push_back(Shape(picked.get(), pickedBox));
}

// Where badges go: the bottom right part from this cell of the grid on is left out of a comparison.
struct Corner { int x, y; };
constexpr Corner kNoBadge = {kGrid, kGrid}, kBadge = {kGrid * 3 / 8, kGrid * 3 / 8},
    kBigBadge = {2, 5};                       // (a count of two digits covers most of a small icon)

// How far two samples are apart, 0 (the same) to 1.
inline double Distance(const Sample& a, const Sample& b, const Corner& out) {
    double sum = 0;
    int n = 0;
    for (int y = 0; y < kGrid; ++y) {
        for (int x = 0; x < kGrid; ++x) {
            if (x >= out.x && y >= out.y) continue;
            for (int c = 0; c < 4; ++c) sum += std::fabs(a[(y * kGrid + x) * 4 + c] - b[(y * kGrid + x) * 4 + c]);
            n += 4;
        }
    }
    return sum / n;
}


inline Artwork MakeArtwork(const Surface& large) {
    Artwork art;
    if (!large) return art;
    art.box = Content(large.get());
    if (art.box.w <= 0) return art;
    art.large = large;
    AddSamples(art, large.get());
    return art;
}

inline Artwork MakeArtwork(const IconSet& set) {
    const IconPicture* largest = Largest(set);
    if (largest == nullptr || largest->width < 48) return Artwork();
    Artwork art = MakeArtwork(Decode(largest->file));
    if (!art.large) return art;
    for (const IconPicture& p : set) {
        if (p.width > 64 || p.bits < 8) continue;
        const Surface small = Decode(p.file);
        if (small) AddSamples(art, small.get());
    }
    return art;
}

struct Match {
    const Artwork* art = nullptr;
    double distance = 1;
    bool badge = false;       // only alike beside a badge, which starts here:
    Corner corner = kNoBadge;
};

constexpr double kAlike = 0.048, kAlikeBesideBadge = 0.045, kSurelyAlike = 0.03;

// Is this artwork a better find than the one so far? Of two about equally close, the finer one is.
inline bool Closer(const Artwork* art, double distance, const Match& so) {
    if (so.art == nullptr || distance < so.distance - 0.003) return true;
    return distance <= so.distance + 0.003 && art->box.w > so.art->box.w;
}

inline Match Find(cairo_surface_t* small, const std::vector<const Artwork*>& candidates) {
    Match whole, beside, big;
    big.badge = beside.badge = true;
    beside.corner = kBadge;
    big.corner = kBigBadge;
    const Box box = Content(small);
    if (box.w < 6 || box.h < 6) return Match();
    const Sample wanted = Shape(small, box);
    const double shape = static_cast<double>(box.w) / box.h;
    for (const Artwork* art : candidates) {
        if (art == nullptr || !art->large) continue;
        const double other = static_cast<double>(art->box.w) / art->box.h;
        if (other / shape > 1.25 || shape / other > 1.25) continue;
        for (const Sample& s : art->samples) {
            for (Match* match : {&whole, &beside, &big}) {
                const double d = Distance(wanted, s, match->corner);
                if (Closer(art, d, *match)) { match->art = art; match->distance = d; }
            }
        }
    }
    // The less of a picture is compared, the more alike it has to be.
    if (whole.art != nullptr && whole.distance <= kAlike) return whole;
    if (beside.art != nullptr && beside.distance <= kSurelyAlike) return beside;
    if (big.art != nullptr && big.distance <= kSurelyAlike) return big;
    if (beside.art != nullptr && beside.distance <= kAlikeBesideBadge) return beside;
    Match none;
    none.distance = whole.distance;
    return none;
}

// ---- Enlarging --------------------------------------------------------------

// A small picture enlarged smoothly: colors are spread into the clear pixels (no dark rim), it is interpolated with a
// cubic curve, and the edge is drawn in again.
inline Surface Enlarge(cairo_surface_t* small, int px) {
    cairo_surface_flush(small);
    const int w = cairo_image_surface_get_width(small), h = cairo_image_surface_get_height(small);
    std::vector<float> color(w * h * 3, 0.0f), alpha(w * h, 0.0f);
    std::vector<char> known(w * h, 0);
    for (int y = 0; y < h; ++y) {
        const uint32_t* row = Row(small, y);
        for (int x = 0; x < w; ++x) {
            const int at = y * w + x;
            const float a = (row[x] >> 24) / 255.0f;
            alpha[at] = a;
            if (a <= 0) continue;
            for (int c = 0; c < 3; ++c) color[at * 3 + c] = std::min(1.0f, ((row[x] >> (16 - 8 * c)) & 0xff) / 255.0f / a);
            known[at] = 1;
        }
    }
    for (int pass = 0; pass < 3; ++pass) {
        std::vector<char> next = known;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (known[y * w + x]) continue;
                float sum[3] = {0, 0, 0};
                int n = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int u = x + dx, v = y + dy;
                        if (u < 0 || v < 0 || u >= w || v >= h || !known[v * w + u]) continue;
                        for (int c = 0; c < 3; ++c) sum[c] += color[(v * w + u) * 3 + c];
                        ++n;
                    }
                }
                if (n == 0) continue;
                for (int c = 0; c < 3; ++c) color[(y * w + x) * 3 + c] = sum[c] / n;
                next[y * w + x] = 1;
            }
        }
        known = next;
    }
    auto curve = [](double t) {                 // Catmull-Rom
        t = std::fabs(t);
        if (t < 1) return 1.5 * t * t * t - 2.5 * t * t + 1;
        if (t < 2) return -0.5 * t * t * t + 2.5 * t * t - 4 * t + 2;
        return 0.0;
    };
    const double scale = std::min(static_cast<double>(px) / w, static_cast<double>(px) / h);
    const double left = (px - w * scale) / 2, top = (px - h * scale) / 2;
    const double firm = std::min(1.8, std::max(1.0, scale * 0.45));
    Surface result = NewSurface(px, px);
    for (int y = 0; y < px; ++y) {
        uint32_t* row = Row(result.get(), y);
        const double sy = (y + 0.5 - top) / scale - 0.5;
        for (int x = 0; x < px; ++x) {
            const double sx = (x + 0.5 - left) / scale - 0.5;
            double a = 0, rgb[3] = {0, 0, 0};
            for (int j = -1; j <= 2; ++j) {
                const int v = static_cast<int>(std::floor(sy)) + j;
                const double ky = curve(sy - v);
                const int cv = std::clamp(v, 0, h - 1);
                for (int i = -1; i <= 2; ++i) {
                    const int u = static_cast<int>(std::floor(sx)) + i;
                    const double k = ky * curve(sx - u);
                    const int cu = std::clamp(u, 0, w - 1);
                    if (u >= 0 && u < w && v >= 0 && v < h) a += k * alpha[cv * w + cu];
                    for (int c = 0; c < 3; ++c) rgb[c] += k * color[(cv * w + cu) * 3 + c];
                }
            }
            a = std::clamp((std::clamp(a, 0.0, 1.0) - 0.5) * firm + 0.5, 0.0, 1.0);
            uint32_t pixel = static_cast<uint32_t>(a * 255 + 0.5) << 24;
            for (int c = 0; c < 3; ++c)
                pixel |= static_cast<uint32_t>(std::clamp(rgb[c], 0.0, 1.0) * a * 255 + 0.5) << (16 - 8 * c);
            row[x] = pixel;
        }
    }
    cairo_surface_mark_dirty(result.get());
    return result;
}

// The artwork drawn where the small picture shows its own, with the badge of the small picture on top.
inline Surface Compose(cairo_surface_t* small, const Match& match, int px) {
    const Box box = Content(small);
    const double w = cairo_image_surface_get_width(small), h = cairo_image_surface_get_height(small);
    const double scale = std::min(px / w, px / h);
    // The margin a tray picture has around its icon is only kept in part: the artwork would look small beside others.
    const double grow = std::min(0.94 * px / (std::max(box.w, box.h) * scale), 1.15);
    const double width = box.w * scale * grow, height = box.h * scale * grow;
    const double x = (px - width) / 2, y = (px - height) / 2;
    Surface result = NewSurface(px, px);
    cairo_t* cr = cairo_create(result.get());
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, width / match.art->box.w, height / match.art->box.h);
    cairo_set_source_surface(cr, match.art->large.get(), -match.art->box.x, -match.art->box.y);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_rectangle(cr, 0, 0, match.art->box.w, match.art->box.h);
    cairo_fill(cr);
    cairo_restore(cr);
    if (match.badge) {
        // where the picture and the artwork really differ: the badge
        const Sample mine = Shape(small, box);
        const Corner from = match.corner;
        int left = kGrid, top = kGrid, right = -1, bottom = -1;
        const Sample* theirs = &match.art->samples[0];
        for (const Sample& s : match.art->samples)
            if (Distance(mine, s, from) < Distance(mine, *theirs, from)) theirs = &s;
        for (int gy = from.y; gy < kGrid; ++gy) {
            for (int gx = from.x; gx < kGrid; ++gx) {
                double d = 0;
                for (int c = 0; c < 4; ++c) d += std::fabs(mine[(gy * kGrid + gx) * 4 + c] - (*theirs)[(gy * kGrid + gx) * 4 + c]);
                if (d / 4 < 0.12) continue;
                left = std::min(left, gx); right = std::max(right, gx);
                top = std::min(top, gy); bottom = std::max(bottom, gy);
            }
        }
        if (right >= 0) {
            const double cell = width / kGrid, cellY = height / kGrid;
            const double bx = x + left * cell, by = y + top * cellY;
            const double bw = (right - left + 1) * cell, bh = (bottom - top + 1) * cellY, r = std::min(bw, bh) * 0.35;
            const Surface large = Enlarge(small, std::max(1, static_cast<int>(px * grow + 0.5)));
            const double offset = (px - px * grow) / 2;
            cairo_new_path(cr);
            cairo_arc(cr, bx + bw - r, by + r, r, -G_PI / 2, 0);
            cairo_arc(cr, bx + bw - r, by + bh - r, r, 0, G_PI / 2);
            cairo_arc(cr, bx + r, by + bh - r, r, G_PI / 2, G_PI);
            cairo_arc(cr, bx + r, by + r, r, G_PI, G_PI * 1.5);
            cairo_close_path(cr);
            cairo_clip(cr);
            cairo_set_source_surface(cr, large.get(), offset, offset);
            cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
            cairo_paint(cr);
        }
    }
    cairo_destroy(cr);
    return result;
}

}  // namespace trayicons

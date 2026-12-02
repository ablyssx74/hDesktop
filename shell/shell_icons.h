// Pictures from the bytes of an icon file (HVIF, SVG or an image the translators know): the taskbars' program icons.
#ifndef SHELL_SHELL_ICONS_H
#define SHELL_SHELL_ICONS_H

#include <Bitmap.h>
#include <Entry.h>
#include <TranslationUtils.h>
#include <dlfcn.h>
#include <string.h>
#include <vector>
#include <string>
#include <SupportDefs.h>

// SVG pictures are drawn by librsvg, which is loaded when one is there to draw: the package is not required.
struct SvgLibrary {
    bool tried = false, ok = false;
    void* (*newFromData)(const unsigned char*, size_t, void**) = nullptr;
    int (*renderDocument)(void*, void*, const double*, void**) = nullptr;
    void (*unref)(void*) = nullptr;
    void* (*surfaceCreate)(int, int, int) = nullptr;
    void* (*create)(void*) = nullptr;
    void (*destroy)(void*) = nullptr;
    void (*surfaceDestroy)(void*) = nullptr;
    void (*surfaceFlush)(void*) = nullptr;
    unsigned char* (*surfaceData)(void*) = nullptr;
    int (*surfaceStride)(void*) = nullptr;
};

static const SvgLibrary* LoadSvgLibrary() {
    static SvgLibrary library;
    static BLocker lock("hDesktop svg");
    BAutolock locked(lock);
    if (!library.tried) {
        void* rsvg = dlopen("librsvg-2.so.2", RTLD_NOW | RTLD_GLOBAL);
        void* cairo = dlopen("libcairo.so.2", RTLD_NOW | RTLD_GLOBAL);
        void* gobject = dlopen("libgobject-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        // (not installed yet: looked for again the next time, so that installing it is enough)
        if (rsvg == nullptr || cairo == nullptr || gobject == nullptr) return nullptr;
        library.tried = true;
        auto find = [](void* image, const char* name) { return dlsym(image, name); };
        library.newFromData = reinterpret_cast<void* (*)(const unsigned char*, size_t, void**)>(find(rsvg, "rsvg_handle_new_from_data"));
        library.renderDocument = reinterpret_cast<int (*)(void*, void*, const double*, void**)>(find(rsvg, "rsvg_handle_render_document"));
        library.unref = reinterpret_cast<void (*)(void*)>(find(gobject, "g_object_unref"));
        library.surfaceCreate = reinterpret_cast<void* (*)(int, int, int)>(find(cairo, "cairo_image_surface_create"));
        library.create = reinterpret_cast<void* (*)(void*)>(find(cairo, "cairo_create"));
        library.destroy = reinterpret_cast<void (*)(void*)>(find(cairo, "cairo_destroy"));
        library.surfaceDestroy = reinterpret_cast<void (*)(void*)>(find(cairo, "cairo_surface_destroy"));
        library.surfaceFlush = reinterpret_cast<void (*)(void*)>(find(cairo, "cairo_surface_flush"));
        library.surfaceData = reinterpret_cast<unsigned char* (*)(void*)>(find(cairo, "cairo_image_surface_get_data"));
        library.surfaceStride = reinterpret_cast<int (*)(void*)>(find(cairo, "cairo_image_surface_get_stride"));
        library.ok = library.newFromData && library.renderDocument && library.unref && library.surfaceCreate && library.create
            && library.destroy && library.surfaceDestroy && library.surfaceFlush && library.surfaceData && library.surfaceStride;
    }
    return library.ok ? &library : nullptr;
}

static bool LooksLikeSvg(const std::vector<uint8>& data) {
    if (data.empty() || data[0] == 0) return false;
    const std::string start(reinterpret_cast<const char*>(data.data()), std::min<size_t>(data.size(), 4096));
    const size_t first = start.find_first_not_of(" \t\r\n\xef\xbb\xbf");
    return first != std::string::npos && start[first] == '<' && start.find("<svg") != std::string::npos;
}

// An SVG picture drawn into the bitmap (B_RGBA32, square), keeping its shape.
static bool DrawSvg(const std::vector<uint8>& data, BBitmap* bitmap, int size) {
    const SvgLibrary* svg = LoadSvgLibrary();
    if (svg == nullptr) return false;
    void* handle = svg->newFromData(data.data(), data.size(), nullptr);
    if (handle == nullptr) return false;
    void* surface = svg->surfaceCreate(0 /* ARGB32 */, size, size);
    void* cairo = surface != nullptr ? svg->create(surface) : nullptr;
    bool drawn = false;
    if (cairo != nullptr) {
        const double viewport[4] = { 0, 0, static_cast<double>(size), static_cast<double>(size) };
        drawn = svg->renderDocument(handle, cairo, viewport, nullptr) != 0;
        svg->destroy(cairo);
    }
    if (drawn) {
        svg->surfaceFlush(surface);
        const unsigned char* from = svg->surfaceData(surface);
        const int stride = svg->surfaceStride(surface);
        drawn = from != nullptr && stride >= size * 4;
        for (int y = 0; drawn && y < size; ++y) {
            const uint8* in = from + y * stride;
            uint8* out = static_cast<uint8*>(bitmap->Bits()) + y * bitmap->BytesPerRow();
            for (int x = 0; x < size; ++x, in += 4, out += 4) {
                // (cairo's colours are multiplied by their opacity, a BBitmap's are not)
                const unsigned alpha = in[3];
                for (int c = 0; c < 3; ++c)
                    out[c] = alpha == 0 ? 0 : static_cast<uint8>(std::min(255u, (in[c] * 255u + alpha / 2) / alpha));
                out[3] = static_cast<uint8>(alpha);
            }
        }
    }
    if (surface != nullptr) svg->surfaceDestroy(surface);
    svg->unref(handle);
    return drawn;
}

// A picture from the bytes of a file: an HVIF icon (as Icon-O-Matic exports one), an SVG picture, or an image the
// translators know (PNG and others), at size x size.
static BBitmap* BitmapFromIconData(const std::vector<uint8>& data, int size) {
    if (data.size() < 4) return nullptr;
    BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
    if (bitmap->InitCheck() != B_OK) {
        delete bitmap;
        return nullptr;
    }
    if (memcmp(data.data(), "ncif", 4) == 0) {
        if (BIconUtils::GetVectorIcon(data.data(), data.size(), bitmap) == B_OK) return bitmap;
        delete bitmap;
        return nullptr;
    }
    if (LooksLikeSvg(data)) {
        if (DrawSvg(data, bitmap, size)) return bitmap;
        delete bitmap;
        return nullptr;
    }
    BMemoryIO stream(data.data(), data.size());
    BBitmap* image = BTranslationUtils::GetBitmap(&stream);
    // (a picture with a palette or in shades of grey, as some PNG files are, is turned into full colours)
    if (image != nullptr && image->ColorSpace() != B_RGBA32 && image->ColorSpace() != B_RGB32) {
        BBitmap* full = new BBitmap(image->Bounds(), B_RGBA32);
        if (full->InitCheck() != B_OK || full->ImportBits(image) != B_OK) {
            delete full;
            full = nullptr;
        }
        delete image;
        image = full;
    }
    if (image == nullptr) {
        delete image;
        delete bitmap;
        return nullptr;
    }
    // fitted into the square, each pixel the average of the part of the picture it covers
    const int width = image->Bounds().IntegerWidth() + 1, height = image->Bounds().IntegerHeight() + 1;
    const float step = std::max(width, height) / static_cast<float>(size);
    const float left = (size - width / step) / 2.0f, top = (size - height / step) / 2.0f;
    const bool opaque = image->ColorSpace() == B_RGB32;
    for (int y = 0; y < size; ++y) {
        uint8* out = static_cast<uint8*>(bitmap->Bits()) + y * bitmap->BytesPerRow();
        for (int x = 0; x < size; ++x, out += 4) {
            float sum[4] = { 0, 0, 0, 0 };
            const int samples = std::max(1, std::min(8, static_cast<int>(ceilf(step))));
            for (int j = 0; j < samples; ++j) {
                for (int i = 0; i < samples; ++i) {
                    const float sx = (x + (i + 0.5f) / samples - left) * step, sy = (y + (j + 0.5f) / samples - top) * step;
                    if (sx < 0 || sy < 0 || sx >= width || sy >= height) continue;
                    const uint8* in = static_cast<const uint8*>(image->Bits()) + static_cast<int>(sy) * image->BytesPerRow()
                        + static_cast<int>(sx) * 4;
                    const float alpha = opaque ? 255.0f : in[3];
                    for (int c = 0; c < 3; ++c) sum[c] += in[c] * alpha;
                    sum[3] += alpha;
                }
            }
            for (int c = 0; c < 3; ++c) out[c] = sum[3] > 0 ? static_cast<uint8>(sum[c] / sum[3]) : 0;
            out[3] = static_cast<uint8>(sum[3] / (samples * samples));
        }
    }
    delete image;
    return bitmap;
}

#endif

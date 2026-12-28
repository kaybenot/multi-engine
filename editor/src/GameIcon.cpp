#include "GameIcon.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <thread>

#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_surface.h>

#include "StbImage.h"
#include "me/editor/Platform.h"
#include "me/packages/Package.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#elif defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void* pool);
#endif

namespace me::editor {
namespace fs = std::filesystem;

namespace {

// The sizes Windows uses at 100 to 300 % display scaling (16: title bar and lists, 32: taskbar, 48 and 256: folders).
constexpr int kWindowsSizes[] = {16, 20, 24, 32, 40, 48, 64, 96, 256};

SDL_Surface* surfaceOf(const IconPicture& picture) {
    return SDL_CreateSurfaceFrom(picture.size, picture.size, SDL_PIXELFORMAT_RGBA32, const_cast<uint8_t*>(picture.rgba.data()), picture.size * 4);
}

bool pngBytes(const IconPicture& picture, std::vector<uint8_t>& out, std::string* error) {
    SDL_Surface* surface = surfaceOf(picture);
    SDL_IOStream* memory = SDL_IOFromDynamicMem();
    const bool ok = surface && memory && SDL_SavePNG_IO(surface, memory, false);
    if (ok) {
        const auto* bytes = static_cast<const uint8_t*>(
            SDL_GetPointerProperty(SDL_GetIOProperties(memory), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr));
        const Sint64 size = SDL_TellIO(memory);
        if (bytes && size > 0) out.assign(bytes, bytes + size);
    } else if (error) {
        *error = std::string("cannot write a PNG: ") + SDL_GetError();
    }
    if (memory) SDL_CloseIO(memory);
    SDL_DestroySurface(surface);
    return ok;
}

void put16(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
}
void put32(std::vector<uint8_t>& out, uint32_t v) {
    put16(out, v);
    put16(out, v >> 16);
}

// A size of an icon as a 32-bit bitmap: rows from the bottom, BGRA, then a mask with the bits of the transparent pixels.
std::vector<uint8_t> iconBitmap(const IconPicture& picture) {
    const auto n = static_cast<size_t>(picture.size);
    std::vector<uint8_t> out;
    out.reserve(40 + n * n * 4 + (n + 31) / 32 * 4 * n);
    put32(out, 40);
    put32(out, static_cast<uint32_t>(n));
    put32(out, static_cast<uint32_t>(n * 2));  // the colors and the mask
    put16(out, 1);
    put16(out, 32);
    out.resize(40, 0);
    for (size_t y = n; y-- > 0;)
        for (size_t x = 0; x < n; ++x) {
            const uint8_t* p = &picture.rgba[(y * n + x) * 4];
            out.insert(out.end(), {p[2], p[1], p[0], p[3]});
        }
    for (size_t y = n; y-- > 0;) {
        std::vector<uint8_t> row((n + 31) / 32 * 4, 0);
        for (size_t x = 0; x < n; ++x)
            if (picture.rgba[(y * n + x) * 4 + 3] == 0) row[x / 8] = static_cast<uint8_t>(row[x / 8] | (0x80 >> (x % 8)));
        out.insert(out.end(), row.begin(), row.end());
    }
    return out;
}

}  // namespace

bool readIcon(const fs::path& file, IconPicture& out, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    int width = 0, height = 0, channels = 0;
    stbi_uc* pixels = bytes.empty() ? nullptr : stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &channels, 4);
    if (!pixels) {
        if (error) *error = "cannot read the image " + pathToUtf8(file.filename()) + (bytes.empty() ? "" : std::string(": ") + stbi_failure_reason());
        return false;
    }
    const auto w = static_cast<size_t>(width), h = static_cast<size_t>(height), n = std::max(w, h);
    out.size = static_cast<int>(n);
    out.rgba.assign(n * n * 4, 0);
    const size_t left = (n - w) / 2, top = (n - h) / 2;
    for (size_t y = 0; y < h; ++y) std::copy_n(pixels + y * w * 4, w * 4, out.rgba.begin() + static_cast<std::ptrdiff_t>(((top + y) * n + left) * 4));
    stbi_image_free(pixels);
    return true;
}

IconPicture scaledIcon(const IconPicture& picture, int size) {
    if (size == picture.size) return picture;
    const auto from = static_cast<size_t>(picture.size), to = static_cast<size_t>(size);
    // Along one axis: which pixels a new pixel covers, and how much of each.
    struct Part {
        size_t first = 0;
        std::vector<float> weights;
    };
    const double step = static_cast<double>(from) / static_cast<double>(to);
    std::vector<Part> parts(to);
    for (size_t i = 0; i < to; ++i) {
        const double begin = static_cast<double>(i) * step, end = std::min(begin + step, static_cast<double>(from));
        parts[i].first = std::min(static_cast<size_t>(begin), from - 1);
        for (size_t p = parts[i].first; p < from && static_cast<double>(p) < end; ++p) {
            const double covered = std::min(end, static_cast<double>(p + 1)) - std::max(begin, static_cast<double>(p));
            parts[i].weights.push_back(static_cast<float>(std::max(covered, 0.0) / step));
        }
    }
    // Colors count by their opacity, or the colors of transparent pixels would show at the edges.
    std::vector<float> rows(to * from * 4, 0.0f);
    for (size_t y = 0; y < from; ++y)
        for (size_t x = 0; x < to; ++x) {
            float* sum = &rows[(y * to + x) * 4];
            for (size_t k = 0; k < parts[x].weights.size(); ++k) {
                const uint8_t* p = &picture.rgba[(y * from + parts[x].first + k) * 4];
                const float alpha = static_cast<float>(p[3]) * parts[x].weights[k];
                for (size_t c = 0; c < 3; ++c) sum[c] += static_cast<float>(p[c]) * alpha;
                sum[3] += alpha;
            }
        }
    IconPicture out{size, std::vector<uint8_t>(to * to * 4, 0)};
    for (size_t y = 0; y < to; ++y)
        for (size_t x = 0; x < to; ++x) {
            float sum[4] = {};
            for (size_t k = 0; k < parts[y].weights.size(); ++k)
                for (size_t c = 0; c < 4; ++c) sum[c] += rows[((parts[y].first + k) * to + x) * 4 + c] * parts[y].weights[k];
            uint8_t* p = &out.rgba[(y * to + x) * 4];
            if (sum[3] <= 0.0f) continue;
            for (size_t c = 0; c < 3; ++c) p[c] = static_cast<uint8_t>(std::clamp(std::lround(sum[c] / sum[3]), 0L, 255L));
            p[3] = static_cast<uint8_t>(std::clamp(std::lround(sum[3]), 0L, 255L));
        }
    return out;
}

bool writeIconPng(const IconPicture& picture, const fs::path& file, std::string* error) {
    std::vector<uint8_t> bytes;
    if (!pngBytes(picture, bytes, error)) return false;
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out && error) *error = "cannot write " + pathToUtf8(file);
    return static_cast<bool>(out);
}

bool iconResources(const IconPicture& picture, IconResources& out, std::string* error) {
    out = {};
    put16(out.group, 0);
    put16(out.group, 1);  // an icon
    put16(out.group, static_cast<uint32_t>(std::size(kWindowsSizes)));
    for (const int size : kWindowsSizes) {
        const IconPicture scaled = scaledIcon(picture, size);
        std::vector<uint8_t> image;
        if (size < 256) image = iconBitmap(scaled);
        else if (!pngBytes(scaled, image, error)) return false;
        out.group.insert(out.group.end(), {static_cast<uint8_t>(size % 256), static_cast<uint8_t>(size % 256), 0, 0});  // 256 is written as 0
        put16(out.group, 1);
        put16(out.group, 32);
        put32(out.group, static_cast<uint32_t>(image.size()));
        out.images.push_back(std::move(image));
        put16(out.group, static_cast<uint32_t>(out.images.size()));  // the picture's id
    }
    return true;
}

#ifdef _WIN32
bool setExecutableIcon(const fs::path& executable, const IconPicture& picture, std::string* error) {
    IconResources icon;
    if (!iconResources(picture, icon, error)) return false;
    // An antivirus program may hold a new .exe for a moment: tried again
    DWORD code = 0;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(100 << attempt));
        const HANDLE update = BeginUpdateResourceW(executable.c_str(), FALSE);  // FALSE: the other resources (the manifest) stay
        if (!update) {
            code = GetLastError();
            continue;
        }
        const WORD neutral = MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL);
        bool ok = true;
        for (size_t i = 0; i < icon.images.size() && ok; ++i)
            ok = UpdateResourceW(update, MAKEINTRESOURCEW(3) /* RT_ICON */, MAKEINTRESOURCEW(i + 1), neutral, icon.images[i].data(),
                                 static_cast<DWORD>(icon.images[i].size())) != FALSE;
        ok = ok && UpdateResourceW(update, MAKEINTRESOURCEW(14) /* RT_GROUP_ICON */, MAKEINTRESOURCEW(1), neutral, icon.group.data(),
                                   static_cast<DWORD>(icon.group.size())) != FALSE;
        if (!ok) code = GetLastError();
        if (EndUpdateResourceW(update, ok ? FALSE : TRUE) && ok) {
            SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, executable.c_str(), nullptr);  // Explorer drops the picture it remembers
            return true;
        }
        if (ok) code = GetLastError();
    }
    if (error) *error = "Windows cannot change " + pathToUtf8(executable.filename()) + " (error " + std::to_string(code) + ")";
    return false;
}
#elif defined(__APPLE__)
bool setExecutableIcon(const fs::path& executable, const IconPicture& picture, std::string* error) {
    // [[NSWorkspace sharedWorkspace] setIcon:[[NSImage alloc] initWithData:png] forFile:path options:0] through the
    // Objective-C runtime's C functions, as in Platform.cpp
    std::vector<uint8_t> png;
    if (!pngBytes(scaledIcon(picture, 1024), png, error)) return false;
    void* const pool = objc_autoreleasePoolPush();
    using Send = id (*)(id, SEL);
    const auto type = [](const char* name) { return reinterpret_cast<id>(objc_getClass(name)); };
    const std::string file = fs::absolute(executable).lexically_normal().string();
    id data = reinterpret_cast<id (*)(id, SEL, const void*, unsigned long)>(objc_msgSend)(type("NSData"), sel_registerName("dataWithBytes:length:"),
                                                                                        png.data(), static_cast<unsigned long>(png.size()));
    id path = reinterpret_cast<id (*)(id, SEL, const char*)>(objc_msgSend)(type("NSString"), sel_registerName("stringWithUTF8String:"), file.c_str());
    id image = reinterpret_cast<id (*)(id, SEL, id)>(objc_msgSend)(reinterpret_cast<Send>(objc_msgSend)(type("NSImage"), sel_registerName("alloc")),
                                                                    sel_registerName("initWithData:"), data);
    id workspace = reinterpret_cast<Send>(objc_msgSend)(type("NSWorkspace"), sel_registerName("sharedWorkspace"));
    const BOOL ok = image && workspace && path
                        ? reinterpret_cast<BOOL (*)(id, SEL, id, id, unsigned long)>(objc_msgSend)(
                              workspace, sel_registerName("setIcon:forFile:options:"), image, path, 0UL)
                        : NO;
    if (image) reinterpret_cast<void (*)(id, SEL)>(objc_msgSend)(image, sel_registerName("release"));
    objc_autoreleasePoolPop(pool);
    if (ok != YES && error) *error = "the Finder's icon of " + pathToUtf8(executable.filename()) + " cannot be set";
    return ok == YES;
}
#else
bool setExecutableIcon(const fs::path&, const IconPicture&, std::string*) { return true; }
#endif

}  // namespace me::editor

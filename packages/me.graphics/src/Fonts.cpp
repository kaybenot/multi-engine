#include "me/render/Fonts.h"

#include <climits>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <system_error>

#include <imgui.h>

namespace me::render {

namespace {

#include "DejaVuSans.inc"
#ifndef __EMSCRIPTEN__
#include "DejaVuSansMono.inc"
#endif

constexpr float kFontSize = 17.0f;

bool addSystemFont(ImFontAtlas& atlas, std::initializer_list<const char*> candidates) {
    for (const char* path : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec) && atlas.AddFontFromFileTTF(path, kFontSize)) return true;
    }
    return false;
}

template <int N>
ImFont* addEmbeddedFont(ImFontAtlas& atlas, const unsigned char (&data)[N], const char* name, ImFont* mergeInto) {
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.MergeMode = mergeInto != nullptr;
    config.DstFont = mergeInto;
    std::snprintf(config.Name, sizeof(config.Name), "%s", name);
    return atlas.AddFontFromMemoryTTF(const_cast<unsigned char*>(data), N, kFontSize, &config);
}

// mergeInto: only the characters that font does not have
ImFont* addBundledFont(ImFontAtlas& atlas, UiFont which, ImFont* mergeInto = nullptr) {
#ifdef __EMSCRIPTEN__
    if (which == UiFont::Monospace) return mergeInto ? mergeInto : atlas.AddFontDefault();  // no editor in a browser: not worth the download
#else
    if (which == UiFont::Monospace) return addEmbeddedFont(atlas, kDejaVuSansMono, "DejaVuSansMono.ttf", mergeInto);
#endif
    return addEmbeddedFont(atlas, kDejaVuSans, "DejaVuSans.ttf", mergeInto);
}

// The fonts of the UI's atlas (there is one per process). The default ones stay loaded when others replace them.
struct UiFonts {
    ImFont* defaults[2] = {};
    ImFont* chosen[2] = {};
};
UiFonts g_fonts;

bool hasFont(const ImFontAtlas& atlas, const ImFont* font) {
    for (const ImFont* f : atlas.Fonts)
        if (f == font) return font != nullptr;
    return false;
}

// Fonts[0] and Fonts[1] = the fonts in use, then every other one in its order (default fonts that were replaced, fonts
// of game UI documents).
void orderFonts(ImFontAtlas& atlas) {
    for (int i = 1; i >= 0; --i) {
        ImFont* font = g_fonts.chosen[i] ? g_fonts.chosen[i] : g_fonts.defaults[i];
        atlas.Fonts.find_erase(font);
        atlas.Fonts.push_front(font);
    }
}

void replaceFont(ImFontAtlas& atlas, UiFont which, ImFont* font) {
    ImFont*& slot = g_fonts.chosen[static_cast<int>(which)];
    ImFont* old = slot;
    slot = font;
    orderFonts(atlas);  // first: ImGui falls back to Fonts[0] when the font it draws with is removed
    if (old) atlas.RemoveFont(old);
}

}  // namespace

void loadUiFonts(ImFontAtlas& atlas, bool systemFonts) {
    g_fonts = {};
    // Dear ImGui >= 1.92 rasterizes glyphs on demand: every character the font has is available.
    if (!systemFonts || !addSystemFont(atlas, {"C:/Windows/Fonts/segoeui.ttf", "/System/Library/Fonts/SFNS.ttf"})) addBundledFont(atlas, UiFont::Interface);
    g_fonts.defaults[0] = atlas.Fonts.back();
    // Fonts[1]: monospace (code, git history graph)
    if (!systemFonts || !addSystemFont(atlas, {"C:/Windows/Fonts/consola.ttf", "/System/Library/Fonts/Menlo.ttc"})) addBundledFont(atlas, UiFont::Monospace);
    g_fonts.defaults[1] = atlas.Fonts.back();
}

bool setUiFont(ImFontAtlas& atlas, UiFont which, const void* data, size_t size, int face, const char* name) {
    if (!data || size == 0 || size > static_cast<size_t>(INT_MAX) || !hasFont(atlas, g_fonts.defaults[0])) return false;
    void* copy = IM_ALLOC(size);  // the atlas owns it, also when it cannot read it
    std::memcpy(copy, data, size);
    ImFontConfig config;
    config.FontNo = static_cast<ImU32>(face);
    std::snprintf(config.Name, sizeof(config.Name), "%s", name);
    ImFont* font = atlas.AddFontFromMemoryTTF(copy, static_cast<int>(size), kFontSize, &config);
    if (!font) return false;
    addBundledFont(atlas, which, font);
    replaceFont(atlas, which, font);
    return true;
}

void setBundledUiFont(ImFontAtlas& atlas, UiFont which) {
    if (hasFont(atlas, g_fonts.defaults[0])) replaceFont(atlas, which, addBundledFont(atlas, which));
}

void resetUiFont(ImFontAtlas& atlas, UiFont which) {
    if (hasFont(atlas, g_fonts.defaults[0])) replaceFont(atlas, which, nullptr);
}

ImFont* defaultUiFont(const ImFontAtlas& atlas) {
    if (hasFont(atlas, g_fonts.defaults[0])) return g_fonts.defaults[0];
    return atlas.Fonts.empty() ? nullptr : atlas.Fonts[0];  // an atlas without loadUiFonts() (tests)
}

}  // namespace me::render

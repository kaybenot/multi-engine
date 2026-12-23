#include "me/render/Fonts.h"

#include <cstdio>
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
void addEmbeddedFont(ImFontAtlas& atlas, const unsigned char (&data)[N], const char* name) {
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    std::snprintf(config.Name, sizeof(config.Name), "%s", name);
    atlas.AddFontFromMemoryTTF(const_cast<unsigned char*>(data), N, kFontSize, &config);
}

}  // namespace

void loadUiFonts(ImFontAtlas& atlas, bool systemFonts) {
    // Dear ImGui >= 1.92 rasterizes glyphs on demand: every character the font has is available.
    if (!systemFonts || !addSystemFont(atlas, {"C:/Windows/Fonts/segoeui.ttf", "/System/Library/Fonts/SFNS.ttf"}))
        addEmbeddedFont(atlas, kDejaVuSans, "DejaVuSans.ttf");
    // Fonts[1]: monospace (code, git history graph)
    if (systemFonts && addSystemFont(atlas, {"C:/Windows/Fonts/consola.ttf", "/System/Library/Fonts/Menlo.ttc"})) return;
#ifdef __EMSCRIPTEN__
    atlas.AddFontDefault();  // no editor in a browser: not worth the download
#else
    addEmbeddedFont(atlas, kDejaVuSansMono, "DejaVuSansMono.ttf");
#endif
}

}  // namespace me::render

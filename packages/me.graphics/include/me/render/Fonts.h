#pragma once
#include <cstddef>

struct ImFont;
struct ImFontAtlas;

namespace me::render {

// Adds the fonts of the engine's own UI: Fonts[0] = UI font, Fonts[1] = monospace. On Windows and macOS the system's
// UI fonts; everywhere else, and when those are missing, DejaVu Sans, which is compiled in: where Linux distributions
// keep their fonts differs, and Dear ImGui's built-in font has no letters outside Latin-1 (Polish text showed "?").
// systemFonts = false: always the compiled-in ones.
void loadUiFonts(ImFontAtlas& atlas, bool systemFonts = true);

// Replacing one of the two (the editor's Preferences > Appearance). Only between ImGui frames (after Render(), before
// NewFrame()): the previous font is gone afterwards, so keep no ImFont* of Fonts[0] and Fonts[1] across frames.
enum class UiFont { Interface = 0, Monospace = 1 };  // = the index in ImFontAtlas::Fonts
// A TrueType / OpenType file in memory (copied); face: which font of a collection (.ttc). Characters it does not have
// come from the compiled-in DejaVu. False (and nothing changes) when the data cannot be read.
bool setUiFont(ImFontAtlas& atlas, UiFont which, const void* data, size_t size, int face, const char* name);
void setBundledUiFont(ImFontAtlas& atlas, UiFont which);  // the compiled-in DejaVu Sans / DejaVu Sans Mono
void resetUiFont(ImFontAtlas& atlas, UiFont which);       // what loadUiFonts() picked

// The interface font loadUiFonts() picked, also after setUiFont(): what a game's texts without a font of their own are
// drawn with, so a game looks the same in the editor whatever font its user chose.
ImFont* defaultUiFont(const ImFontAtlas& atlas);

}  // namespace me::render

#pragma once

struct ImFontAtlas;

namespace me::render {

// Adds the fonts of the engine's own UI: Fonts[0] = UI font, Fonts[1] = monospace. On Windows and macOS the system's
// UI fonts; everywhere else, and when those are missing, DejaVu Sans, which is compiled in: where Linux distributions
// keep their fonts differs, and Dear ImGui's built-in font has no letters outside Latin-1 (Polish text showed "?").
// systemFonts = false: always the compiled-in ones.
void loadUiFonts(ImFontAtlas& atlas, bool systemFonts = true);

}  // namespace me::render

#pragma once
// Font files for the editor's own UI (Preferences > Appearance): what a file has inside and which fonts are installed
// on this computer. Reads only the few tables it needs, so listing hundreds of fonts takes a moment.
#include <filesystem>
#include <string>
#include <vector>

namespace me::editor {

struct FontFace {
    std::string family;       // "Segoe UI", "Segoe UI Semibold" (UTF-8)
    std::filesystem::path file;
    int index = 0;            // in a collection (.ttc)
    bool bold = false, italic = false;
    int weight = 400;
    bool monospace = false;   // every Latin letter and digit equally wide
};

// The faces of a TrueType / OpenType file (.ttf, .otf, .ttc, .otc) that the editor can draw text with: outlines ImGui
// reads and Latin letters. Empty: another kind of file, a damaged one, only symbols or only bitmaps.
std::vector<FontFace> readFontFile(const std::filesystem::path& file);

// The face to use for a family: not bold, not italic, the weight nearest to regular. Null: no faces.
const FontFace* regularFace(const std::vector<FontFace>& faces);

// Where this system keeps fonts, those of the user included.
std::vector<std::filesystem::path> systemFontFolders();

// One face per family (regularFace) of every font in the folders (with their subfolders), sorted by name.
std::vector<FontFace> listFonts(const std::vector<std::filesystem::path>& folders);

}  // namespace me::editor

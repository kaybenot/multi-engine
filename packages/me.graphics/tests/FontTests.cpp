// The compiled-in UI fonts have every character of the UI's translations (no window, no GPU).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

#include <imgui.h>

#include "me/render/Fonts.h"

namespace fs = std::filesystem;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
}

// Characters above ASCII of a UTF-8 file.
void collect(const fs::path& file, std::set<unsigned>& out) {
    std::ifstream in(file, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        const int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        unsigned code = extra == 3 ? c & 0x07u : extra == 2 ? c & 0x0Fu : extra == 1 ? c & 0x1Fu : c;
        for (int k = 1; k <= extra && i + k < text.size(); ++k) code = (code << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
        if (code > 0x7F && code != 0xFEFF) out.insert(code);
        i += 1 + extra;
    }
}

}  // namespace

int main() {
    const fs::path root = ME_SOURCE_DIR;
    std::set<unsigned> characters = {0x104, 0x105, 0x106, 0x107, 0x118, 0x119, 0x141, 0x142, 0x143, 0x144,   // Ą Ć Ę Ł Ń
                                     0xD3,  0xF3,  0x15A, 0x15B, 0x179, 0x17A, 0x17B, 0x17C};                // Ó Ś Ź Ż
    int files = 0;
    auto addLocales = [&](const fs::path& dir) {
        if (!fs::is_directory(dir)) return;
        for (const auto& entry : fs::directory_iterator(dir)) {
            if (entry.path().extension() != ".json") continue;
            collect(entry.path(), characters);
            ++files;
        }
    };
    addLocales(root / "editor/locales");
    for (const auto& package : fs::directory_iterator(root / "packages")) addLocales(package.path() / "locales");
    check(files > 1, "translations found");

    ImGui::CreateContext();
    ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
    me::render::loadUiFonts(atlas, false);
    check(atlas.Fonts.Size == 2, "a UI font and a monospace font");
    for (ImFont* font : atlas.Fonts) {
        for (unsigned code : characters) {
            char text[64];
            std::snprintf(text, sizeof(text), "%s has U+%04X", font->GetDebugName(), code);
            check(font->IsGlyphInFont(static_cast<ImWchar>(code)), text);
        }
    }
    ImGui::DestroyContext();
    std::printf("font_tests: %zu characters of %d translations, %d failures\n", characters.size(), files, failures);
    return failures ? 1 : 0;
}

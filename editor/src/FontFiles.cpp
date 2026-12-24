#include "FontFiles.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <string_view>
#include <system_error>
#include <tuple>

namespace me::editor {
namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<uint8_t>;

// Big-endian numbers of a table; 0 past its end.
uint32_t u8(const Bytes& b, size_t at) { return at < b.size() ? b[at] : 0u; }
uint32_t u16(const Bytes& b, size_t at) { return (u8(b, at) << 8) | u8(b, at + 1); }
uint32_t u32(const Bytes& b, size_t at) { return (u16(b, at) << 16) | u16(b, at + 2); }
int s16(const Bytes& b, size_t at) { return static_cast<int16_t>(u16(b, at)); }

constexpr uint32_t tag(const char (&t)[5]) {
    return (static_cast<uint32_t>(t[0]) << 24) | (static_cast<uint32_t>(t[1]) << 16) | (static_cast<uint32_t>(t[2]) << 8) | static_cast<uint32_t>(t[3]);
}

class FontFile {
public:
    explicit FontFile(const fs::path& path) : in_(path, std::ios::binary) {
        in_.seekg(0, std::ios::end);
        const std::streamoff end = in_.tellg();
        size_ = in_ && end > 0 ? static_cast<uint64_t>(end) : 0;
    }
    Bytes read(uint64_t offset, uint64_t size) {
        if (offset > size_ || size > size_ - offset) return {};
        Bytes b(static_cast<size_t>(size));
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(offset));
        in_.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(size));
        return in_ ? b : Bytes{};
    }
    uint64_t size() const { return size_; }

private:
    std::ifstream in_;
    uint64_t size_ = 0;
};

void appendUtf8(std::string& out, uint32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// Name 1 (the family as font lists show it: "Segoe UI Semibold" is a family of its own), the English one if there is.
std::string familyName(const Bytes& name) {
    std::string best;
    int bestScore = 0;
    const uint32_t count = u16(name, 2), strings = u16(name, 4);
    for (uint32_t i = 0; i < count; ++i) {
        const size_t r = 6 + i * 12u;
        if (r + 12 > name.size()) break;
        const uint32_t platform = u16(name, r), encoding = u16(name, r + 2), language = u16(name, r + 4);
        if (u16(name, r + 6) != 1) continue;
        const size_t length = u16(name, r + 8), at = strings + static_cast<size_t>(u16(name, r + 10));
        if (at + length > name.size()) continue;
        const bool utf16 = platform == 0 || (platform == 3 && (encoding == 0 || encoding == 1 || encoding == 10));
        const bool roman = platform == 1 && encoding == 0;
        const int score = utf16 ? (platform == 3 && language == 0x409 ? 4 : platform == 0 ? 3 : 2) : roman ? 1 : 0;
        if (score <= bestScore) continue;
        std::string text;
        if (utf16) {
            for (size_t k = 0; k + 1 < length; k += 2) {
                uint32_t c = u16(name, at + k);
                if (c >= 0xD800 && c < 0xDC00 && k + 3 < length) {
                    const uint32_t low = u16(name, at + k + 2);
                    if (low >= 0xDC00 && low < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00), k += 2;
                }
                if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
                if (c >= 0x20) appendUtf8(text, c);
            }
        } else {
            for (size_t k = 0; k < length; ++k)
                if (const uint32_t c = u8(name, at + k); c >= 0x20 && c < 0x7F) text += static_cast<char>(c);
        }
        if (text.empty()) continue;
        best = std::move(text);
        bestScore = score;
    }
    return best;
}

// The glyph of a character in a Unicode subtable (formats 4 and 12, the ones text fonts have). 0: none.
uint32_t glyphIn(const Bytes& cmap, size_t table, uint32_t c) {
    switch (u16(cmap, table)) {
        case 4: {
            const size_t segments = u16(cmap, table + 6) / 2;
            const size_t ends = table + 14, starts = ends + segments * 2 + 2, deltas = starts + segments * 2, offsets = deltas + segments * 2;
            for (size_t i = 0; i < segments; ++i) {
                if (c > u16(cmap, ends + i * 2)) continue;
                const uint32_t start = u16(cmap, starts + i * 2);
                if (c < start) return 0;
                const uint32_t delta = u16(cmap, deltas + i * 2), offset = u16(cmap, offsets + i * 2);
                if (offset == 0) return (c + delta) & 0xFFFF;
                const uint32_t glyph = u16(cmap, offsets + i * 2 + offset + (c - start) * 2u);
                return glyph ? (glyph + delta) & 0xFFFF : 0;
            }
            return 0;
        }
        case 12: {
            const uint32_t groups = u32(cmap, table + 12);
            for (uint32_t i = 0; i < groups; ++i) {
                const size_t g = table + 16 + static_cast<size_t>(i) * 12;
                if (g + 12 > cmap.size()) return 0;
                if (c >= u32(cmap, g) && c <= u32(cmap, g + 4)) return u32(cmap, g + 8) + (c - u32(cmap, g));
            }
            return 0;
        }
        default: return 0;
    }
}

// The font at `offset` of the file; nothing when the editor cannot draw text with it.
std::optional<FontFace> readFace(FontFile& file, uint64_t offset) {
    const Bytes header = file.read(offset, 12);
    const uint32_t kind = u32(header, 0);
    if (kind != 0x00010000 && kind != tag("true") && kind != tag("OTTO")) return {};
    const Bytes directory = file.read(offset + 12, u16(header, 4) * 16u);
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> tables;  // tag -> offset, size
    for (size_t r = 0; r + 16 <= directory.size(); r += 16) {
        const uint32_t at = u32(directory, r + 8), size = u32(directory, r + 12);
        if (at > file.size() || size > file.size() - at) return {};  // cut off
        tables[u32(directory, r)] = {at, size};
    }
    const auto table = [&](uint32_t t) {
        const auto it = tables.find(t);
        return it == tables.end() ? Bytes{} : file.read(it->second.first, it->second.second);
    };
    // outlines stb_truetype reads (not CFF2, not fonts of pictures only: emoji)
    if (!tables.count(tag("CFF ")) && !(tables.count(tag("glyf")) && tables.count(tag("loca")))) return {};
    const Bytes head = table(tag("head")), hhea = table(tag("hhea")), hmtx = table(tag("hmtx")), cmap = table(tag("cmap"));
    if (head.size() < 54 || hhea.size() < 36 || s16(hhea, 4) - s16(hhea, 6) <= 0) return {};

    // the subtable ImGui (stb_truetype) uses: the last Unicode one
    size_t unicode = 0;
    for (uint32_t i = 0, n = u16(cmap, 2); i < n; ++i) {
        const size_t r = 4 + i * 8u;
        const uint32_t platform = u16(cmap, r), encoding = u16(cmap, r + 2);
        if (platform == 0 || (platform == 3 && (encoding == 1 || encoding == 10))) unicode = u32(cmap, r + 4);
    }
    if (!unicode) return {};
    const uint32_t advances = u16(hhea, 34);
    if (advances == 0 || hmtx.size() < advances * 4u) return {};
    uint32_t width = 0;
    bool sameWidth = true;
    for (const char c : std::string_view("aimMW019")) {
        const uint32_t glyph = glyphIn(cmap, unicode, static_cast<unsigned char>(c));
        if (!glyph) return {};  // symbols, or another alphabet only
        const uint32_t w = u16(hmtx, std::min(glyph, advances - 1) * size_t{4});
        if (width && w != width) sameWidth = false;
        width = w;
    }

    FontFace face;
    face.family = familyName(table(tag("name")));
    face.monospace = sameWidth;
    const uint32_t style = u16(head, 44);
    face.bold = style & 1;
    face.italic = style & 2;
    if (const Bytes os2 = table(tag("OS/2")); os2.size() >= 6) face.weight = static_cast<int>(u16(os2, 4));
    return face;
}

bool fontExtension(const fs::path& file) {
    std::string e = file.extension().string();
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return e == ".ttf" || e == ".otf" || e == ".ttc" || e == ".otc";
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return c < 0x80 ? static_cast<char>(std::tolower(c)) : static_cast<char>(c); });
    return s;
}

auto styleRank(const FontFace& f) { return std::tuple(f.italic, f.bold, std::abs(f.weight - 400)); }

}  // namespace

std::vector<FontFace> readFontFile(const fs::path& path) {
    FontFile file(path);
    std::vector<uint64_t> offsets = {0};
    if (const Bytes header = file.read(0, 12); u32(header, 0) == tag("ttcf")) {
        offsets.clear();
        const Bytes list = file.read(12, uint64_t{u32(header, 8)} * 4);
        for (size_t i = 0; i + 4 <= list.size(); i += 4) offsets.push_back(u32(list, i));
    }
    std::vector<FontFace> faces;
    for (size_t i = 0; i < offsets.size(); ++i) {
        std::optional<FontFace> face = readFace(file, offsets[i]);
        if (!face) continue;
        face->file = path;
        face->index = static_cast<int>(i);
        if (face->family.empty()) {
            const std::u8string stem = path.stem().u8string();
            face->family.assign(reinterpret_cast<const char*>(stem.data()), stem.size());
        }
        faces.push_back(std::move(*face));
    }
    return faces;
}

const FontFace* regularFace(const std::vector<FontFace>& faces) {
    const auto it = std::min_element(faces.begin(), faces.end(), [](const FontFace& a, const FontFace& b) { return styleRank(a) < styleRank(b); });
    return it == faces.end() ? nullptr : &*it;
}

std::vector<fs::path> systemFontFolders() {
    std::vector<fs::path> folders;
#ifdef _WIN32
    const auto variable = [](const wchar_t* name) -> fs::path {  // wide: a user name can have any letters
        wchar_t* value = nullptr;
        size_t length = 0;
        if (_wdupenv_s(&value, &length, name) != 0 || !value) return {};
        fs::path path(value);
        std::free(value);
        return path;
    };
    const fs::path windows = variable(L"SystemRoot"), local = variable(L"LOCALAPPDATA");
    folders.push_back((windows.empty() ? fs::path("C:/Windows") : windows) / "Fonts");
    if (!local.empty()) folders.push_back(local / "Microsoft" / "Windows" / "Fonts");  // installed for one user
#else
    const auto variable = [](const char* name) {
        const char* value = std::getenv(name);
        return std::string(value ? value : "");
    };
    const fs::path home = variable("HOME");
#ifdef __APPLE__
    if (!home.empty()) folders.push_back(home / "Library" / "Fonts");
    folders.insert(folders.end(), {"/Library/Fonts", "/System/Library/Fonts"});
#else
    if (const std::string data = variable("XDG_DATA_HOME"); !data.empty()) folders.push_back(fs::path(data) / "fonts");
    else if (!home.empty()) folders.push_back(home / ".local" / "share" / "fonts");
    if (!home.empty()) folders.push_back(home / ".fonts");
    std::string dirs = variable("XDG_DATA_DIRS");
    if (dirs.empty()) dirs = "/usr/local/share:/usr/share";
    for (size_t at = 0; at <= dirs.size();) {
        const size_t end = std::min(dirs.find(':', at), dirs.size());
        if (end > at) folders.push_back(fs::path(dirs.substr(at, end - at)) / "fonts");
        at = end + 1;
    }
    folders.insert(folders.end(), {"/usr/local/share/fonts", "/usr/share/fonts", "/run/current-system/sw/share/X11/fonts"});  // the last: NixOS
#endif
#endif
    std::vector<fs::path> unique;
    for (const fs::path& f : folders)
        if (std::find(unique.begin(), unique.end(), f) == unique.end()) unique.push_back(f);
    return unique;
}

std::vector<FontFace> listFonts(const std::vector<fs::path>& folders) {
    std::vector<fs::path> files;
    for (const fs::path& folder : folders) {
        std::error_code ec;
        const size_t first = files.size();
        fs::recursive_directory_iterator it(folder, fs::directory_options::follow_directory_symlink | fs::directory_options::skip_permission_denied, ec);
        for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
            if (it.depth() >= 6) it.disable_recursion_pending();  // links can go in circles
            std::error_code none;
            if (fontExtension(it->path()) && it->is_regular_file(none)) files.push_back(it->path());
        }
        std::sort(files.begin() + static_cast<std::ptrdiff_t>(first), files.end());  // the same list every time
    }
    std::map<std::string, FontFace> families;  // lower case name -> its best face
    for (const fs::path& file : files)
        for (FontFace& face : readFontFile(file)) {
            if (face.family[0] == '.') continue;  // macOS: the system's private fonts
            const auto [entry, added] = families.try_emplace(lower(face.family), face);
            if (!added && styleRank(face) < styleRank(entry->second)) entry->second = std::move(face);
        }
    std::vector<FontFace> list;
    for (auto& [key, face] : families) list.push_back(std::move(face));
    return list;
}

}  // namespace me::editor

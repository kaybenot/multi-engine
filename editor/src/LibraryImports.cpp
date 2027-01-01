#include "LibraryImports.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>

#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Little-endian numbers and texts of a file in memory; 0 and "" past its end.
struct Bytes {
    std::string data;
    template <class T>
    T at(size_t offset) const {
        T v{};
        if (offset <= data.size() && data.size() - offset >= sizeof(T)) std::memcpy(&v, data.data() + offset, sizeof(T));
        return v;
    }
    std::string text(size_t offset) const {
        if (offset >= data.size()) return {};
        const size_t end = data.find('\0', offset);
        return end == std::string::npos || end - offset > 260 ? std::string() : data.substr(offset, end - offset);
    }
};

// Microsoft's C++ runtime, which Visual Studio and the Redistributable put into System32 beside Windows' own files.
bool isCppRuntime(const std::string& name) {
    for (const char* prefix : {"msvcp1", "vcruntime", "concrt", "vccorlib", "vcomp", "ucrtbased"})
        if (name.starts_with(prefix)) return true;
    return false;
}

}  // namespace

std::vector<std::string> importedLibraries(const fs::path& file) {
    Bytes b;
    if (std::ifstream in(file, std::ios::binary); in) b.data.assign(std::istreambuf_iterator<char>(in), {});
    const size_t pe = b.at<uint32_t>(0x3C);
    if (!b.data.starts_with("MZ") || b.at<uint32_t>(pe) != 0x00004550) return {};  // "PE\0\0"
    const size_t sectionCount = b.at<uint16_t>(pe + 6), optionalSize = b.at<uint16_t>(pe + 20), optional = pe + 24;
    if (b.at<uint16_t>(optional) != 0x20B) return {};  // PE32+ (64-bit)
    const size_t sections = optional + optionalSize;
    const auto fileOffset = [&](uint32_t address) -> size_t {  // a place in memory -> in the file
        for (size_t i = 0; i < sectionCount; ++i) {
            const size_t s = sections + i * 40;
            const uint32_t start = b.at<uint32_t>(s + 12), size = b.at<uint32_t>(s + 16);
            if (address >= start && address - start < size) return size_t{b.at<uint32_t>(s + 20)} + (address - start);
        }
        return b.data.size();
    };
    std::vector<std::string> out;
    if (b.at<uint32_t>(optional + 108) < 2) return out;  // the import table is the second data directory
    const uint32_t table = b.at<uint32_t>(optional + 120);
    if (!table) return out;
    for (size_t entry = fileOffset(table);; entry += 20) {
        const uint32_t name = b.at<uint32_t>(entry + 12);
        if (!name) break;
        if (std::string text = b.text(fileOffset(name)); !text.empty()) out.push_back(std::move(text));
    }
    return out;
}

std::vector<std::string> completeLibraries(const fs::path& dir, const std::vector<fs::path>& sources, const fs::path& system,
                                           const std::function<void(const std::string&)>& log) {
    std::error_code ec;
    std::set<std::string> present;
    std::vector<fs::path> open;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const std::string ext = lower(pathToUtf8(entry.path().extension()));
        if (ext != ".exe" && ext != ".dll") continue;
        present.insert(lower(pathToUtf8(entry.path().filename())));
        open.push_back(entry.path());
    }
    std::sort(open.begin(), open.end());
    std::set<std::string> reported;
    std::vector<std::string> missing;
    for (size_t i = 0; i < open.size(); ++i) {
        const std::string user = pathToUtf8(open[i].filename());
        for (const std::string& name : importedLibraries(open[i])) {
            const std::string key = lower(name);
            if (key.starts_with("api-ms-win-") || key.starts_with("ext-ms-") || present.contains(key) || reported.contains(key)) continue;
            bool copied = false;
            for (const fs::path& source : sources) {
                if (!fs::is_regular_file(source / pathFromUtf8(name), ec)) continue;
                fs::copy_file(source / pathFromUtf8(name), dir / pathFromUtf8(name), fs::copy_options::overwrite_existing, ec);
                if (ec) continue;
                log(name + " (needed by " + user + ")");
                present.insert(key);
                open.push_back(dir / pathFromUtf8(name));
                copied = true;
                break;
            }
            if (copied || (!isCppRuntime(key) && fs::is_regular_file(system / pathFromUtf8(name), ec))) continue;
            reported.insert(key);
            missing.push_back(name + " (needed by " + user + ")");
        }
    }
    return missing;
}

}  // namespace me::editor

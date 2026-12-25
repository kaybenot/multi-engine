#include "me/runtime/GameContent.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/core/ContentPackage.h"
#include "me/maps/Maps.h"
#include "me/runtime/GameRuntime.h"

namespace me {
namespace fs = std::filesystem;

namespace {

std::string utf8(const fs::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}
fs::path fromUtf8(std::string_view text) { return fs::path(std::u8string(text.begin(), text.end())); }

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool readFile(const fs::path& file, std::string& out) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), {});
    return true;
}

// Every file below `folder`, relative to it, sorted.
bool filesBelow(const fs::path& folder, std::vector<fs::path>& out, std::string* error) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec)) out.push_back(it->path().lexically_relative(folder));
    if (ec) {
        if (error) *error = "cannot list " + utf8(folder) + ": " + ec.message();
        return false;
    }
    std::sort(out.begin(), out.end());
    return true;
}

bool isSound(const std::string& extension) { return extension == ".wav" || extension == ".flac" || extension == ".ogg" || extension == ".mp3"; }

// What a map's package may take: only the picture and the sound read these files. (.acoustics: baked echoes, me.audio; .lightmap: baked
// light, me.lightmaps)
bool isMapData(const std::string& extension) {
    return extension == ".mesh" || extension == ".tex" || extension == ".acoustics" || extension == ".lightmap" || isSound(extension);
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The assets known by id, and the search for their ids in any file.
class IdFinder {
public:
    void add(AssetId id) {
        if (!id || isBuiltinAsset(id) || !ids_.insert(id).second) return;
        maybe_[bucket(id)] = true;
    }
    // Calls found(id) for every known id in `bytes`: 16 hex digits standing alone, or its 8 bytes at any place.
    template <class F>
    void find(std::string_view bytes, F&& found) const {
        uint64_t window = 0;  // the last 8 bytes, the newest on top (little endian: how an id is stored)
        uint64_t hex = 0;
        size_t digits = 0;
        for (size_t i = 0; i < bytes.size(); ++i) {
            const char c = bytes[i];
            window = window >> 8 | static_cast<uint64_t>(static_cast<uint8_t>(c)) << 56;
            if (i >= 7 && maybe_[bucket(window)] && ids_.count(window)) found(window);
            if (const int digit = hexDigit(c); digit >= 0) {
                hex = hex << 4 | static_cast<uint64_t>(digit);
                ++digits;
                if (i + 1 < bytes.size()) continue;
            }
            if (digits == 16 && ids_.count(hex)) found(hex);
            digits = 0;
            hex = 0;
        }
    }

private:
    static size_t bucket(uint64_t id) { return static_cast<size_t>((id ^ id >> 32) & 0xFFFFF); }
    std::unordered_set<AssetId> ids_;
    std::vector<bool> maybe_ = std::vector<bool>(1 << 20);  // most places in a file are no id: a look here says so
};

// Who uses an asset: nobody found yet, one map (its number), or everybody.
constexpr int kNobody = -1, kEverybody = -2;

uint32_t u32(std::string_view b, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= b.size()) std::memcpy(&v, b.data() + at, 4);
    return v;
}
uint16_t u16(std::string_view b, size_t at) {
    uint16_t v = 0;
    if (at + 2 <= b.size()) std::memcpy(&v, b.data() + at, 2);
    return v;
}

void appendUtf8(std::string& out, uint32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | c >> 6);
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | c >> 12);
        out += static_cast<char>(0x80 | (c >> 6 & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | c >> 18);
        out += static_cast<char>(0x80 | (c >> 12 & 0x3F));
        out += static_cast<char>(0x80 | (c >> 6 & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

std::string packageName(const std::string& map) {
    std::string name = map;
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 32 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) c = '_';
    return "Map." + name + kContentPackageExtension;
}

}  // namespace

std::vector<std::string> assemblyStrings(std::string_view b) {
    // ECMA-335 II.24: the metadata root ("BSJB", a version, the streams), its stream "#US": strings of UTF-16 with their
    // length in bytes (compressed) in front and one more byte after them
    std::vector<std::string> out;
    const size_t root = b.find("BSJB");
    if (root == std::string_view::npos || root + 20 > b.size()) return out;
    size_t at = root + 16 + u32(b, root + 12);  // past the version
    const uint16_t streams = u16(b, at + 2);
    at += 4;
    for (uint16_t s = 0; s < streams && at + 8 < b.size(); ++s) {
        const size_t offset = root + u32(b, at), size = u32(b, at + 4);
        const size_t end = b.find('\0', at + 8);
        if (end == std::string_view::npos) return out;
        const std::string_view name = b.substr(at + 8, end - at - 8);
        at += 8 + (name.size() / 4 + 1) * 4;
        if (name != "#US" || offset > b.size() || size > b.size() - offset) continue;
        const std::string_view heap = b.substr(offset, size);
        for (size_t i = 1; i < heap.size();) {
            const auto byte = [&](size_t k) { return k < heap.size() ? static_cast<uint32_t>(static_cast<uint8_t>(heap[k])) : 0u; };
            size_t length = byte(i);
            if ((length & 0x80) == 0) i += 1;
            else if ((length & 0x40) == 0) length = (length & 0x3F) << 8 | byte(i + 1), i += 2;
            else length = (length & 0x1F) << 24 | byte(i + 1) << 16 | byte(i + 2) << 8 | byte(i + 3), i += 4;
            if (length > heap.size() - std::min(i, heap.size())) break;
            std::string text;
            for (size_t k = i; k + 2 <= i + length; k += 2) {
                uint32_t c = u16(heap, k);
                if (c >= 0xD800 && c < 0xDC00 && k + 4 <= i + length) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (u16(heap, k + 2) - 0xDC00u);
                    k += 2;
                }
                appendUtf8(text, c);
            }
            if (!text.empty()) out.push_back(std::move(text));
            i += length;
        }
    }
    return out;
}

bool findMapContent(const fs::path& sideDir, MapContent& out, std::string* error) {
    out = {};
    GameConfig config;
    if (!config.load(sideDir / "game.json", error)) return false;
    const fs::path content = sideDir / "Content";
    AssetDatabase assets;
    if (!assets.open(content, error)) return false;
    MapRegistry maps;
    maps.load(config.settings, assets, config.startupScene);
    if (maps.maps().size() < 2) return true;
    const std::string start = maps.defaultMap()->name;

    // What there is: assets by id, each with the files that hold its data (the asset itself, its .meta, what was imported).
    struct Node {
        std::vector<fs::path> files;  // relative to Content/
        std::vector<AssetId> refs;
        int user = kNobody;
        bool referenced = false;
        bool map = false;  // a map or one of its scenes: does not hand on to its assets that something refers to it
    };
    std::unordered_map<AssetId, Node> nodes;
    std::vector<fs::path> files;
    if (!filesBelow(content, files, error)) return false;
    std::unordered_map<std::string, AssetId> byPath;  // lower case, relative to Content/
    for (const AssetInfo* a : assets.all()) {
        if (a->type == AssetType::Folder) continue;
        nodes[a->id].map = a->type == AssetType::Map;
        byPath[lower(a->relative)] = a->id;
    }
    // the maps' scenes, and the files of a streaming map's cells: where its references start
    std::vector<std::vector<fs::path>> mapFiles(maps.maps().size());
    std::vector<std::pair<std::string, size_t>> cellFolders;
    std::unordered_map<AssetId, std::vector<size_t>> sceneOf;
    for (size_t m = 0; m < maps.maps().size(); ++m) {
        const MapDefinition& map = maps.maps()[m];
        for (const std::string& scene : map.scenes)
            if (auto found = byPath.find(lower(scene)); found != byPath.end()) {
                nodes[found->second].map = true;
                sceneOf[found->second].push_back(m);
            }
        if (map.streaming.enabled && !map.cells.empty()) cellFolders.emplace_back(lower(map.cells) + "/", m);
    }
    std::vector<fs::path> others;  // files of no asset: what they name, everybody uses
    for (const fs::path& file : files) {
        const std::string relative = utf8(file), key = lower(relative);
        if (key.starts_with("library/imported/")) {
            const std::string name = utf8(file.filename());
            const AssetId id = name.size() > 16 && name[16] == '.' ? AssetDatabase::idFromString(name.substr(0, 16)) : 0;
            if (id) nodes[id].files.push_back(file);
            else others.push_back(file);
            continue;
        }
        const std::string asset = key.ends_with(".meta") ? key.substr(0, key.size() - 5) : key;
        if (auto found = byPath.find(asset); found != byPath.end()) {
            nodes[found->second].files.push_back(file);
            continue;
        }
        if (key.ends_with(".meta") || key == "audio/banks.json" || key == "packs.json") continue;  // folders; lists of what each map plays
        const auto cells = std::find_if(cellFolders.begin(), cellFolders.end(), [&](const auto& c) { return key.starts_with(c.first); });
        if (cells != cellFolders.end()) mapFiles[cells->second].push_back(file);
        else others.push_back(file);
    }

    IdFinder finder;
    for (const auto& [id, node] : nodes) finder.add(id);
    std::vector<AssetId> work;  // assets whose user is known better than before
    const auto uses = [&](AssetId id, int user) {
        Node& node = nodes[id];
        if (node.map || node.user == user || node.user == kEverybody) return;
        node.user = node.user == kNobody ? user : kEverybody;
        work.push_back(id);
    };
    const auto name = [&](size_t map) { return maps.maps()[map].name == start ? kEverybody : static_cast<int>(map); };
    std::string bytes;
    // every asset's references (a picture's or a sound's data has none)
    for (auto& [id, node] : nodes) {
        for (const fs::path& file : node.files) {
            const std::string extension = lower(utf8(file.extension()));
            if (extension == ".tex" || extension == ".acoustics" || extension == ".lightmap" || isSound(extension)) continue;
            if (!readFile(content / file, bytes)) continue;
            finder.find(bytes, [&](AssetId ref) {
                if (ref != id) node.refs.push_back(ref);
            });
        }
        std::sort(node.refs.begin(), node.refs.end());
        node.refs.erase(std::unique(node.refs.begin(), node.refs.end()), node.refs.end());
    }
    for (const auto& [id, node] : nodes)
        for (const AssetId ref : node.refs) nodes[ref].referenced = true;

    // where references start: the maps ...
    for (const auto& [scene, users] : sceneOf)
        for (const size_t m : users)
            for (const AssetId ref : nodes[scene].refs) uses(ref, name(m));
    for (size_t m = 0; m < mapFiles.size(); ++m)
        for (const fs::path& file : mapFiles[m])
            if (readFile(content / file, bytes))
                finder.find(bytes, [&](AssetId ref) {
                    nodes[ref].referenced = true;
                    uses(ref, name(m));
                });
    // ... the game's settings, files of no asset, a scene of no map, ...
    const auto everybody = [&](AssetId ref) {
        nodes[ref].referenced = true;
        uses(ref, kEverybody);
    };
    if (readFile(sideDir / "game.json", bytes)) finder.find(bytes, everybody);
    for (const fs::path& file : others)
        if (readFile(content / file, bytes)) finder.find(bytes, everybody);
    // ... the code: strings that are an id, a path or a name of an asset, or a folder
    {
        std::unordered_multimap<std::string, AssetId> named;
        for (const auto& [path, id] : byPath) {
            const fs::path p = fromUtf8(path);
            for (const std::string& key : {path, path.substr(0, path.size() - utf8(p.extension()).size()), utf8(p.filename()), utf8(p.stem())}) named.emplace(key, id);
        }
        // sources of models and pictures are not in a build: what was imported from them is known by its id only
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(sideDir / "Managed", ec)) {
            const std::string file = lower(utf8(entry.path().filename()));
            if (!file.starts_with("game.") || !file.ends_with(".dll") || !readFile(entry.path(), bytes)) continue;
            finder.find(bytes, everybody);  // new AssetRef(0x...)
            for (const std::string& text : assemblyStrings(bytes)) {
                finder.find(text, everybody);
                std::string key = lower(text);
                std::replace(key.begin(), key.end(), '\\', '/');
                const auto [first, last] = named.equal_range(key);
                for (auto it = first; it != last; ++it) everybody(it->second);
                while (!key.empty() && key.back() == '/') key.pop_back();
                if (key.find('/') == std::string::npos || !fs::is_directory(content / fromUtf8(key), ec)) continue;  // ("Assets" alone says nothing)
                for (const auto& [path, id] : byPath)
                    if (path.size() > key.size() && path.starts_with(key) && path[key.size()] == '/') everybody(id);
            }
        }
    }
    // ... and what nothing refers to: code may load it by a name it puts together
    for (auto& [id, node] : nodes) {
        if (node.map && !sceneOf.count(id)) {
            for (const AssetId ref : node.refs) uses(ref, kEverybody);
        } else if (!node.referenced) {
            uses(id, kEverybody);
        }
    }
    const auto spread = [&] {
        while (!work.empty()) {
            const AssetId id = work.back();
            work.pop_back();
            const int user = nodes[id].user;
            for (const AssetId ref : nodes[id].refs) uses(ref, user);
        }
    };
    spread();
    for (auto& [id, node] : nodes)  // assets that only refer to each other
        if (node.user == kNobody) uses(id, kEverybody);
    spread();

    for (const auto& [id, node] : nodes) {
        for (const fs::path& file : node.files) {
            const std::string extension = lower(utf8(file.extension()));
            if (!isMapData(extension)) continue;
            const std::string path = "Content/" + utf8(file);
            if (node.user >= 0) out.files[maps.maps()[static_cast<size_t>(node.user)].name].push_back(path);
            else if (!node.referenced && (extension == ".mesh" || extension == ".tex")) out.unreferenced.push_back(path);
        }
    }
    for (auto& [map, list] : out.files) std::sort(list.begin(), list.end());
    std::sort(out.unreferenced.begin(), out.unreferenced.end());
    return true;
}

bool packGameContent(const fs::path& sideDir, const GameContentOptions& options, const std::function<void(const std::string&)>& logLine, std::string* error) {
    const auto log = [&](const std::string& line) {
        if (logLine) logLine(line);
    };
    std::error_code ec;
    struct Pack {
        fs::path folder;
        std::string mount;
        std::string file;
        bool storeSounds;
        std::vector<std::string> only;  // a package of chosen files (Packs.json); empty: the whole folder
        std::string map;                // the map it belongs to ("" all)
    };
    const auto mb = [](uint64_t bytes) { return std::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0)); };
    std::vector<Pack> packs;
    MapContent maps;
    if (options.perMap && fs::is_directory(sideDir / "Content", ec) && !findMapContent(sideDir, maps, error)) return false;
    // packages of chosen files first (Content/Packs.json, written by packages' build steps: a map's sounds): what
    // they take is not in the folder's own package
    const fs::path packsFile = sideDir / "Content" / "Packs.json";
    if (fs::is_regular_file(packsFile, ec)) {
        nlohmann::json j;
        std::ifstream in(packsFile);
        j = nlohmann::json::parse(in, nullptr, false);
        in.close();
        fs::remove(packsFile, ec);
        if (j.is_object() && j.contains("packs") && j["packs"].is_array())
            for (const nlohmann::json& e : j["packs"]) {
                if (!e.is_object() || !e.contains("files") || !e["files"].is_array()) continue;
                const std::string mount = e.value("mount", std::string()), file = e.value("file", std::string());
                // only below this side's folder, into a package next to the others
                if (mount.empty() || file.empty() || file.find_first_of("/\\") != std::string::npos || mount.find("..") != std::string::npos) continue;
                Pack pack{sideDir / fromUtf8(mount), mount, file, true, {}, options.perMap ? e.value("map", std::string()) : std::string()};
                const auto own = maps.files.find(pack.map);
                for (const nlohmann::json& f : e["files"]) {
                    if (!f.is_string() || f.get<std::string>().find("..") != std::string::npos) continue;
                    std::string name = f.get<std::string>();
                    // of a map: only what no other map and no code uses, and only isMapData() files
                    if (options.perMap && !pack.map.empty() &&
                        (own == maps.files.end() || !std::binary_search(own->second.begin(), own->second.end(), mount + "/" + name)))
                        continue;
                    pack.only.push_back(std::move(name));
                }
                if (!pack.only.empty()) packs.push_back(std::move(pack));
            }
    }
    std::unordered_set<std::string> taken;  // sounds in a package of me.audio's
    for (const Pack& pack : packs)
        for (const std::string& name : pack.only) taken.insert(pack.mount + "/" + name);
    for (const auto& [map, files] : maps.files) {
        Pack pack{sideDir / "Content", "Content", packageName(map), true, {}, map};
        for (const std::string& file : files)
            if (!taken.count(file)) pack.only.push_back(file.substr(std::strlen("Content/")));
        if (!pack.only.empty()) packs.push_back(std::move(pack));
    }
    if (options.perMap) {
        std::string packages, list;
        for (const Pack& pack : packs) {
            if (pack.map.empty()) continue;
            packages += pack.file + "\t" + pack.map + "\n";
            for (const std::string& name : pack.only) list += pack.mount + "/" + name + "\t" + pack.file + "\n";
        }
        if (!packages.empty()) {
            std::ofstream(sideDir / kMapPackagesFile, std::ios::binary) << packages;
            std::ofstream(sideDir / "Content" / kMapFilesFile, std::ios::binary) << list;
        }
        if (!maps.unreferenced.empty()) {
            uint64_t bytes = 0;
            for (const std::string& file : maps.unreferenced)
                if (const auto size = fs::file_size(sideDir / fromUtf8(file), ec); !ec) bytes += size;
            log(std::format("build:   {} meshes and textures ({} unpacked) are used by no map, prefab or script that names them; players download "
                            "them all the same, as a script may load them",
                            maps.unreferenced.size(), mb(bytes)));
        }
    }
    packs.push_back({sideDir / "Content" / "Audio", "Content/Audio", "Audio.mepak", true, {}, {}});
    packs.push_back({sideDir / "Content", "Content", "Content.mepak", false, {}, {}});
    packs.push_back({sideDir / "shaders", "shaders", "Shaders.mepak", false, {}, {}});
    for (const Pack& pack : packs) {
        if (!fs::is_directory(pack.folder, ec)) continue;
        ContentPackageInput input;
        input.mountFolder = pack.mount;
        input.level = options.level;
        const auto add = [&](const fs::path& path) {
            input.files.push_back({path, utf8(path.lexically_relative(pack.folder)), !(pack.storeSounds && isSound(lower(utf8(path.extension()))))});
        };
        if (pack.only.empty()) {
            std::vector<fs::path> files;
            if (!filesBelow(pack.folder, files, error)) return false;
            for (const fs::path& file : files) add(pack.folder / file);
        } else {
            for (const std::string& name : pack.only) {
                std::error_code missing;  // a file that is not there is left out
                if (const fs::path path = pack.folder / fromUtf8(name); fs::is_regular_file(path, missing)) add(path);
            }
        }
        if (input.files.empty()) continue;
        ContentPackageStats stats;
        if (!writeContentPackage(input, sideDir / fromUtf8(pack.file), &stats, error)) return false;
        ec.clear();
        if (pack.only.empty()) {
            fs::remove_all(pack.folder, ec);
        } else {
            for (const ContentPackageInput::File& f : input.files) fs::remove(f.source, ec);
        }
        if (ec) {
            if (error) *error = "cannot remove " + utf8(pack.folder) + " after packing it: " + ec.message();
            return false;
        }
        log(std::format("build:   {}: {} files, {} -> {} ({} compressed){}", pack.file, stats.files, mb(stats.bytes), mb(stats.packedBytes),
                        stats.compressed, pack.map.empty() ? std::string() : ", downloaded with the map " + pack.map));
    }
    return true;
}

}  // namespace me

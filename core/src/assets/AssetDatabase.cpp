#include "me/assets/AssetDatabase.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <random>

#include <nlohmann/json.hpp>

#include "me/assets/AssetManager.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"

namespace me {
namespace fs = std::filesystem;

namespace {
AssetDatabase* g_active = nullptr;

std::string key(const fs::path& p) {
    std::error_code ec;
    fs::path canonical = fs::weakly_canonical(p, ec);
    std::string s = (ec ? p : canonical).generic_string();
#ifdef _WIN32
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    return s;
}

fs::path metaPath(const fs::path& file) {
    fs::path m = file;
    m += ".meta";
    return m;
}
}  // namespace

AssetDatabase* activeAssets() { return g_active; }
void setActiveAssets(AssetDatabase* assets) {
    if (g_active == assets) return;
    g_active = assets;
    AssetManager::instance().invalidateAll();  // ids mean other files now
}

AssetType AssetDatabase::typeFromExtension(const fs::path& path) {
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".fbx" || ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".dae" || ext == ".3ds" || ext == ".ply" ||
        ext == ".stl" || ext == ".polymesh" || ext == ".bvh")  // .polymesh: an editable mesh of the modeler (package me.modeler)
        return AssetType::Model;
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".hdr" || ext == ".dds")
        return AssetType::Texture;
    if (ext == ".scene") return AssetType::Scene;
    if (ext == ".shadergraph" || ext == ".shadersubgraph") return AssetType::ShaderGraph;  // package me.shadergraph
    if (ext == ".mat") return AssetType::Material;
    // package me.animation: blend trees, animator controllers, clips, retarget profiles, pose libraries, rigs
    if (ext == ".blendtree" || ext == ".animator" || ext == ".clip" || ext == ".retarget" || ext == ".poselib" || ext == ".rig")
        return AssetType::Animation;
    if (ext == ".prefab") return AssetType::Prefab;
    if (ext == ".cs") return AssetType::Script;
    if (ext == ".wav" || ext == ".ogg" || ext == ".mp3" || ext == ".flac") return AssetType::Audio;
    if (ext == ".audioevent") return AssetType::AudioEvent;  // package me.audio
    if (ext == ".meui") return AssetType::UiDocument;        // package me.ui
    if (ext == ".meuss") return AssetType::UiStyleSheet;     // package me.ui
    if (ext == ".ttf" || ext == ".otf") return AssetType::Font;
    if (ext == ".volume") return AssetType::VolumeProfile;  // package me.rendering
    if (ext == ".vfx") return AssetType::VisualEffect;      // package me.vfx
    if (ext == ".terrain") return AssetType::Terrain;       // package me.terrain
    if (ext == ".terrainmat") return AssetType::TerrainMaterial;
    if (ext == ".map") return AssetType::Map;  // package me.netcode
    if (ext == ".foliage") return AssetType::Foliage;  // package me.rendering
    if (ext == ".action") return AssetType::Action;    // package me.actions
    if (ext == ".rendertexture") return AssetType::RenderTexture;  // package me.rendering
    if (ext == ".txt" || ext == ".json" || ext == ".md" || ext == ".csv" || ext == ".xml") return AssetType::Text;
    return AssetType::Unknown;
}

const char* AssetDatabase::typeName(AssetType type) {
    switch (type) {
        case AssetType::Folder: return "folder";
        case AssetType::Model: return "model";
        case AssetType::Texture: return "texture";
        case AssetType::Scene: return "scene";
        case AssetType::Prefab: return "prefab";
        case AssetType::Script: return "script";
        case AssetType::Audio: return "audio";
        case AssetType::Text: return "text";
        case AssetType::ShaderGraph: return "shader graph";
        case AssetType::Material: return "material";
        case AssetType::Animation: return "animation";
        case AssetType::AudioEvent: return "audio event";
        case AssetType::UiDocument: return "UI document";
        case AssetType::UiStyleSheet: return "UI style sheet";
        case AssetType::Font: return "font";
        case AssetType::VolumeProfile: return "volume profile";
        case AssetType::VisualEffect: return "visual effect";
        case AssetType::Terrain: return "terrain";
        case AssetType::TerrainMaterial: return "terrain material";
        case AssetType::Map: return "map";
        case AssetType::Foliage: return "foliage";
        case AssetType::Action: return "action";
        case AssetType::RenderTexture: return "render texture";
        default: return "file";
    }
}

std::string AssetDatabase::idToString(AssetId id) { return std::format("{:016x}", id); }

AssetId AssetDatabase::idFromString(std::string_view text) {
    if (text.empty() || text.size() > 16) return 0;
    AssetId id = 0;
    for (char c : text) {
        id <<= 4;
        if (c >= '0' && c <= '9') id |= static_cast<AssetId>(c - '0');
        else if (c >= 'a' && c <= 'f') id |= static_cast<AssetId>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') id |= static_cast<AssetId>(c - 'A' + 10);
        else return 0;
    }
    return id;
}

AssetId AssetDatabase::newId() {
    static std::mt19937_64 rng{std::random_device{}() ^ (static_cast<uint64_t>(std::random_device{}()) << 32)};
    AssetId id = 0;
    while (id == 0) id = rng();
    return id;
}

bool AssetDatabase::open(const fs::path& projectRoot, std::string* error) {
    close();
    std::error_code ec;
    if (!vfs::isDirectory(projectRoot)) {
        if (error) *error = "project folder does not exist: " + projectRoot.string();
        return false;
    }
    root_ = fs::weakly_canonical(projectRoot, ec);
    readOnly_ = vfs::isPacked(root_);  // a game build's content package: nothing is written
    if (!readOnly_) {
        fs::create_directories(assetsDir(), ec);
        fs::create_directories(libraryDir() / "Imported", ec);
    }
    refresh();
    return true;
}

void AssetDatabase::close() {
    if (g_active == this && !root_.empty()) AssetManager::instance().invalidateAll();  // another project may open in it
    root_.clear();
    byId_.clear();
    byPath_.clear();
}

void AssetDatabase::refresh() {
    byId_.clear();
    byPath_.clear();
    if (root_.empty()) return;
    scanDirectory(assetsDir());
    if (vfs::isDirectory(audioDir())) scanDirectory(audioDir());
}

void AssetDatabase::scanDirectory(const fs::path& dir) {
    // vfs: loose files, or a game build's content package (me/core/VirtualFiles.h)
    const std::vector<vfs::Entry> entries = vfs::list(dir);
    for (const vfs::Entry& entry : entries) {
        const fs::path p = dir / fs::path(std::u8string(reinterpret_cast<const char8_t*>(entry.name.data()), entry.name.size()));
        if (p.extension() == ".meta") continue;
        const std::string& name = entry.name;
        if (!name.empty() && name[0] == '.') continue;  // hidden files
        if (entry.directory) {
            // the cells of a streaming map and its navigation meshes (package me.navigation): its data, not assets
            if (p.extension() == ".cells" || p.extension() == ".navmesh") continue;
            readOrCreateMeta(p, AssetType::Folder);
            scanDirectory(p);
        } else {
            readOrCreateMeta(p, typeFromExtension(p));
        }
    }
    // Remove orphaned .meta files (their asset was deleted outside the editor).
    if (readOnly_) return;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const fs::path& p = entry.path();
        if (p.extension() != ".meta") continue;
        fs::path asset = p;
        asset.replace_extension();
        if (!fs::exists(asset, ec)) fs::remove(p, ec);
    }
}

AssetId AssetDatabase::readOrCreateMeta(const fs::path& file, AssetType type) {
    fs::path meta = metaPath(file);
    AssetId id = 0;
    {
        std::string text;
        if (vfs::read(meta, text)) {
            try {
                nlohmann::json j = nlohmann::json::parse(text);
                id = idFromString(j.value("guid", ""));
            } catch (const std::exception&) {
                logWarn("assets: broken meta file {}{}", meta.string(), readOnly_ ? "" : ", creating a new id");
            }
        }
    }
    if (readOnly_ && (id == 0 || byId_.count(id))) {
        // a packed build cannot write a .meta file: an id from the path, the same every run (nothing saved refers
        // to it, so a file someone references by id was missing its .meta in the project)
        if (type != AssetType::Folder) logWarn("assets: {} has no valid .meta file in the content package", file.string());
        std::error_code ec;
        id = fnv1a64(fs::relative(file, root_, ec).generic_string(), 0x6d652e70616b2e31ull);
        while (id == 0 || byId_.count(id)) ++id;
        index(id, type, file);
        return id;
    }
    if (id == 0 || byId_.count(id)) {  // duplicated ids happen when a file is copied with its .meta
        id = newId();
        nlohmann::json j{{"guid", idToString(id)}, {"type", typeName(type)}};
        std::ofstream out(meta);
        out << j.dump(2) << "\n";
    }
    index(id, type, file);
    return id;
}

void AssetDatabase::index(AssetId id, AssetType type, const fs::path& path) {
    std::error_code ec;
    AssetInfo info;
    info.id = id;
    info.type = type;
    info.path = fs::weakly_canonical(path, ec);
    info.relative = fs::relative(info.path, root_, ec).generic_string();
    byPath_[key(info.path)] = id;
    byId_[id] = std::move(info);
}

AssetId AssetDatabase::ensure(const fs::path& absolutePath) {
    if (const AssetInfo* existing = findByPath(absolutePath)) return existing->id;
    return readOrCreateMeta(absolutePath, vfs::isDirectory(absolutePath) ? AssetType::Folder : typeFromExtension(absolutePath));
}

const AssetInfo* AssetDatabase::find(AssetId id) const {
    auto it = byId_.find(id);
    return it == byId_.end() ? nullptr : &it->second;
}

const AssetInfo* AssetDatabase::findByPath(const fs::path& absolutePath) const {
    auto it = byPath_.find(key(absolutePath));
    return it == byPath_.end() ? nullptr : find(it->second);
}

std::vector<const AssetInfo*> AssetDatabase::all() const {
    std::vector<const AssetInfo*> out;
    out.reserve(byId_.size());
    for (const auto& [id, info] : byId_) out.push_back(&info);
    std::sort(out.begin(), out.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
    return out;
}

std::vector<const AssetInfo*> AssetDatabase::list(AssetType type, std::string_view folder) const {
    // "Assets\Data/" -> "assets/data/": compared with the start of every asset's path
    std::string prefix(folder);
    std::replace(prefix.begin(), prefix.end(), '\\', '/');
    while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
    while (!prefix.empty() && prefix.front() == '/') prefix.erase(prefix.begin());
    auto lower = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
    std::transform(prefix.begin(), prefix.end(), prefix.begin(), lower);
    if (!prefix.empty()) prefix += '/';
    std::vector<const AssetInfo*> out;
    for (const auto& [id, info] : byId_) {
        if (type != AssetType::Unknown && info.type != type) continue;
        if (!prefix.empty()) {
            if (info.relative.size() <= prefix.size()) continue;
            if (!std::equal(prefix.begin(), prefix.end(), info.relative.begin(), [&](char a, char b) { return a == lower(static_cast<unsigned char>(b)); }))
                continue;
        }
        out.push_back(&info);
    }
    std::sort(out.begin(), out.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
    return out;
}

bool AssetDatabase::readText(AssetId id, std::string& out) const {
    out.clear();
    const AssetInfo* info = find(id);
    if (!info || info->type != AssetType::Text) return false;
    if (!vfs::read(info->path, out)) return false;
    if (out.size() >= 3 && out.compare(0, 3, "\xEF\xBB\xBF") == 0) out.erase(0, 3);
    return true;
}

fs::path AssetDatabase::importedPath(AssetId id, const char* extension) const {
    return libraryDir() / "Imported" / (idToString(id) + extension);
}

std::string AssetDatabase::displayName(AssetId id) const {
    if (id == 0) return "-";
    const AssetInfo* info = find(id);
    return info ? info->path.filename().string() : "(missing " + idToString(id) + ")";
}

bool AssetDatabase::move(const fs::path& from, const fs::path& to, std::string* error) {
    std::error_code ec;
    if (fs::exists(to, ec)) {
        if (error) *error = "target already exists";
        return false;
    }
    fs::rename(from, to, ec);
    if (ec) {
        if (error) *error = ec.message();
        return false;
    }
    if (fs::exists(metaPath(from), ec)) fs::rename(metaPath(from), metaPath(to), ec);
    refresh();
    return true;
}

bool AssetDatabase::remove(const fs::path& path, std::string* error) {
    std::error_code ec;
    if (const AssetInfo* info = findByPath(path)) fs::remove(importedPath(info->id, ".mesh"), ec);
    fs::remove_all(path, ec);
    if (ec) {
        if (error) *error = ec.message();
        return false;
    }
    fs::remove(metaPath(path), ec);
    refresh();
    return true;
}

}  // namespace me

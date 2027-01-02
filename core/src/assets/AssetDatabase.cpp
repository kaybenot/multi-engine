#include "me/assets/AssetDatabase.h"
#include "me/assets/GeneratedAssets.h"
#include "me/assets/RuntimeMeshes.h"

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

// A path as it is written, without asking the file system.
std::string spelled(const fs::path& p) {
    std::string s = p.generic_string();
#ifdef _WIN32
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    return s;
}

std::string key(const fs::path& p) {
    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(p, ec);
    return spelled(ec ? p : canonical);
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
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".hdr" || ext == ".dds" ||
        ext == ".ies")  // .ies: how a real lamp shines, imported as the texture of a light (package me.shadergraph)
        return AssetType::Texture;
    if (ext == ".scene") return AssetType::Scene;
    if (ext == ".shadergraph" || ext == ".shadersubgraph") return AssetType::ShaderGraph;  // package me.shadergraph
    if (ext == ".mat") return AssetType::Material;
    // package me.animation: blend trees, animator controllers, clips, retarget profiles, pose libraries, rigs
    if (ext == ".blendtree" || ext == ".animator" || ext == ".clip" || ext == ".retarget" || ext == ".poselib" || ext == ".rig")
        return AssetType::Animation;
    if (ext == ".prefab") return AssetType::Prefab;
    if (ext == ".cs") return AssetType::Script;
    if (ext == ".wav" || ext == ".ogg" || ext == ".mp3" || ext == ".flac" || ext == ".soundgraph") return AssetType::Audio;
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
    if (ext == ".softbody") return AssetType::SoftBody;            // package me.softbody
    if (ext == ".vegetation") return AssetType::Vegetation;        // package me.vegetation
    if (ext == ".vegmap") return AssetType::VegetationMap;
    if (ext == ".reflectionprobe") return AssetType::ReflectionProbe;  // package me.rendering
    if (ext == ".lightprobes") return AssetType::LightProbes;  // package me.lightprobes
    if (ext == ".lensflare") return AssetType::LensFlare;      // package me.rendering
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
        case AssetType::SoftBody: return "soft body";
        case AssetType::Vegetation: return "vegetation";
        case AssetType::VegetationMap: return "vegetation map";
        case AssetType::ReflectionProbe: return "reflection probe";
        case AssetType::LightProbes: return "light probes";
        case AssetType::LensFlare: return "lens flare";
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
    while (id == 0 || (id >> 48 >= 0x4D45 && id >> 48 <= 0x4D48)) id = rng();  // (those are the engine's: isBuiltinAsset(), me/assets/Mesh.h)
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
    ++revision_;
    byId_.clear();
    byPath_.clear();
}

void AssetDatabase::refresh() {
    if (root_.empty()) {
        apply({});
        return;
    }
    apply(scan(root_, readOnly_));
}

AssetDatabase::Scan AssetDatabase::scan(const fs::path& root, bool readOnly) {
    Scan out;
    scanDirectory(root, root / "Assets", readOnly, out);
    if (vfs::isDirectory(root / "Audio")) scanDirectory(root, root / "Audio", readOnly, out);
    return out;
}

void AssetDatabase::apply(Scan scan) {
    ++revision_;
    byId_.clear();
    byPath_.clear();
    if (root_.empty()) return;
    std::error_code ec;
    for (Scan::Entry& entry : scan.entries) {
        const AssetId id = entry.info.id;
        if (!readOnly_ && (id == 0 || byId_.count(id)) && !fs::exists(entry.file, ec)) continue;  // gone since the scan: no .meta file for it
        add(std::move(entry));
    }
    if (readOnly_) return;
    for (const fs::path& meta : scan.orphans) {
        fs::path asset = meta;
        asset.replace_extension();
        if (!fs::exists(asset, ec)) fs::remove(meta, ec);  // (asked again: the file may be back since the scan)
    }
}

void AssetDatabase::scanDirectory(const fs::path& root, const fs::path& dir, bool readOnly, Scan& out) {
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
            out.entries.push_back(scanFile(root, p, AssetType::Folder, readOnly));
            scanDirectory(root, p, readOnly, out);
        } else {
            out.entries.push_back(scanFile(root, p, typeFromExtension(p), readOnly));
        }
    }
    // Orphaned .meta files (their asset was deleted outside the editor).
    if (readOnly) return;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const fs::path& p = entry.path();
        if (p.extension() != ".meta") continue;
        fs::path asset = p;
        asset.replace_extension();
        std::error_code existsError;
        if (!fs::exists(asset, existsError)) out.orphans.push_back(p);
    }
}

AssetDatabase::Scan::Entry AssetDatabase::scanFile(const fs::path& root, const fs::path& file, AssetType type, bool readOnly) {
    Scan::Entry entry;
    const fs::path meta = metaPath(file);
    std::string text;
    if (vfs::read(meta, text)) {
        try {
            nlohmann::json j = nlohmann::json::parse(text);
            entry.info.id = idFromString(j.value("guid", ""));
        } catch (const std::exception&) {
            logWarn("assets: broken meta file {}{}", meta.string(), readOnly ? "" : ", creating a new id");
        }
    }
    std::error_code ec;
    entry.file = file;
    entry.info.type = type;
    entry.info.path = fs::weakly_canonical(file, ec);
    entry.info.relative = fs::relative(entry.info.path, root, ec).generic_string();
    entry.pathKey = key(entry.info.path);
    return entry;
}

AssetId AssetDatabase::add(Scan::Entry entry) {
    AssetId& id = entry.info.id;
    if (id == 0 || byId_.count(id)) {  // duplicated ids happen when a file is copied with its .meta
        if (readOnly_) {
            // a packed build cannot write a .meta file: an id from the path, the same every run (nothing saved refers
            // to it, so a file someone references by id was missing its .meta in the project)
            if (entry.info.type != AssetType::Folder)
                logWarn("assets: {} has no valid .meta file in the content package", entry.file.string());
            std::error_code ec;
            id = fnv1a64(fs::relative(entry.file, root_, ec).generic_string(), 0x6d652e70616b2e31ull);
            while (id == 0 || byId_.count(id)) ++id;
        } else {
            id = newId();
            nlohmann::json j{{"guid", idToString(id)}, {"type", typeName(entry.info.type)}};
            std::ofstream out(metaPath(entry.file));
            out << j.dump(2) << "\n";
        }
    }
    const AssetId added = id;
    byPath_[std::move(entry.pathKey)] = added;
    byId_[added] = std::move(entry.info);
    return added;
}

AssetId AssetDatabase::ensure(const fs::path& absolutePath) {
    if (const AssetInfo* existing = findByPath(absolutePath)) return existing->id;
    ++revision_;
    return add(scanFile(root_, absolutePath, vfs::isDirectory(absolutePath) ? AssetType::Folder : typeFromExtension(absolutePath), readOnly_));
}

const AssetInfo* AssetDatabase::find(AssetId id) const {
    auto it = byId_.find(id);
    return it == byId_.end() ? GeneratedAssets::instance().find(id) : &it->second;
}

const AssetInfo* AssetDatabase::findByPath(const fs::path& absolutePath) const {
    // Written like in the index (the root and a path in it: what games ask for, some of them every frame), it needs no file
    // system: resolving a path opens every folder of it, 0.3 ms on Windows.
    auto it = byPath_.find(spelled(absolutePath));
    if (it == byPath_.end()) it = byPath_.find(key(absolutePath));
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
    if (isRuntimeMesh(id)) return RuntimeMeshes::file(id, extension);
    if (fs::path generated = GeneratedAssets::instance().file(id, extension); !generated.empty()) return generated;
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

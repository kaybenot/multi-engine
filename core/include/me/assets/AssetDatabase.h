#pragma once
// Project assets. Every file under <project>/Assets and <project>/Audio (the project's sounds and
// audio events, package me.audio) gets a stable 64-bit id stored next to it in "<file>.meta",
// so components can reference assets (AssetRef / FieldKind::Asset) and the
// reference survives renames and moves. Derived data (imported meshes) lives in
// <project>/Library/Imported and can always be regenerated.
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace me {

using AssetId = uint64_t;  // 0 = none

// Ids the engine reserves for assets it makes itself (never files): built-in meshes are
// 0x4D45'0000'xxxx'xxxx (me/assets/Mesh.h), built-in materials 0x4D45'0001'xxxx'xxxx (me/assets/Material.h), meshes made by
// game code 0x4D45'52xx'xxxx'xxxx (me/assets/RuntimeMeshes.h).
inline bool isBuiltinAsset(AssetId id) { return (id >> 32) == 0x4D450000ull || (id >> 32) == 0x4D450001ull; }

// Values are stored nowhere but mirrored by C# (MultiEngine.AssetKind): add new kinds at the end.
enum class AssetType : uint8_t {
    Unknown, Folder, Model, Texture, Scene, Prefab, Script, Audio, Text, ShaderGraph, Material, Animation, AudioEvent,
    UiDocument,    // .meui: a UI screen or widget template (package me.ui)
    UiStyleSheet,  // .meuss: shared UI styles and color tokens (package me.ui)
    Font,          // .ttf / .otf
    VolumeProfile, // .volume: post-processing, sky, fog and clouds of Volume entities (package me.rendering)
    VisualEffect,  // .vfx: a VFX Graph (GPU particles; package me.vfx)
    Terrain,       // .terrain: heights, painted layers and holes of a terrain (package me.terrain)
    TerrainMaterial,  // .terrainmat: the layers of terrains and their rules (package me.terrain)
    Map,           // .map: the scenes of a map and how the server runs copies of it (package me.netcode)
    Foliage,       // .foliage: instances of one mesh drawn without entities (grass, trees; package me.rendering)
    Action,        // .action: a timed action (ranges, events, root motion, volumes; package me.actions)
    RenderTexture, // .rendertexture: a texture a camera draws into (mirrors, monitors, minimaps; package me.rendering)
    SoftBody,      // .softbody: which points of a model are held and how far others may move (package me.softbody)
    Vegetation,    // .vegetation: the plants that cover terrains and their rules (package me.vegetation)
    VegetationMap, // .vegmap: what was painted onto the vegetation of one terrain (package me.vegetation)
    ReflectionProbe, // .reflectionprobe: what a reflection probe saw when it was baked (package me.rendering)
    LightProbes = 28,  // .lightprobes: the baked light of a volume of light probes (package me.lightprobes)
    LensFlare = 29,    // .lensflare: what a lens makes of a bright light (package me.rendering)
};

struct AssetInfo {
    AssetId id = 0;
    AssetType type = AssetType::Unknown;
    std::filesystem::path path;  // absolute
    std::string relative;        // relative to the project root, '/' separators
};

class AssetDatabase {
public:
    // Scans <projectRoot>/Assets (and <projectRoot>/Audio when it exists) and creates missing .meta files.
    bool open(const std::filesystem::path& projectRoot, std::string* error = nullptr);
    void close();
    bool isOpen() const { return !root_.empty(); }
    // The root is in a mounted content package (a packaged game build, me/core/VirtualFiles.h): files are read
    // through the virtual file system and no .meta file is ever written.
    bool readOnly() const { return readOnly_; }
    void refresh();  // rescan after files were added/removed outside the editor

    // refresh() in two parts, so that the slow one (reading the folders and the .meta files) can run on a worker:
    // scan() only reads and touches no database; apply() replaces the index with what it found, writes the .meta
    // files that are missing and removes those whose asset is gone. A scan is out of date once revision() changed
    // after it started: apply() would undo what the database learned meanwhile, so scan again.
    struct Scan {
        struct Entry {
            AssetInfo info;      // id 0: no .meta file yet, or a broken one
            std::string pathKey; // of byPath_
            std::filesystem::path file;  // as found in the folder (info.path is canonical)
        };
        std::vector<Entry> entries;  // a folder before what is in it
        std::vector<std::filesystem::path> orphans;  // .meta files without their asset
    };
    static Scan scan(const std::filesystem::path& root, bool readOnly = false);
    void apply(Scan scan);
    uint64_t revision() const { return revision_; }  // grows with every change of the index

    // (also the assets made while the game runs, me/assets/GeneratedAssets.h)
    const AssetInfo* find(AssetId id) const;
    const AssetInfo* findByPath(const std::filesystem::path& absolutePath) const;
    // Registers a file (creating its .meta if needed) and returns its id.
    AssetId ensure(const std::filesystem::path& absolutePath);
    std::vector<const AssetInfo*> all() const;
    // The assets of one type (Unknown: every type) in a folder relative to the project root ("Assets/Data":
    // that folder and the folders in it; empty: everywhere), sorted by path. Upper / lower case and '\' in
    // `folder` do not matter.
    std::vector<const AssetInfo*> list(AssetType type, std::string_view folder = {}) const;
    // The content of a text asset (AssetType::Text: .txt, .json, .csv, .xml, .md) without a UTF-8 byte order
    // mark. False: no such asset, another type, or the file cannot be read.
    bool readText(AssetId id, std::string& out) const;

    // Moves/renames a file or folder together with its .meta files. Ids stay the same.
    bool move(const std::filesystem::path& from, const std::filesystem::path& to, std::string* error = nullptr);
    // Deletes a file or folder, its .meta files and imported data.
    bool remove(const std::filesystem::path& path, std::string* error = nullptr);

    const std::filesystem::path& root() const { return root_; }
    std::filesystem::path assetsDir() const { return root_ / "Assets"; }
    // The project's audio (sounds, audio events, mixer): package me.audio.
    std::filesystem::path audioDir() const { return root_ / "Audio"; }
    std::filesystem::path libraryDir() const { return root_ / "Library"; }
    // Where imported data for an asset is cached, e.g. Library/Imported/<id>.mesh
    std::filesystem::path importedPath(AssetId id, const char* extension) const;

    std::string displayName(AssetId id) const;  // file name, or "(missing)"

    static AssetType typeFromExtension(const std::filesystem::path& path);
    static const char* typeName(AssetType type);
    static std::string idToString(AssetId id);
    static AssetId idFromString(std::string_view text);
    static AssetId newId();

private:
    static void scanDirectory(const std::filesystem::path& root, const std::filesystem::path& dir, bool readOnly, Scan& out);
    static Scan::Entry scanFile(const std::filesystem::path& root, const std::filesystem::path& file, AssetType type, bool readOnly);
    AssetId add(Scan::Entry entry);  // gives it an id (and a .meta file) when it has none of its own

    std::filesystem::path root_;
    bool readOnly_ = false;
    uint64_t revision_ = 0;
    std::unordered_map<AssetId, AssetInfo> byId_;
    std::unordered_map<std::string, AssetId> byPath_;  // generic absolute path string -> id
};

// The asset database of the open project (set by the editor / game), used by systems that
// have no other way to reach it — e.g. prefab instantiation requested from C#.
AssetDatabase* activeAssets();
void setActiveAssets(AssetDatabase* assets);

}  // namespace me

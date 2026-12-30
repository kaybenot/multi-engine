#include "me/editor/StandardLit.h"

#include "SurfaceGraphs.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Material.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {
// The same graph? Not compared: where its nodes are and its notes. Numbers may have gone through a float.
bool sameGraph(const json& a, const json& b) {
    if (a.is_number() && b.is_number()) return std::abs(a.get<double>() - b.get<double>()) < 1e-5;
    if (a.is_array() && b.is_array()) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (!sameGraph(a[i], b[i])) return false;
        return true;
    }
    if (a.is_object() && b.is_object()) {
        const auto compared = [](const std::string& key) { return key != "view" && key != "notes" && key != "pos"; };
        for (const auto& [key, value] : a.items())
            if (compared(key) && (!b.contains(key) || !sameGraph(value, b[key]))) return false;
        for (const auto& [key, value] : b.items())
            if (compared(key) && !a.contains(key)) return false;
        return true;
    }
    return a == b;
}

bool writeGraph(const fs::path& path, std::string* error) {
    std::ofstream out(path, std::ios::binary);
    out << standardLitGraph();
    if (out) return true;
    if (error) *error = "cannot write " + pathToUtf8(path);
    return false;
}

// A graph of an earlier engine that nobody edited becomes the current one.
bool upgradeGraph(const fs::path& path, std::string* error, bool* upgraded) {
    json graph;
    if (!scene::readJson(path, graph)) return true;
    for (const char* earlier : kEarlierGraphs)
        if (sameGraph(json::parse(earlier), graph)) {
            if (!writeGraph(path, error)) return false;
            logInfo("{}: updated to this engine's Standard Lit (ORM and emission maps)", pathToUtf8(path.filename()));
            if (upgraded) *upgraded = true;
            return true;
        }
    return true;
}

constexpr AssetId kSkinBesideLayeredId = 0x5a17d1a700000102ull;  // Standard Skin where Layered Lit has its id

fs::path surfaceGraphPath(const AssetDatabase& assets, SurfaceType type) {
    return assets.assetsDir() / "Shaders" / (std::string(surfaceGraphName(type)) + ".shadergraph");
}
}  // namespace

bool ensureStandardLit(AssetDatabase& assets, std::string* error, bool* created) {
    if (const AssetInfo* info = assets.find(kStandardLitId)) return upgradeGraph(info->path, error, created);
    const fs::path path = assets.assetsDir() / "Shaders" / "Standard Lit.shadergraph";
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (!(fs::exists(path, ec) ? upgradeGraph(path, error, nullptr) : writeGraph(path, error))) return false;
    fs::path meta = path;
    meta += ".meta";
    scene::writeJson(meta, json{{"guid", AssetDatabase::idToString(kStandardLitId)}, {"type", "shader graph"}});
    assets.ensure(path);
    if (created) *created = true;
    return true;
}

bool layeredLitHasSkinId(const AssetDatabase& assets) {
    const AssetInfo* info = assets.find(kStandardSkinId);
    if (!info) return false;
    const std::string name = pathToUtf8(info->path.stem());
    if (name == "Layered Lit") return true;
    if (name == surfaceGraphName(SurfaceType::Skin)) return false;
    // renamed: what it is made of
    json graph;
    if (!scene::readJson(info->path, graph) || !graph.is_object()) return false;
    if (const auto settings = graph.find("settings"); settings != graph.end() && settings->is_object() && settings->value("surface", json()) == "skin") return false;
    const auto nodes = graph.find("nodes");
    return nodes != graph.end() && nodes->is_array() && std::any_of(nodes->begin(), nodes->end(), [](const json& node) {
        const auto type = node.is_object() ? node.find("type") : node.end();
        return type != node.end() && type->is_string() && type->get_ref<const std::string&>().starts_with("layers.");
    });
}

uint64_t surfaceGraphId(const AssetDatabase& assets, SurfaceType type) {
    const AssetId id = kStandardLitId + static_cast<uint64_t>(type);
    if (type != SurfaceType::Skin) return id;
    if (assets.find(kSkinBesideLayeredId)) return kSkinBesideLayeredId;
    if (!layeredLitHasSkinId(assets)) return id;
    // both files were put into the project from others: it gave the second one a new id
    const AssetInfo* file = assets.findByPath(surfaceGraphPath(assets, type));
    return file ? file->id : kSkinBesideLayeredId;
}

std::optional<SurfaceType> surfaceTypeOfGraph(const AssetDatabase& assets, uint64_t graph) {
    if (graph == kStandardSkinId) return layeredLitHasSkinId(assets) ? std::nullopt : std::optional(SurfaceType::Skin);
    if (graph >= kStandardLitId && graph - kStandardLitId < static_cast<uint64_t>(kSurfaceTypeCount)) return static_cast<SurfaceType>(graph - kStandardLitId);
    if (graph && graph == surfaceGraphId(assets, SurfaceType::Skin)) return SurfaceType::Skin;
    return std::nullopt;
}

namespace {
// A ready-made graph with an id of its own, written into the project when it is not there.
bool ensureGraph(AssetDatabase& assets, AssetId id, const char* name, const std::function<json()>& graph, std::string* error, bool* created) {
    if (assets.find(id)) return true;
    const fs::path path = assets.assetsDir() / "Shaders" / (std::string(name) + ".shadergraph");
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (!fs::exists(path, ec)) {
        std::ofstream out(path, std::ios::binary);
        out << graph().dump(2) << "\n";
        if (!out) {
            if (error) *error = "cannot write " + pathToUtf8(path);
            return false;
        }
    }
    fs::path meta = path;
    meta += ".meta";
    scene::writeJson(meta, json{{"guid", AssetDatabase::idToString(id)}, {"type", "shader graph"}});
    assets.ensure(path);
    if (created) *created = true;
    return true;
}
}  // namespace

bool ensureSurfaceGraph(AssetDatabase& assets, SurfaceType type, std::string* error, bool* created) {
    if (type == SurfaceType::Standard) return ensureStandardLit(assets, error, created);
    return ensureGraph(assets, surfaceGraphId(assets, type), surfaceGraphName(type), [&] { return surfaceGraph(type); }, error, created);
}

bool ensureReliefGraph(AssetDatabase& assets, std::string* error, bool* created) {
    return ensureGraph(assets, kStandardReliefId, kStandardReliefName, reliefGraph, error, created);
}

const char* surfaceTypeName(SurfaceType type) {
    switch (type) {
        case SurfaceType::Skin: return tr("Skin");
        case SurfaceType::Leaves: return tr("Leaves (translucent)");
        case SurfaceType::ClearCoat: return tr("Clear coat");
        case SurfaceType::Cloth: return tr("Cloth");
        case SurfaceType::Glass: return tr("Glass");
        default: return tr("Standard");
    }
}

const char* surfaceTypeHint(SurfaceType type) {
    switch (type) {
        case SurfaceType::Skin: return tr("Skin: light spreads under the surface, so the edges of shadows turn soft and red, and shines through thin parts like ears.");
        case SurfaceType::Leaves: return tr("Leaves: light shines through from the other side. Also for grass, paper and curtains.");
        case SurfaceType::ClearCoat: return tr("Clear coat: a smooth layer of lacquer over the surface. For car paint and varnished wood.");
        case SurfaceType::Cloth: return tr("Cloth: fibers catch the light at the edges. For velvet, wool and felt.");
        case SurfaceType::Glass: return tr("Glass: shows what is behind it, bent, blurred when it is not smooth, and colored. Always transparent.");
        default: return tr("Standard: metal, plastic, wood, stone and most other things.");
    }
}

const char* surfaceTypeId(SurfaceType type) {
    static constexpr const char* kIds[kSurfaceTypeCount] = {"standard", "skin", "leaves", "clearCoat", "cloth", "glass"};
    return kIds[static_cast<size_t>(type)];
}

void setValuesForMaps(MaterialFile& material) {
    const auto has = [&](const char* map) {
        const auto it = material.textures.find(map);
        return it != material.textures.end() && it->second != 0;
    };
    if (has("_OrmMap")) {
        material.values.try_emplace("_Metallic", std::array<float, 4>{1, 0, 0, 0});
        material.values.try_emplace("_Smoothness", std::array<float, 4>{0, 0, 0, 0});
    }
    if (has("_EmissionMap")) material.values.try_emplace("_EmissionColor", std::array<float, 4>{1, 1, 1, 1});
}

void resetValuesForMap(MaterialFile& material, const std::string& map) {
    const auto reset = [&](const char* name, std::array<float, 4> value) {
        const auto it = material.values.find(name);
        if (it != material.values.end() && it->second == value) material.values.erase(it);
    };
    if (map == "_OrmMap") {
        reset("_Metallic", {1, 0, 0, 0});
        reset("_Smoothness", {0, 0, 0, 0});
    } else if (map == "_EmissionMap") {
        reset("_EmissionColor", {1, 1, 1, 1});
    }
}

}  // namespace me::editor

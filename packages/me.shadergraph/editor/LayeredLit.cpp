#include "LayeredLit.h"

#include <cstdio>
#include <filesystem>
#include <system_error>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"
#include "me/editor/StandardLit.h"

namespace me::shadergraph {
namespace fs = std::filesystem;

Graph makeLayeredLitGraph() {
    Graph g = makeDefaultGraph(MaterialModel::Lit);
    g.settings.normalSpace = NormalSpace::World;

    // a property and the node that reads it
    const auto property = [&](const std::string& name, const std::string& reference, ShaderPropertyType type, std::array<float, 4> value, float x, float y) {
        Property p;
        char id[9];
        std::snprintf(id, sizeof id, "1a7e%04x", static_cast<unsigned>(g.properties.size() + 1));  // (the same file in every project)
        p.id = id;
        p.name = name;
        p.reference = reference;
        p.type = type;
        p.value = value;
        g.properties.push_back(p);
        const NodeId node = g.add("property", x, y);
        g.find(node)->texts["Property"] = p.id;
        return node;
    };
    const auto range = [&](float min, float max) {
        Property& p = g.properties.back();
        p.slider = true;
        p.rangeMin = min;
        p.rangeMax = max;
    };
    using Type = ShaderPropertyType;
    const NodeId weights = g.add("layers.weights", -760, -260);
    const NodeId heightBlend = property("Height Blend", "_HeightBlend", Type::Float, {0.35f, 0, 0, 0}, -760, 0);
    range(0, 1);
    const NodeId farTiling = property("Far Tiling", "_FarTiling", Type::Float, {0.35f, 0, 0, 0}, -760, 80);
    range(0, 1);
    const NodeId farDistance = property("Far Distance", "_FarDistance", Type::Float, {35, 0, 0, 0}, -760, 160);

    NodeId before = kNoNode;
    for (int i = 0; i < 5; ++i) {
        const std::string group = i == 0 ? "Base/" : "Layer " + std::to_string(i) + "/", number = i == 0 ? "" : std::to_string(i);
        const float x = -400.0f + 560.0f * static_cast<float>(i);
        float y = 300;
        const NodeId layer = g.add("layers.add", x + 260, -100);
        const auto input = [&](int port, const char* name, const std::string& reference, Type type, std::array<float, 4> value) {
            g.connect(property(group + name, reference + number, type, value, x, y), 0, layer, port);
            y += 70;
        };
        if (before != kNoNode)
            for (int port = 0; port < 3; ++port) g.connect(before, port, layer, port);
        g.connect(weights, i, layer, 3);
        input(4, "Base Map", "_BaseMap", Type::Texture2D, {});
        input(7, "Color", "_BaseColor", Type::Color, {1, 1, 1, 1});
        input(5, "Normal Map", "_NormalMap", Type::Texture2D, {});
        g.properties.back().textureDefault = TextureDefault::Normal;
        input(8, "Normal Strength", "_NormalStrength", Type::Float, {1, 0, 0, 0});
        range(0, 2);
        input(6, "ORM Map", "_OrmMap", Type::Texture2D, {});
        input(9, "Smoothness", "_Smoothness", Type::Float, {});
        range(0, 1);
        input(11, "Size", "_Size", Type::Float, {2, 0, 0, 0});
        input(14, "Height Offset", "_HeightOffset", Type::Float, {});
        range(-1, 1);
        input(12, "Three Sides", "_ThreeSides", Type::Bool, {});
        input(13, "Mesh UV", "_MeshUv", Type::Bool, {});
        g.connect(heightBlend, 0, layer, 15);
        g.connect(farTiling, 0, layer, 16);
        g.connect(farDistance, 0, layer, 17);
        before = layer;
    }
    const NodeId blend = g.add("layers.blend", 2700, -100), object = g.add("input.object", 2700, 160), tinted = g.add("math.multiply", 2960, -100);
    for (int port = 0; port < 3; ++port) g.connect(before, port, blend, port);
    const NodeId fragment = g.master(false);
    g.connect(blend, 0, tinted, 0);
    g.connect(object, 3, tinted, 1);
    g.connect(tinted, 0, fragment, 0);
    g.connect(blend, 2, fragment, 1);
    g.connect(blend, 3, fragment, 2);
    g.connect(blend, 4, fragment, 3);
    g.connect(blend, 5, fragment, 5);
    g.find(fragment)->x = g.find(g.master(true))->x = 3220;
    g.find(fragment)->y = -100;
    g.find(g.master(true))->y = -340;
    g.notes.push_back({1, -760, -520, 900, 200,
                       "Layered Lit: a base and four layers of textures, blended by the mesh's weights (MeshData.Layers in C#, or vertex colors: red, "
                       "green, blue and alpha are layers 1 to 4). ORM Map: occlusion, roughness, metallic, and the height in alpha. More layers: "
                       "chain more Add Layer nodes; a material has room for 16 textures. Weights may come from anywhere: a texture, noise, the "
                       "slope. Editing this graph changes every material that uses it, so copy it for a look of your own."});
    g.viewX = -800;
    g.viewY = -560;
    g.zoom = 0.4f;
    return g;
}

namespace {
fs::path layeredLitPath(const AssetDatabase& assets) { return assets.assetsDir() / "Shaders" / (std::string(kLayeredLitName) + ".shadergraph"); }
}  // namespace

uint64_t layeredLitId(const AssetDatabase& assets) {
    if (assets.find(kLayeredLitId)) return kLayeredLitId;
    if (!assets.find(editor::kStandardSkinId)) return kLayeredLitId;
    if (editor::layeredLitHasSkinId(assets)) return editor::kStandardSkinId;
    // both files were put into the project from others: it gave the second one a new id
    const AssetInfo* file = assets.findByPath(layeredLitPath(assets));
    return file ? file->id : kLayeredLitId;
}

bool ensureLayeredLit(AssetDatabase& assets, std::string* error, bool* created) {
    const AssetId id = layeredLitId(assets);
    if (assets.find(id)) return true;
    const fs::path path = layeredLitPath(assets);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (!fs::exists(path, ec) && !saveGraph(path, makeLayeredLitGraph(), error)) return false;
    fs::path meta = path;
    meta += ".meta";
    scene::writeJson(meta, nlohmann::json{{"guid", AssetDatabase::idToString(id)}, {"type", "shader graph"}});
    assets.ensure(path);
    if (created) *created = true;
    return true;
}

}  // namespace me::shadergraph

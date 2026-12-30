#pragma once
// The texts of the ready-made graphs of the material types (docs/design/material-types.md): Standard Lit with the inputs of
// one type linked to properties. StandardLit.cpp writes them into projects; render_tests draws with them.
#include <array>
#include <cstdio>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "StandardLitGraph.h"
#include "me/assets/Material.h"

namespace me::editor {

inline const char* surfaceGraphName(SurfaceType type) {
    static constexpr const char* kNames[kSurfaceTypeCount] = {"Standard Lit", "Standard Skin", "Standard Leaves", "Standard Clear Coat", "Standard Cloth", "Standard Glass"};
    return kNames[static_cast<size_t>(type)];
}

namespace surfacegraph {
// Adds a property, its node and what the type needs between it and the Fragment node (id 2 in Standard Lit). The numbers of
// the node's inputs: kSurfaceInputs in me.shadergraph's Graph.h.
struct Builder {
    nlohmann::json graph = nlohmann::json::parse(standardLitGraph());
    int node = 40, property = 0xb1;
    float y = 1300;

    int addNode(const char* type, float x, nlohmann::json options = {}) {
        nlohmann::json n = {{"id", node}, {"type", type}, {"pos", {x, y}}};
        if (!options.is_null()) n["options"] = std::move(options);
        graph["nodes"].push_back(std::move(n));
        return node++;
    }
    void link(int from, int output, int to, int input) { graph["links"].push_back({from, output, to, input}); }
    int addProperty(const char* name, const char* reference, const char* type, std::array<float, 4> value, bool slider = false, float most = 1.0f, float least = 0.0f,
                    float x = 0) {
        char id[16];
        std::snprintf(id, sizeof(id), "5a0000%02x", property++);
        nlohmann::json p = {{"id", id},          {"name", name}, {"reference", reference}, {"type", type},   {"value", value},
                            {"hdr", false},      {"slider", slider}, {"min", least},       {"max", most},    {"exposed", true}};
        if (std::string_view(type) == "texture2d")
            p.update({{"texture", "0000000000000000"}, {"default", "white"}, {"filter", "trilinear"}, {"wrap", "repeat"}});
        graph["properties"].push_back(std::move(p));
        return addNode("property", x, {{"Property", id}});
    }
    void number(const char* name, const char* reference, float value, int input, float most = 1.0f, float least = 0.0f) {
        link(addProperty(name, reference, "float", {value, 0, 0, 0}, true, most, least), 0, 2, input);
        y += 100;
    }
    void color(const char* name, const char* reference, std::array<float, 4> value, int input) {
        link(addProperty(name, reference, "color", value), 0, 2, input);
        y += 100;
    }
    // A texture, white without one; the node to take its channels from (0: rgba, 1-4: r, g, b, a).
    int map(const char* name, const char* reference) {
        const int sample = addProperty(name, reference, "texture2d", {0, 0, 0, 0}, false, 1.0f, 0.0f, -400);
        const int texture = addNode("texture.sample", -200, {{"Type", 0}, {"Default", 0}, {"Filter", 2}, {"Wrap", 0}});
        link(sample, 0, texture, 0);
        return texture;
    }
    // A channel of a texture x a property.
    void mapped(int texture, int channel, const char* name, const char* reference, const char* type, std::array<float, 4> value, int input) {
        const int factor = addProperty(name, reference, type, value, std::string_view(type) == "float");
        const int product = addNode("math.multiply", 220);
        link(texture, channel, product, 0);
        link(factor, 0, product, 1);
        link(product, 0, 2, input);
        y += 140;
    }
    void defaultOf(const char* reference, std::array<float, 4> value) {
        for (nlohmann::json& p : graph["properties"])
            if (p["reference"] == reference) p["value"] = value;
    }
};
}  // namespace surfacegraph

inline nlohmann::json surfaceGraph(SurfaceType type) {
    surfacegraph::Builder b;
    nlohmann::json& settings = b.graph["settings"];
    const char* note = "";
    switch (type) {
        case SurfaceType::Standard: return b.graph;
        case SurfaceType::Skin:
            settings["surface"] = "skin";
            b.defaultOf("_Smoothness", {0.45f, 0, 0, 0});
            b.number("Subsurface", "_Subsurface", 1.0f, 12);
            b.color("Subsurface Color", "_SubsurfaceColor", {1.0f, 0.62f, 0.48f, 1.0f}, 13);
            b.mapped(b.map("Thickness Map", "_ThicknessMap"), 1, "Thickness", "_Thickness", "float", {1, 0, 0, 0}, 14);
            note = "Subsurface: how far light spreads under the skin, Subsurface Color: how far each color does (red the farthest). Thickness Map (red): "
                   "black where light shines through (ears, nostrils, fingers), white where it does not.";
            break;
        case SurfaceType::Leaves:
            settings["surface"] = "leaves";
            settings["cull"] = "off";
            settings["alphaClip"] = true;
            b.number("Alpha Cutoff", "_Cutoff", 0.5f, 7);
            b.mapped(b.map("Translucency Map", "_TranslucencyMap"), 1, "Translucency", "_Translucency", "float", {0.7f, 0, 0, 0}, 15);
            b.color("Translucency Color", "_TranslucencyColor", {1, 1, 1, 1}, 16);
            note = "Translucency: how much light from the other side shines through, in the base color x Translucency Color. Pixels of the Base Map with "
                   "alpha below Alpha Cutoff are not drawn.";
            break;
        case SurfaceType::ClearCoat:
            settings["surface"] = "clearCoat";
            b.mapped(b.map("Coat Map", "_CoatMap"), 1, "Coat", "_Coat", "float", {1, 0, 0, 0}, 8);
            b.number("Coat Smoothness", "_CoatSmoothness", 0.95f, 9);
            note = "A layer of lacquer over the surface: Metallic, Smoothness and the Normal Map are the paint's under it. Coat Map (red): where the "
                   "lacquer is.";
            break;
        case SurfaceType::Cloth: {
            settings["surface"] = "cloth";
            b.defaultOf("_Smoothness", {0.1f, 0, 0, 0});
            const int map = b.map("Sheen Map", "_SheenMap");
            b.mapped(map, 0, "Sheen Color", "_SheenColor", "color", {0.6f, 0.6f, 0.6f, 1.0f}, 10);
            b.mapped(map, 4, "Sheen Roughness", "_SheenRoughness", "float", {0.5f, 0, 0, 0}, 11);
            note = "Sheen: the light the fibers catch at the edges. Sheen Map: its color, and in alpha its roughness, as in glTF.";
            break;
        }
        case SurfaceType::Glass:
            settings["surface"] = "glass";
            settings["transparent"] = true;
            b.defaultOf("_Smoothness", {1, 0, 0, 0});
            b.mapped(b.map("Transmission Map", "_TransmissionMap"), 1, "Transmission", "_Transmission", "float", {1, 0, 0, 0}, 17);
            b.number("Index of Refraction", "_Ior", 1.5f, 18, 2.5f, 1.0f);
            b.number("Glass Thickness", "_GlassThickness", 0.0f, 19, 2.0f);
            b.color("Absorption Color", "_AbsorptionColor", {1, 1, 1, 1}, 20);
            b.number("Absorption Distance", "_AbsorptionDistance", 1.0f, 21, 10.0f);
            note = "Base Color tints what is behind it, Smoothness below 1 frosts it. Glass Thickness: how many meters of glass the light crosses; 0 is a "
                   "thin pane, which does not bend it. White light has the Absorption Color after Absorption Distance meters.";
            break;
    }
    b.graph["notes"].push_back({{"id", 2}, {"rect", {-420.0, 1180.0 - 80.0, 700.0, 110.0}}, {"text", note}});
    return b.graph;
}

// Standard Relief (docs/design/parallax-relief.md): Standard Lit whose maps are read where the view meets a height map.
inline nlohmann::json reliefGraph() {
    surfacegraph::Builder b;
    std::vector<int> samples;
    for (const nlohmann::json& n : b.graph["nodes"])
        if (n["type"] == "texture.sample") samples.push_back(n["id"].get<int>());
    b.y = 1300;
    const int map = b.addProperty("Height Map", "_HeightMap", "texture2d", {0, 0, 0, 0}, false, 1, 0, -1100);
    const auto put = [&](const char* name, const char* reference, const char* type, std::array<float, 4> value, bool slider = false, float most = 1.0f) {
        b.y += 100;
        return b.addProperty(name, reference, type, value, slider, most, 0, -1100);
    };
    const int depth = put("Relief Depth", "_ReliefDepth", "float", {0.05f, 0, 0, 0}, true, 0.5f);
    const int silhouettes = put("Silhouettes", kSilhouettesReference, "bool", {1, 0, 0, 0});
    const int cut = put("Cut Edges", "_CutEdges", "bool", {0, 0, 0, 0});
    const int edges = put("Edges", "_Edges", "vector4", {0, 0, 1, 1});
    const int shadows = put("Relief Shadows", "_ReliefShadows", "float", {1, 0, 0, 0}, true);
    b.y = 1300;
    const int relief = b.addNode("uv.relief", -800, {{"Channel", 0}, {"Default", 0}, {"Filter", 2}, {"Wrap", 0}});
    b.link(map, 0, relief, 0);
    b.link(depth, 0, relief, 2);
    b.link(silhouettes, 0, relief, 3);
    b.link(cut, 0, relief, 4);
    b.link(edges, 0, relief, 5);
    b.link(shadows, 0, relief, 6);
    for (const int sample : samples) b.link(relief, 0, sample, 1);
    b.graph["notes"].push_back({{"id", 2}, {"rect", {-1100.0, 1120.0, 700.0, 130.0}}, {"text",
        "Height Map (red): white lies on the mesh, black is Relief Depth meters below it. Silhouettes: the relief stands out at the edge of curved surfaces "
        "(off: cheaper). Cut Edges: also at the sides of Edges, a rectangle in the mesh's UVs (min x, min y, max x, max y), for walls and tiles that end there."}});
    return b.graph;
}

}  // namespace me::editor

// Models brought into a project (docs/design/material-maps.md): the maps a file mentions and the ones that lie next to it,
// ORM maps used as they are or packed, tangents of the file and made ones, materials an earlier engine wrote.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <SDL3/SDL_surface.h>
#include <nlohmann/json.hpp>

#include "ModelImporter.h"
#include "me/assets/Material.h"
#include "me/assets/Scene.h"
#include "me/editor/Platform.h"
#include "me/editor/StandardLit.h"
#include "me/testing/Check.h"

using namespace me;
using namespace me::editor;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {
using Color = std::array<uint8_t, 4>;

// A project of its own in a temporary folder.
struct TestProject {
    fs::path root;
    AssetDatabase assets;
    explicit TestProject(const char* name) : root(fs::temp_directory_path() / "me_model_import_tests" / name) {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "Assets", ec);
        std::string error;
        CHECK(assets.open(root, &error));
    }
    ~TestProject() {
        assets.close();
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    fs::path file(const std::string& name) const { return root / "Assets" / pathFromUtf8(name); }
    void text(const std::string& name, const std::string& content) const { std::ofstream(file(name), std::ios::binary) << content; }
    void image(const std::string& name, Color c, int size = 4) const {
        std::vector<Color> pixels(static_cast<size_t>(size) * static_cast<size_t>(size), c);
        SDL_Surface* s = SDL_CreateSurfaceFrom(size, size, SDL_PIXELFORMAT_RGBA32, pixels.data(), size * 4);
        CHECK(s && SDL_SavePNG(s, pathToUtf8(file(name)).c_str()));
        SDL_DestroySurface(s);
    }
    ModelImport import(const std::string& name) {
        ModelImport model;
        std::string error;
        const AssetId id = assets.ensure(file(name));
        const bool ok = importModel(file(name), readImportSettings(file(name)), model, &error) && writeModelImport(assets, id, model, &error);
        if (!ok) std::printf("  %s: %s\n", name.c_str(), error.c_str());
        CHECK(ok);
        return model;
    }
    MaterialFile material(const std::string& name, SurfaceType type = SurfaceType::Standard) const {
        MaterialFile m;
        std::string error;
        CHECK(readMaterialFile(file(name), m, &error));
        CHECK(m.shader == surfaceGraphId(assets, type) && assets.find(m.shader));
        return m;
    }
    // The file name of a material's texture, and what its .meta says it is.
    std::string texture(const MaterialFile& m, const char* map, const char* kind = nullptr) const {
        const auto it = m.textures.find(map);
        const AssetInfo* info = it == m.textures.end() ? nullptr : assets.find(it->second);
        if (!info) return {};
        if (kind) {
            fs::path meta = info->path;
            meta += ".meta";
            json j;
            CHECK(scene::readJson(meta, j) && j.contains("texture") && j["texture"].value("kind", "") == kind);
        }
        return pathToUtf8(info->path.filename());
    }
};

Color firstPixel(const fs::path& file, int* width = nullptr) {
    Color c{};
    SDL_Surface* loaded = SDL_LoadPNG(pathToUtf8(file).c_str());
    SDL_Surface* s = loaded ? SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32) : nullptr;
    CHECK(s != nullptr);
    if (s) {
        std::memcpy(c.data(), s->pixels, 4);
        if (width) *width = s->w;
        SDL_DestroySurface(s);
    }
    if (loaded) SDL_DestroySurface(loaded);
    return c;
}

float value(const MaterialFile& m, const char* name, float missing = -1.0f) {
    const auto it = m.values.find(name);
    return it == m.values.end() ? missing : it->second[0];
}
bool near(float a, float b) { return std::abs(a - b) < 1e-4f; }

// A square on the ground, 1 m wide, as glTF: U along +X, the image's top at -Z. `tangent`: the file's own ("" : none).
json gltfSquare(const TestProject& project, const std::string& name, const json& material, const std::vector<std::string>& images, const float* tangent = nullptr) {
    const float positions[4][3] = {{-0.5f, 0, -0.5f}, {0.5f, 0, -0.5f}, {-0.5f, 0, 0.5f}, {0.5f, 0, 0.5f}}, uvs[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    std::string bin;
    const auto add = [&](const void* data, size_t bytes) { bin.append(static_cast<const char*>(data), bytes); };
    add(positions, sizeof(positions));
    for (int i = 0; i < 4; ++i) add(std::array<float, 3>{0, 1, 0}.data(), 12);
    add(uvs, sizeof(uvs));
    const uint16_t indices[6] = {0, 2, 1, 1, 2, 3};
    add(indices, sizeof(indices));
    if (tangent)
        for (int i = 0; i < 4; ++i) {  // (not all the same: assimp takes such an array for damaged)
            const float t[4] = {tangent[0] + 0.005f * static_cast<float>(i), tangent[1], tangent[2], tangent[3]};
            add(t, sizeof(t));
        }
    project.text(name + ".bin", bin);
    const auto view = [](size_t offset, size_t bytes) { return json{{"buffer", 0}, {"byteOffset", offset}, {"byteLength", bytes}}; };
    json g{{"asset", {{"version", "2.0"}}},
           {"scene", 0},
           {"scenes", {{{"nodes", {0}}}}},
           {"nodes", json::array({{{"name", "Square"}, {"mesh", 0}}})},
           {"buffers", json::array({{{"uri", name + ".bin"}, {"byteLength", bin.size()}}})},
           {"bufferViews", json::array({view(0, 48), view(48, 48), view(96, 32), view(128, 12)})},
           {"accessors", json::array({{{"bufferView", 0}, {"componentType", 5126}, {"count", 4}, {"type", "VEC3"}, {"min", {-0.5, 0, -0.5}}, {"max", {0.5, 0, 0.5}}},
                                      {{"bufferView", 1}, {"componentType", 5126}, {"count", 4}, {"type", "VEC3"}},
                                      {{"bufferView", 2}, {"componentType", 5126}, {"count", 4}, {"type", "VEC2"}},
                                      {{"bufferView", 3}, {"componentType", 5123}, {"count", 6}, {"type", "SCALAR"}}})},
           {"meshes", json::array({{{"primitives", json::array({{{"attributes", {{"POSITION", 0}, {"NORMAL", 1}, {"TEXCOORD_0", 2}}}, {"indices", 3}, {"material", 0}}})}}})},
           {"materials", json::array({material})}};
    if (tangent) {
        g["bufferViews"].push_back(view(140, 64));
        g["accessors"].push_back({{"bufferView", 4}, {"componentType", 5126}, {"count", 4}, {"type", "VEC4"}});
        g["meshes"][0]["primitives"][0]["attributes"]["TANGENT"] = 4;
    }
    for (const std::string& image : images) {
        g["images"].push_back({{"uri", image}});
        g["textures"].push_back({{"source", g["textures"].size()}});
    }
    return g;
}

void testGltfMaps() {
    std::printf("glTF: maps\n");
    TestProject p("gltf");
    p.image("base.png", {200, 100, 50, 255});
    p.image("surface.png", {128, 64, 255, 255});
    p.image("bumps.png", {128, 128, 255, 255});
    p.image("light.png", {255, 0, 0, 255});
    p.image("ao.png", {100, 100, 100, 255}, 8);
    const std::vector<std::string> images = {"base.png", "surface.png", "bumps.png", "light.png", "ao.png"};
    json m{{"name", "Crate"},
           {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}, {"metallicRoughnessTexture", {{"index", 1}}}, {"metallicFactor", 0.75}, {"roughnessFactor", 0.5}}},
           {"normalTexture", {{"index", 2}, {"scale", 0.5}}},
           {"occlusionTexture", {{"index", 1}, {"strength", 0.25}}},
           {"emissiveTexture", {{"index", 3}}},
           {"emissiveFactor", {1.0, 0.5, 0.25}},
           {"extensions", {{"KHR_materials_emissive_strength", {{"emissiveStrength", 4.0}}}}}};
    json file = gltfSquare(p, "crate", m, images);
    file["extensionsUsed"] = {"KHR_materials_emissive_strength"};
    p.text("crate.gltf", file.dump());
    p.import("crate.gltf");
    const MaterialFile crate = p.material("crate Materials/Crate.mat");
    CHECK(p.texture(crate, "_BaseMap") == "base.png" && p.texture(crate, "_NormalMap", "normal") == "bumps.png");
    CHECK(p.texture(crate, "_OrmMap", "data") == "surface.png");  // one image with all three: as it is
    CHECK(p.texture(crate, "_EmissionMap") == "light.png");
    CHECK(near(value(crate, "_Metallic"), 0.75f) && near(value(crate, "_Smoothness"), 0.5f));
    CHECK(near(value(crate, "_NormalStrength"), 0.5f) && near(value(crate, "_OcclusionStrength"), 0.25f));
    const auto glow = crate.values.at("_EmissionColor");
    CHECK(near(glow[0], 4.0f) && near(glow[1], 2.0f) && near(glow[2], 1.0f));
    CHECK(!fs::exists(p.file("crate Materials/Crate_ORM.png")));

    // no occlusion in the file: the red channel means nothing
    m.erase("occlusionTexture");
    m["name"] = "NoOcclusion";
    p.text("plain.gltf", gltfSquare(p, "plain", m, images).dump());
    p.import("plain.gltf");
    const MaterialFile plain = p.material("plain Materials/NoOcclusion.mat");
    CHECK(p.texture(plain, "_OrmMap") == "surface.png" && value(plain, "_OcclusionStrength") == 0.0f);

    // occlusion in an image of its own: packed, as large as the largest
    m["occlusionTexture"] = {{"index", 4}};
    m["name"] = "Separate";
    p.text("separate.gltf", gltfSquare(p, "separate", m, images).dump());
    p.import("separate.gltf");
    const MaterialFile separate = p.material("separate Materials/Separate.mat");
    CHECK(p.texture(separate, "_OrmMap", "data") == "Separate_ORM.png" && value(separate, "_OcclusionStrength") == -1.0f);
    int width = 0;
    CHECK((firstPixel(p.file("separate Materials/Separate_ORM.png"), &width) == Color{100, 64, 255, 255}) && width == 8);

    // a second set of texture coordinates, which meshes do not have
    m["occlusionTexture"] = {{"index", 4}, {"texCoord", 1}};
    m["name"] = "SecondSet";
    p.text("second.gltf", gltfSquare(p, "second", m, images).dump());
    p.import("second.gltf");
    CHECK(p.texture(p.material("second Materials/SecondSet.mat"), "_OrmMap") == "surface.png");
}

// Glass, lacquer and cloth of glTF files become the material types of the engine.
void testMaterialTypes() {
    std::printf("glTF: material types\n");
    TestProject p("types");
    p.image("mask.png", {255, 128, 0, 255});
    const auto import = [&](const std::string& name, const json& extensions) {
        json file = gltfSquare(p, name, {{"name", "M"}, {"extensions", extensions}}, {"mask.png"});
        for (const auto& [extension, values] : extensions.items()) file["extensionsUsed"].push_back(extension);
        p.text(name + ".gltf", file.dump());
        p.import(name + ".gltf");
    };
    import("glass", {{"KHR_materials_transmission", {{"transmissionFactor", 0.9}, {"transmissionTexture", {{"index", 0}}}}},
                     {"KHR_materials_ior", {{"ior", 1.33}}},
                     {"KHR_materials_volume", {{"thicknessFactor", 0.25}, {"attenuationDistance", 2.0}, {"attenuationColor", {1.0, 0.2140411, 0.0}}}}});
    const MaterialFile glass = p.material("glass Materials/M.mat", SurfaceType::Glass);
    CHECK(near(value(glass, "_Transmission"), 0.9f) && near(value(glass, "_Ior"), 1.33f) && near(value(glass, "_GlassThickness"), 0.25f));
    CHECK(near(value(glass, "_AbsorptionDistance"), 2.0f) && p.texture(glass, "_TransmissionMap", "data") == "mask.png");
    const auto absorption = glass.values.at("_AbsorptionColor");  // the file's is linear, ours sRGB
    CHECK(near(absorption[0], 1.0f) && near(absorption[1], 0.5f) && near(absorption[2], 0.0f));

    import("car", {{"KHR_materials_clearcoat", {{"clearcoatFactor", 0.8}, {"clearcoatRoughnessFactor", 0.25}, {"clearcoatTexture", {{"index", 0}}}}}});
    const MaterialFile car = p.material("car Materials/M.mat", SurfaceType::ClearCoat);
    CHECK(near(value(car, "_Coat"), 0.8f) && near(value(car, "_CoatSmoothness"), 0.75f) && p.texture(car, "_CoatMap", "data") == "mask.png");

    import("coat", {{"KHR_materials_sheen", {{"sheenColorFactor", {0.2140411, 0.0, 1.0}}, {"sheenRoughnessFactor", 0.4}}}});
    const MaterialFile coat = p.material("coat Materials/M.mat", SurfaceType::Cloth);
    CHECK(near(value(coat, "_SheenColor"), 0.5f) && near(coat.values.at("_SheenColor")[2], 1.0f) && near(value(coat, "_SheenRoughness"), 0.4f));
}

void testWhoGetsMaterials() {
    std::printf("which models get materials\n");
    TestProject p("which");
    p.image("bumps.png", {128, 128, 255, 255});
    p.text("color.gltf", gltfSquare(p, "color", {{"name", "Red"}, {"pbrMetallicRoughness", {{"baseColorFactor", {1, 0, 0, 1}}}}}, {}).dump());
    ModelImport model = p.import("color.gltf");
    CHECK(model.materials.empty() && model.mesh.submeshes.empty() && model.mesh.vertices[0].color == packColor(1, 0, 0));
    // a normal map and no color texture, and a lamp without any texture
    p.text("bumpy.gltf", gltfSquare(p, "bumpy", {{"name", "Bumpy"}, {"pbrMetallicRoughness", {{"baseColorFactor", {1, 0, 0, 1}}}}, {"normalTexture", {{"index", 0}}}}, {"bumps.png"}).dump());
    model = p.import("bumpy.gltf");
    const MaterialFile bumpy = p.material("bumpy Materials/Bumpy.mat");
    CHECK(p.texture(bumpy, "_NormalMap") == "bumps.png" && bumpy.textures.size() == 1 && value(bumpy, "_BaseColor") == 1.0f && bumpy.values.at("_BaseColor")[1] == 0.0f);
    CHECK(model.mesh.vertices[0].color == 0xffffffffu);
    p.text("lamp.gltf", gltfSquare(p, "lamp", {{"name", "Lamp"}, {"emissiveFactor", {1, 1, 0}}}, {}).dump());
    p.import("lamp.gltf");
    const MaterialFile lamp = p.material("lamp Materials/Lamp.mat");
    CHECK(lamp.textures.empty() && lamp.values.at("_EmissionColor") == (std::array<float, 4>{1, 1, 0, 1}));
}

const char* const kObj = "mtllib crate.mtl\nv 0 0 0\nv 1 0 0\nv 1 0 -1\nv 0 0 -1\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 1 0\nusemtl Crate\nf 1/1/1 2/2/1 3/3/1 4/4/1\n";

void testSiblings() {
    std::printf("maps next to the color texture\n");
    TestProject p("siblings");
    p.text("crate.obj", kObj);
    p.text("crate.mtl", "newmtl Crate\nKd 1 1 1\nmap_Kd Crate_BaseColor.png\n");
    p.image("Crate_BaseColor.png", {200, 100, 50, 255});
    p.image("Crate_Roughness.png", {50, 50, 50, 255});
    p.image("Crate_Metallic.png", {200, 200, 200, 255});
    p.image("Crate_AO.png", {120, 120, 120, 255});
    p.image("Crate_NormalDX.png", {128, 128, 255, 255});
    p.image("Crate_NormalGL.png", {128, 128, 255, 255});
    p.image("Crate_Emission.png", {0, 0, 255, 255});
    p.image("Barrel_Roughness.png", {1, 1, 1, 255});
    p.import("crate.obj");
    MaterialFile m = p.material("crate Materials/Crate.mat");
    CHECK(p.texture(m, "_BaseMap") == "Crate_BaseColor.png" && p.texture(m, "_NormalMap", "normal") == "Crate_NormalGL.png" && p.texture(m, "_EmissionMap") == "Crate_Emission.png");
    CHECK(p.texture(m, "_OrmMap", "data") == "Crate_ORM.png" && value(m, "_Metallic") == 1.0f && value(m, "_Smoothness") == 0.0f);
    CHECK((firstPixel(p.file("crate Materials/Crate_ORM.png")) == Color{120, 50, 200, 255}));
    CHECK(m.values.at("_EmissionColor") == (std::array<float, 4>{1, 1, 1, 1}));

    // painted again: the packed map follows, the material stays
    p.image("Crate_Roughness.png", {70, 70, 70, 255});
    fs::last_write_time(p.file("Crate_Roughness.png"), fs::file_time_type::clock::now() + std::chrono::seconds(5));
    m.values["_Smoothness"] = {0.1f, 0, 0, 0};
    std::string error;
    CHECK(writeMaterialFile(p.file("crate Materials/Crate.mat"), m, &error));
    p.import("crate.obj");
    CHECK((firstPixel(p.file("crate Materials/Crate_ORM.png")) == Color{120, 70, 200, 255}));
    CHECK(near(value(p.material("crate Materials/Crate.mat"), "_Smoothness"), 0.1f));

    // Unity's packing: metallic in red, smoothness in alpha
    TestProject unity("unity");
    unity.text("crate.obj", kObj);
    unity.text("crate.mtl", "newmtl Crate\nmap_Kd Crate_AlbedoTransparency.png\n");
    unity.image("Crate_AlbedoTransparency.png", {200, 100, 50, 255});
    unity.image("Crate_MetallicSmoothness.png", {180, 180, 180, 55});
    unity.import("crate.obj");
    CHECK((firstPixel(unity.file("crate Materials/Crate_ORM.png")) == Color{255, 200, 180, 255}));

    // an ORM map: used where it is. A texture named after metal is no metallic map.
    TestProject orm("orm");
    orm.text("crate.obj", kObj);
    orm.text("crate.mtl", "newmtl Crate\nmap_Kd metal_plate_diff_2k.png\n");
    orm.image("metal_plate_diff_2k.png", {200, 100, 50, 255});
    orm.image("metal_plate_arm_2k.png", {255, 100, 50, 255});
    orm.import("crate.obj");
    CHECK(orm.texture(orm.material("crate Materials/Crate.mat"), "_OrmMap", "data") == "metal_plate_arm_2k.png");
    TestProject metal("metal");
    metal.text("crate.obj", kObj);
    metal.text("crate.mtl", "newmtl Crate\nmap_Kd Scratched metal.png\n");
    metal.image("Scratched metal.png", {200, 100, 50, 255});
    metal.image("Scratched.png", {200, 100, 50, 255});
    metal.import("crate.obj");
    const MaterialFile scratched = metal.material("crate Materials/Crate.mat");
    CHECK(metal.texture(scratched, "_BaseMap") == "Scratched metal.png" && scratched.textures.size() == 1 && value(scratched, "_Metallic") == 0.0f);
}

void testOldMaterials() {
    std::printf("materials an earlier engine wrote\n");
    TestProject p("old");
    p.image("base.png", {200, 100, 50, 255});
    p.image("surface.png", {128, 64, 255, 255});
    const json m{{"name", "Crate"},
                 {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}, {"metallicRoughnessTexture", {{"index", 1}}}, {"metallicFactor", 0.3}, {"roughnessFactor", 0.9}}}};
    p.text("crate.gltf", gltfSquare(p, "crate", m, {"base.png", "surface.png"}).dump());
    MaterialFile old;
    old.shader = kStandardLitId;
    old.values["_BaseColor"] = {1, 1, 1, 1};
    old.values["_Metallic"] = {0.3f, 0, 0, 0};
    old.values["_Smoothness"] = {1.0f - 0.9f, 0, 0, 0};
    old.textures["_BaseMap"] = p.assets.ensure(p.file("base.png"));
    const fs::path file = p.file("crate Materials/Crate.mat");
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::string error;
    CHECK(writeMaterialFile(file, old, &error));
    p.import("crate.gltf");
    CHECK(p.texture(p.material("crate Materials/Crate.mat"), "_OrmMap") == "surface.png");
    // edited: the project's own
    old.values["_Smoothness"] = {0.2f, 0, 0, 0};
    CHECK(writeMaterialFile(file, old, &error));
    p.import("crate.gltf");
    const MaterialFile kept = p.material("crate Materials/Crate.mat");
    CHECK(!kept.textures.contains("_OrmMap") && near(value(kept, "_Smoothness"), 0.2f));
}

// The project's folder by another name: a link here, a short name ("RUNNER~1") on Windows.
void testOtherPath() {
    std::printf("a project reached through a link\n");
    TestProject p("real");
    const fs::path link = fs::temp_directory_path() / "me_model_import_tests" / "link";
    std::error_code ec;
    fs::remove(link, ec);
    fs::create_directory_symlink(p.root, link, ec);
    if (ec) return;  // Windows asks for a right to make links
    p.image("base.png", {200, 100, 50, 255});
    p.text("crate.gltf", gltfSquare(p, "crate", {{"name", "Crate"}, {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}}}}, {"base.png"}).dump());
    const AssetId texture = p.assets.ensure(p.file("base.png"));
    const fs::path real = p.root;
    p.root = link;
    p.import("crate.gltf");
    CHECK(p.material("crate Materials/Crate.mat").textures["_BaseMap"] == texture);
    CHECK(!fs::exists(p.file("crate Materials/base.png")));  // it is an asset already: no copy
    p.root = real;
    fs::remove(link, ec);
}

void testTangents() {
    std::printf("tangents\n");
    TestProject p("tangents");
    const json material{{"name", "Plain"}};
    const auto check = [&](const std::string& name, Vec3 expected, Vec3 up, bool skinned) {
        const ModelImport model = p.import(name);
        CHECK(model.mesh.skinned() == skinned && model.mesh.vertices.size() == 4);
        for (const MeshVertex& v : model.mesh.vertices) {
            Vec3 t;
            bool mirrored = false;
            CHECK(unpackTangent(v.tangent, t, mirrored));
            const Vec3 b = cross(Vec3{v.normal[0], v.normal[1], v.normal[2]}, t) * (mirrored ? -1.0f : 1.0f);
            const bool same = lengthSq(t - expected) < 1e-3f && lengthSq(b - up) < 1e-3f;
            CHECK(same);
            if (!same) std::printf("    %s: tangent %.2f %.2f %.2f, up %.2f %.2f %.2f\n", name.c_str(), t.x, t.y, t.z, b.x, b.y, b.z);
        }
    };
    // made from the texture coordinates
    json made = gltfSquare(p, "made", material, {});
    p.text("made.gltf", made.dump());
    check("made.gltf", {1, 0, 0}, {0, 0, -1}, false);
    // the file's own, here on purpose not what the coordinates say; w = -1: the image's top is the other way
    const float own[4] = {0, 0, 1, -1};
    json file = gltfSquare(p, "own", material, {}, own);
    p.text("own.gltf", file.dump());
    check("own.gltf", {0, 0, 1}, {-1, 0, 0}, false);
    // turned by its node (90 degrees around Y: X becomes -Z), as a static and as an animated model
    file["nodes"][0]["rotation"] = {0, std::sqrt(0.5), 0, std::sqrt(0.5)};
    p.text("turned.gltf", file.dump());
    check("turned.gltf", {1, 0, 0}, {0, 0, 1}, false);
    made["nodes"][0]["rotation"] = file["nodes"][0]["rotation"];
    made["nodes"][0]["scale"] = {-1, 1, 1};
    {
        std::ofstream bin(p.file("made.bin"), std::ios::binary | std::ios::app);  // a key frame that moves it nowhere
        const float zero[4] = {0, 0, 0, 0};
        bin.write(reinterpret_cast<const char*>(zero), sizeof(zero));
    }
    made["buffers"][0]["byteLength"] = 156;
    made["bufferViews"].push_back({{"buffer", 0}, {"byteOffset", 140}, {"byteLength", 16}});
    made["accessors"].push_back({{"bufferView", 4}, {"componentType", 5126}, {"count", 1}, {"type", "SCALAR"}, {"min", {0}}, {"max", {0}}});
    made["accessors"].push_back({{"bufferView", 4}, {"componentType", 5126}, {"count", 1}, {"type", "VEC3"}});
    made["animations"] = json::array({{{"name", "Stand"},
                                       {"samplers", json::array({{{"input", 4}, {"output", 5}}})},
                                       {"channels", json::array({{{"sampler", 0}, {"target", {{"node", 0}, {"path", "translation"}}}}})}}});
    p.text("animated.gltf", made.dump());
    check("animated.gltf", {0, 0, 1}, {-1, 0, 0}, true);
}
// ---- blend shapes (docs/design/blend-shapes.md)
// Two lips, a triangle up and one down, that share two corners at rest: "open" moves them apart, "wide" moves the right corner of
// both and turns its normal. As glTF, turned 90 degrees around Y (X becomes -Z) and twice as large; "wide" is at 0.5 in the file.
json gltfLips(const TestProject& project, const std::string& name, bool animated) {
    const float positions[6][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, -1, 0}};
    const float open[6][3] = {{0, 0.25f, 0}, {0, 0.25f, 0}, {0, 0, 0}, {0, -0.25f, 0}, {0, -0.25f, 0}, {0, 0, 0}};
    const float wide[6][3] = {{0, 0, 0}, {0.5f, 0, 0}, {0, 0, 0}, {0.5f, 0, 0}, {0, 0, 0}, {0, 0, 0}};
    const float turned[6][3] = {{0, 0, 0}, {1, 0, -1}, {0, 0, 0}, {1, 0, -1}, {0, 0, 0}, {0, 0, 0}};
    const uint16_t indices[6] = {0, 1, 2, 3, 4, 5};
    const float times[3] = {0, 1, 2}, weights[6] = {0, 0.5f, 1, 0.5f, 0.25f, 0.5f};
    std::string bin;
    json views = json::array();
    const auto add = [&](const void* data, size_t bytes) {
        views.push_back({{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", bytes}});
        bin.append(static_cast<const char*>(data), bytes);
    };
    add(positions, sizeof(positions));
    std::array<std::array<float, 3>, 6> normals;
    normals.fill({0, 0, 1});
    add(normals.data(), sizeof(normals));
    add(open, sizeof(open));
    add(wide, sizeof(wide));
    add(turned, sizeof(turned));
    add(indices, sizeof(indices));
    add(times, sizeof(times));
    add(weights, sizeof(weights));
    project.text(name + ".bin", bin);
    const auto vec3 = [](int view, json min, json max) { return json{{"bufferView", view}, {"componentType", 5126}, {"count", 6}, {"type", "VEC3"}, {"min", std::move(min)}, {"max", std::move(max)}}; };
    json g{{"asset", {{"version", "2.0"}}},
           {"scene", 0},
           {"scenes", {{{"nodes", {0}}}}},
           {"nodes", json::array({{{"name", "Mouth"}, {"mesh", 0}, {"rotation", {0, std::sqrt(0.5), 0, std::sqrt(0.5)}}, {"scale", {2, 2, 2}}}})},
           {"buffers", json::array({{{"uri", name + ".bin"}, {"byteLength", bin.size()}}})},
           {"bufferViews", views},
           {"accessors", json::array({vec3(0, {0, -1, 0}, {1, 1, 0}), vec3(1, {0, 0, 1}, {0, 0, 1}), vec3(2, {0, -0.25, 0}, {0, 0.25, 0}), vec3(3, {0, 0, 0}, {0.5, 0, 0}),
                                      vec3(4, {0, 0, -1}, {1, 0, 0}), {{"bufferView", 5}, {"componentType", 5123}, {"count", 6}, {"type", "SCALAR"}},
                                      {{"bufferView", 6}, {"componentType", 5126}, {"count", 3}, {"type", "SCALAR"}, {"min", {0}}, {"max", {2}}},
                                      {{"bufferView", 7}, {"componentType", 5126}, {"count", 6}, {"type", "SCALAR"}}})},
           {"meshes", json::array({{{"primitives", json::array({{{"attributes", {{"POSITION", 0}, {"NORMAL", 1}}},
                                                                 {"indices", 5},
                                                                 {"targets", json::array({{{"POSITION", 2}}, {{"POSITION", 3}, {"NORMAL", 4}}})}}})},
                                    {"weights", {0, 0.5}},
                                    {"extras", {{"targetNames", {"open", "wide"}}}}}})}};
    if (animated)
        g["animations"] = json::array({{{"name", "Talk"},
                                        {"samplers", json::array({{{"input", 6}, {"output", 7}, {"interpolation", "LINEAR"}}})},
                                        {"channels", json::array({{{"sampler", 0}, {"target", {{"node", 0}, {"path", "weights"}}}}})}}});
    return g;
}

const BlendShape* shapeOf(const MeshData& mesh, const std::string& name) {
    for (const BlendShape& s : mesh.shapes)
        if (s.name == name) return &s;
    return nullptr;
}

void checkLips(const MeshData& mesh, bool wideAtHalf) {
    CHECK(mesh.vertices.size() == 6 && mesh.indices.size() == 6 && mesh.shapes.size() == 2);  // corners that move apart stay two
    const BlendShape *open = shapeOf(mesh, "open"), *wide = shapeOf(mesh, "wide");
    CHECK(open && wide);
    if (!open || !wide) return;
    CHECK(open->weight == 0.0f && near(wide->weight, wideAtHalf ? 0.5f : 0.0f));
    CHECK(wide->deltas.size() == 2);
    MeshData opened = mesh, widened = mesh;
    applyShapes(opened, open == mesh.shapes.data() ? std::vector<float>{1, 0} : std::vector<float>{0, 1});
    applyShapes(widened, wide == mesh.shapes.data() ? std::vector<float>{1, 0} : std::vector<float>{0, 1});
    int up = 0, down = 0, right = 0;
    for (size_t v = 0; v < mesh.vertices.size(); ++v) {
        const MeshVertex &was = mesh.vertices[v], &o = opened.vertices[v], &w = widened.vertices[v];
        const float dy = o.position[1] - was.position[1];
        up += near(dy, 0.5f);
        down += near(dy, -0.5f);
        CHECK(near(o.position[0], was.position[0]) && near(o.position[2], was.position[2]));
        if (near(w.position[2] - was.position[2], -1.0f)) {  // +0.5 along the file's X, twice as large
            ++right;
            CHECK(near(was.position[2], -2.0f));
            CHECK(std::fabs(w.normal[0]) < 1e-3f && near(w.normal[2], -1.0f));  // from the file's +Z to its +X
        }
    }
    CHECK(up == 2 && down == 2 && right == 2);
}

void testShapes() {
    std::printf("blend shapes\n");
    TestProject p("shapes");
    p.text("mouth.gltf", gltfLips(p, "mouth", false).dump());
    checkLips(p.import("mouth.gltf").mesh, true);
    // the file on the disk has them too
    MeshData written;
    std::string error;
    const AssetInfo* info = p.assets.findByPath(p.file("mouth.gltf"));
    CHECK(info && readMesh(p.assets.importedPath(info->id, ".mesh"), written, &error));
    checkLips(written, true);

    // with a clip that moves only the weights: tracks on the component, by the shapes' names
    p.text("talk.gltf", gltfLips(p, "talk", true).dump());
    const ModelImport talk = p.import("talk.gltf");
    checkLips(talk.mesh, true);
    CHECK(talk.clips.clips.size() == 1);
    if (talk.clips.clips.size() == 1) {
        const anim::AnimationClip& clip = talk.clips.clips[0];
        CHECK(near(clip.duration, 2.0f) && clip.properties.size() == 2);
        for (const anim::PropertyTrack& t : clip.properties) {
            CHECK(t.component == "MultiEngine.BlendShapes" && t.target == 0 && t.type == anim::PropertyType::Float);
            float at0[4], at1[4], at15[4];
            anim::sampleProperty(t, anim::clipFrame(clip, 0.0f, false), at0);
            anim::sampleProperty(t, anim::clipFrame(clip, 1.0f, false), at1);
            anim::sampleProperty(t, anim::clipFrame(clip, 1.5f, false), at15);
            if (t.field == "open") CHECK(near(at0[0], 0) && near(at1[0], 1) && std::fabs(at15[0] - 0.625f) < 0.01f);
            else CHECK(t.field == "wide" && t.samples.size() == 1 && near(at0[0], 0.5f));  // it stands still: one value
        }
    }

    // FBX (text): percents, names of a channel and of its shape
    p.text("mouth.fbx", R"(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXHeaderVersion: 1003
	FBXVersion: 7400
}
GlobalSettings:  {
	Version: 1000
	Properties70:  {
		P: "UpAxis", "int", "Integer", "",1
		P: "UpAxisSign", "int", "Integer", "",1
		P: "FrontAxis", "int", "Integer", "",2
		P: "FrontAxisSign", "int", "Integer", "",1
		P: "CoordAxis", "int", "Integer", "",0
		P: "CoordAxisSign", "int", "Integer", "",1
		P: "UnitScaleFactor", "double", "Number", "",100
	}
}
Objects:  {
	Geometry: 100, "Geometry::Mouth", "Mesh" {
		Vertices: *18 {
			a: 0,0,0, 1,0,0, 0,1,0, 1,0,0, 0,0,0, 0,-1,0
		}
		PolygonVertexIndex: *6 {
			a: 0,1,-3,3,4,-6
		}
		GeometryVersion: 124
		LayerElementNormal: 0 {
			Version: 101
			Name: ""
			MappingInformationType: "ByPolygonVertex"
			ReferenceInformationType: "Direct"
			Normals: *18 {
				a: 0,0,1, 0,0,1, 0,0,1, 0,0,1, 0,0,1, 0,0,1
			}
		}
		Layer: 0 {
			Version: 100
			LayerElement:  {
				Type: "LayerElementNormal"
				TypedIndex: 0
			}
		}
	}
	Geometry: 101, "Geometry::openShape", "Shape" {
		Version: 100
		Indexes: *4 {
			a: 0,1,3,4
		}
		Vertices: *12 {
			a: 0,0.25,0, 0,0.25,0, 0,-0.25,0, 0,-0.25,0
		}
		Normals: *12 {
			a: 0,0,0, 0,0,0, 0,0,0, 0,0,0
		}
	}
	Geometry: 102, "Geometry::wideShape", "Shape" {
		Version: 100
		Indexes: *2 {
			a: 1,3
		}
		Vertices: *6 {
			a: 0.5,0,0, 0.5,0,0
		}
		Normals: *6 {
			a: 1,0,-1, 1,0,-1
		}
	}
	Model: 200, "Model::Mouth", "Mesh" {
		Version: 232
		Properties70:  {
			P: "Lcl Rotation", "Lcl Rotation", "", "A",0,90,0
			P: "Lcl Scaling", "Lcl Scaling", "", "A",2,2,2
		}
		Shading: T
		Culling: "CullingOff"
	}
	Deformer: 300, "Deformer::Morpher", "BlendShape" {
		Version: 100
	}
	Deformer: 301, "SubDeformer::open", "BlendShapeChannel" {
		Version: 100
		DeformPercent: 0
		FullWeights: *1 {
			a: 100
		}
	}
	Deformer: 302, "SubDeformer::wide", "BlendShapeChannel" {
		Version: 100
		DeformPercent: 0
		FullWeights: *1 {
			a: 100
		}
	}
	AnimationStack: 400, "AnimStack::Talk", "" {
		Properties70:  {
			P: "LocalStop", "KTime", "Time", "",92372316000
			P: "ReferenceStop", "KTime", "Time", "",92372316000
		}
	}
	AnimationLayer: 401, "AnimLayer::Base", "" {
	}
	AnimationCurveNode: 402, "AnimCurveNode::DeformPercent", "" {
		Properties70:  {
			P: "d|DeformPercent", "Number", "", "A",0
		}
	}
	AnimationCurve: 403, "AnimCurve::", "" {
		Default: 0
		KeyVer: 4008
		KeyTime: *3 {
			a: 0,46186158000,92372316000
		}
		KeyValueFloat: *3 {
			a: 0,100,25
		}
		KeyAttrFlags: *1 {
			a: 24836
		}
		KeyAttrDataFloat: *4 {
			a: 0,0,0,0
		}
		KeyAttrRefCount: *1 {
			a: 3
		}
	}
}
Connections:  {
	C: "OO",200,0
	C: "OO",100,200
	C: "OO",300,100
	C: "OO",301,300
	C: "OO",302,300
	C: "OO",101,301
	C: "OO",102,302
	C: "OO",401,400
	C: "OO",402,401
	C: "OP",402,301, "DeformPercent"
	C: "OP",403,402, "d|DeformPercent"
}
)");
    const ModelImport fbx = p.import("mouth.fbx");
    checkLips(fbx.mesh, false);
    CHECK(fbx.clips.clips.size() == 1);
    if (fbx.clips.clips.size() == 1) {
        const anim::AnimationClip& clip = fbx.clips.clips[0];
        CHECK(near(clip.duration, 2.0f) && !clip.properties.empty());
        for (const anim::PropertyTrack& t : clip.properties) {
            float v[4];
            anim::sampleProperty(t, anim::clipFrame(clip, 1.0f, false), v);
            if (t.field == "open") CHECK(near(v[0], 1.0f));
        }
        CHECK(std::any_of(clip.properties.begin(), clip.properties.end(), [](const anim::PropertyTrack& t) { return t.field == "open" && t.samples.size() > 1; }));
    }
}
}  // namespace

int main() {
    testGltfMaps();
    testMaterialTypes();
    testWhoGetsMaterials();
    testSiblings();
    testOldMaterials();
    testOtherPath();
    testTangents();
    testShapes();
    std::error_code ec;
    fs::remove_all(fs::temp_directory_path() / "me_model_import_tests", ec);
    return me::testing::report("model_import_tests");
}

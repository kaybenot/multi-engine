#include "ModelMaterials.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <map>
#include <system_error>
#include <unordered_map>
#include <utility>

#include <assimp/GltfMaterial.h>
#include <assimp/material.h>
#include <assimp/scene.h>
#include <nlohmann/json.hpp>

#include "me/assets/Material.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/OrmMap.h"
#include "me/editor/Platform.h"
#include "me/editor/StandardLit.h"
#include "me/editor/TextureNames.h"

namespace me::editor {
namespace fs = std::filesystem;
using Kind = ImportedTexture::Kind;

namespace {
fs::path metaOf(const fs::path& file) {
    fs::path m = file;
    m += ".meta";
    return m;
}

std::string safeFileName(std::string s) {
    for (char& c : s)
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*' || static_cast<unsigned char>(c) < 32) c = '_';
    while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();
    return s.empty() ? std::string("Material") : s;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// Reads the textures of one model file.
class TextureCollector {
public:
    TextureCollector(const aiScene& scene, const fs::path& source, ModelImport& out)
        : scene_(scene), dir_(source.parent_path()), stem_(pathToUtf8(source.stem())), out_(out) {}

    // The first of the types the material has a texture for (-1: none). `suffix` names an embedded texture without a name.
    int collect(const aiMaterial& mat, std::initializer_list<aiTextureType> types, Kind kind, const char* suffix) {
        aiString path;
        for (aiTextureType type : types) {
            if (mat.GetTextureCount(type) == 0 || mat.GetTexture(type, 0, &path) != AI_SUCCESS || path.length == 0) continue;
            int uvSet = 0;
            if (kind != Kind::Color && mat.Get(AI_MATKEY_UVWSRC(type, 0), uvSet) == AI_SUCCESS && uvSet != 0) {
                logWarn("import: texture '{}' of material '{}' uses a second set of texture coordinates, which models do not have here: left out", path.C_Str(),
                        mat.GetName().C_Str());
                return -1;
            }
            return add(mat, path, kind, suffix);
        }
        return -1;
    }

    // A file next to the model's textures that the model does not mention.
    int addFile(const fs::path& file, Kind kind) {
        for (size_t i = 0; i < out_.textures.size(); ++i)
            if (out_.textures[i].file == file) return static_cast<int>(i);
        ImportedTexture t;
        t.kind = kind;
        t.file = file;
        t.name = safeFileName(pathToUtf8(file.filename()));
        out_.textures.push_back(std::move(t));
        return static_cast<int>(out_.textures.size() - 1);
    }

    // The textures next to an external one that belong to the same surface by their names ("Crate_BaseColor.png" and
    // "Crate_Normal.png"), by role.
    std::map<TextureRole, fs::path> siblings(int texture) {
        std::map<TextureRole, fs::path> found;
        if (texture < 0 || out_.textures[static_cast<size_t>(texture)].file.empty()) return found;
        const fs::path& file = out_.textures[static_cast<size_t>(texture)].file;
        TextureName name = parseTextureName(file);
        if (name.role != TextureRole::Color) {  // "Scratched metal.png" is a picture of metal, not the metallic map of "Scratched": all of the name counts
            fs::path color = file.stem();
            color += "_basecolor.png";
            name = parseTextureName(color);
        }
        for (const fs::path& other : texturesIn(file.parent_path())) {
            const TextureName candidate = parseTextureName(other);
            if (other != file && candidate.role != TextureRole::Unknown && candidate.set == name.set) found.emplace(candidate.role, other);
        }
        return found;
    }

private:
    int add(const aiMaterial& mat, const aiString& path, Kind kind, const char* suffix) {
        const std::string key = path.C_Str();
        if (const auto it = known_.find(key); it != known_.end()) return it->second;
        ImportedTexture t;
        t.kind = kind;
        std::string name = pathToUtf8(pathFromUtf8(key).filename());
        if (const aiTexture* embedded = scene_.GetEmbeddedTexture(path.C_Str())) {
            if (embedded->mHeight != 0) return -1;  // raw texels (rare): not supported
            const auto* bytes = reinterpret_cast<const uint8_t*>(embedded->pcData);
            t.data.assign(bytes, bytes + embedded->mWidth);
            const std::string hint = embedded->achFormatHint[0] ? embedded->achFormatHint : "png";
            if (name.empty() || key[0] == '*') name = stem_ + "_" + std::string(mat.GetName().C_Str()) + suffix;
            if (pathFromUtf8(name).extension().empty()) name += "." + hint;
        } else {
            const fs::path rel = pathFromUtf8(key);
            std::error_code ec;
            for (const fs::path& candidate : {rel.is_absolute() ? rel : dir_ / rel, dir_ / rel.filename(), dir_ / (stem_ + ".fbm") / rel.filename()})
                if (fs::is_regular_file(candidate, ec)) {
                    t.file = candidate.lexically_normal();
                    break;
                }
            if (t.file.empty()) {
                logWarn("import: texture '{}' of material '{}' not found next to the model", key, mat.GetName().C_Str());
                return -1;
            }
        }
        t.name = safeFileName(name);
        out_.textures.push_back(std::move(t));
        return known_[key] = static_cast<int>(out_.textures.size() - 1);
    }

    const std::vector<fs::path>& texturesIn(const fs::path& folder) {
        const auto [it, added] = folders_.try_emplace(folder.lexically_normal().generic_string());
        if (added) {
            std::error_code ec;
            for (fs::directory_iterator f(folder, ec), end; !ec && f != end; f.increment(ec)) {
                std::error_code typeError;
                if (f->is_regular_file(typeError) && AssetDatabase::typeFromExtension(f->path()) == AssetType::Texture) it->second.push_back(f->path().lexically_normal());
            }
            std::sort(it->second.begin(), it->second.end());  // the same choice on every computer
        }
        return it->second;
    }

    const aiScene& scene_;
    fs::path dir_;
    std::string stem_;
    ModelImport& out_;
    std::unordered_map<std::string, int> known_;                   // path in the file -> texture
    std::unordered_map<std::string, std::vector<fs::path>> folders_;
};

TextureRole roleOf(const ModelImport& model, int texture) {
    return texture >= 0 ? parseTextureName(pathFromUtf8(model.textures[static_cast<size_t>(texture)].name)).role : TextureRole::Unknown;
}

// Occlusion, roughness and metallic of a format that has no fixed layout for them (FBX, OBJ, ...): a grey picture each, or
// a packed one, which its name tells.
void collectSurface(TextureCollector& textures, const aiMaterial& mat, const ModelImport& model, ImportedMaterial& im) {
    const int metal = textures.collect(mat, {aiTextureType_METALNESS}, Kind::Data, "_metallic");
    const int rough = textures.collect(mat, {aiTextureType_DIFFUSE_ROUGHNESS}, Kind::Data, "_roughness");
    const int occlusion = textures.collect(mat, {aiTextureType_AMBIENT_OCCLUSION}, Kind::Data, "_occlusion");
    const auto isOrm = [&](int texture) { return roleOf(model, texture) == TextureRole::Orm; };
    if (metal >= 0) im.metal = {metal, isOrm(metal) || metal == rough ? 2 : 0};
    if (rough >= 0) im.roughness = {rough, isOrm(rough) || metal == rough ? 1 : 0, roleOf(model, rough) == TextureRole::Smoothness};
    if (occlusion >= 0) im.occlusion = {occlusion};
    if (rough < 0) {
        // FBX has a shininess map. Blender writes the roughness there, others gloss.
        const int shininess = textures.collect(mat, {aiTextureType_SHININESS}, Kind::Data, "_shininess");
        const TextureRole role = roleOf(model, shininess);
        if (shininess >= 0 && role == TextureRole::Orm) im.roughness = {shininess, 1};
        else if (shininess >= 0) im.roughness = {shininess, 0, role != TextureRole::Roughness};
    }
    if (im.metal.texture >= 0 && im.roughness.texture < 0 && roleOf(model, metal) == TextureRole::MetallicSmoothness) im.roughness = {metal, 3, true};
    if (im.occlusion.texture < 0)
        for (int texture : {metal, im.roughness.texture})
            if (isOrm(texture)) im.occlusion = {texture};
}

// Maps the file does not mention, found by the names of the files next to its color texture: OBJ and most FBX
// exporters only write the color.
void addSiblings(TextureCollector& textures, ImportedMaterial& im) {
    const std::map<TextureRole, fs::path> found = textures.siblings(im.baseMap);
    const auto file = [&](TextureRole role) {
        const auto it = found.find(role);
        return it == found.end() ? -1 : textures.addFile(it->second, role == TextureRole::Normal     ? Kind::Normal
                                                                     : role == TextureRole::Emission ? Kind::Color
                                                                                                     : Kind::Data);
    };
    if (im.normalMap < 0) im.normalMap = file(TextureRole::Normal);
    if (im.emissionMap < 0) im.emissionMap = file(TextureRole::Emission);
    if (!im.hasOrm() && found.contains(TextureRole::Orm)) {
        const int orm = file(TextureRole::Orm);
        im.occlusion = {orm, 0};
        im.roughness = {orm, 1};
        im.metal = {orm, 2};
    }
    if (im.occlusion.texture < 0) im.occlusion = {file(TextureRole::Occlusion)};
    if (im.metal.texture < 0) im.metal = {file(TextureRole::Metallic)};
    if (im.roughness.texture < 0) im.roughness = {file(TextureRole::Roughness)};
    if (im.roughness.texture < 0) im.roughness = {file(TextureRole::Smoothness), 0, true};
    if (im.metal.texture < 0 && im.roughness.texture < 0) {
        const int both = file(TextureRole::MetallicSmoothness);
        im.metal = {both, 0};
        im.roughness = {both, 3, true};
    }
}

// Linear, as glTF files have it, to the sRGB of a color property.
std::array<float, 4> colorValue(const aiColor3D& c) {
    const auto encode = [](float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    };
    return {encode(c.r), encode(c.g), encode(c.b), 1.0f};
}

// What a material is made of (docs/design/material-types.md). A material has one type here: glass before lacquer before cloth.
void collectType(TextureCollector& textures, const aiMaterial& mat, ImportedMaterial& im) {
    float transmission = 0, coat = 0;
    aiColor3D sheen(0, 0, 0);
    mat.Get(AI_MATKEY_TRANSMISSION_FACTOR, transmission);
    mat.Get(AI_MATKEY_CLEARCOAT_FACTOR, coat);
    mat.Get(AI_MATKEY_SHEEN_COLOR_FACTOR, sheen);
    const auto number = [&](const char* property, float v) { im.typeValues[property] = {v, 0, 0, 0}; };
    const auto map = [&](const char* property, aiTextureType type, Kind kind, const char* suffix) {
        if (const int texture = textures.collect(mat, {type}, kind, suffix); texture >= 0) im.typeMaps[property] = texture;
    };
    if (transmission > 0.0f) {
        im.surface = SurfaceType::Glass;
        number("_Transmission", std::min(transmission, 1.0f));
        map("_TransmissionMap", aiTextureType_TRANSMISSION, Kind::Data, "_transmission");
        float ior = 1.5f, thickness = 0, distance = 0;
        aiColor3D absorption(1, 1, 1);
        if (mat.Get(AI_MATKEY_REFRACTI, ior) == AI_SUCCESS && ior >= 1.0f) number("_Ior", ior);
        if (mat.Get(AI_MATKEY_VOLUME_THICKNESS_FACTOR, thickness) == AI_SUCCESS && thickness > 0.0f) number("_GlassThickness", thickness);
        if (mat.Get(AI_MATKEY_VOLUME_ATTENUATION_DISTANCE, distance) == AI_SUCCESS && std::isfinite(distance) && distance > 0.0f && distance < 1e6f &&
            mat.Get(AI_MATKEY_VOLUME_ATTENUATION_COLOR, absorption) == AI_SUCCESS) {
            im.typeValues["_AbsorptionColor"] = colorValue(absorption);
            number("_AbsorptionDistance", distance);
        }
    } else if (coat > 0.0f) {
        im.surface = SurfaceType::ClearCoat;
        number("_Coat", std::min(coat, 1.0f));
        float roughness = 0;
        mat.Get(AI_MATKEY_CLEARCOAT_ROUGHNESS_FACTOR, roughness);
        number("_CoatSmoothness", std::clamp(1.0f - roughness, 0.0f, 1.0f));
        map("_CoatMap", aiTextureType_CLEARCOAT, Kind::Data, "_coat");
    } else if (std::max({sheen.r, sheen.g, sheen.b}) > 0.0f) {
        im.surface = SurfaceType::Cloth;
        im.typeValues["_SheenColor"] = colorValue(sheen);
        float roughness = 0;
        mat.Get(AI_MATKEY_SHEEN_ROUGHNESS_FACTOR, roughness);
        number("_SheenRoughness", std::clamp(roughness, 0.0f, 1.0f));
        map("_SheenMap", aiTextureType_SHEEN, Kind::Color, "_sheen");
    }
}
}  // namespace

int ImportedMaterial::readyOrm() const {
    const int texture = roughness.texture;
    const auto fits = [&](const ImportedChannel& c, int channel) { return c.texture == texture && c.channel == channel && !c.invert; };
    return texture >= 0 && fits(roughness, 1) && fits(metal, 2) && (occlusion.texture < 0 || fits(occlusion, 0)) ? texture : -1;
}

bool collectMaterials(const aiScene& scene, const fs::path& source, ModelImport& out) {
    out.textures.clear();
    out.materials.clear();
    const std::string extension = lower(pathToUtf8(source.extension()));
    const bool gltf = extension == ".gltf" || extension == ".glb";
    TextureCollector textures(scene, source, out);
    bool glows = false, typed = false;
    for (unsigned m = 0; m < scene.mNumMaterials; ++m) {
        const aiMaterial& mat = *scene.mMaterials[m];
        ImportedMaterial im;
        im.name = mat.GetName().length ? mat.GetName().C_Str() : "Material " + std::to_string(m + 1);
        im.baseMap = textures.collect(mat, {aiTextureType_BASE_COLOR, aiTextureType_DIFFUSE}, Kind::Color, "_color");
        im.normalMap = textures.collect(mat, {aiTextureType_NORMALS, aiTextureType_NORMAL_CAMERA}, Kind::Normal, "_normal");
        im.emissionMap = textures.collect(mat, {aiTextureType_EMISSION_COLOR, aiTextureType_EMISSIVE}, Kind::Color, "_emission");
        aiColor4D c(1, 1, 1, 1);
        if (mat.Get(AI_MATKEY_BASE_COLOR, c) != AI_SUCCESS) mat.Get(AI_MATKEY_COLOR_DIFFUSE, c);
        // with a texture the color only tints it: exporters often write grey or black there
        im.baseColor = im.baseMap >= 0 ? std::array<float, 4>{1, 1, 1, std::clamp(c.a, 0.0f, 1.0f)}
                                       : std::array<float, 4>{std::clamp(c.r, 0.0f, 1.0f), std::clamp(c.g, 0.0f, 1.0f), std::clamp(c.b, 0.0f, 1.0f),
                                                              std::clamp(c.a, 0.0f, 1.0f)};
        float metallic = 0, roughness = 0;
        if (mat.Get(AI_MATKEY_METALLIC_FACTOR, metallic) == AI_SUCCESS) im.fileMetallic = std::clamp(metallic, 0.0f, 1.0f);
        if (mat.Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness) == AI_SUCCESS) im.fileSmoothness = std::clamp(1.0f - roughness, 0.0f, 1.0f);
        im.metallic = im.fileMetallic;
        im.smoothness = im.fileSmoothness;
        aiColor3D emission(0, 0, 0);
        float intensity = 1;
        mat.Get(AI_MATKEY_COLOR_EMISSIVE, emission);
        if (mat.Get(AI_MATKEY_EMISSIVE_INTENSITY, intensity) == AI_SUCCESS && std::isfinite(intensity)) emission = emission * std::max(intensity, 0.0f);
        im.emission = {std::max(emission.r, 0.0f), std::max(emission.g, 0.0f), std::max(emission.b, 0.0f)};
        if (gltf) {
            // red occlusion, green roughness, blue metallic; the numbers multiply the maps
            const int surface = textures.collect(mat, {aiTextureType_METALNESS}, Kind::Data, "_metallicRoughness");
            if (surface >= 0) {
                im.roughness = {surface, 1};
                im.metal = {surface, 2};
            }
            im.occlusion.texture = textures.collect(mat, {aiTextureType_LIGHTMAP}, Kind::Data, "_occlusion");
            mat.Get(AI_MATKEY_GLTF_TEXTURE_SCALE(aiTextureType_NORMALS, 0), im.normalStrength);
            mat.Get(AI_MATKEY_GLTF_TEXTURE_STRENGTH(aiTextureType_LIGHTMAP, 0), im.occlusionStrength);
            collectType(textures, mat, im);
            typed = typed || im.surface != SurfaceType::Standard;
        } else {
            if (im.normalMap < 0) {  // OBJ and FBX "bump" is a height map or, more and more often, a normal map
                aiString bump;
                if (mat.GetTexture(aiTextureType_HEIGHT, 0, &bump) == AI_SUCCESS && parseTextureName(pathFromUtf8(bump.C_Str())).role == TextureRole::Normal)
                    im.normalMap = textures.collect(mat, {aiTextureType_HEIGHT}, Kind::Normal, "_normal");
            }
            collectSurface(textures, mat, out, im);
            addSiblings(textures, im);
            // these formats have no rule for a map and a number together, and exporters leave any number there
            if (im.metal.texture >= 0) im.metallic = 1.0f;
            if (im.roughness.texture >= 0) im.smoothness = 0.0f;
            if (im.emissionMap >= 0 && std::max({im.emission[0], im.emission[1], im.emission[2]}) <= 0.0f) im.emission = {1, 1, 1};
        }
        glows = glows || (gltf && std::max({im.emission[0], im.emission[1], im.emission[2]}) > 0.0f);
        out.materials.push_back(std::move(im));
    }
    if (out.textures.empty() && !glows && !typed) out.materials.clear();
    return !out.materials.empty();
}

namespace {
class MaterialWriter {
public:
    MaterialWriter(AssetDatabase& assets, const fs::path& modelFile, const ModelImport& model, bool* created)
        : assets_(assets),
          model_(model),
          folder_(modelFile.parent_path() / (pathToUtf8(modelFile.stem()) + " Materials")),
          assetsDir_(assets.assetsDir().lexically_normal()),
          textureIds_(model.textures.size(), 0),
          created_(created) {}

    bool write(const ImportedMaterial& m, AssetId& id, std::string* error) {
        std::error_code ec;
        fs::create_directories(folder_, ec);
        const fs::path target = folder_ / pathFromUtf8(safeFileName(m.name) + ".mat");
        const bool exists = fs::exists(target, ec);
        if (!exists || isUneditedOld(target, m)) {
            const MaterialFile mat = material(m);
            if (!writeMaterialFile(target, mat, error)) return false;
            if (exists) logInfo("import: {}: the material now has the model's other maps too", pathToUtf8(target.filename()));
            wrote();
        } else {
            refreshPacked(m);
        }
        id = assets_.ensure(target);
        return true;
    }

private:
    void wrote() {
        if (created_) *created_ = true;
    }

    bool inAssets(const fs::path& file) const {
        const auto below = [&](const fs::path& path) {
            const fs::path rel = path.lexically_relative(assetsDir_);
            return !rel.empty() && *rel.begin() != "..";
        };
        if (below(file.lexically_normal())) return true;
        std::error_code ec;  // the same folder by another name: a link, or a short name of Windows ("RUNNER~1")
        const fs::path real = fs::weakly_canonical(file, ec);
        return !ec && below(real);
    }

    // Images that are not colors say so in their .meta (the texture importer reads it).
    void setKind(const fs::path& file, Kind kind) const {
        if (kind == Kind::Color) return;
        nlohmann::json meta;
        scene::readJson(metaOf(file), meta);
        if (meta.contains("texture")) return;
        meta["texture"] = {{"kind", kind == Kind::Normal ? "normal" : "data"}, {"mipmaps", true}, {"maxSize", 4096}};
        scene::writeJson(metaOf(file), meta);
    }

    AssetId texture(int index) {
        if (index < 0 || static_cast<size_t>(index) >= model_.textures.size()) return 0;
        AssetId& id = textureIds_[static_cast<size_t>(index)];
        if (id) return id;
        const ImportedTexture& t = model_.textures[static_cast<size_t>(index)];
        fs::path target = folder_ / pathFromUtf8(t.name);
        std::error_code ec;
        if (!t.file.empty() && inAssets(t.file)) {
            target = t.file.lexically_normal();  // already an asset
        } else if (!fs::exists(target, ec)) {
            if (!t.data.empty()) {
                std::ofstream out(target, std::ios::binary);
                out.write(reinterpret_cast<const char*>(t.data.data()), static_cast<std::streamsize>(t.data.size()));
            } else {
                fs::copy_file(t.file, target, ec);
            }
            wrote();
        }
        id = assets_.ensure(target);
        setKind(target, t.kind);
        return id;
    }

    OrmSource source(const ImportedChannel& c) const {
        OrmSource s;
        if (c.texture < 0) return s;
        const ImportedTexture& t = model_.textures[static_cast<size_t>(c.texture)];
        s.file = t.file;
        s.data = t.data;
        s.channel = c.channel;
        s.invert = c.invert;
        return s;
    }

    fs::path packedPath(const ImportedMaterial& m) const { return folder_ / pathFromUtf8(safeFileName(m.name) + "_ORM.png"); }

    bool pack(const ImportedMaterial& m) {
        std::string problem;
        if (!writeOrmMap({source(m.occlusion), source(m.roughness), source(m.metal)}, packedPath(m), &problem)) {
            logWarn("import: material '{}' gets no ORM map: {}", m.name, problem);
            return false;
        }
        wrote();
        return true;
    }

    // The packed map of a material that is kept follows the files it was made from.
    void refreshPacked(const ImportedMaterial& m) {
        std::error_code ec;
        const fs::path target = packedPath(m);
        if (!m.hasOrm() || m.readyOrm() >= 0 || !fs::exists(target, ec)) return;
        const auto built = fs::last_write_time(target, ec);
        for (const ImportedChannel* c : {&m.occlusion, &m.roughness, &m.metal}) {
            if (c->texture < 0) continue;
            const fs::path& file = model_.textures[static_cast<size_t>(c->texture)].file;
            if (!file.empty() && fs::last_write_time(file, ec) > built && !ec) {
                pack(m);
                return;
            }
        }
    }

    AssetId orm(const ImportedMaterial& m) {
        if (const int ready = m.readyOrm(); ready >= 0) return texture(ready);
        const auto key = [](const ImportedChannel& c) { return std::array<int, 3>{c.texture, c.channel, c.invert ? 1 : 0}; };
        const auto [it, added] = packed_.try_emplace({key(m.occlusion), key(m.roughness), key(m.metal)}, 0);  // materials that share maps share this one
        if (!added) return it->second;
        const fs::path target = packedPath(m);
        std::error_code ec;
        if (fs::exists(target, ec)) refreshPacked(m);
        else if (!pack(m)) return 0;
        it->second = assets_.ensure(target);
        setKind(target, Kind::Data);
        return it->second;
    }

    MaterialFile material(const ImportedMaterial& m) {
        MaterialFile mat;
        mat.shader = surfaceGraphId(assets_, m.surface);
        mat.values["_BaseColor"] = m.baseColor;
        mat.values["_Metallic"] = {m.metallic, 0, 0, 0};
        mat.values["_Smoothness"] = {m.smoothness, 0, 0, 0};
        if (const AssetId base = texture(m.baseMap)) mat.textures["_BaseMap"] = base;
        if (const AssetId normal = texture(m.normalMap)) {
            mat.textures["_NormalMap"] = normal;
            if (m.normalStrength != 1.0f) mat.values["_NormalStrength"] = {m.normalStrength, 0, 0, 0};
        }
        if (m.hasOrm()) {
            if (const AssetId map = orm(m)) {
                mat.textures["_OrmMap"] = map;
                const float occlusion = m.occlusion.texture >= 0 ? m.occlusionStrength : 0.0f;  // nothing said the red channel is one
                if (occlusion != 1.0f) mat.values["_OcclusionStrength"] = {occlusion, 0, 0, 0};
            } else {
                mat.values["_Metallic"] = {m.fileMetallic, 0, 0, 0};
                mat.values["_Smoothness"] = {m.fileSmoothness, 0, 0, 0};
            }
        }
        if (const AssetId emission = texture(m.emissionMap)) mat.textures["_EmissionMap"] = emission;
        if (std::max({m.emission[0], m.emission[1], m.emission[2]}) > 0.0f) mat.values["_EmissionColor"] = {m.emission[0], m.emission[1], m.emission[2], 1};
        for (const auto& [property, value] : m.typeValues) mat.values[property] = value;
        for (const auto& [property, index] : m.typeMaps)
            if (const AssetId map = texture(index)) mat.textures[property] = map;
        return mat;
    }

    // A material exactly as engines up to 0.8 wrote it (color and normal map, two numbers): nobody changed it since.
    bool isUneditedOld(const fs::path& file, const ImportedMaterial& m) {
        MaterialFile mat;
        if (!readMaterialFile(file, mat, nullptr) || mat.shader != kStandardLitId || mat.missingPipeline || mat.values.size() != 3) return false;
        const auto same = [&](const char* name, std::array<float, 4> expected) {
            const auto it = mat.values.find(name);
            if (it == mat.values.end()) return false;
            for (size_t i = 0; i < 4; ++i)
                if (std::fabs(it->second[i] - expected[i]) > 1e-5f) return false;
            return true;
        };
        if (!same("_BaseColor", m.baseColor) || !same("_Metallic", {m.fileMetallic, 0, 0, 0}) || !same("_Smoothness", {m.fileSmoothness, 0, 0, 0})) return false;
        const auto sameTexture = [&](const char* name, int index) {  // the one the import would use, or none
            const auto it = mat.textures.find(name);
            return it == mat.textures.end() || (index >= 0 && it->second == texture(index));
        };
        for (const auto& [name, id] : mat.textures)
            if (name != "_BaseMap" && name != "_NormalMap") return false;
        if (!sameTexture("_BaseMap", m.baseMap) || !sameTexture("_NormalMap", m.normalMap)) return false;
        const bool news = m.surface != SurfaceType::Standard || m.hasOrm() || m.emissionMap >= 0 || m.normalStrength != 1.0f || std::max({m.emission[0], m.emission[1], m.emission[2]}) > 0.0f ||
                          (m.normalMap >= 0 && !mat.textures.contains("_NormalMap"));
        return news;
    }

    AssetDatabase& assets_;
    const ModelImport& model_;
    fs::path folder_, assetsDir_;
    std::vector<AssetId> textureIds_;
    std::map<std::array<std::array<int, 3>, 3>, AssetId> packed_;
    bool* created_;
};
}  // namespace

bool writeMaterials(AssetDatabase& assets, const fs::path& modelFile, ModelImport& model, std::string* error, bool* created) {
    if (model.materials.empty() || model.mesh.submeshes.size() != model.materials.size()) return true;
    if (!ensureStandardLit(assets, error, created)) return false;
    for (const ImportedMaterial& m : model.materials)
        if (!ensureSurfaceGraph(assets, m.surface, error, created)) return false;
    MaterialWriter writer(assets, modelFile, model, created);
    for (size_t i = 0; i < model.materials.size(); ++i)
        if (!writer.write(model.materials[i], model.mesh.submeshes[i].material, error)) return false;
    return true;
}

}  // namespace me::editor

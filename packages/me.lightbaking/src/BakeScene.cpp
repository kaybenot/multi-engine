#include "me/lightbaking/BakeScene.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <numbers>
#include <tuple>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/Texture.h"
#include "me/maps/Maps.h"
#include "me/netcode/NetComponents.h"
#include "me/render/WorldView.h"
#include "me/rendering/BakeGeometry.h"
#include "me/rendering/RenderingAssets.h"
#include "me/world/Builtins.h"

namespace me::lightbaking {
namespace {

using namespace raytracing;
constexpr float kPi = std::numbers::pi_v<float>;

Vec3 linearColor(uint32_t rgba8) {
    const auto c = [&](int shift) { return srgbToLinear(static_cast<float>((rgba8 >> shift) & 255) / 255.0f); };
    return {c(0), c(8), c(16)};
}
Vec3 mul(Vec3 a, Vec3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }

Mat4 matrixOf(Vec3 position, const Quat& rotation, Vec3 scale) {
    float r[3][3];
    rotationMatrix(rotation, r);
    Mat4 m = Mat4::identity();
    const float s[3] = {scale.x, scale.y, scale.z};
    for (int c = 0; c < 3; ++c)
        for (int row = 0; row < 3; ++row) m.m[c][row] = r[row][c] * s[c];
    m.m[3][0] = position.x;
    m.m[3][1] = position.y;
    m.m[3][2] = position.z;
    return m;
}

class Collector {
public:
    Collector(const World& world, const BakeSceneSettings& settings, BakeScene& out) : world_(world), settings_(settings), out_(out) {}

    void models() {
        const ComponentRegistry& r = world_.registry();
        const ComponentId modelId = r.idOf(kModelName), foliageId = r.idOf(kFoliageName), valuesId = r.idOf(kMaterialValuesName);
        if (modelId != kInvalidComponent)
            for (const EntityId e : world_.entitiesWith(modelId)) {
                const LightBakingRole role = render::lightBakingOf(world_, e);
                const auto* t = world_.get<Transform>(e);
                if (!t || !role.contributes) continue;
                const auto& model = *static_cast<const Model*>(world_.get(modelId, e));
                const auto* values = valuesId != kInvalidComponent ? static_cast<const MaterialValues*>(world_.get(valuesId, e)) : nullptr;
                add(e, role, model.mesh, model.material, model.tint, values, t->position - settings_.origin, t->rotation, t->scale);
            }
        if (foliageId != kInvalidComponent)
            for (const EntityId e : world_.entitiesWith(foliageId)) {
                const LightBakingRole role = roleOf(e, false);
                const auto* t = world_.get<Transform>(e);
                if (!t || !role.contributes) continue;
                const auto& f = *static_cast<const Foliage*>(world_.get(foliageId, e));
                const std::shared_ptr<const FoliageAsset> asset = foliageAsset(f.instances);
                if (!asset) {
                    note(e, "its foliage file cannot be read");
                    continue;
                }
                for (const FoliageInstance& i : asset->instances)
                    add(e, role, f.mesh, f.material, 0xFFFFFFFFu, nullptr, (t->position + i.position) - settings_.origin,
                        t->rotation * quatFromYawPitchRoll(i.yaw), t->scale * i.scale);
            }
    }

    // Terrains, and whatever else packages have.
    void geometry() {
        std::vector<BakeGeometry> all;
        collectBakeGeometry(world_, {.origin = settings_.origin, .range = settings_.range, .groundCell = settings_.groundCell}, all);
        for (BakeGeometry& g : all) {
            const LightBakingRole role = roleOf(g.entity, true);
            if (!g.mesh || g.mesh->indices.empty() || !role.contributes) continue;
            RayMaterial material;
            if (g.colorWidth && g.colorHeight && g.color.size() == size_t{g.colorWidth} * g.colorHeight * 4) {
                material.baseTexture = static_cast<uint32_t>(out_.desc.textures.size());
                out_.desc.textures.push_back({g.colorWidth, g.colorHeight, std::move(g.color)});
                material.alpha = RayMaterial::Alpha::Clip;
            }
            RayInstance in;
            in.mesh = addMesh(*g.mesh);
            in.objectToWorld = g.transform;
            in.materials = {static_cast<uint32_t>(out_.desc.materials.size())};
            out_.desc.materials.push_back(material);
            push(std::move(in), g.entity, role, 0);
        }
    }

    void lights() {
        render::SceneLighting l;
        render::collectLighting(world_, l);
        // Lux and lumens to what a white surface shows (nits), as the renderer does (shaderIntensity)
        if (l.sunIntensity > 0.0f && l.sunMode != LightMode::Live && hasSun()) {
            RayLight sun;
            sun.type = RayLight::Type::Directional;
            sun.direction = normalize(l.sunDirection) * -1.0f;
            sun.color = Vec3{l.sunColor[0], l.sunColor[1], l.sunColor[2]} * (l.sunIntensity / kPi);
            sun.size = 0.00465f;  // the sun's half angle, radians
            sun.direct = l.sunMode == LightMode::Baked;
            out_.desc.lights.push_back(sun);
            out_.lightEntities.push_back(world_.entitiesWith(world_.registry().idOf(kDirectionalLightName)).front());
        }
        for (const render::SceneLight& s : l.lights) {
            if (s.mode == LightMode::Live || !(s.intensity > 0.0f)) continue;
            RayLight r;
            r.position = s.position - settings_.origin;
            r.direction = s.direction;
            r.range = s.range;
            r.direct = s.mode == LightMode::Baked;
            float scale = 1.0f / (4.0f * kPi * kPi);
            switch (s.type) {
                case render::LightType::Directional:
                    r.type = RayLight::Type::Directional;
                    r.size = 0.00465f;
                    scale = 1.0f / kPi;
                    break;
                case render::LightType::Spot:
                    r.type = RayLight::Type::Spot;
                    r.innerAngle = s.innerAngle;
                    r.outerAngle = s.outerAngle;
                    break;
                case render::LightType::Rect:
                case render::LightType::Disc:
                    r.type = s.type == render::LightType::Disc ? RayLight::Type::Disc : RayLight::Type::Rect;
                    r.right = s.right;
                    r.halfWidth = s.width * 0.5f;
                    r.halfHeight = s.height * 0.5f;
                    r.twoSided = s.twoSided;
                    scale = 1.0f / (kPi * kPi * (s.twoSided ? 2.0f : 1.0f));
                    break;
                default: r.type = RayLight::Type::Point; break;
            }
            r.color = Vec3{s.color[0], s.color[1], s.color[2]} * (s.intensity * scale);
            out_.desc.lights.push_back(r);
            out_.lightEntities.push_back(s.id);
        }
        if (settings_.sky) {
            out_.desc.sky = *settings_.sky;
            return;
        }
        const ComponentId ambient = world_.registry().idOf(kAmbientLightName);
        if (ambient == kInvalidComponent || world_.entitiesWith(ambient).empty()) return;
        const float k = l.ambientIntensity / kPi;
        out_.desc.sky.up = Vec3{l.ambientSky[0], l.ambientSky[1], l.ambientSky[2]} * k;
        out_.desc.sky.horizon = Vec3{l.ambientEquator[0], l.ambientEquator[1], l.ambientEquator[2]} * k;
        out_.desc.sky.down = Vec3{l.ambientGround[0], l.ambientGround[1], l.ambientGround[2]} * k;
    }

private:
    struct Mesh {
        uint32_t index = 0;
        std::shared_ptr<const MeshData> data;
        std::vector<Vec3> partColor;  // average vertex color per part (what Default Lit shows)
        float radius = 0.0f;          // of its bounds around the entity's position
    };

    // Entities without a Model: `still` (terrains never move) or the Static marker, and what their LightBaking says.
    LightBakingRole roleOf(EntityId e, bool still) const {
        const ComponentRegistry& r = world_.registry();
        const ComponentId isStatic = r.idOf(kStaticName), baking = r.idOf(kLightBakingName);
        const auto* settings = baking != kInvalidComponent ? static_cast<const LightBaking*>(world_.get(baking, e)) : nullptr;
        return me::lightBakingOf(still || (isStatic != kInvalidComponent && world_.has(isStatic, e)), settings);
    }

    bool hasSun() const {
        const ComponentId id = world_.registry().idOf(kDirectionalLightName);
        return id != kInvalidComponent && !world_.entitiesWith(id).empty();
    }

    void note(EntityId e, const std::string& what) {
        const auto* name = world_.get<Name>(e);
        out_.notes.push_back((name && name->text[0] ? std::string(name->text) : "entity #" + std::to_string(e)) + ": " + what);
    }

    uint32_t addMesh(const MeshData& data) {
        RayMesh m;
        m.positions.reserve(data.vertices.size());
        m.normals.reserve(data.vertices.size());
        m.uvs.reserve(data.vertices.size() * 2);
        for (const MeshVertex& v : data.vertices) {
            m.positions.push_back({v.position[0], v.position[1], v.position[2]});
            m.normals.push_back({v.normal[0], v.normal[1], v.normal[2]});
            m.uvs.insert(m.uvs.end(), {v.uv[0], v.uv[1]});
        }
        m.indices = data.indices;
        if (!data.submeshes.empty()) {
            m.materialSlots.assign(data.indices.size() / 3, 0);
            for (uint32_t s = 0; s < data.submeshes.size(); ++s) {
                const SubMesh& part = data.submeshes[s];
                const size_t end = std::min<size_t>((size_t{part.firstIndex} + part.indexCount) / 3, m.materialSlots.size());
                for (size_t t = part.firstIndex / 3; t < end; ++t) m.materialSlots[t] = s;
            }
        }
        out_.desc.meshes.push_back(std::move(m));
        return static_cast<uint32_t>(out_.desc.meshes.size() - 1);
    }

    const Mesh* meshOf(EntityId e, uint64_t id) {
        const auto [it, fresh] = meshes_.try_emplace(id);
        Mesh& m = it->second;
        if (!fresh) return m.data ? &m : nullptr;
        if (MeshData builtin; builtinMesh(id, builtin)) m.data = std::make_shared<const MeshData>(std::move(builtin));
        else m.data = AssetManager::instance().get<MeshData>(id);
        if (!m.data || m.data->indices.empty()) {
            m.data = nullptr;
            note(e, "its mesh " + AssetDatabase::idToString(id) + " cannot be read");
            return nullptr;
        }
        m.index = addMesh(*m.data);
        const size_t parts = std::max<size_t>(m.data->submeshes.size(), 1);
        for (size_t p = 0; p < parts; ++p) {
            const size_t first = m.data->submeshes.empty() ? 0 : m.data->submeshes[p].firstIndex;
            const size_t end = m.data->submeshes.empty() ? m.data->indices.size() : first + m.data->submeshes[p].indexCount;
            Vec3 sum;
            size_t n = 0;
            for (size_t i = first; i < std::min(end, m.data->indices.size()); ++i, ++n) sum = sum + linearColor(m.data->vertices[m.data->indices[i]].color);
            m.partColor.push_back(n ? sum * (1.0f / static_cast<float>(n)) : Vec3{1, 1, 1});
        }
        for (const MeshVertex& v : m.data->vertices) m.radius = std::max(m.radius, std::sqrt(v.position[0] * v.position[0] + v.position[1] * v.position[1] + v.position[2] * v.position[2]));
        return &m;
    }

    uint32_t textureOf(uint64_t id) {
        if (!id) return kNoTexture;
        const auto [it, fresh] = textures_.try_emplace(id, kNoTexture);
        if (!fresh) return it->second;
        const std::shared_ptr<const TextureData> data = AssetManager::instance().get<TextureData>(id);
        // a smaller copy is enough: the scene keeps its textures at a few hundred pixels a side
        uint32_t w = data ? data->width : 0, h = data ? data->height : 0;
        size_t mip = 0;
        while (data && mip + 1 < data->mips.size() && std::max(w, h) > 1024) {
            w = std::max(w / 2, 1u);
            h = std::max(h / 2, 1u);
            ++mip;
        }
        std::vector<uint8_t> texels;
        if (data && mip < data->mips.size()) texels = texturePixels(*data, mip);  // whatever its format, blocks included
        if (texels.empty() || texels.size() != size_t{w} * h * 4) {
            out_.notes.push_back("texture " + AssetDatabase::idToString(id) + " cannot be read");
            return kNoTexture;
        }
        out_.desc.textures.push_back({w, h, std::move(texels)});
        return it->second = static_cast<uint32_t>(out_.desc.textures.size() - 1);
    }

    // What a material looks like to light: its base color, emission and transparency, by the names Standard Lit has for
    // them; of other graphs, a property with one of these names, else the first color and the first color texture.
    RayMaterial read(uint64_t id, const MaterialValues* values) {
        RayMaterial out;
        out.baseColor = {0.5f, 0.5f, 0.5f};
        AssetManager& assets = AssetManager::instance();
        std::shared_ptr<const MaterialFile> file = assets.find<MaterialFile>(id).get();
        const AssetInfo* info = activeAssets() ? activeAssets()->find(id) : nullptr;
        if (!file && (!info || info->type == AssetType::Material)) file = assets.get<MaterialFile>(id);
        const std::shared_ptr<const CompiledShader> shader = assets.get<CompiledShader>(file ? file->shader : id);
        if (!shader) {
            out_.notes.push_back("material " + AssetDatabase::idToString(id) + " cannot be read: baked as gray");
            return out;
        }
        const auto valueOf = [&](const ShaderProperty& p) {
            std::array<float, 4> v = p.value;
            if (file)
                if (const auto it = file->values.find(p.reference); it != file->values.end()) v = it->second;
            if (values)
                for (int i = 0; i < MaterialValues::kSlots; ++i)
                    if (p.reference == values->property(i)) std::copy_n(values->value(i), 4, v.begin());
            return shaderValue(p, v);
        };
        const auto pictureOf = [&](const ShaderProperty& p) {
            uint64_t t = p.texture;
            if (file)
                if (const auto it = file->textures.find(p.reference); it != file->textures.end()) t = it->second;
            if (values)
                for (int i = 0; i < MaterialValues::kSlots; ++i)
                    if (p.reference == values->property(i) && values->texture(i)) t = values->texture(i);
            return t;
        };
        const auto named = [&](std::initializer_list<const char*> names) -> const ShaderProperty* {
            for (const char* n : names)
                if (const ShaderProperty* p = shader->find(n)) return p;
            return nullptr;
        };
        const ShaderProperty* color = named({"_BaseColor", "_Color"});
        const ShaderProperty* map = named({"_BaseMap", "_MainTex", "_Albedo"});
        const ShaderProperty* glow = named({"_EmissionColor", "_Emission"});
        const ShaderProperty* glowMap = named({"_EmissionMap"});
        for (const ShaderProperty& p : shader->properties) {
            if (!color && p.type == ShaderPropertyType::Color && &p != glow) color = &p;
            if (!map && p.type == ShaderPropertyType::Texture2D && p.textureDefault != TextureDefault::Normal && &p != glowMap) map = &p;
        }
        float alpha = 1.0f;
        out.baseColor = {1, 1, 1};
        if (color && color->type == ShaderPropertyType::Color) {
            const auto v = valueOf(*color);
            out.baseColor = {v[0], v[1], v[2]};
            alpha = v[3];
        }
        if (map && map->type == ShaderPropertyType::Texture2D) out.baseTexture = textureOf(pictureOf(*map));
        if (glow && glow->type == ShaderPropertyType::Color) {
            const auto v = valueOf(*glow);
            out.emission = {v[0], v[1], v[2]};
            if (glowMap && glowMap->type == ShaderPropertyType::Texture2D && dot(out.emission, {1, 1, 1}) > 0.0f) {
                const uint64_t t = pictureOf(*glowMap);
                out.emissionTexture = textureOf(t);
                if (!t && glowMap->textureDefault == TextureDefault::Black) out.emission = {};
            }
        }
        // (no surface gives back more than it gets)
        out.baseColor = {std::clamp(out.baseColor.x, 0.0f, 1.0f), std::clamp(out.baseColor.y, 0.0f, 1.0f), std::clamp(out.baseColor.z, 0.0f, 1.0f)};
        out.twoSided = shader->state.cull != CullMode::Back;
        if (shader->state.alphaClip) {
            out.alpha = RayMaterial::Alpha::Clip;
            if (const ShaderProperty* p = named({"_AlphaClip", "_AlphaClipThreshold", "_Cutoff"}); p && p->type == ShaderPropertyType::Float) out.alphaCutoff = valueOf(*p)[0];
        } else if (shader->state.transparent) {
            out.alpha = RayMaterial::Alpha::Coverage;
            out.opacity = std::clamp(alpha, 0.0f, 1.0f);
        }
        return out;
    }

    uint32_t materialOf(uint64_t id, uint32_t tint, Vec3 vertexColor, const MaterialValues* values) {
        const bool lit = id == 0 || id == static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
        if (!lit) vertexColor = {1, 1, 1};
        const auto key = std::tuple(id, tint, vertexColor.x, vertexColor.y, vertexColor.z);
        if (!values)
            if (const auto it = materials_.find(key); it != materials_.end()) return it->second;
        RayMaterial m;
        if (lit) m.baseColor = vertexColor;
        else m = read(id, values);
        m.baseColor = mul(m.baseColor, linearColor(tint));
        out_.desc.materials.push_back(m);
        const auto index = static_cast<uint32_t>(out_.desc.materials.size() - 1);
        if (!values) materials_.emplace(key, index);
        return index;
    }

    void add(EntityId e, const LightBakingRole& role, uint64_t meshId, uint64_t material, uint32_t tint, const MaterialValues* values, Vec3 position,
             const Quat& rotation, Vec3 scale) {
        if (!meshId) return;
        const Mesh* mesh = meshOf(e, meshId);
        if (!mesh) return;
        if (settings_.range > 0.0f) {
            const float reach = settings_.range + mesh->radius * std::max({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)});
            if (position.x * position.x + position.z * position.z > reach * reach) return;
        }
        RayInstance in;
        in.mesh = mesh->index;
        in.objectToWorld = matrixOf(position, rotation, scale);
        // Default Lit: the parts' own materials (appendModelItems)
        const bool own = material != static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
        for (size_t p = 0; p < mesh->partColor.size(); ++p) {
            const uint64_t id = own || mesh->data->submeshes.empty() ? material : mesh->data->submeshes[p].material;
            in.materials.push_back(materialOf(id, tint, mesh->partColor[p], values));
        }
        push(std::move(in), e, role, meshId);
    }

    void push(RayInstance&& in, EntityId e, const LightBakingRole& role, uint64_t mesh) {
        out_.desc.instances.push_back(std::move(in));
        out_.entities.push_back(e);
        out_.roles.push_back(role);
        out_.meshes.push_back(mesh);
    }

    const World& world_;
    const BakeSceneSettings& settings_;
    BakeScene& out_;
    std::map<uint64_t, Mesh> meshes_;
    std::map<uint64_t, uint32_t> textures_;
    std::map<std::tuple<uint64_t, uint32_t, float, float, float>, uint32_t> materials_;
};

}  // namespace

bool collectBakeScene(const World& world, const BakeSceneSettings& settings, BakeScene& out, std::string* error) {
    out = {};
    out.origin = settings.origin;
    if (world.registry().idOf(kTransformName) == kInvalidComponent) {
        if (error) *error = "the world has no transforms";
        return false;
    }
    Collector c(world, settings, out);
    c.models();
    c.geometry();
    c.lights();
    return true;
}

render::SurfaceLight surfaceLight(const TraceResult& probe) {
    // TraceResult: light + 2 (along . n). Harmonics: 0.282095 L0 + 0.488603 (L1 . n), L1 in the order y, z, x
    render::SurfaceLight s;
    const Vec3 rows[4] = {probe.light * (1.0f / 0.282095f), probe.along[1] * (2.0f / 0.488603f), probe.along[2] * (2.0f / 0.488603f), probe.along[0] * (2.0f / 0.488603f)};
    for (int i = 0; i < 4; ++i) {
        s.harmonics[i][0] = rows[i].x;
        s.harmonics[i][1] = rows[i].y;
        s.harmonics[i][2] = rows[i].z;
    }
    s.complete = true;
    return s;
}

std::filesystem::path lightFolderOf(const std::filesystem::path& file) {
    std::filesystem::path p = file;
    return p.replace_extension(kLightFolderExtension);
}

std::filesystem::path lightFolder(const MapDefinition& map, const AssetDatabase& assets) {
    if (map.id)
        if (const AssetInfo* info = assets.find(map.id)) return lightFolderOf(info->path);
    if (!map.scenes.empty()) return lightFolderOf(assets.root() / std::filesystem::path(reinterpret_cast<const char8_t*>(map.scenes.front().c_str())));
    return {};
}

}  // namespace me::lightbaking

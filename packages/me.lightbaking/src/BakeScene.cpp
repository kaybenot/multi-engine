#include "me/lightbaking/BakeScene.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <numbers>
#include <tuple>
#include <unordered_map>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/assets/Texture.h"
#include "me/core/JobSystem.h"
#include "me/maps/Maps.h"
#include "me/netcode/NetComponents.h"
#include "me/render/WorldView.h"
#include "me/rendering/BakeGeometry.h"
#include "me/rendering/BlendShapes.h"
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

Vec3 transformPoint(const Mat4& m, Vec3 p) {
    return {m.m[0][0] * p.x + m.m[1][0] * p.y + m.m[2][0] * p.z + m.m[3][0], m.m[0][1] * p.x + m.m[1][1] * p.y + m.m[2][1] * p.z + m.m[3][1],
            m.m[0][2] * p.x + m.m[1][2] * p.y + m.m[2][2] * p.z + m.m[3][2]};
}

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

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 32);
}
uint64_t bitsOf(float v) {
    uint32_t b;
    std::memcpy(&b, &v, 4);
    return b;
}

RayMesh rayMesh(const MeshData& data, float detail) {
    RayMesh m;
    m.positions.reserve(data.vertices.size());
    m.normals.reserve(data.vertices.size());
    m.uvs.reserve(data.vertices.size() * 2);
    const auto add = [&](const std::vector<MeshVertex>& vertices) {
        for (const MeshVertex& v : vertices) {
            m.positions.push_back({v.position[0], v.position[1], v.position[2]});
            m.normals.push_back({v.normal[0], v.normal[1], v.normal[2]});
            m.uvs.insert(m.uvs.end(), {v.uv[0], v.uv[1]});
        }
    };
    add(data.vertices);
    const std::vector<uint32_t>* indices = &data.indices;
    const std::vector<SubMesh>* parts = &data.submeshes;
    for (const MeshLod& lod : data.lods)  // (from the most detailed to the simplest)
        if (detail > 0.0f && lod.error <= detail && !lod.indices.empty()) {
            indices = &lod.indices;
            parts = &lod.parts;
        }
    if (indices != &data.indices) add(data.lodVertices);
    m.indices = *indices;
    if (!data.submeshes.empty()) {
        m.materialSlots.assign(m.indices.size() / 3, 0);
        for (uint32_t s = 0; s < parts->size(); ++s) {
            const SubMesh& part = (*parts)[s];
            const size_t end = std::min<size_t>((size_t{part.firstIndex} + part.indexCount) / 3, m.materialSlots.size());
            for (size_t t = part.firstIndex / 3; t < end; ++t) m.materialSlots[t] = s;
        }
    }
    return m;
}

// The average vertex color of each part (what Default Lit shows).
std::vector<Vec3> partColors(const MeshData& data) {
    std::vector<Vec3> out;
    const size_t parts = std::max<size_t>(data.submeshes.size(), 1);
    for (size_t p = 0; p < parts; ++p) {
        const size_t first = data.submeshes.empty() ? 0 : data.submeshes[p].firstIndex;
        const size_t end = data.submeshes.empty() ? data.indices.size() : first + data.submeshes[p].indexCount;
        Vec3 sum;
        size_t n = 0;
        for (size_t i = first; i < std::min(end, data.indices.size()); ++i, ++n) sum = sum + linearColor(data.vertices[data.indices[i]].color);
        out.push_back(n ? sum * (1.0f / static_cast<float>(n)) : Vec3{1, 1, 1});
    }
    return out;
}

// Entities without a Model: `still` (terrains never move) or the Static marker, and what their LightBaking says.
LightBakingRole roleOf(const World& world, EntityId e, bool still) {
    const ComponentRegistry& r = world.registry();
    const ComponentId isStatic = r.idOf(kStaticName), baking = r.idOf(kLightBakingName);
    const auto* settings = baking != kInvalidComponent ? static_cast<const LightBaking*>(world.get(baking, e)) : nullptr;
    return me::lightBakingOf(still || (isStatic != kInvalidComponent && world.has(isStatic, e)), settings);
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
                add(e, role, model.mesh, model.material, model.tint, values, t->position - settings_.origin, t->rotation, t->scale,
                    (model.flags & kModelNoShadowCasting) == 0);
            }
        if (foliageId != kInvalidComponent)
            for (const EntityId e : world_.entitiesWith(foliageId)) {
                const LightBakingRole role = roleOf(world_, e, false);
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
                        t->rotation * quatFromYawPitchRoll(i.yaw), t->scale * i.scale, f.castShadows != 0);
            }
    }

    // Terrains, and whatever else packages have.
    void geometry() {
        std::vector<BakeGeometry> all;
        BakeRegion region{.origin = settings_.origin, .range = settings_.range, .groundCell = settings_.groundCell};
        region.landscape = !settings_.only;
        if (settings_.cache) {
            region.pieces = true;
            region.missing = &out_.missing;
            region.known = [this](uint64_t stamp) { return settings_.cache->has(stamp); };
        }
        collectBakeGeometry(world_, region, all);
        for (BakeGeometry& g : all) {
            LightBakingRole role = geometryRole(world_, g);
            if (!role.contributes) continue;
            if (g.model || g.material) {
                role.lightmap = false;  // (no surface of it is one of the entity's Model)
                looksLikeModel(g, role);
                continue;
            }
            if (settings_.only) continue;
            const bool later = settings_.cache && g.stamp;
            if (!later && g.make) g.make(g);
            if (!later && (!g.mesh || g.mesh->indices.empty())) continue;
            RayMaterial material;
            RayInstance in;
            in.objectToWorld = g.transform;
            in.materials = {static_cast<uint32_t>(out_.desc.materials.size())};
            if (later) {
                in.mesh = static_cast<uint32_t>(out_.desc.meshes.size());
                out_.desc.meshes.emplace_back();
                material.baseTexture = static_cast<uint32_t>(out_.desc.textures.size());
                out_.desc.textures.emplace_back();  // (finishBakeScene: its picture, or white)
                BakeScene::Pending p;
                p.mesh = in.mesh;
                p.key = g.stamp;
                p.texture = material.baseTexture;
                p.material = in.materials[0];
                if (g.make) p.make = std::move(g.make);
                else if (g.mesh)
                    p.make = [made = std::move(g)](BakeGeometry& out) { out = made; };
                out_.pending.push_back(std::move(p));
            } else {
                if (g.colorWidth && g.colorHeight && g.color.size() == size_t{g.colorWidth} * g.colorHeight * 4) {
                    material.baseTexture = static_cast<uint32_t>(out_.desc.textures.size());
                    out_.desc.textures.push_back({g.colorWidth, g.colorHeight, std::move(g.color)});
                    material.alpha = RayMaterial::Alpha::Clip;
                }
                in.mesh = addMesh(*g.mesh);
            }
            out_.desc.materials.push_back(material);
            push(std::move(in), g.entity, role, 0, g.stamp);
        }
    }

    void lights() {
        render::SceneLighting l;
        render::collectLighting(world_, l);
        // Lux and lumens to what a white surface shows (nits), as the renderer does (shaderIntensity)
        if (!settings_.cache && l.sunIntensity > 0.0f && l.sunMode != LightMode::Live && hasSun()) {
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
            if (settings_.cache && s.type == render::LightType::Directional) continue;  // (moonlight and the like follow the sun)
            if (settings_.range > 0.0f && s.type != render::LightType::Directional) {
                const Vec3 at = s.position - settings_.origin;
                const float reach = settings_.range + s.range;
                if (at.x * at.x + at.z * at.z > reach * reach) continue;
            }
            if (settings_.cache || settings_.only) {  // a lamp of a prefab counts with it, and not outside of it
                const Vec3 at = s.position - settings_.origin;
                const Vec3 point[8] = {at, at, at, at, at, at, at, at};
                if (leftOut(point)) continue;
            }
            RayLight r;
            r.position = s.position - settings_.origin;
            r.direction = s.direction;
            r.range = s.range;
            r.direct = s.mode == LightMode::Baked && !settings_.cache;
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
        bool good = false;
        Vec3 min, max;                    // its bounds
        std::vector<uint64_t> materials;  // per part; none: it has no parts
        std::vector<Vec3> partColor;  // average vertex color per part (what Default Lit shows)
        float radius = 0.0f;          // of its bounds around the entity's position
        size_t parts = 1;
        uint64_t key = 0;             // of the cache
    };

    // It belongs to a prefab baked apart, or is not of the one that is baked.
    bool leftOut(const Vec3 (&corners)[8]) const {
        if (settings_.only && !settings_.only->holds(settings_.origin, corners)) return true;
        for (const BakeBox& b : settings_.without)
            if (b.holds(settings_.origin, corners)) return true;
        return false;
    }

    // Plants, and what stands or is bent along a curve.
    void looksLikeModel(BakeGeometry& g, const LightBakingRole& role) {
        const uint64_t material = g.material ? g.material : static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
        const auto column = [&](int c) { return std::sqrt(lengthSq(Vec3{g.transform.m[c][0], g.transform.m[c][1], g.transform.m[c][2]})); };
        float size = std::max({column(0), column(1), column(2)});
        if (std::abs(size - 1.0f) < 1e-3f) size = 1.0f;  // (only turned)
        if (g.model) {
            for (const BakePlace& p : g.places) {
                const Vec3 at = transformPoint(g.transform, p.position);
                const float largest = size * std::max({std::abs(p.scale.x), std::abs(p.scale.y), std::abs(p.scale.z)});
                if (const Mesh* mesh = nearMesh(g.entity, g.model, at, largest))
                    place(*mesh, g.entity, role, 0, material, fewTints(p.tint), nullptr, g.transform * matrixOf(p.position, p.rotation, p.scale));
            }
            return;
        }
        if (!g.mesh || g.mesh->indices.empty()) return;
        const std::shared_ptr<const MeshData> data = std::move(g.mesh);
        Mesh mesh;
        mesh.good = true;
        mesh.min = data->boundsMin;
        mesh.max = data->boundsMax;
        for (const SubMesh& part : data->submeshes) mesh.materials.push_back(part.material);
        mesh.parts = std::max<size_t>(mesh.materials.size(), 1);
        mesh.radius = reachOf(*data);
        if (!inRange(transformPoint(g.transform, {}), mesh.radius * size)) return;
        if (settings_.cache && g.stamp) {
            prepareLater(mesh, mix(g.stamp, bitsOf(settings_.detail)) | 1, data, settings_.detail / std::max(size, 1e-3f));
        } else {
            mesh.index = addMesh(*data);
            mesh.partColor = partColors(*data);
        }
        place(mesh, g.entity, role, 0, material, 0xFFFFFFFFu, nullptr, g.transform);
    }

    // Every plant has a tint of its own, light does not need a material for each: 16 steps a channel.
    static uint32_t fewTints(uint32_t rgba8) {
        uint32_t out = 0xFF000000u;
        for (int shift = 0; shift < 24; shift += 8) out |= (((rgba8 >> shift & 255u) + 8u) / 17u * 17u) << shift;
        return out;
    }

    // m from its origin the mesh gets at most.
    static float reachOf(const MeshData& data) {
        const Vec3 lo = data.boundsMin, hi = data.boundsMax;
        return std::sqrt(lengthSq(Vec3{std::max(std::abs(lo.x), std::abs(hi.x)), std::max(std::abs(lo.y), std::abs(hi.y)), std::max(std::abs(lo.z), std::abs(hi.z))}));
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
        out_.desc.meshes.push_back(rayMesh(data, 0.0f));
        return static_cast<uint32_t>(out_.desc.meshes.size() - 1);
    }

    // For a cache: the mesh is prepared later. m.good stays false while it is on its way, or when there is none.
    void meshLater(EntityId e, uint64_t id, Mesh& m, float detail, const BlendShapes* shapes) {
        static const std::unordered_map<uint64_t, std::shared_ptr<const MeshData>> builtins = [] {
            std::unordered_map<uint64_t, std::shared_ptr<const MeshData>> all;
            for (const BuiltinMesh b : {BuiltinMesh::Sphere, BuiltinMesh::Plane, BuiltinMesh::Cylinder, BuiltinMesh::Capsule, BuiltinMesh::Cube}) {
                MeshData data;
                if (builtinMesh(static_cast<uint64_t>(b), data)) all.emplace(static_cast<uint64_t>(b), std::make_shared<const MeshData>(std::move(data)));
            }
            return all;
        }();
        BakeSceneCache& cache = *settings_.cache;
        if (cache.known.size() > 65536) cache.known.clear();  // (a world without an end)
        const uint64_t revision = revisionOf(id);
        std::shared_ptr<const MeshData> data;
        const auto keyOf = [&](const BakeSceneCache::Known& k) { return mix(mix(mix(mix(0x4D455348, id), k.revision), shapes ? mix(k.content, hashOf(*shapes)) : k.content), bitsOf(detail)) & ~uint64_t{1}; };  // (stamps of packages' pieces are odd)
        const auto builtin = builtins.find(id);
        auto known = cache.known.find(id);
        if (known != cache.known.end() && known->second.revision != revision) {
            cache.known.erase(known);
            known = cache.known.end();
        }
        MeshData generated;
        if (builtin != builtins.end()) data = builtin->second;
        else if (known == cache.known.end() || !cache.has(keyOf(known->second))) {
            if (builtinMesh(id, generated)) data = std::make_shared<const MeshData>(std::move(generated));
            else {
                const AssetRef<MeshData> ref = AssetManager::instance().load<MeshData>(id);
                data = ref.get();
                if (!data) {
                    // (one made in code may still be on its way)
                    if (ref.state() == AssetState::Loading || isRuntimeMesh(id)) out_.missing = true;
                    else note(e, "its mesh " + AssetDatabase::idToString(id) + " cannot be read");
                    return;
                }
            }
        }
        // A file may be loaded again because it was changed, or because it had to make room: its content decides.
        uint64_t version = 0;
        if (!revision && builtin == builtins.end())
            if (const AssetRef<MeshData> ref = AssetManager::instance().find<MeshData>(id); const std::shared_ptr<const MeshData> now = ref.get()) {
                version = ref.version();
                if (known == cache.known.end() || version != known->second.version) data = now;
            }
        if (data && (known == cache.known.end() || version != known->second.version)) {
            BakeSceneCache::Known k;
            k.revision = revision;
            k.version = version;
            if (version) k.content = contentOf(*data);
            k.min = data->boundsMin;
            k.max = data->boundsMax;
            k.radius = reachOf(*data);
            for (const SubMesh& part : data->submeshes) k.materials.push_back(part.material);
            known = cache.known.insert_or_assign(id, std::move(k)).first;
        }
        if (data && data->indices.empty()) return;
        const BakeSceneCache::Known& k = known->second;
        m.min = k.min;
        m.max = k.max;
        m.radius = k.radius;
        m.materials = k.materials;
        m.parts = std::max<size_t>(k.materials.size(), 1);
        const uint64_t key = keyOf(k);
        prepareLater(m, key, data && !cache.has(key) ? shaped(std::move(data), shapes) : std::move(data), detail);
    }

    // finishBakeScene() makes it, unless the cache has it. `data` may then be missing.
    void prepareLater(Mesh& m, uint64_t key, std::shared_ptr<const MeshData> data, float detail) {
        m.key = key;
        m.index = static_cast<uint32_t>(out_.desc.meshes.size());
        out_.desc.meshes.emplace_back();
        m.good = true;
        BakeScene::Pending p;
        p.mesh = m.index;
        p.key = m.key;
        p.data = std::move(data);
        p.detail = detail;
        out_.pending.push_back(std::move(p));
    }
    static uint64_t revisionOf(uint64_t mesh) { return isRuntimeMesh(mesh) ? RuntimeMeshes::instance().drawnRevision(mesh) : 0; }
    static uint64_t contentOf(const MeshData& data) {
        uint64_t h = mix(data.vertices.size(), data.indices.size());
        for (const MeshVertex& v : data.vertices) h = mix(mix(mix(h, bitsOf(v.position[0]) | bitsOf(v.position[1]) << 32), bitsOf(v.position[2]) | uint64_t{v.color} << 32), bitsOf(v.uv[0]) | bitsOf(v.uv[1]) << 32);
        for (size_t i = 0; i + 1 < data.indices.size(); i += 2) h = mix(h, data.indices[i] | uint64_t{data.indices[i + 1]} << 32);
        for (const SubMesh& part : data.submeshes) h = mix(mix(h, part.material), part.firstIndex | uint64_t{part.indexCount} << 32);
        for (const BlendShape& shape : data.shapes)
            for (const BlendShapeDelta& d : shape.deltas) h = mix(mix(h, d.vertex | uint64_t{bitsOf(d.position[0])} << 32), bitsOf(d.position[1]) | uint64_t{bitsOf(d.position[2])} << 32);
        return h;
    }
    static uint64_t hashOf(const BlendShapes& shapes) {
        uint64_t h = 0;
        for (uint32_t i = 0; i < BlendShapes::kSlots; ++i)
            if (shapes.names[i] && shapes.weights[i] != 0.0f) h = mix(h, shapes.names[i] | uint64_t{bitsOf(shapes.weights[i])} << 32);
        return h;
    }
    // The mesh as it stands there: with the shapes of the model file and of the entity.
    static std::shared_ptr<const MeshData> shaped(std::shared_ptr<const MeshData> data, const BlendShapes* own) {
        if (data->shapes.empty()) return data;
        const BlendShapeSet set(*data);
        std::vector<ActiveBlendShape> active;
        BlendShapeWeights::instance().active(nullptr, kInvalidEntity, set, own, active);
        if (active.empty()) return data;
        std::vector<float> weights(set.names.size(), 0.0f);
        for (const ActiveBlendShape& s : active) weights[s.shape] = s.weight;
        auto out = std::make_shared<MeshData>(*data);
        applyShapes(*out, weights);
        return out;
    }

    const Mesh* meshOf(EntityId e, uint64_t id, float scale) {
        // (a power of two: instances of about the same size share one copy)
        const int size = settings_.cache && settings_.detail > 0.0f ? std::clamp(static_cast<int>(std::ceil(std::log2(std::max(scale, 1e-3f)))), -10, 20) : 0;
        const BlendShapes* shapes = world_.get<BlendShapes>(e);  // still things keep the shape their component gives them
        const auto [it, fresh] = meshes_.try_emplace({id, size, shapes ? hashOf(*shapes) : 0});
        Mesh& m = it->second;
        if (!fresh) return m.good ? &m : nullptr;
        if (settings_.cache) {
            meshLater(e, id, m, settings_.detail / std::exp2(static_cast<float>(size)), shapes);
            return m.good ? &m : nullptr;
        }
        std::shared_ptr<const MeshData> data;
        if (MeshData builtin; builtinMesh(id, builtin)) data = std::make_shared<const MeshData>(std::move(builtin));
        else data = AssetManager::instance().get<MeshData>(id);
        if (!data || data->indices.empty()) {
            note(e, "its mesh " + AssetDatabase::idToString(id) + " cannot be read");
            return nullptr;
        }
        data = shaped(std::move(data), shapes);
        m.good = true;
        m.index = addMesh(*data);
        m.partColor = partColors(*data);
        m.parts = m.partColor.size();
        m.min = data->boundsMin;
        m.max = data->boundsMax;
        for (const SubMesh& part : data->submeshes) m.materials.push_back(part.material);
        for (const MeshVertex& v : data->vertices) m.radius = std::max(m.radius, std::sqrt(v.position[0] * v.position[0] + v.position[1] * v.position[1] + v.position[2] * v.position[2]));
        return &m;
    }

    // In a running game nothing is waited for.
    template <class T>
    std::shared_ptr<const T> get(uint64_t id) {
        if (!settings_.cache) return AssetManager::instance().get<T>(id);
        const AssetRef<T> ref = AssetManager::instance().load<T>(id);
        if (ref.state() == AssetState::Loading) out_.missing = true;
        return ref.get();
    }

    uint32_t textureOf(uint64_t id) {
        if (!id) return kNoTexture;
        const auto [it, fresh] = textures_.try_emplace(id, kNoTexture);
        if (!fresh) return it->second;
        if (settings_.cache)
            if (const auto k = settings_.cache->pictures.find(id); k != settings_.cache->pictures.end()) {
                const AssetRef<TextureData> now = AssetManager::instance().find<TextureData>(id);
                if (!now.ready() || now.version() == k->second.first) {
                    out_.desc.textures.push_back(k->second.second);
                    return it->second = static_cast<uint32_t>(out_.desc.textures.size() - 1);
                }
            }
        const std::shared_ptr<const TextureData> data = get<TextureData>(id);
        if (!data && settings_.cache) {
            if (AssetManager::instance().find<TextureData>(id).state() != AssetState::Loading) return kNoTexture;
            textures_.erase(id);
            return kNoTexture;
        }
        // a smaller copy is enough: the scene keeps its textures at a few hundred pixels a side
        uint32_t w = data ? data->width : 0, h = data ? data->height : 0;
        size_t mip = 0;
        while (data && mip + 1 < data->mips.size() && std::max(w, h) > (settings_.cache ? 64u : 1024u)) {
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
        if (settings_.cache) settings_.cache->pictures.insert_or_assign(id, std::pair{AssetManager::instance().find<TextureData>(id).version(), out_.desc.textures.back()});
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
        if (!file && (!info || info->type == AssetType::Material)) file = get<MaterialFile>(id);
        const std::shared_ptr<const CompiledShader> shader = get<CompiledShader>(file ? file->shader : id);
        if (!shader && settings_.cache && out_.missing) return out;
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

    // `mesh` and `part`: whose vertex color a lit part shows; known later with a cache.
    uint32_t materialOf(uint64_t id, uint32_t tint, const Mesh& mesh, size_t part, const MaterialValues* values) {
        const bool lit = id == 0 || id == static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
        const bool later = lit && settings_.cache;
        const Vec3 vertexColor = !lit ? Vec3{1, 1, 1} : later ? Vec3{-1.0f, static_cast<float>(mesh.index), static_cast<float>(part)} : mesh.partColor[part];
        const auto key = std::tuple(id, tint, vertexColor.x, vertexColor.y, vertexColor.z);
        if (!values)
            if (const auto it = materials_.find(key); it != materials_.end()) return it->second;
        RayMaterial m;
        if (later) out_.colors.push_back({static_cast<uint32_t>(out_.desc.materials.size()), mesh.index, static_cast<uint32_t>(part)});
        else if (lit) m.baseColor = vertexColor;
        else m = read(id, values);
        m.baseColor = mul(m.baseColor, linearColor(tint));
        out_.desc.materials.push_back(m);
        const auto index = static_cast<uint32_t>(out_.desc.materials.size() - 1);
        if (!values) materials_.emplace(key, index);
        return index;
    }

    void add(EntityId e, const LightBakingRole& role, uint64_t meshId, uint64_t material, uint32_t tint, const MaterialValues* values, Vec3 position,
             const Quat& rotation, Vec3 scale, bool castsShadows) {
        if (!meshId) return;
        const Mesh* mesh = nearMesh(e, meshId, position, std::max({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)}));
        if (mesh) place(*mesh, e, role, meshId, material, tint, values, matrixOf(position, rotation, scale), castsShadows);
    }

    // Whether something at `position` that gets `radius` m from there is in the scene.
    bool inRange(Vec3 position, float radius) const {
        const float reach = settings_.range + radius;
        return settings_.range <= 0.0f || position.x * position.x + position.z * position.z <= reach * reach;
    }

    // The mesh for an instance there, its largest scale `largest`. nullptr: out of range, on its way, or there is none.
    const Mesh* nearMesh(EntityId e, uint64_t meshId, Vec3 position, float largest) {
        // (a mesh far away is not even loaded, once its size is known)
        if (settings_.cache)
            if (const auto k = settings_.cache->known.find(meshId);
                k != settings_.cache->known.end() && k->second.revision == revisionOf(meshId) && !inRange(position, k->second.radius * largest))
                return nullptr;
        const Mesh* mesh = meshOf(e, meshId, largest);
        return mesh && inRange(position, mesh->radius * largest) ? mesh : nullptr;
    }

    // An instance of a mesh. `meshId`: BakeScene::meshes.
    void place(const Mesh& mesh, EntityId e, const LightBakingRole& role, uint64_t meshId, uint64_t material, uint32_t tint, const MaterialValues* values,
               const Mat4& objectToWorld, bool castsShadows = true) {
        RayInstance in;
        in.mesh = mesh.index;
        in.castsShadows = castsShadows;
        in.objectToWorld = objectToWorld;
        if (settings_.only || !settings_.without.empty()) {
            Vec3 corners[8];
            const Vec3 lo = mesh.min, hi = mesh.max;
            for (int c = 0; c < 8; ++c) corners[c] = transformPoint(in.objectToWorld, {c & 1 ? hi.x : lo.x, c & 2 ? hi.y : lo.y, c & 4 ? hi.z : lo.z});
            if (leftOut(corners)) return;
        }
        // Default Lit: the parts' own materials (appendModelItems)
        const bool own = material != static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
        uint64_t stamp = mix(mesh.key, tint);
        if (!castsShadows) stamp = mix(stamp, 1);
        for (size_t p = 0; p < mesh.parts; ++p) {
            const uint64_t id = own || mesh.materials.empty() ? material : mesh.materials[p];
            in.materials.push_back(materialOf(id, tint, mesh, p, values));
            if (settings_.cache) stamp = mix(mix(stamp, id), AssetManager::instance().find<MaterialFile>(id).version());
        }
        if (values && settings_.cache)
            for (int i = 0; i < MaterialValues::kSlots; ++i)
                for (int k = 0; k < 4; ++k) stamp = mix(stamp, bitsOf(values->value(i)[k]));
        push(std::move(in), e, role, meshId, stamp);
    }

    void push(RayInstance&& in, EntityId e, const LightBakingRole& role, uint64_t mesh, uint64_t stamp) {
        out_.desc.instances.push_back(std::move(in));
        out_.entities.push_back(e);
        out_.roles.push_back(role);
        out_.meshes.push_back(mesh);
        out_.stamps.push_back(stamp);
    }

    const World& world_;
    const BakeSceneSettings& settings_;
    BakeScene& out_;
    std::map<std::tuple<uint64_t, int, uint64_t>, Mesh> meshes_;  // by id, how large it is shown (with simplified copies), its blend shapes
    std::map<uint64_t, uint32_t> textures_;
    std::map<std::tuple<uint64_t, uint32_t, float, float, float>, uint32_t> materials_;
};

}  // namespace

bool BakeBox::holds(const WorldPosition& origin, const Vec3 (&corners)[8]) const {
    const Quat back = conjugate(rotation);
    const Vec3 from = origin - center;
    constexpr float kRoom = 0.01f;  // m: what stands on the box' floor is in it
    for (const Vec3 c : corners) {
        const Vec3 p = rotate(back, from + c);
        if (std::abs(p.x) > half.x + kRoom || std::abs(p.y) > half.y + kRoom || std::abs(p.z) > half.z + kRoom) return false;
    }
    return true;
}

const BakeSceneCache::Entry* BakeSceneCache::find(uint64_t key) const {
    const auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : &it->second;
}
uint64_t BakeSceneCache::bytes() const {
    uint64_t sum = 0;
    for (const auto& [key, e] : entries_) sum += (e.mesh ? e.mesh->bytes() : 0) + (e.picture ? e.picture->rgba.size() : 0);
    return sum;
}

void finishBakeScene(BakeScene& scene, BakeSceneCache& cache) {
    ++cache.scene_;
    std::vector<BakeScene::Pending*> fresh;
    for (BakeScene::Pending& p : scene.pending) {
        const auto [it, added] = cache.entries_.try_emplace(p.key);
        it->second.lastUsed = cache.scene_;
        if (added) fresh.push_back(&p);
    }
    std::vector<BakeSceneCache::Entry> made(fresh.size());
    std::atomic<size_t> next{0};
    const auto work = [&] {
        for (size_t i = next++; i < fresh.size(); i = next++) {
            BakeScene::Pending& p = *fresh[i];
            BakeSceneCache::Entry& e = made[i];
            std::shared_ptr<const MeshData> data = p.data;
            if (p.make) {
                BakeGeometry g;
                p.make(g);
                data = g.mesh;
                if (g.colorWidth && g.colorHeight && g.color.size() == size_t{g.colorWidth} * g.colorHeight * 4)
                    e.picture = std::make_shared<const RayTexture>(RayTexture{g.colorWidth, g.colorHeight, std::move(g.color)});
            }
            if (!data || data->indices.empty()) continue;
            e.mesh = prepareMesh(rayMesh(*data, p.detail), cache.trees_);
            e.partColor = partColors(*data);
        }
    };
    // This thread, and workers with nothing else to do: a frame that waits for its own jobs must not get one of these.
    std::vector<JobSystem::Handle> helpers;
    if (kThreads)
        for (size_t i = 0; i < std::min<size_t>(fresh.size() / 2, JobSystem::instance().workers() / 2); ++i)
            helpers.push_back(JobSystem::instance().run(work, JobSystem::Priority::Background));
    work();
    for (const JobSystem::Handle& h : helpers) JobSystem::instance().wait(h);
    for (size_t i = 0; i < fresh.size(); ++i) {
        made[i].lastUsed = cache.scene_;
        cache.entries_[fresh[i]->key] = std::move(made[i]);
    }
    std::vector<uint64_t> keyOf(scene.desc.meshes.size(), 0);
    for (const BakeScene::Pending& p : scene.pending) {
        const BakeSceneCache::Entry& e = cache.entries_.at(p.key);
        scene.desc.meshes[p.mesh].prepared = e.mesh;
        keyOf[p.mesh] = p.key;
        if (p.texture == kNoTexture) continue;
        RayMaterial& m = scene.desc.materials[p.material];
        if (e.picture) m.alpha = RayMaterial::Alpha::Clip;
        else m.baseTexture = kNoTexture;
        scene.desc.textures[p.texture] = e.picture ? *e.picture : RayTexture{1, 1, {255, 255, 255, 255}};
    }
    for (const BakeScene::PendingColor& c : scene.colors) {
        const std::vector<Vec3>& parts = cache.entries_.at(keyOf[c.mesh]).partColor;
        RayMaterial& m = scene.desc.materials[c.material];
        if (c.part < parts.size()) m.baseColor = mul(m.baseColor, parts[c.part]);
    }
    scene.pending.clear();
    scene.colors.clear();
    // (the scene before is still needed to see what changed)
    std::erase_if(cache.entries_, [&](const auto& e) { return e.second.lastUsed + 1 < cache.scene_; });
}

LightBakingRole geometryRole(const World& world, const BakeGeometry& geometry) { return roleOf(world, geometry.entity, !geometry.needsStatic); }

void collectBakeLights(const World& world, const BakeSceneSettings& settings, BakeScene& out) { Collector(world, settings, out).lights(); }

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

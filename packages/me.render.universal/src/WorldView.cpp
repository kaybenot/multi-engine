#include "me/render/WorldView.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

#include "me/core/Log.h"

#include "me/render/RendererExtension.h"

#include "me/netcode/NetComponents.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/rendering/Foliage.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"

namespace me::render {

namespace {

// .foliage files: read once, again when they change on disk (checked about once a second).
const std::vector<FoliageInstance>* foliageInstances(uint64_t id) {
    struct Cached {
        std::filesystem::file_time_type stamp{};
        std::chrono::steady_clock::time_point checked{};
        std::vector<FoliageInstance> instances;
    };
    static std::unordered_map<uint64_t, Cached> cache;
    AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(id) : nullptr;
    if (!info) return nullptr;
    Cached& c = cache[id];
    const auto now = std::chrono::steady_clock::now();
    // (a built game reads the file once: me/assets/AssetManager.h)
    const bool first = c.checked == std::chrono::steady_clock::time_point{};
    if ((first || AssetManager::instance().hotReload()) && now - c.checked > std::chrono::seconds(1)) {
        c.checked = now;
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(info->path, ec);
        if (!ec && stamp != c.stamp) {
            c.stamp = stamp;
            if (!readFoliage(info->path, c.instances)) c.instances.clear();
        }
    }
    return &c.instances;
}

// The instances of a Foliage entity near the camera, as instances of its mesh (one draw per part).
void appendFoliageItems(SceneRenderer& renderer, const Transform& t, const Foliage& f, const Vec3* camera, std::vector<DrawItem>& out) {
    const std::vector<FoliageInstance>* instances = f.instances ? foliageInstances(f.instances) : nullptr;
    if (!instances || instances->empty()) return;
    Model model;  // what each instance shows
    model.mesh = f.mesh;
    model.material = f.material;
    model.flags = f.castShadows ? 0u : static_cast<uint32_t>(kModelNoShadowCasting);
    const float max2 = f.maxDistance > 0.0f ? f.maxDistance * f.maxDistance : 0.0f;
    for (const FoliageInstance& i : *instances) {
        Transform it = t;
        it.position = t.position + i.position;
        if (camera && max2 > 0.0f && distanceSq(it.position, *camera) > max2) continue;
        it.rotation = t.rotation * quatFromYawPitchRoll(i.yaw);
        it.scale = t.scale * i.scale;
        appendModelItems(renderer, makeDrawItem(renderer, it, &model), &model, out);
    }
}

void unpackLinear(uint32_t rgba8, float out[3]) {
    for (int i = 0; i < 3; ++i) out[i] = srgbToLinear(static_cast<float>((rgba8 >> (i * 8)) & 255) / 255.0f);
}

}  // namespace

void reportModelProblems(const World& world, EntityId e, const Model& model, const DrawItem& item, SceneRenderer& renderer) {
    std::string why;
    if (renderer.isErrorMesh(item.mesh)) {
        why = "its mesh " + AssetDatabase::idToString(model.mesh) + " is drawn as the error mesh: " + renderer.meshError(model.mesh);
    } else if (item.material == renderer.errorMaterial()) {
        why = model.material == 0 ? std::string("it has no material (drawn with the error material)")
                                  : "its material " + AssetDatabase::idToString(model.material) + " is drawn with the error material: " +
                                        renderer.materialError(model.material);
    } else if (model.material == static_cast<uint64_t>(BuiltinMaterial::DefaultLit) && item.mesh != SceneRenderer::kMeshLoading) {
        for (const SubMesh& part : renderer.submeshes(item.mesh))  // the materials the importer made
            if (part.material && renderer.materialFor(part.material) == renderer.errorMaterial()) {
                why = "the imported material " + AssetDatabase::idToString(part.material) + " of its mesh is drawn with the error material: " +
                      renderer.materialError(part.material);
                break;
            }
    }
    if (why.empty()) return;
    static std::unordered_set<std::string> reported;
    const auto* name = world.get<Name>(e);
    const std::string label = name && name->text[0] ? std::string(name->text) : "entity #" + std::to_string(e);
    if (reported.insert(label + "|" + why).second) logWarn("{}: {}", label, why);
}

bool isCameraOnly(const World& world, EntityId e, ComponentId modelId) {
    if (modelId != kInvalidComponent && world.has(modelId, e)) return false;
    const ComponentId cameraId = world.registry().idOf(kCameraName);
    return cameraId != kInvalidComponent && world.has(cameraId, e);
}

bool isLightOnly(const World& world, EntityId e, ComponentId modelId) {
    const ComponentRegistry& reg = world.registry();
    if (modelId != kInvalidComponent && world.has(modelId, e)) return false;
    for (const char* name : {kDirectionalLightName, kAmbientLightName, kPointLightName, kSpotLightName, kAreaLightName}) {
        const ComponentId id = reg.idOf(name);
        if (id != kInvalidComponent && world.has(id, e)) return true;
    }
    return false;
}

void collectDrawItems(const World& world, SceneRenderer& renderer, const ClientHost* client, std::vector<DrawItem>& out) {
    const ComponentRegistry& reg = world.registry();
    const ComponentId transformId = reg.idOf(kTransformName);
    const ComponentId modelId = reg.idOf(kModelName);
    const ComponentId serverOnlyId = reg.idOf(kServerOnlyName);
    const ComponentId foliageId = reg.idOf(kFoliageName);
    if (transformId == kInvalidComponent) return;
    // Foliage farther than its maxDistance from the active camera is not drawn.
    Vec3 cameraPosition;
    const Vec3* camera = nullptr;
    if (foliageId != kInvalidComponent && !world.entitiesWith(foliageId).empty())
        if (const EntityId cam = findActiveCamera(world); cam != kInvalidEntity) {
            Transform ct = *static_cast<const Transform*>(world.get(transformId, cam));
            if (client) client->sampleTransform(cam, ct);
            cameraPosition = ct.position;
            camera = &cameraPosition;
        }
    for (EntityId e : world.entitiesWith(transformId)) {
        if (serverOnlyId != kInvalidComponent && world.has(serverOnlyId, e)) continue;  // never on clients (the editor's Game view of a scene)
        if (const auto* foliage = foliageId != kInvalidComponent ? static_cast<const Foliage*>(world.get(foliageId, e)) : nullptr) {
            Transform t = *static_cast<const Transform*>(world.get(transformId, e));
            if (client) client->sampleTransform(e, t);
            appendFoliageItems(renderer, t, *foliage, camera, out);
            continue;
        }
        // Only models are drawn. Everything else with a Transform (sounds, effects, lights, cameras, colliders, spawners,
        // game data) has nothing to show in the game; the editor's Scene view marks those itself.
        const Model* model = modelId != kInvalidComponent ? static_cast<const Model*>(world.get(modelId, e)) : nullptr;
        if (!model || model->mesh == 0) continue;  // no mesh: nothing to draw
        Transform t = *static_cast<const Transform*>(world.get(transformId, e));
        if (client) client->sampleTransform(e, t);
        DrawItem item = makeDrawItem(renderer, t, model);
        item.entity = e;  // motion vectors: its transform last frame
        reportModelProblems(world, e, *model, item, renderer);
        applySkinPose(world, e, item);
        appendModelItems(renderer, item, model, out);
    }
}

void collectLighting(const World& world, SceneLighting& out, const ClientHost* client) {
    const ComponentRegistry& reg = world.registry();
    const ComponentId transformId = reg.idOf(kTransformName);
    const ComponentId sunId = reg.idOf(kDirectionalLightName);
    const ComponentId ambientId = reg.idOf(kAmbientLightName);
    out.lights.clear();
    // The light's transform: position + axes (it shines along its forward axis, -Z).
    struct Frame {
        Vec3 position, forward{0, 0, -1}, right{1, 0, 0}, up{0, 1, 0};
        Vec3 scale{1, 1, 1};
    };
    auto frameOf = [&](EntityId e) {
        Frame f;
        const auto* stored = transformId != kInvalidComponent ? static_cast<const Transform*>(world.get(transformId, e)) : nullptr;
        if (!stored) return f;
        Transform t = *stored;
        if (client) client->sampleTransform(e, t);
        float r[3][3];
        rotationMatrix(t.rotation, r);
        f.position = t.position;
        f.right = normalize(Vec3{r[0][0], r[1][0], r[2][0]});
        f.up = normalize(Vec3{r[0][1], r[1][1], r[2][1]});
        f.forward = normalize(Vec3{-r[0][2], -r[1][2], -r[2][2]});
        f.scale = t.scale;
        return f;
    };
    if (sunId != kInvalidComponent) {
        bool first = true;
        for (EntityId e : world.entitiesWith(sunId)) {
            const auto* sun = static_cast<const DirectionalLight*>(world.get(sunId, e));
            const Frame f = frameOf(e);
            if (first) {  // the main light
                unpackLinear(sun->color, out.sunColor);
                out.sunIntensity = sun->intensity;
                out.sunDirection = f.forward * -1.0f;  // shaders want the direction towards the light
                out.sunCastShadows = sun->castShadows != 0;
                out.sunShadowStrength = sun->shadowStrength;
                first = false;
                continue;
            }
            SceneLight l;
            l.id = e;
            l.type = LightType::Directional;
            l.direction = f.forward;
            unpackLinear(sun->color, l.color);
            l.intensity = sun->intensity;
            out.lights.push_back(l);
        }
    }
    if (ambientId != kInvalidComponent && !world.entitiesWith(ambientId).empty()) {
        const auto* a = static_cast<const AmbientLight*>(world.get(ambientId, world.entitiesWith(ambientId).front()));
        unpackLinear(a->skyColor, out.ambientSky);
        unpackLinear(a->equatorColor, out.ambientEquator);
        unpackLinear(a->groundColor, out.ambientGround);
        out.ambientIntensity = a->intensity;
    }
    if (const ComponentId id = reg.idOf(kPointLightName); id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const auto* p = static_cast<const PointLight*>(world.get(id, e));
            SceneLight l;
            l.id = e;
            l.type = LightType::Point;
            l.position = frameOf(e).position;
            unpackLinear(p->color, l.color);
            l.intensity = p->intensity;
            l.range = p->range;
            l.castShadows = p->castShadows != 0;
            l.shadowStrength = p->shadowStrength;
            out.lights.push_back(l);
        }
    if (const ComponentId id = reg.idOf(kSpotLightName); id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const auto* p = static_cast<const SpotLight*>(world.get(id, e));
            const Frame f = frameOf(e);
            SceneLight l;
            l.id = e;
            l.type = LightType::Spot;
            l.position = f.position;
            l.direction = f.forward;
            unpackLinear(p->color, l.color);
            l.intensity = p->intensity;
            l.range = p->range;
            l.innerAngle = p->innerAngle;
            l.outerAngle = p->outerAngle;
            l.castShadows = p->castShadows != 0;
            l.shadowStrength = p->shadowStrength;
            out.lights.push_back(l);
        }
    if (const ComponentId id = reg.idOf(kAreaLightName); id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const auto* p = static_cast<const AreaLight*>(world.get(id, e));
            const Frame f = frameOf(e);
            SceneLight l;
            l.id = e;
            l.type = p->shape == static_cast<uint32_t>(AreaShape::Disc) ? LightType::Disc : LightType::Rect;
            l.position = f.position;
            l.direction = f.forward;
            l.right = f.right;
            l.up = f.up;
            unpackLinear(p->color, l.color);
            l.intensity = p->intensity;
            l.range = p->range;
            l.width = p->width;
            l.height = p->height;
            l.twoSided = p->twoSided != 0;
            l.castShadows = p->castShadows != 0;
            l.shadowStrength = p->shadowStrength;
            out.lights.push_back(l);
        }
    out.fogVolumes.clear();
    if (const ComponentId id = reg.idOf(kLocalFogVolumeName); id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const auto* v = static_cast<const LocalFogVolume*>(world.get(id, e));
            const Frame f = frameOf(e);
            SceneFogVolume fv;
            fv.position = f.position;
            fv.right = f.right;
            fv.up = f.up;
            fv.forward = f.forward;
            fv.size = {v->size.x * f.scale.x, v->size.y * f.scale.y, v->size.z * f.scale.z};
            unpackLinear(v->albedo, fv.albedo);
            fv.meanFreePath = v->meanFreePath;
            fv.blendDistance = v->blendDistance;
            fv.noiseIntensity = v->noiseIntensity;
            fv.noiseScale = v->noiseScale;
            fv.noiseScroll = v->noiseScroll;
            out.fogVolumes.push_back(fv);
        }
    // terrains, water surfaces, visual effects, ...: the packages' renderer extensions (each fills its
    // own data; visual effects go to out.effects)
    out.effects.clear();
    const RendererExtensionRegistry& extensions = RendererExtensionRegistry::instance();
    for (auto it = out.extensions.begin(); it != out.extensions.end();)
        it = extensions.find(it->first) ? std::next(it) : out.extensions.erase(it);  // its package is gone
    for (const ExtensionType& type : extensions.types())
        if (type.collect) type.collect(world, static_cast<const WorldHost*>(client), out, out.extensions[type.id]);
}

void collectEnvironment(const World& world, EntityId camera, Vec3 position, uint64_t defaultProfile, EnvironmentSettings& out,
                        const ClientHost* client) {
    out = EnvironmentSettings{};
    VolumeProfileCache& cache = VolumeProfileCache::instance();
    if (const VolumeProfile* p = cache.get(defaultProfile)) applyVolumeProfile(out, *p, 1.0f);
    const ComponentRegistry& reg = world.registry();
    const ComponentId volumeId = reg.idOf(kVolumeName);
    const ComponentId transformId = reg.idOf(kTransformName);
    if (volumeId == kInvalidComponent || transformId == kInvalidComponent) return;
    uint32_t layers = 0xFFFFFFFFu;
    if (const ComponentId cameraId = reg.idOf(kCameraName); cameraId != kInvalidComponent && camera != kInvalidEntity) {
        if (const auto* c = static_cast<const Camera*>(world.get(cameraId, camera))) {
            layers = c->volumeLayers;
            const EntityId trigger = c->volumeTrigger;
            if (trigger != kInvalidEntity && trigger != camera)
                if (const auto* stored = static_cast<const Transform*>(world.get(transformId, trigger))) {
                    Transform t = *stored;
                    if (client) client->sampleTransform(trigger, t);
                    position = t.position;
                }
        }
    }
    struct Hit {
        float priority;
        EntityId entity;
        float weight;
        const VolumeProfile* profile;
    };
    std::vector<Hit> hits;
    for (EntityId e : world.entitiesWith(volumeId)) {
        const auto* v = static_cast<const Volume*>(world.get(volumeId, e));
        if (!v || (v->layers & layers) == 0 || v->profile == 0) continue;
        Transform t{};
        if (const auto* stored = static_cast<const Transform*>(world.get(transformId, e))) {
            t = *stored;
            if (client) client->sampleTransform(e, t);
        }
        const float w = volumeWeight(*v, t, position);
        if (w <= 0.0f) continue;
        const VolumeProfile* profile = cache.get(v->profile);
        if (!profile) continue;
        hits.push_back({v->priority, e, w, profile});
    }
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.priority != b.priority ? a.priority < b.priority : a.entity < b.entity; });
    for (const Hit& h : hits) applyVolumeProfile(out, *h.profile, h.weight);
}

EntityId findActiveCamera(const World& world) {
    const ComponentRegistry& reg = world.registry();
    const ComponentId cameraId = reg.idOf(kCameraName);
    const ComponentId transformId = reg.idOf(kTransformName);
    if (cameraId == kInvalidComponent || transformId == kInvalidComponent) return kInvalidEntity;
    EntityId best = kInvalidEntity;
    int32_t bestPriority = 0;
    for (EntityId e : world.entitiesWith(cameraId)) {
        if (!world.has(transformId, e)) continue;
        const int32_t priority = static_cast<const Camera*>(world.get(cameraId, e))->priority;
        if (best == kInvalidEntity || priority > bestPriority || (priority == bestPriority && e < best)) {
            best = e;
            bestPriority = priority;
        }
    }
    return best;
}

SceneView cameraView(const Transform& t, const Camera& c, float aspect) {
    SceneView v;
    float r[3][3];
    rotationMatrix(t.rotation, r);
    // The inverse of the camera's placement (rotation transposed, no scale).
    Mat4 view = Mat4::identity();
    const float p[3] = {t.position.x, t.position.y, t.position.z};
    for (int col = 0; col < 3; ++col)
        for (int row = 0; row < 3; ++row) view.m[col][row] = r[col][row];
    for (int row = 0; row < 3; ++row) view.m[3][row] = -(r[0][row] * p[0] + r[1][row] * p[1] + r[2][row] * p[2]);
    v.view = view;
    const float zNear = std::max(c.nearClip, 0.001f);
    const float zFar = std::max(c.farClip, zNear + 0.01f);
    aspect = aspect > 0 ? aspect : 1.0f;
    if (c.projection == static_cast<uint32_t>(CameraProjection::Orthographic)) {
        const float h = std::max(c.orthographicSize, 0.001f);
        v.projection = orthographic(-h * aspect, h * aspect, -h, h, zNear, zFar);
        v.orthographic = true;
    } else {
        v.projection = perspective(std::clamp(c.fieldOfView, 1.0f, 179.0f) * 3.14159265f / 180.0f, aspect, zNear, zFar);
    }
    v.cameraPosition = t.position;
    v.fovY = std::clamp(c.fieldOfView, 1.0f, 179.0f) * 3.14159265f / 180.0f;
    v.nearPlane = zNear;
    v.farPlane = zFar;
    v.drawGrid = false;
    for (int i = 0; i < 4; ++i) v.clearColor[i] = static_cast<float>((c.clearColor >> (i * 8)) & 255) / 255.0f;
    v.clearColor[3] = 1.0f;
    return v;
}

bool cameraView(const World& world, EntityId camera, float aspect, SceneView& out, const ClientHost* client) {
    const ComponentRegistry& reg = world.registry();
    const ComponentId cameraId = reg.idOf(kCameraName);
    const ComponentId transformId = reg.idOf(kTransformName);
    if (cameraId == kInvalidComponent || transformId == kInvalidComponent) return false;
    const auto* c = static_cast<const Camera*>(world.get(cameraId, camera));
    const auto* stored = static_cast<const Transform*>(world.get(transformId, camera));
    if (!c || !stored) return false;
    Transform t = *stored;
    if (client) client->sampleTransform(camera, t);
    out = cameraView(t, *c, aspect);
    return true;
}

bool ViewCuts::update(const ClientHost* client, bool hasCamera) {
    const uint32_t epoch = client ? client->epoch() : 0;
    const bool ready = !client || client->mapReady();
    if (client != client_ || epoch != epoch_ || ready != ready_ || hasCamera != camera_) frames_ = 12;  // ~0.2 s at 60 FPS
    client_ = client;
    epoch_ = epoch;
    ready_ = ready;
    camera_ = hasCamera;
    const bool cut = frames_ > 0;
    if (hasCamera && ready && frames_ > 0) --frames_;
    return cut;
}

}  // namespace me::render


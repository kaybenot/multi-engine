#include "me/render/WorldView.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

#include "me/core/Log.h"

#include "me/render/RendererExtension.h"

#include "me/netcode/NetComponents.h"
#include "me/assets/AssetDatabase.h"
#include "me/rendering/Foliage.h"
#include "me/rendering/PlacedDecals.h"
#include "me/rendering/RenderingAssets.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"

namespace me::render {

namespace {

// The components the view of a world reads, resolved once per registry (me/world/ComponentRegistry.h).
struct ViewComponents {
    ViewComponents() = default;
    explicit ViewComponents(const ComponentRegistry& r)
        : transform(r, kTransformName), model(r, kModelName), serverOnly(r, kServerOnlyName), foliage(r, kFoliageName), camera(r, kCameraName),
          sun(r, kDirectionalLightName), ambient(r, kAmbientLightName), point(r, kPointLightName), spot(r, kSpotLightName), area(r, kAreaLightName),
          localFog(r, kLocalFogVolumeName), reflectionProbe(r, kReflectionProbeName), decal(r, kDecalName), volume(r, kVolumeName), materialValues(r, kMaterialValuesName), isStatic(r, kStaticName), blendShapes(r, kBlendShapesName), lightBaking(r, kLightBakingName), lensFlare(r, kLensFlareName) {}
    ComponentHandle<Transform> transform;
    ComponentHandle<Model> model;
    ComponentHandle<ServerOnly> serverOnly;
    ComponentHandle<Foliage> foliage;
    ComponentHandle<Camera> camera;
    ComponentHandle<DirectionalLight> sun;
    ComponentHandle<AmbientLight> ambient;
    ComponentHandle<PointLight> point;
    ComponentHandle<SpotLight> spot;
    ComponentHandle<AreaLight> area;
    ComponentHandle<LocalFogVolume> localFog;
    ComponentHandle<ReflectionProbe> reflectionProbe;
    ComponentHandle<Decal> decal;
    ComponentHandle<Volume> volume;
    ComponentHandle<MaterialValues> materialValues;
    ComponentHandle<Static> isStatic;
    ComponentHandle<BlendShapes> blendShapes;
    ComponentHandle<LightBaking> lightBaking;
    ComponentHandle<LensFlare> lensFlare;
};
const ViewComponents& viewComponents(const World& world) { return resolvedComponents<ViewComponents>(world.registry()); }

// The instances of a Foliage entity near the camera, as instances of its mesh (one draw per part).
void appendFoliageItems(SceneRenderer& renderer, const Transform& t, const Foliage& f, const Vec3* camera, std::vector<DrawItem>& out) {
    // (read at first use; a changed file comes back through the AssetManager)
    const std::shared_ptr<const FoliageAsset> asset = foliageAsset(f.instances);
    if (!asset || asset->instances.empty()) return;
    Model model;  // what each instance shows
    model.mesh = f.mesh;
    model.material = f.material;
    model.flags = f.castShadows ? 0u : static_cast<uint32_t>(kModelNoShadowCasting);
    const float max2 = f.maxDistance > 0.0f ? f.maxDistance * f.maxDistance : 0.0f;
    for (const FoliageInstance& i : asset->instances) {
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
    const ComponentHandle<Camera> camera = viewComponents(world).camera;
    return camera && world.has(camera, e);
}

bool isLightOnly(const World& world, EntityId e, ComponentId modelId) {
    const ViewComponents& c = viewComponents(world);
    if (modelId != kInvalidComponent && world.has(modelId, e)) return false;
    for (const ComponentId id : {c.sun.id, c.ambient.id, c.point.id, c.spot.id, c.area.id})
        if (id != kInvalidComponent && world.has(id, e)) return true;
    return false;
}

void applyBlendShapes(SceneRenderer& renderer, const World& world, EntityId e, DrawItem& item) {
    const SceneRenderer::MeshShapes* shapes = renderer.meshShapes(item.mesh);
    if (!shapes) return;
    const ComponentHandle<BlendShapes> own = viewComponents(world).blendShapes;
    static thread_local std::vector<ActiveBlendShape> active;
    BlendShapeWeights::instance().active(&world, e, *shapes->set, own ? static_cast<const BlendShapes*>(world.get(own.id, e)) : nullptr, active);
    if (!active.empty()) renderer.setBlendShapes(item, active);
}

void collectDrawItems(const World& world, SceneRenderer& renderer, const ClientHost* client, std::vector<DrawItem>& out) {
    const ViewComponents& c = viewComponents(world);
    const ComponentId transformId = c.transform.id, modelId = c.model.id, serverOnlyId = c.serverOnly.id, foliageId = c.foliage.id;
    if (transformId == kInvalidComponent) return;
    BlendShapeWeights::instance().prune(world);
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
        if (!model) continue;
        DeformedModel deformed;
        model = deformedModel(world, e, model, deformed);
        if (model->mesh == 0) continue;  // no mesh: nothing to draw
        Transform t = *static_cast<const Transform*>(world.get(transformId, e));
        if (client) client->sampleTransform(e, t);
        DrawItem item = makeDrawItem(renderer, t, model);
        item.entity = e;  // motion vectors: its transform last frame
        if (c.materialValues.id != kInvalidComponent) item.values = static_cast<const MaterialValues*>(world.get(c.materialValues.id, e));
        reportModelProblems(world, e, *model, item, renderer);
        applyDeformedOrPose(renderer, world, e, deformed, item);
        appendModelItems(renderer, item, model, out);
    }
}

LightBakingRole lightBakingOf(const World& world, EntityId e) {
    const ViewComponents& c = viewComponents(world);
    if (c.isStatic.id == kInvalidComponent || !world.has(c.isStatic.id, e)) return {};
    if (c.model.id == kInvalidComponent || !world.has(c.model.id, e)) return {};
    return lightBakingOf(true, c.lightBaking.id != kInvalidComponent ? static_cast<const LightBaking*>(world.get(c.lightBaking.id, e)) : nullptr);
}

ItemView itemView(const SceneView& view) {
    ItemView v;
    v.position = view.cameraPosition;
    v.farPlane = view.farPlane;
    if (!view.orthographic) v.lodScale = 0.57735f / std::max(std::tan(view.fovY * 0.5f), 1e-3f);
    return v;
}

SkinPoseView skinPoseView(const SceneView& view, EntityId camera) {
    SkinPoseView v;
    v.camera = camera;
    v.position = view.cameraPosition;
    float r[3][3];
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col) r[row][col] = view.view.m[row][col];  // (the view matrix holds the inverse, stored by columns)
    v.rotation = quatFromMatrix(r);
    v.fovY = view.fovY;
    const float x = std::fabs(view.projection.m[0][0]), y = std::fabs(view.projection.m[1][1]);
    v.aspect = x > 0.0f ? y / x : 1.0f;
    if (view.orthographic && y > 0.0f) v.orthographicSize = 1.0f / y;
    return v;
}

void collectExtensionItems(const World& world, SceneRenderer& renderer, const std::vector<ItemView>& views, std::vector<DrawItem>& out) {
    if (views.empty()) return;
    for (const ExtensionType& type : RendererExtensionRegistry::instance().types())
        if (type.items) type.items(world, renderer, views, out);
}

void lightDrawItems(const World& world, SceneRenderer& renderer, const std::vector<ItemView>& views, std::vector<DrawItem>& items) {
    if (items.empty()) return;
    for (const ExtensionType& type : RendererExtensionRegistry::instance().types())
        if (type.light) type.light(world, renderer, views, items);
}

void collectLighting(const World& world, SceneLighting& out, const ClientHost* client) {
    const ViewComponents& c = viewComponents(world);
    const ComponentId transformId = c.transform.id, sunId = c.sun.id, ambientId = c.ambient.id;
    out.lights.clear();
    out.baked = false;
    out.sunMode = LightMode::Live;
    out.sunMaskChannel = -1;
    out.sunCookie = 0;
    out.sunFlare = {};
    out.sunFogIntensity = 1.0f;
    // The light's transform: position + axes (it shines along its forward axis, -Z).
    struct Frame {
        WorldPosition position;
        Vec3 forward{0, 0, -1}, right{1, 0, 0}, up{0, 1, 0};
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
    const ComponentId flareId = c.lensFlare.id;
    auto flareOf = [&](EntityId e, uint32_t shown) {
        LightFlare flare;
        if (!shown) flare = {true, 0.0f};
        if (!shown || flareId == kInvalidComponent) return flare;
        if (const auto* f = static_cast<const LensFlare*>(world.get(flareId, e))) flare = {true, std::max(f->intensity, 0.0f), std::max(f->size, 0.0f), f->look};
        return flare;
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
                out.sunMode = static_cast<LightMode>(sun->mode);
                out.sunCookie = sun->cookie;
                out.sunCookieSize = sun->cookieSize;
                out.sunPosition = f.position;
                out.sunRight = f.right;
                out.sunUp = f.up;
                out.sunFlare = flareOf(e, sun->lensFlare);
                out.sunFogIntensity = sun->fogIntensity;
                first = false;
                continue;
            }
            SceneLight l;
            l.id = e;
            l.flare = flareOf(e, sun->lensFlare);
            l.fogIntensity = sun->fogIntensity;
            l.type = LightType::Directional;
            l.direction = f.forward;
            unpackLinear(sun->color, l.color);
            l.intensity = sun->intensity;
            l.mode = static_cast<LightMode>(sun->mode);
            l.position = f.position;
            l.right = f.right;
            l.up = f.up;
            l.cookie = sun->cookie;
            l.cookieSize = sun->cookieSize;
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
    if (const ComponentId id = c.point.id; id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const auto* p = static_cast<const PointLight*>(world.get(id, e));
            SceneLight l;
            l.id = e;
            l.flare = flareOf(e, p->lensFlare);
            l.fogIntensity = p->fogIntensity;
            l.type = LightType::Point;
            const Frame f = frameOf(e);
            l.position = f.position;
            l.direction = f.forward;
            l.right = f.right;
            l.up = f.up;
            l.cookie = p->cookie;
            unpackLinear(p->color, l.color);
            l.intensity = p->intensity;
            l.range = p->range;
            l.castShadows = p->castShadows != 0;
            l.shadowStrength = p->shadowStrength;
            l.mode = static_cast<LightMode>(p->mode);
            out.lights.push_back(l);
        }
    if (const ComponentId id = c.spot.id; id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const auto* p = static_cast<const SpotLight*>(world.get(id, e));
            const Frame f = frameOf(e);
            SceneLight l;
            l.id = e;
            l.flare = flareOf(e, p->lensFlare);
            l.fogIntensity = p->fogIntensity;
            l.type = LightType::Spot;
            l.position = f.position;
            l.direction = f.forward;
            unpackLinear(p->color, l.color);
            l.intensity = p->intensity;
            l.range = p->range;
            l.innerAngle = p->innerAngle;
            l.outerAngle = p->outerAngle;
            l.right = f.right;
            l.up = f.up;
            l.cookie = p->cookie;
            l.castShadows = p->castShadows != 0;
            l.shadowStrength = p->shadowStrength;
            l.mode = static_cast<LightMode>(p->mode);
            out.lights.push_back(l);
        }
    if (const ComponentId id = c.area.id; id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const auto* p = static_cast<const AreaLight*>(world.get(id, e));
            const Frame f = frameOf(e);
            SceneLight l;
            l.id = e;
            l.flare = flareOf(e, p->lensFlare);
            l.fogIntensity = p->fogIntensity;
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
            l.mode = static_cast<LightMode>(p->mode);
            out.lights.push_back(l);
        }
    out.fogVolumes.clear();
    if (const ComponentId id = c.localFog.id; id != kInvalidComponent)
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
    out.reflectionProbes.clear();
    if (const ComponentId id = c.reflectionProbe.id; id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const auto* p = static_cast<const ReflectionProbe*>(world.get(id, e));
            const Frame f = frameOf(e);
            SceneReflectionProbe probe;
            probe.id = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&world)) * 0x9E3779B97F4A7C15ull) ^ e;
            probe.entity = e;
            probe.position = f.position;
            probe.right = f.right;
            probe.up = f.up;
            probe.forward = f.forward;
            probe.size = {std::abs(p->size.x * f.scale.x), std::abs(p->size.y * f.scale.y), std::abs(p->size.z * f.scale.z)};
            probe.captureOffset = {p->captureOffset.x * f.scale.x, p->captureOffset.y * f.scale.y, p->captureOffset.z * f.scale.z};
            probe.blendDistance = std::max(p->blendDistance, 0.0f);
            probe.boxProjection = p->boxProjection != 0;
            probe.intensity = std::max(p->intensity, 0.0f);
            probe.brightnessAdaptation = std::clamp(p->brightnessAdaptation, 0.0f, 1.0f);
            probe.priority = p->priority;
            probe.drawDistance = p->drawDistance;
            probe.mode = static_cast<ReflectionProbeMode>(std::min(p->mode, 2u));
            probe.refreshRequest = p->refreshRequest;
            probe.baked = p->baked;
            out.reflectionProbes.push_back(probe);
        }
    out.decals.clear();
    auto addDecal = [&](const Decal& d, WorldPosition position, const Vec3& right, const Vec3& up, const Vec3& scale) {
        SceneDecal s;
        s.position = position;
        s.right = right;
        s.up = up;
        s.size = {std::abs(d.size.x * scale.x), std::abs(d.size.y * scale.y), std::abs(d.size.z * scale.z)};
        s.material = d.material;
        unpackLinear(d.color, s.color);
        s.opacity = d.opacity * static_cast<float>(d.color >> 24) / 255.0f;
        s.emission = d.emission;
        s.affectsColor = d.affectsColor != 0;
        s.affectsNormal = d.affectsNormal != 0;
        s.affectsSmoothness = d.affectsSmoothness != 0;
        s.maxAngle = d.maxAngle;
        s.depthFade = d.depthFade;
        s.drawDistance = d.drawDistance;
        s.priority = d.priority;
        s.layers = d.layers;
        out.decals.push_back(s);
    };
    if (const ComponentId id = c.decal.id; id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const Frame f = frameOf(e);
            addDecal(*static_cast<const Decal*>(world.get(id, e)), f.position, f.right, f.up, f.scale);
        }
    static thread_local std::vector<PlacedDecal> placed;
    PlacedDecals::instance().collect(&world, placed);
    for (const PlacedDecal& p : placed) {
        WorldPosition position = p.position;
        Quat rotation = p.rotation;
        if (p.attachedTo != kInvalidEntity) {
            const auto* stored = transformId != kInvalidComponent ? static_cast<const Transform*>(world.get(transformId, p.attachedTo)) : nullptr;
            if (!stored) continue;
            Transform t = *stored;
            if (client) client->sampleTransform(p.attachedTo, t);
            position = t.position + rotate(t.rotation, Vec3(p.position));
            rotation = t.rotation * p.rotation;
        }
        addDecal(p.decal, position, rotate(rotation, Vec3{1, 0, 0}), rotate(rotation, Vec3{0, 1, 0}), Vec3{1, 1, 1});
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
    const ViewComponents& c = viewComponents(world);
    const ComponentId volumeId = c.volume.id, transformId = c.transform.id;
    if (volumeId == kInvalidComponent || transformId == kInvalidComponent) return;
    uint32_t layers = 0xFFFFFFFFu;
    if (const ComponentId cameraId = c.camera.id; cameraId != kInvalidComponent && camera != kInvalidEntity) {
        if (const auto* cam = static_cast<const Camera*>(world.get(cameraId, camera))) {
            layers = cam->volumeLayers;
            const EntityId trigger = cam->volumeTrigger;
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
    const ComponentId cameraId = viewComponents(world).camera.id;
    const ComponentId transformId = viewComponents(world).transform.id;
    if (cameraId == kInvalidComponent || transformId == kInvalidComponent) return kInvalidEntity;
    EntityId best = kInvalidEntity;
    int32_t bestPriority = 0;
    for (EntityId e : world.entitiesWith(cameraId)) {
        if (!world.has(transformId, e)) continue;
        const auto* camera = static_cast<const Camera*>(world.get(cameraId, e));
        if (camera->targetTexture != 0) continue;  // draws into a texture, not on the screen
        const int32_t priority = camera->priority;
        if (best == kInvalidEntity || priority > bestPriority || (priority == bestPriority && e < best)) {
            best = e;
            bestPriority = priority;
        }
    }
    return best;
}

void planCameras(const World& world, CameraPlan& out) {
    out.textures.clear();
    out.overlays.clear();
    out.screen = kInvalidEntity;
    const ComponentId cameraId = viewComponents(world).camera.id;
    const ComponentId transformId = viewComponents(world).transform.id;
    if (cameraId == kInvalidComponent || transformId == kInvalidComponent) return;
    auto priority = [&](EntityId e) { return static_cast<const Camera*>(world.get(cameraId, e))->priority; };
    // lower priority first; ties: the newer entity first, so that the oldest one is drawn last (wins) as with the
    // screen's camera
    auto drawnBefore = [&](EntityId a, EntityId b) { return priority(a) != priority(b) ? priority(a) < priority(b) : a > b; };
    int32_t screenPriority = 0;
    for (EntityId e : world.entitiesWith(cameraId)) {
        if (!world.has(transformId, e)) continue;
        const auto* camera = static_cast<const Camera*>(world.get(cameraId, e));
        if (camera->targetTexture != 0) {
            out.textures.push_back(e);
        } else if (cameraFillsScreen(*camera)) {
            if (out.screen == kInvalidEntity || camera->priority > screenPriority || (camera->priority == screenPriority && e < out.screen)) {
                out.screen = e;
                screenPriority = camera->priority;
            }
        } else if (const CameraViewport v = cameraViewport(*camera); v.width > 0.0f && v.height > 0.0f) {
            out.overlays.push_back(e);
        }
    }
    std::sort(out.textures.begin(), out.textures.end(), drawnBefore);
    std::sort(out.overlays.begin(), out.overlays.end(), drawnBefore);
}

PixelRect viewportPixels(const CameraViewport& v, uint32_t width, uint32_t height) {
    if (v.width <= 0.0f || v.height <= 0.0f || width == 0 || height == 0) return {};
    // the edges are rounded (not the sizes): viewports that touch on the screen touch in pixels too
    auto edge = [](float f, uint32_t size) { return static_cast<uint32_t>(std::clamp(std::lround(f * static_cast<float>(size)), 0L, static_cast<long>(size))); };
    PixelRect r;
    r.x = std::min(edge(v.x, width), width - 1);
    r.y = std::min(edge(v.y, height), height - 1);
    r.width = std::max(edge(v.x + v.width, width), r.x + 1) - r.x;
    r.height = std::max(edge(v.y + v.height, height), r.y + 1) - r.y;
    return r;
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
    const ComponentId cameraId = viewComponents(world).camera.id;
    const ComponentId transformId = viewComponents(world).transform.id;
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


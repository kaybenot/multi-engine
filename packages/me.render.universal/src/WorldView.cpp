#include "me/render/WorldView.h"

#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"

namespace me::render {

namespace {

void unpackLinear(uint32_t rgba8, float out[3]) {
    for (int i = 0; i < 3; ++i) out[i] = srgbToLinear(static_cast<float>((rgba8 >> (i * 8)) & 255) / 255.0f);
}

}  // namespace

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
    const ComponentId colliderId = reg.idOf(kColliderName);
    if (transformId == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(transformId)) {
        const Model* model = modelId != kInvalidComponent ? static_cast<const Model*>(world.get(modelId, e)) : nullptr;
        if (!model && colliderId != kInvalidComponent && world.has(colliderId, e)) continue;  // collision only: invisible
        if (!model && isLightOnly(world, e, modelId)) continue;                              // lights are not drawn
        Transform t = *static_cast<const Transform*>(world.get(transformId, e));
        if (client) client->sampleTransform(e, t);
        DrawItem item = makeDrawItem(renderer, t, model);
        if (model) applySkinPose(world, e, item);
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
        rotationMatrix(t.yaw, t.pitch, t.roll, r);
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
}

EntityId findOwnEntity(const World& world, const ClientHost& client) {
    if (client.id() == kNoClient) return kInvalidEntity;
    const ComponentId transformId = world.registry().idOf(kTransformName);
    if (transformId == kInvalidComponent) return kInvalidEntity;
    for (EntityId e : world.entitiesWith(transformId))
        if (world.owner(e) == client.id()) return e;
    return kInvalidEntity;
}

}  // namespace me::render

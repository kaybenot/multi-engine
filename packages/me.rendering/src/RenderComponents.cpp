#include "me/rendering/RenderComponents.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"
#include "me/rendering/Foliage.h"
#include "me/core/Math.h"
#include "me/world/Builtins.h"

namespace me {

namespace {

// Scene version 2: physical light units. Version 1 intensities were relative to the sun
// (1 = the sun, point lights: the sun one meter away); the renderer now takes lux and lumens.
// 1 old sun = 100000 lux; a point light of old intensity I is as bright as one of
// I x 100000 candela = I x 4 pi x 100000 lumens; an area light shines into a half space.
void upgradeLightsToPhysicalUnits(nlohmann::json& components) {
    constexpr double kSunLux = 100000.0;
    constexpr double kPi = std::numbers::pi;
    auto scale = [&](const char* component, double oldDefault, double factor) {
        auto it = components.find(component);
        if (it == components.end() || !it->is_object()) return;
        nlohmann::json& fields = *it;
        double value = oldDefault;
        if (auto f = fields.find("intensity"); f != fields.end() && f->is_number()) value = f->get<double>();
        fields["intensity"] = value * factor;
    };
    scale(kDirectionalLightName, 1.0, kSunLux);
    scale(kAmbientLightName, 1.0, kSunLux);
    scale(kPointLightName, 1.0, 4.0 * kPi * kSunLux);
    scale(kSpotLightName, 2.0, 4.0 * kPi * kSunLux);
    if (auto it = components.find(kAreaLightName); it != components.end() && it->is_object()) {
        const bool twoSided = it->value("twoSided", 0u) != 0;
        scale(kAreaLightName, 1.0, (twoSided ? 2.0 : 1.0) * kPi * kSunLux);
    }
}

}  // namespace

// Version 4: 0 stopped meaning "the placeholder cube" (mesh) and "the mesh's own materials, else the default
// lit one" (material). Files from before keep their look: those zeros (written or missing) become the built-ins
// that draw the same (Cube, Default Lit).
static void upgradeModelDefaults(nlohmann::json& components) {
    auto fix = [](nlohmann::json& fields, const char* key, uint64_t builtin) {
        auto it = fields.find(key);
        const bool zero = it == fields.end() || it->is_null() || (it->is_string() && AssetDatabase::idFromString(it->get<std::string>()) == 0) ||
                          (it->is_number() && it->get<double>() == 0.0);
        if (zero) fields[key] = AssetDatabase::idToString(builtin);
    };
    for (const char* name : {kModelName, kFoliageName}) {
        auto it = components.find(name);
        if (it == components.end() || !it->is_object()) continue;
        if (std::string_view(name) == kModelName) fix(*it, "mesh", static_cast<uint64_t>(BuiltinMesh::Cube));
        else if (auto m = it->find("mesh"); m != it->end() && m->is_string() && AssetDatabase::idFromString(m->get<std::string>()) == 0)
            *m = AssetDatabase::idToString(static_cast<uint64_t>(BuiltinMesh::Cube));  // foliage without a mesh drew cubes
        fix(*it, "material", static_cast<uint64_t>(BuiltinMaterial::DefaultLit));
    }
}

void registerRenderComponents(ComponentRegistry& registry) {
    scene::registerSceneUpgrader(2, "me.rendering.lights", upgradeLightsToPhysicalUnits);
    scene::registerSceneUpgrader(4, "me.rendering.model-defaults", upgradeModelDefaults);
    registry.add<Model>(kModelName, {
                                        ME_FIELD_ASSET(Model, mesh, Reliable, ME_ASSET_TYPE(Model)),
                                        ME_FIELD(Model, tint, UInt, Reliable),
                                        ME_FIELD(Model, flags, UInt, Reliable),
                                        ME_FIELD_ASSET(Model, material, Reliable, ME_ASSET_TYPE(Material) | ME_ASSET_TYPE(ShaderGraph)),
                                        ME_FIELD(Model, layers, UInt, Reliable),
                                    });
    registry.add<MaterialValues>(kMaterialValuesName, {
                                                          ME_FIELD(MaterialValues, property0, String, Reliable),
                                                          ME_FIELD(MaterialValues, value0, Raw, Reliable),
                                                          ME_FIELD(MaterialValues, property1, String, Reliable),
                                                          ME_FIELD(MaterialValues, value1, Raw, Reliable),
                                                          ME_FIELD(MaterialValues, property2, String, Reliable),
                                                          ME_FIELD(MaterialValues, value2, Raw, Reliable),
                                                          ME_FIELD(MaterialValues, property3, String, Reliable),
                                                          ME_FIELD(MaterialValues, value3, Raw, Reliable),
                                                          ME_FIELD_ASSET(MaterialValues, texture0, Reliable, ME_ASSET_TYPE(Texture) | ME_ASSET_TYPE(RenderTexture)),
                                                          ME_FIELD_ASSET(MaterialValues, texture1, Reliable, ME_ASSET_TYPE(Texture) | ME_ASSET_TYPE(RenderTexture)),
                                                          ME_FIELD_ASSET(MaterialValues, texture2, Reliable, ME_ASSET_TYPE(Texture) | ME_ASSET_TYPE(RenderTexture)),
                                                          ME_FIELD_ASSET(MaterialValues, texture3, Reliable, ME_ASSET_TYPE(Texture) | ME_ASSET_TYPE(RenderTexture)),
                                                      });
    // Many copies of one mesh without an entity each (Foliage.h): what clients draw.
    registry.add<Foliage>(kFoliageName, {
                                            ME_FIELD_ASSET(Foliage, instances, Reliable, ME_ASSET_TYPE(Foliage)),
                                            ME_FIELD_ASSET(Foliage, mesh, Reliable, ME_ASSET_TYPE(Model)),
                                            ME_FIELD_ASSET(Foliage, material, Reliable, ME_ASSET_TYPE(Material) | ME_ASSET_TYPE(ShaderGraph)),
                                            ME_FIELD(Foliage, maxDistance, Float, Reliable),
                                            ME_FIELD(Foliage, castShadows, UInt, Reliable),
                                        });
    registry.add<DirectionalLight>(kDirectionalLightName, {
                                                              ME_FIELD(DirectionalLight, color, UInt, Reliable),
                                                              ME_FIELD(DirectionalLight, intensity, Float, Reliable),
                                                              ME_FIELD(DirectionalLight, castShadows, UInt, Reliable),
                                                              ME_FIELD(DirectionalLight, shadowStrength, Float, Reliable),
                                                              ME_FIELD(DirectionalLight, mode, UInt, Reliable),
                                                              ME_FIELD(DirectionalLight, cookieSize, Float, Reliable),
                                                              ME_FIELD_ASSET(DirectionalLight, cookie, Reliable, ME_ASSET_TYPE(Texture)),
                                                              ME_FIELD(DirectionalLight, lensFlare, UInt, Reliable),
                                                              ME_FIELD(DirectionalLight, fogIntensity, Float, Reliable),
                                                          });
    registry.add<PointLight>(kPointLightName, {
                                                  ME_FIELD(PointLight, color, UInt, Reliable),
                                                  ME_FIELD(PointLight, intensity, Float, Reliable),
                                                  ME_FIELD(PointLight, range, Float, Reliable),
                                                  ME_FIELD(PointLight, castShadows, UInt, Reliable),
                                                  ME_FIELD(PointLight, shadowStrength, Float, Reliable),
                                                  ME_FIELD(PointLight, mode, UInt, Reliable),
                                                  ME_FIELD_ASSET(PointLight, cookie, Reliable, ME_ASSET_TYPE(Texture)),
                                                  ME_FIELD(PointLight, lensFlare, UInt, Reliable),
                                                  ME_FIELD(PointLight, fogIntensity, Float, Reliable),
                                              });
    registry.add<SpotLight>(kSpotLightName, {
                                                ME_FIELD(SpotLight, color, UInt, Reliable),
                                                ME_FIELD(SpotLight, intensity, Float, Reliable),
                                                ME_FIELD(SpotLight, range, Float, Reliable),
                                                ME_FIELD(SpotLight, innerAngle, Float, Reliable),
                                                ME_FIELD(SpotLight, outerAngle, Float, Reliable),
                                                ME_FIELD(SpotLight, castShadows, UInt, Reliable),
                                                ME_FIELD(SpotLight, shadowStrength, Float, Reliable),
                                                ME_FIELD(SpotLight, mode, UInt, Reliable),
                                                ME_FIELD_ASSET(SpotLight, cookie, Reliable, ME_ASSET_TYPE(Texture)),
                                                ME_FIELD(SpotLight, lensFlare, UInt, Reliable),
                                                ME_FIELD(SpotLight, fogIntensity, Float, Reliable),
                                            });
    registry.add<AreaLight>(kAreaLightName, {
                                                ME_FIELD(AreaLight, color, UInt, Reliable),
                                                ME_FIELD(AreaLight, intensity, Float, Reliable),
                                                ME_FIELD(AreaLight, range, Float, Reliable),
                                                ME_FIELD(AreaLight, width, Float, Reliable),
                                                ME_FIELD(AreaLight, height, Float, Reliable),
                                                ME_FIELD(AreaLight, shape, UInt, Reliable),
                                                ME_FIELD(AreaLight, twoSided, UInt, Reliable),
                                                ME_FIELD(AreaLight, castShadows, UInt, Reliable),
                                                ME_FIELD(AreaLight, shadowStrength, Float, Reliable),
                                                ME_FIELD(AreaLight, mode, UInt, Reliable),
                                                ME_FIELD(AreaLight, lensFlare, UInt, Reliable),
                                                ME_FIELD(AreaLight, fogIntensity, Float, Reliable),
                                            });
    registry.add<AmbientLight>(kAmbientLightName, {
                                                      ME_FIELD(AmbientLight, skyColor, UInt, Reliable),
                                                      ME_FIELD(AmbientLight, equatorColor, UInt, Reliable),
                                                      ME_FIELD(AmbientLight, groundColor, UInt, Reliable),
                                                      ME_FIELD(AmbientLight, intensity, Float, Reliable),
                                                  });
    // For the editor's bake: nothing is replicated.
    registry.add<LightBaking>(kLightBakingName, {
                                                    ME_FIELD(LightBaking, mode, UInt, None),
                                                    ME_FIELD(LightBaking, resolution, Float, None),
                                                });
    // Client-side only (ClientOnly entities, or created by client code): nothing is replicated.
    registry.add<Camera>(kCameraName, {
                                          ME_FIELD(Camera, projection, UInt, None),
                                          ME_FIELD(Camera, fieldOfView, Float, None),
                                          ME_FIELD(Camera, orthographicSize, Float, None),
                                          ME_FIELD(Camera, nearClip, Float, None),
                                          ME_FIELD(Camera, farClip, Float, None),
                                          ME_FIELD(Camera, priority, Int, None),
                                          ME_FIELD(Camera, clearColor, UInt, None),
                                          ME_FIELD(Camera, volumeLayers, UInt, None),
                                          ME_FIELD(Camera, volumeTrigger, UInt, None),
                                          ME_FIELD(Camera, viewportX, Float, None),
                                          ME_FIELD(Camera, viewportY, Float, None),
                                          ME_FIELD(Camera, viewportWidth, Float, None),
                                          ME_FIELD(Camera, viewportHeight, Float, None),
                                          ME_FIELD_ASSET(Camera, targetTexture, None, ME_ASSET_TYPE(RenderTexture)),
                                          ME_FIELD(Camera, renderInterval, UInt, None),
                                          ME_FIELD(Camera, renderRequest, UInt, None),
                                          ME_FIELD(Camera, effects, UInt, None),
                                          ME_FIELD(Camera, renderScale, Float, None),
                                      });
    // Replicated when the server owns them (weather); usually ClientOnly scene entities.
    registry.add<Volume>(kVolumeName, {
                                          ME_FIELD(Volume, shape, UInt, Reliable),
                                          ME_FIELD(Volume, size, Vec3, Reliable),
                                          ME_FIELD(Volume, blendDistance, Float, Reliable),
                                          ME_FIELD(Volume, weight, Float, Reliable),
                                          ME_FIELD(Volume, priority, Float, Reliable),
                                          ME_FIELD_ASSET(Volume, profile, Reliable, ME_ASSET_TYPE(VolumeProfile)),
                                          ME_FIELD(Volume, layers, UInt, Reliable),
                                      });
    registry.add<LocalFogVolume>(kLocalFogVolumeName, {
                                                          ME_FIELD(LocalFogVolume, size, Vec3, Reliable),
                                                          ME_FIELD(LocalFogVolume, albedo, UInt, Reliable),
                                                          ME_FIELD(LocalFogVolume, meanFreePath, Float, Reliable),
                                                          ME_FIELD(LocalFogVolume, blendDistance, Float, Reliable),
                                                          ME_FIELD(LocalFogVolume, noiseIntensity, Float, Reliable),
                                                          ME_FIELD(LocalFogVolume, noiseScale, Float, Reliable),
                                                          ME_FIELD(LocalFogVolume, noiseScroll, Vec3, Reliable),
                                                      });
    registry.add<ReflectionProbe>(kReflectionProbeName, {
                                                             ME_FIELD(ReflectionProbe, size, Vec3, Reliable),
                                                             ME_FIELD(ReflectionProbe, captureOffset, Vec3, Reliable),
                                                             ME_FIELD(ReflectionProbe, blendDistance, Float, Reliable),
                                                             ME_FIELD(ReflectionProbe, boxProjection, UInt, Reliable),
                                                             ME_FIELD(ReflectionProbe, intensity, Float, Reliable),
                                                             ME_FIELD(ReflectionProbe, brightnessAdaptation, Float, Reliable),
                                                             ME_FIELD(ReflectionProbe, priority, Int, Reliable),
                                                             ME_FIELD(ReflectionProbe, drawDistance, Float, Reliable),
                                                             ME_FIELD(ReflectionProbe, mode, UInt, Reliable),
                                                             ME_FIELD(ReflectionProbe, refreshRequest, UInt, Reliable),
                                                             ME_FIELD_ASSET(ReflectionProbe, baked, Reliable, ME_ASSET_TYPE(ReflectionProbe)),
                                                        });
    registry.add<Decal>(kDecalName, {
                                        ME_FIELD(Decal, size, Vec3, Reliable),
                                        ME_FIELD(Decal, color, UInt, Reliable),
                                        ME_FIELD(Decal, opacity, Float, Reliable),
                                        ME_FIELD(Decal, emission, Float, Reliable),
                                        ME_FIELD(Decal, affectsColor, UInt, Reliable),
                                        ME_FIELD(Decal, affectsNormal, UInt, Reliable),
                                        ME_FIELD(Decal, affectsSmoothness, UInt, Reliable),
                                        ME_FIELD(Decal, maxAngle, Float, Reliable),
                                        ME_FIELD(Decal, depthFade, Float, Reliable),
                                        ME_FIELD(Decal, drawDistance, Float, Reliable),
                                        ME_FIELD(Decal, priority, Int, Reliable),
                                        ME_FIELD(Decal, layers, UInt, Reliable),
                                        ME_FIELD_ASSET(Decal, material, Reliable, ME_ASSET_TYPE(Material) | ME_ASSET_TYPE(ShaderGraph)),
                                    });
    registry.add<LensFlare>(kLensFlareName, {
                                                ME_FIELD(LensFlare, intensity, Float, Reliable),
                                                ME_FIELD(LensFlare, size, Float, Reliable),
                                                ME_FIELD_ASSET(LensFlare, look, Reliable, ME_ASSET_TYPE(LensFlare)),
                                            });
    // What the server never changes is never sent. The weights change all the time, like parameters of an animator.
    registry.add<BlendShapes>(kBlendShapesName, {
                                                    ME_FIELD(BlendShapes, names, Raw, Reliable),
                                                    ME_FIELD(BlendShapes, weights, Raw, Unreliable),
                                                });
    // The sun and the ambient light light the whole world: every client gets them.
    registry.setAlwaysRelevant(kDirectionalLightName);
    registry.setAlwaysRelevant(kAmbientLightName);
    registry.setAlwaysRelevant(kVolumeName);  // weather: a zone far away may still be blending in
    // what a client keeps of a far crowd member (me.netcode, CrowdMember)
    for (const char* look : {kModelName, kMaterialValuesName, kBlendShapesName, kPointLightName, kSpotLightName, kAreaLightName})
        registry.setCrowdLook(look);
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kModelName, "Rendering");
    registry.setCategory(kBlendShapesName, "Rendering");
    registry.setCategory(kFoliageName, "Rendering");
    registry.setCategory(kCameraName, "Rendering");
    registry.setCategory(kDirectionalLightName, "Rendering/Lights");
    registry.setCategory(kPointLightName, "Rendering/Lights");
    registry.setCategory(kSpotLightName, "Rendering/Lights");
    registry.setCategory(kAreaLightName, "Rendering/Lights");
    registry.setCategory(kAmbientLightName, "Rendering/Lights");
    registry.setCategory(kLightBakingName, "Rendering/Lights");
    registry.setCategory(kVolumeName, "Rendering/Environment");
    registry.setCategory(kLocalFogVolumeName, "Rendering/Environment");
    registry.setCategory(kReflectionProbeName, "Rendering/Lights");
    registry.setCategory(kDecalName, "Rendering");
    registry.setCategory(kLensFlareName, "Rendering/Lights");
}

LightBakingRole lightBakingOf(bool isStatic, const LightBaking* settings) {
    LightBakingRole role;
    if (!isStatic) return role;
    const LightBaking l = settings ? *settings : LightBaking{};
    role.contributes = l.mode != static_cast<uint32_t>(LightBakingMode::Excluded);
    role.lightmap = role.contributes && l.mode != static_cast<uint32_t>(LightBakingMode::Probes);
    role.resolution = std::isfinite(l.resolution) && l.resolution > 0.0f ? l.resolution : 1.0f;
    return role;
}

CameraViewport cameraViewport(const Camera& c) {
    auto finite = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
    CameraViewport v;
    v.x = std::clamp(finite(c.viewportX, 0.0f), 0.0f, 1.0f);
    v.y = std::clamp(finite(c.viewportY, 0.0f), 0.0f, 1.0f);
    v.width = std::clamp(finite(c.viewportWidth, 1.0f), 0.0f, 1.0f - v.x);
    v.height = std::clamp(finite(c.viewportHeight, 1.0f), 0.0f, 1.0f - v.y);
    return v;
}

bool cameraRenderDue(const Camera& c, uint32_t entity, uint64_t frame, uint32_t seenRequest, bool fresh) {
    if (fresh || c.renderRequest != seenRequest) return true;
    if (c.renderInterval <= 1) return c.renderInterval == 1;
    return (frame + entity) % c.renderInterval == 0;
}

bool cameraFillsScreen(const Camera& c) {
    constexpr float kEpsilon = 1.0f / 40000.0f;  // a tenth of a pixel of a 4K screen
    const CameraViewport v = cameraViewport(c);
    return v.x <= kEpsilon && v.y <= kEpsilon && v.width >= 1.0f - kEpsilon && v.height >= 1.0f - kEpsilon;
}

float volumeWeight(const Volume& v, const Transform& t, Vec3 p) {
    const float weight = std::clamp(v.weight, 0.0f, 1.0f);
    if (v.shape == static_cast<uint32_t>(VolumeShape::Global) || weight <= 0.0f) return weight;
    float distance = 0.0f;  // meters outside the shape
    const Vec3 d = p - t.position;
    if (v.shape == static_cast<uint32_t>(VolumeShape::Sphere)) {
        const float s = std::max({std::abs(t.scale.x), std::abs(t.scale.y), std::abs(t.scale.z)});
        distance = std::max(std::sqrt(lengthSq(d)) - std::abs(v.size.x) * s, 0.0f);
    } else {
        float r[3][3];
        rotationMatrix(t.rotation, r);
        const float dv[3] = {d.x, d.y, d.z};
        const float half[3] = {std::abs(v.size.x * t.scale.x) * 0.5f, std::abs(v.size.y * t.scale.y) * 0.5f, std::abs(v.size.z * t.scale.z) * 0.5f};
        float outside2 = 0.0f;
        for (int axis = 0; axis < 3; ++axis) {
            const float local = r[0][axis] * dv[0] + r[1][axis] * dv[1] + r[2][axis] * dv[2];
            const float o = std::max(std::abs(local) - half[axis], 0.0f);
            outside2 += o * o;
        }
        distance = std::sqrt(outside2);
    }
    if (distance <= 0.0f) return weight;
    if (v.blendDistance <= 0.0f) return 0.0f;
    return weight * std::clamp(1.0f - distance / v.blendDistance, 0.0f, 1.0f);
}

}  // namespace me

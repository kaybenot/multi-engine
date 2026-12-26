#pragma once
// Which part of a texture a material shows at a point of a surface: the material's own shader is run on the CPU for that
// point (me/rendering/ShaderTrace.h), with the values it is drawn with. For the pointer on UI drawn into render textures
// (package me.ui); MaterialSystem::surfaceUv makes them.
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "me/assets/Material.h"
#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/render/SceneTypes.h"
#include "me/rendering/ShaderTrace.h"

namespace me::render {

// What a camera gives the shaders: its matrices, the time, the size of its picture.
class ME_EXPORT SurfaceCamera {
public:
    SurfaceCamera() = default;
    // `view` as render() gets it (world space); the picture in pixels.
    SurfaceCamera(const SceneView& view, uint32_t width, uint32_t height);

private:
    friend class SurfaceUv;
    friend class MaterialSystem;
    std::shared_ptr<const std::vector<uint8_t>> frame_;  // MEFrame, without lights and effects
    Vec3 origin_;        // of the render space
    Mat4 viewProj_;      // render space -> clip
    float width_ = 1.0f, height_ = 1.0f;
};

// A point of a drawn mesh.
struct SurfacePoint {
    Vec3 position;        // world
    Vec3 objectPosition;  // in the entity's space, as it is drawn (posed)
    Vec3 bindPosition;    // the same before the pose
    Vec3 normal{0, 1, 0};  // in the entity's space
    float uv[2] = {0, 0};  // the mesh's
    bool front = true;     // the triangle's front faces the camera
};

// Holds everything it needs: usable after the frame, also when the material is gone.
class ME_EXPORT SurfaceUv {
public:
    // The UV where the shader first samples the texture at this point, and how the texture goes on past 0..1. False when
    // that is not known (it is not sampled there, or the UV depends on something only the GPU has).
    bool at(const SurfaceCamera& camera, const SurfacePoint& point, float uv[2], SamplerWrap* wrap = nullptr) const;

private:
    friend class MaterialSystem;
    std::shared_ptr<const ShaderTrace> trace_;
    std::vector<uint8_t> block_;
    std::vector<std::array<float, 4>> textures_;  // what the material's other textures read as, by slot
    std::array<SamplerWrap, kMaxMaterialTextures> wraps_{};
    uint32_t slots_ = 0;     // the ones with the texture
    SceneInstance instance_;
};

}  // namespace me::render

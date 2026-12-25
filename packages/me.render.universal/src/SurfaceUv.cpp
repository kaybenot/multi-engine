// UVs of materials on the CPU (me/render/SurfaceUv.h).
#include "me/render/SurfaceUv.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "SceneRendererInternal.h"

namespace me::render {

namespace {
// The varyings of shaders/lib/me_graph_main.slang (MEVaryings), by location.
enum Varying : size_t {
    kPositionWS, kPositionOS, kNormalWS, kInstLight, kLightUv, kNormalOS, kBindPositionOS, kBindNormalOS, kTangentWS, kUv0, kVertexColor, kInstPosYaw, kInstScalePitch, kInstTint,
    kInstRollHighlight, kVaryings,
};
static_assert(kVaryings <= ShaderTraceInput::kLocations);
std::array<float, 4> four(Vec3 v, float w = 0.0f) { return {v.x, v.y, v.z, w}; }
}  // namespace

SurfaceCamera::SurfaceCamera(const SceneView& world, uint32_t width, uint32_t height)
    : width_(static_cast<float>(std::max(width, 1u))), height_(static_cast<float>(std::max(height, 1u))) {
    SceneView view = world;
    origin_ = view.renderOrigin = renderOriginOf(world.cameraPosition);
    view.cameraPosition = world.cameraPosition - origin_;
    Mat4 shift = Mat4::identity();  // render space -> world space
    shift.m[3][0] = origin_.x;
    shift.m[3][2] = origin_.z;
    view.view = world.view * shift;
    const Mat4 projection = view.depthProjection();  // (what the picture is drawn with)
    viewProj_ = projection * view.view;
    FrameData fd{};
    writeCamera(fd, view, projection, width, height);
    auto frame = std::make_shared<std::vector<uint8_t>>(sizeof(fd));
    std::memcpy(frame->data(), &fd, sizeof(fd));
    frame_ = std::move(frame);
}

bool SurfaceUv::at(const SurfaceCamera& camera, const SurfacePoint& point, float uv[2], SamplerWrap* wrap) const {
    if (!trace_ || !camera.frame_) return false;
    const SceneInstance& i = instance_;
    const Quat rotation = quatFromYawPitchRoll(i.yaw, i.pitch, i.roll);
    const auto safe = [](float s) { return std::abs(s) < 1e-6f ? 1e-6f : s; };
    const Vec3 position = point.position - camera.origin_;
    const Vec3 facing = point.front ? point.normal : point.normal * -1.0f;
    const Vec3 normal = normalize(rotate(rotation, Vec3{facing.x / safe(i.scale[0]), facing.y / safe(i.scale[1]), facing.z / safe(i.scale[2])}));

    ShaderTraceInput in;
    in.varyings[kPositionWS] = four(position);
    in.varyings[kPositionOS] = four(point.objectPosition);
    in.varyings[kNormalWS] = four(normal);
    in.varyings[kNormalOS] = four(facing);
    in.varyings[kBindPositionOS] = four(point.bindPosition);
    in.varyings[kBindNormalOS] = four(point.normal);
    in.varyings[kTangentWS] = {};  // (w = 0: no tangents, which UVs do not depend on)
    in.varyings[kUv0] = {point.uv[0], point.uv[1], 0.0f, 0.0f};
    in.varyings[kVertexColor] = {1.0f, 1.0f, 1.0f, 1.0f};
    in.varyings[kInstPosYaw] = four(Vec3{i.position[0], i.position[1], i.position[2]} - camera.origin_, i.yaw);
    in.varyings[kInstScalePitch] = {i.scale[0], i.scale[1], i.scale[2], i.pitch};
    in.varyings[kInstTint] = {srgbToLinear(tintChannel(i.tint, 0)), srgbToLinear(tintChannel(i.tint, 1)), srgbToLinear(tintChannel(i.tint, 2)), tintChannel(i.tint, 3)};
    in.varyings[kInstRollHighlight] = {i.roll, i.highlight, 0.0f, i.wind};  // (z = 0: the values are in `block_`)
    in.varyings[kInstLight] = {};
    in.frontFace = point.front;
    const Mat4& m = camera.viewProj_;
    float clip[4];
    for (int r = 0; r < 4; ++r) clip[r] = m.m[0][r] * position.x + m.m[1][r] * position.y + m.m[2][r] * position.z + m.m[3][r];
    const float w = std::abs(clip[3]) > 1e-6f ? clip[3] : 1e-6f;
    in.fragCoord = {(clip[0] / w * 0.5f + 0.5f) * camera.width_, (clip[1] / w * 0.5f + 0.5f) * camera.height_, clip[2] / w, 1.0f / w};
    in.frame = *camera.frame_;
    in.material = block_;
    in.textures = textures_;
    uint32_t slot = 0;
    if (!trace_->sampledAt(slots_, in, uv, &slot)) return false;
    if (wrap) *wrap = wraps_[slot];
    return true;
}

std::shared_ptr<const SurfaceUv> MaterialSystem::surfaceUv(MaterialHandle handle, uint64_t texture, const SceneInstance& instance, const MaterialValues* values) {
    if (!texture || handle >= materials_.size() || !materials_[handle].alive) return nullptr;
    const GpuMaterial& m = materials_[handle];
    if (m.shader >= shaders_.size() || !shaders_[m.shader].meta) return nullptr;
    GpuShader& gpu = shaders_[m.shader];
    const CompiledShader& shader = *gpu.meta;
    if (!gpu.traced) {
        gpu.traced = true;
        std::string error;
        // the Compat tier's stage: no texture table in it, and there on every backend (WebGPU draws with WGSL)
        gpu.trace = ShaderTrace::make(shader.compatFragmentSpirv.empty() ? shader.fragmentSpirv : shader.compatFragmentSpirv, &error);
        if (!gpu.trace) logWarn("shader {}: the pointer on UI it shows uses the mesh's UVs ({})", shader.name, error);
    }
    if (!gpu.trace) return nullptr;

    auto out = std::make_shared<SurfaceUv>();
    std::vector<AssetId> ids;
    materialTextures(shader, &m.values, ids);
    out->textures_.assign(kMaxMaterialTextures, {0.5f, 0.5f, 0.5f, 1.0f});  // a picture's middle: what moves UVs by it swings around that
    for (const ShaderProperty& p : shader.properties) {
        if (p.type != ShaderPropertyType::Texture2D || p.slot < 0 || p.slot >= static_cast<int32_t>(kMaxMaterialTextures)) continue;
        const size_t slot = static_cast<size_t>(p.slot);
        if (slot < ids.size() && ids[slot] == texture) out->slots_ |= 1u << slot;
        if (p.textureDefault == TextureDefault::Normal) out->textures_[slot] = {0.5f, 0.5f, 1.0f, 1.0f};
        out->wraps_[slot] = p.wrap;
    }
    if (!out->slots_) return nullptr;
    out->trace_ = gpu.trace;
    out->instance_ = instance;
    std::vector<float> own;
    if (values && !m.dirty && appendValueBlock(handle, *values, own)) {
        out->block_.resize(own.size() * sizeof(float));
        std::memcpy(out->block_.data(), own.data(), out->block_.size());
    } else if (!m.dirty) {
        out->block_ = m.block;
    } else {
        buildMaterialBlock(shader, &m.values, out->block_);  // (not drawn yet)
    }
    return out;
}

}  // namespace me::render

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

const ShaderTrace* MaterialSystem::traceOf(ShaderHandle handle) {
    if (handle >= shaders_.size() || !shaders_[handle].meta) return nullptr;
    GpuShader& gpu = shaders_[handle];
    if (gpu.traced) return gpu.trace.get();
    gpu.traced = true;
    const CompiledShader& shader = *gpu.meta;
    // the Compat tier's stages: no texture table in them, and there on every backend (WebGPU draws with WGSL)
    const std::vector<uint32_t>& fragment = shader.compatFragmentSpirv.empty() ? shader.fragmentSpirv : shader.compatFragmentSpirv;
    const std::vector<uint32_t>& vertex = shader.compatVertexSpirv.empty() ? shader.vertexSpirv : shader.compatVertexSpirv;
    gpu.namedLevels = texturesAtNamedLevels(fragment) | texturesAtNamedLevels(vertex);
    std::string error;
    gpu.trace = ShaderTrace::make(fragment, &error);
    if (!gpu.trace) logWarn("shader {}: the engine cannot follow what it does to UVs, it goes by the mesh's ({})", shader.name, error);
    return gpu.trace.get();
}

std::shared_ptr<SurfaceUv> MaterialSystem::traceMaterial(MaterialHandle handle, const SceneInstance& instance, const MaterialValues* values) {
    if (handle >= materials_.size() || !materials_[handle].alive) return nullptr;
    const GpuMaterial& m = materials_[handle];
    if (!traceOf(m.shader)) return nullptr;
    const CompiledShader& shader = *shaders_[m.shader].meta;
    auto out = std::make_shared<SurfaceUv>();
    out->textures_.assign(kMaxMaterialTextures, {0.5f, 0.5f, 0.5f, 1.0f});  // a picture's middle: what moves UVs by it swings around that
    for (const ShaderProperty& p : shader.properties) {
        if (p.type != ShaderPropertyType::Texture2D || p.slot < 0 || p.slot >= static_cast<int32_t>(kMaxMaterialTextures)) continue;
        const size_t slot = static_cast<size_t>(p.slot);
        if (p.textureDefault == TextureDefault::Normal) out->textures_[slot] = {0.5f, 0.5f, 1.0f, 1.0f};
        out->wraps_[slot] = p.wrap;
    }
    out->trace_ = shaders_[m.shader].trace;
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

std::shared_ptr<const SurfaceUv> MaterialSystem::surfaceUv(MaterialHandle handle, uint64_t texture, const SceneInstance& instance, const MaterialValues* values) {
    if (!texture || handle >= materials_.size() || !materials_[handle].alive) return nullptr;
    const GpuMaterial& m = materials_[handle];
    if (m.shader >= shaders_.size() || !shaders_[m.shader].meta) return nullptr;
    std::vector<AssetId> ids;
    materialTextures(*shaders_[m.shader].meta, &m.values, ids);
    uint32_t slots = 0;
    for (size_t slot = 0; slot < ids.size() && slot < kMaxMaterialTextures; ++slot)
        if (ids[slot] == texture) slots |= 1u << slot;
    if (!slots) return nullptr;
    const std::shared_ptr<SurfaceUv> out = traceMaterial(handle, instance, values);
    if (out) out->slots_ = slots;
    return out;
}

void MaterialSystem::scaleTextures(MaterialHandle handle, const SurfaceCamera& camera) {
    GpuMaterial& m = materials_[handle];
    m.scalesOf = m.version;
    std::vector<AssetId> ids;
    materialTextures(*shaders_[m.shader].meta, &m.values, ids);
    m.scales.assign(std::max<size_t>(ids.size(), 1), {});  // (as the mesh's uvs, for one that this path through the shader does not read)
    const std::shared_ptr<SurfaceUv> trace = traceMaterial(handle, SceneInstance{}, nullptr);
    SurfacePoint point;
    point.objectPosition = {1.3f, 0.7f, 2.1f};
    point.uv[0] = 0.37f;
    point.uv[1] = 0.61f;
    const auto sample = [&](SurfacePoint p, float (&uv)[2]) {
        p.position = p.objectPosition + Vec3{camera.origin_};
        p.bindPosition = p.objectPosition;
        return trace->at(camera, p, uv);
    };
    const uint32_t named = shaders_[m.shader].namedLevels;
    for (size_t slot = 0; slot < ids.size() && slot < kMaxMaterialTextures; ++slot) {
        if (!ids[slot]) continue;
        GpuMaterial::TextureScale& scale = m.scales[slot];
        scale.sharpest = !trace || (named >> slot & 1u);  // (a shader nobody can follow may tile it any way)
        if (scale.sharpest) continue;
        trace->slots_ = 1u << slot;
        float at[2];
        if (!sample(point, at)) continue;
        constexpr float kUvStep = 1.0f / 1024.0f, kStep = 1.0f / 256.0f;  // m
        float moved[5][2] = {};  // by a step along u, v, x, y, z
        bool known = true;
        for (int k = 0; k < 5 && known; ++k) {
            SurfacePoint p = point;
            if (k < 2) p.uv[k] += kUvStep;
            else (k == 2 ? p.objectPosition.x : k == 3 ? p.objectPosition.y : p.objectPosition.z) += kStep;
            known = sample(p, moved[k]);
            for (int c = 0; c < 2; ++c) {
                const float d = moved[k][c] - at[c];
                moved[k][c] = (d - std::round(d)) / (k < 2 ? kUvStep : kStep);  // (a tile that begins anew is no jump)
            }
        }
        if (!known) continue;
        // the side of the square that a square of 1 x 1 becomes; of one direction only when the other does nothing
        const auto spread = [&](int a, int b) {
            const float la = std::hypot(moved[a][0], moved[a][1]), lb = std::hypot(moved[b][0], moved[b][1]);
            const float side = std::sqrt(std::abs(moved[a][0] * moved[b][1] - moved[a][1] * moved[b][0]));
            return side > 0.05f * std::max(la, lb) ? side : std::max(la, lb);
        };
        const auto real = [](float v) { return std::isfinite(v) && v > 1e-4f ? v : 0.0f; };
        scale.uv = real(spread(0, 1));
        scale.world = real(std::max({spread(2, 3), spread(3, 4), spread(2, 4)}));
    }
}

}  // namespace me::render

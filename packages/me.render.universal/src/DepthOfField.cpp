#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Profiler.h"
#include "me/render/PostProcess.h"
#include "me/render/ScreenEffects.h"

// Depth of field (shaders/dof.slang, dofapply.slang, docs/design/depth-of-field.md): three compute passes at half
// resolution, one pass that puts the picture together.
namespace me::render {
namespace {

constexpr rhi::Format kBlurFormat = rhi::Format::RGBA16Float;
constexpr float kSensorHeight = 0.024f;     // m
constexpr float kSoftReach = 1.25f;         // the Gaussian mode's disc fades out: wider, to blur about as much
// What a spot of a few pixels counts as at most, times white: the Gaussian mode makes a haze of a glint, a lens a disc.
constexpr float kSoftSpots = 4.0f, kBokehSpots = 64.0f;
constexpr float kLargestRadius = 64.0f;     // pixels of a picture 1080 high

// Must match DofParams in shaders/lib/me_dof.slang.
struct DofParams {
    float size[4], output[4], depthSize[4];
    float lens[4], ranges[4];
    float depthToEye[4], uvToView[4];
};
static_assert(sizeof(DofParams) == 7 * 16);

void setSize(float out[4], uint32_t w, uint32_t h) {
    out[0] = static_cast<float>(w);
    out[1] = static_cast<float>(h);
    out[2] = 1.0f / static_cast<float>(w);
    out[3] = 1.0f / static_cast<float>(h);
}

}  // namespace

void ScreenEffects::prewarmDepthOfField(rhi::Format color) {
    for (const char* e : {"dof.csDofPrepare", "dof.csDofSpread", "dof.csDofBokeh", "dof.csDofGaussian"}) screenPipeline(e);
    post_->graphicsPipeline("dofapply.psDepthOfField", color);
}

RGTexture ScreenEffects::recordDepthOfField(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const Camera& cam,
                                            RGTexture color, RGTexture depth) {
    const DepthOfFieldSettings& dof = env.depthOfField;
    if (!ready_ || !q.depthOfField || dof.mode == static_cast<int32_t>(DepthOfFieldMode::Off) || !color || !depth) return color;
    const bool gaussian = dof.mode == static_cast<int32_t>(DepthOfFieldMode::Gaussian);
    const RGTextureDesc d = g.desc(color), dd = g.desc(depth);
    const rhi::Pipeline prepare = screenPipeline("dof.csDofPrepare"), spread = screenPipeline("dof.csDofSpread");
    const rhi::Pipeline blur = screenPipeline(gaussian ? "dof.csDofGaussian" : "dof.csDofBokeh");
    const rhi::Pipeline apply = post_->graphicsPipeline("dofapply.psDepthOfField", d.format);
    if (!prepare || !spread || !blur || !apply) return color;
    ME_PROFILE_SCOPE("Render: depth of field");

    const uint32_t w = std::max((d.width + 1) / 2, 1u), h = std::max((d.height + 1) / 2, 1u);
    const uint32_t groupsX = (w + 7) / 8, groupsY = (h + 7) / 8;  // (a tile is a group)
    DofParams p{};
    setSize(p.size, w, h);
    setSize(p.output, d.width, d.height);
    setSize(p.depthSize, dd.width, dd.height);
    p.depthSize[2] = gaussian ? kSoftSpots : kBokehSpots;
    const float halfHeight = static_cast<float>(d.height) * 0.5f;
    const float largest = std::clamp(dof.maxRadius, 1.0f, kLargestRadius) / 1080.0f * static_cast<float>(d.height) * 0.5f;
    const float focal = std::max(dof.focalLength, 1.0f) * 0.001f, focus = std::max({dof.focusDistance, 0.1f, focal * 1.01f});
    p.lens[0] = static_cast<float>(dof.mode);
    p.lens[1] = focus;
    // the circle of a point infinitely far away: f^2 / (N (s - f)) on the sensor; its radius on the screen
    p.lens[2] = focal * focal / (std::max(dof.aperture, 0.5f) * (focus - focal)) / kSensorHeight * halfHeight * 0.5f;
    p.lens[3] = gaussian ? largest * kSoftReach : largest;
    p.ranges[0] = dof.nearStart;
    p.ranges[1] = std::max(dof.nearEnd, dof.nearStart + 0.01f);
    p.ranges[2] = dof.farStart;
    p.ranges[3] = std::max(dof.farEnd, dof.farStart + 0.01f);
    const Mat4 invProj = cam.view * cam.invViewProj;
    depthToEye(invProj, p.depthToEye);
    if (invProj.m[2][3] != 0.0f) uvToView(invProj, p.uvToView);  // (without perspective every ray goes straight ahead: zeros)
    rhi::Buffer ub;
    uint64_t uo;
    if (!uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return color;

    RGGroup group(g, "Depth Of Field");
    const RGTextureDesc layer{w, h, kBlurFormat, 1, 1, 1, rhi::VisualizeHint::HdrColor};
    const RGTexture half = g.createTexture("DoF 1/2", layer);
    const RGTexture quarter = g.createTexture("DoF 1/4", {(w + 1) / 2, (h + 1) / 2, kBlurFormat, 1, 1, 1, rhi::VisualizeHint::HdrColor});
    const RGTexture eighth = g.createTexture("DoF 1/8", {(w + 3) / 4, (h + 3) / 4, kBlurFormat, 1, 1, 1, rhi::VisualizeHint::HdrColor});
    const RGTexture tiles = g.createTexture("DoF Tiles", {groupsX, groupsY, kBlurFormat}), reach = g.createTexture("DoF Tiles (spread)", {groupsX, groupsY, kBlurFormat});
    const RGTexture front = g.createTexture("DoF In Front", layer), behind = g.createTexture("DoF Behind", layer);
    ScreenEffects* self = this;
    const auto dispatch = [=](RGContext& c, rhi::Pipeline pipeline, ScreenBindings s, uint32_t gx, uint32_t gy) {
        s.uniform = ub;
        s.uniformOffset = uo;
        s.uniformSize = sizeof(DofParams);
        self->screenDispatch(c.cmd, pipeline, self->screenSet(frameIndex, s), gx, gy);
    };
    g.addPass("DoF Prepare", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(depth);
        for (const RGTexture t : {half, quarter, eighth, tiles}) b.write(t, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenBindings s;
            s.textures[0] = c.view(color);
            s.textures[1] = c.view(depth);
            s.storage[0] = c.view(half);
            s.storage[1] = c.view(quarter);
            s.storage[2] = c.view(eighth);
            s.storage[3] = c.view(tiles);
            dispatch(c, prepare, s, groupsX, groupsY);
        };
    });
    g.addPass("DoF Spread", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(tiles);
        b.write(reach, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenBindings s;
            s.textures[0] = c.view(tiles);
            s.storage[0] = c.view(reach);
            dispatch(c, spread, s, (groupsX + 7) / 8, (groupsY + 7) / 8);
        };
    });
    g.addPass(gaussian ? "DoF Gaussian" : "DoF Bokeh", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture t : {reach, half, quarter, eighth}) b.read(t);
        b.write(front, RGUsage::StorageWrite);
        b.write(behind, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenBindings s;
            s.textures[0] = c.view(reach);
            s.textures[2] = c.view(half);
            s.textures[3] = c.view(quarter);
            s.textures[4] = c.view(eighth);
            s.storage[0] = c.view(front);
            s.storage[1] = c.view(behind);
            dispatch(c, blur, s, groupsX, groupsY);
        };
    });
    const RGTexture out = g.createTexture("Depth Of Field", d);
    PostProcess* kit = post_;
    g.addPass("Depth Of Field", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture t : {depth, front, color, behind}) b.read(t);
        b.setColor(0, out, RGLoad::DontCare);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(DofParams);
            sb.textures[0] = c.view(depth);
            sb.textures[1] = c.view(front);
            sb.textures[2] = c.view(color);
            sb.textures[3] = c.view(behind);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Graphics, apply);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
    return out;
}

}  // namespace me::render

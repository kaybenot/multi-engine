#include <algorithm>
#include <array>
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
constexpr uint32_t kFocusPoints = 32;       // must match ME_DOF_FOCUS_POINTS in shaders/doffocus.slang
constexpr float kFarthestFocus = 1000.0f;   // m: the sky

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
    post_->computePipeline("doffocus.csDofFocus");
}

float ScreenEffects::followFocus(FocusState& f, uint32_t frameIndex, float speed, float deltaTime, bool cut) {
    if (cut) f.settled = 0;
    const FocusSlot& slot = f.slots[frameIndex];
    if (!slot.written || !slot.mapped) return f.distance;
    ctx_->invalidate(slot.readback, 0, UINT64_MAX);
    std::array<float, kFocusPoints> seen;
    std::memcpy(seen.data(), slot.mapped, sizeof(seen));
    for (float& d : seen) d = d > 0.0f && d < kFarthestFocus ? d : kFarthestFocus;  // (a NaN too)
    // the nearest thing that covers a third of them: the front of a tree, not the wall one sees through its leaves, and not
    // the twig that crosses the picture
    std::nth_element(seen.begin(), seen.begin() + kFocusPoints / 3, seen.end());
    const float wanted = seen[kFocusPoints / 3];
    // what was measured before a cut comes for some frames after it: at once until then
    const bool jump = f.settled <= rhi::Device::kFramesInFlight || deltaTime <= 0.0f;
    if (jump) ++f.settled;
    // in 1 / distance, as the ring of a lens turns: from 1 m to 2 m is as far as from 2 m to the horizon
    const float now = 1.0f / f.distance, to = 1.0f / wanted;
    f.distance = 1.0f / (jump ? to : now + (to - now) * (1.0f - std::exp(-deltaTime * std::max(speed, 0.0f))));
    return f.distance;
}

void ScreenEffects::recordFocus(RenderGraph& g, FocusState& f, uint32_t frameIndex, RGTexture depth, rhi::Buffer params, uint64_t offset, uint64_t size) {
    const rhi::Pipeline pipeline = post_->computePipeline("doffocus.csDofFocus");
    constexpr uint64_t kBytes = kFocusPoints * sizeof(float);
    FocusSlot& slot = f.slots[frameIndex];
    if (!slot.readback) {
        slot.readback = ctx_->createBuffer({kBytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Focus Readback"});
        if (slot.readback) slot.mapped = ctx_->mapped(slot.readback);
    }
    if (!pipeline || !slot.readback) return;
    PostProcess* kit = post_;
    RGBuffer seen;
    g.addPass("DoF Focus", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        seen = b.createBuffer("Focus Distances", kBytes);
        b.write(seen, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            const rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = params;
            sb.uniformOffset = offset;
            sb.uniformSize = size;
            sb.textures[0] = c.view(depth);
            sb.histogram = c.buffer(seen);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Compute, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.dispatch(1, 1, 1);
        };
    });
    const rhi::Buffer readback = slot.readback;
    g.addPass("DoF Focus Readback", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
        b.read(seen, RGUsage::TransferSrc);
        b.sideEffects();
        return [seen, readback](RGContext& c) {
            const rhi::BufferCopy region{c.bufferOffset(seen), 0, kBytes};
            c.cmd.copyBuffer(c.buffer(seen), readback, std::span<const rhi::BufferCopy>(&region, 1));
            rhi::MemoryBarrier mb;
            mb.srcStages = rhi::stage::AllTransfer;
            mb.srcAccess = rhi::access::TransferWrite;
            mb.dstStages = rhi::stage::Host;
            mb.dstAccess = rhi::access::HostRead;
            c.cmd.barrier({}, {}, std::span<const rhi::MemoryBarrier>(&mb, 1));
        };
    });
    slot.written = true;
}

float ScreenEffects::focusDistance(uint32_t target) const {
    const auto it = targets_.find(target);
    return it == targets_.end() ? 0.0f : it->second.focus.distance;
}

RGTexture ScreenEffects::recordDepthOfField(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const Camera& cam,
                                            RGTexture color, RGTexture depth, uint32_t target, float deltaTime, bool cut) {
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
    const bool automatic = dof.focus == static_cast<int32_t>(DepthOfFieldFocus::Middle) && frameIndex < rhi::Device::kFramesInFlight;
    FocusState* follow = automatic ? &targets_[target].focus : nullptr;
    const float distance = follow ? followFocus(*follow, frameIndex, dof.focusSpeed, deltaTime, cut) : dof.focusDistance;
    const float focal = std::max(dof.focalLength, 1.0f) * 0.001f, focus = std::max({distance, 0.1f, focal * 1.01f});
    p.lens[0] = gaussian && !automatic ? 1.0f : 2.0f;
    p.lens[1] = focus;
    // the circle of a point infinitely far away: f^2 / (N (s - f)) on the sensor; its radius on the screen
    p.lens[2] = focal * focal / (std::max(dof.aperture, 0.5f) * (focus - focal)) / kSensorHeight * halfHeight * 0.5f * (gaussian ? kSoftReach : 1.0f);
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
    if (follow) recordFocus(g, *follow, frameIndex, depth, ub, uo, sizeof(p));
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

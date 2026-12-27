#include <algorithm>
#include <cstring>

#include "me/core/Profiler.h"
#include "me/render/PostProcess.h"
#include "me/render/ScreenEffects.h"

// Motion blur (shaders/motionblur.slang, motionblurapply.slang, docs/design/motion-blur.md): the way of every pixel while the
// shutter is open, the longest way that reaches each tile, then the blur.
namespace me::render {
namespace {

constexpr uint32_t kTile = 16;            // must match ME_BLUR_TILE in shaders/lib/me_motionblur.slang
constexpr float kLongest = 256.0f;        // pixels of a picture 1080 high

// Must match MotionBlurParams in shaders/lib/me_motionblur.slang.
struct MotionBlurParams {
    float invViewProj[16], viewProj[16], prevViewProj[16], pastViewProj[16];
    float output[4], depthSize[4];
    float depthToEye[4], shutter[4];
};
static_assert(sizeof(MotionBlurParams) == 4 * 64 + 4 * 16);

void setSize(float out[4], uint32_t w, uint32_t h) {
    out[0] = static_cast<float>(w);
    out[1] = static_cast<float>(h);
    out[2] = 1.0f / static_cast<float>(w);
    out[3] = 1.0f / static_cast<float>(h);
}

}  // namespace

void ScreenEffects::prewarmMotionBlur(rhi::Format color) {
    for (const char* e : {"motionblur.csBlurVelocity", "motionblur.csBlurSpread"}) screenPipeline(e);
    post_->graphicsPipeline("motionblurapply.psMotionBlur", color);
}

RGTexture ScreenEffects::recordMotionBlur(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const CameraShutter& shutter,
                                          const Mat4& invProj, RGTexture color, RGTexture depth, RGTexture motion) {
    const MotionBlurSettings& mb = env.motionBlur;
    if (!ready_ || !q.motionBlur || mb.intensity <= 0.0f || shutter.ofFrame <= 0.0f || !color || !depth || !motion) return color;
    const RGTextureDesc d = g.desc(color), dd = g.desc(depth);
    const rhi::Pipeline velocity = screenPipeline("motionblur.csBlurVelocity"), spread = screenPipeline("motionblur.csBlurSpread");
    const rhi::Pipeline apply = post_->graphicsPipeline("motionblurapply.psMotionBlur", d.format);
    if (!velocity || !spread || !apply) return color;
    ME_PROFILE_SCOPE("Render: motion blur");

    const uint32_t tilesX = (d.width + kTile - 1) / kTile, tilesY = (d.height + kTile - 1) / kTile;
    MotionBlurParams p{};
    std::memcpy(p.invViewProj, &shutter.invViewProj.m[0][0], 64);
    std::memcpy(p.viewProj, &shutter.viewProj.m[0][0], 64);
    std::memcpy(p.prevViewProj, &shutter.prevViewProj.m[0][0], 64);
    std::memcpy(p.pastViewProj, &shutter.pastViewProj.m[0][0], 64);
    setSize(p.output, d.width, d.height);
    setSize(p.depthSize, dd.width, dd.height);
    depthToEye(invProj, p.depthToEye);
    p.shutter[0] = shutter.ofFrame;
    p.shutter[1] = shutter.ofPast;
    p.shutter[2] = std::clamp(mb.maxVelocity, 1.0f, kLongest) * static_cast<float>(d.height) / 1080.0f;
    // (SMAA and FXAA smooth the finished picture, after this)
    const bool samples = q.antiAliasing == AntiAliasing::MSAA2 || q.antiAliasing == AntiAliasing::MSAA4 || q.antiAliasing == AntiAliasing::MSAA8;
    p.shutter[3] = q.antiAliasing == AntiAliasing::TAA ? 2.0f : samples ? 1.0f : 0.0f;
    rhi::Buffer ub;
    uint64_t uo;
    if (!uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return color;

    RGGroup group(g, "Motion Blur");
    const RGTexture ways = g.createTexture("Blur Velocity", {d.width, d.height, rhi::Format::RGBA16Float});
    const RGTexture tiles = g.createTexture("Blur Tiles", {tilesX, tilesY, rhi::Format::RGBA16Float});
    const RGTexture reach = g.createTexture("Blur Tiles (spread)", {tilesX, tilesY, rhi::Format::RGBA16Float});
    ScreenEffects* self = this;
    const auto dispatch = [=](RGContext& c, rhi::Pipeline pipeline, ScreenBindings s, uint32_t gx, uint32_t gy) {
        s.uniform = ub;
        s.uniformOffset = uo;
        s.uniformSize = sizeof(MotionBlurParams);
        self->screenDispatch(c.cmd, pipeline, self->screenSet(frameIndex, s), gx, gy);
    };
    g.addPass("Blur Velocity", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(motion);
        b.read(depth);
        b.read(color);
        b.write(ways, RGUsage::StorageWrite);
        b.write(tiles, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenBindings s;
            s.textures[0] = c.view(motion);
            s.textures[1] = c.view(depth);
            s.textures[2] = c.view(color);
            s.storage[0] = c.view(ways);
            s.storage[1] = c.view(tiles);
            dispatch(c, velocity, s, tilesX, tilesY);
        };
    });
    g.addPass("Blur Spread", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(tiles);
        b.write(reach, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenBindings s;
            s.textures[0] = c.view(tiles);
            s.storage[0] = c.view(reach);
            dispatch(c, spread, s, (tilesX + 7) / 8, (tilesY + 7) / 8);
        };
    });
    const RGTexture out = g.createTexture("Motion Blur", d);
    PostProcess* kit = post_;
    g.addPass("Motion Blur", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture t : {color, ways, reach}) b.read(t);
        b.setColor(0, out, RGLoad::DontCare);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(MotionBlurParams);
            sb.textures[0] = c.view(color);
            sb.textures[1] = c.view(ways);
            sb.textures[2] = c.view(reach);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Graphics, apply);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
    return out;
}

}  // namespace me::render

#include "LensLight.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr float kTwoPi = 6.28318530718f;

// Must match LensParams in shaders/lens.slang.
struct LensParams {
    float invViewProj[16];
    float camera[4], target[4], source[4];
    float sun[4], sunDirection[4], sunLight[4];
    float shafts[4], flares[4];
};
static_assert(sizeof(LensParams) == 12 * 16);

void size4(float out[4], uint32_t w, uint32_t h) {
    out[0] = static_cast<float>(w);
    out[1] = static_cast<float>(h);
    out[2] = 1.0f / static_cast<float>(w);
    out[3] = 1.0f / static_cast<float>(h);
}

float smoothstep(float a, float b, float x) {
    const float t = std::clamp((x - a) / std::max(b - a, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Where a direction points to in the picture; false when it is behind the camera.
bool projectDirection(const Mat4& m, const Vec3& d, float& u, float& v) {
    const float x = m.m[0][0] * d.x + m.m[1][0] * d.y + m.m[2][0] * d.z;
    const float y = m.m[0][1] * d.x + m.m[1][1] * d.y + m.m[2][1] * d.z;
    const float w = m.m[0][3] * d.x + m.m[1][3] * d.y + m.m[2][3] * d.z;
    if (w <= 1e-3f) return false;
    u = x / w * 0.5f + 0.5f;
    v = y / w * 0.5f + 0.5f;
    return true;
}

// How far a point is outside the picture, in heights of it (0: inside).
float outside(float u, float v, float aspect) {
    const float x = std::max({-u, u - 1.0f, 0.0f}) * aspect, y = std::max({-v, v - 1.0f, 0.0f});
    return std::sqrt(x * x + y * y);
}

float largest(const Vec3& c) { return std::max({c.x, c.y, c.z}); }

// The luminance of the brightest element for 1 lux.
float brightest(const LensFlareLook& look) {
    float most = 0.0f;
    for (const LensFlareElement& e : look.elements)
        if (e.enabled) most = std::max(most, e.intensity * std::max({e.color[0], e.color[1], e.color[2]}));
    return most;
}

}  // namespace

float lampIlluminance(const SceneLight& light, const Vec3& toCamera) {
    const float d2 = std::max(dot(toCamera, toCamera), 1e-4f);
    const Vec3 way = toCamera * (1.0f / std::sqrt(d2));
    const float lumens = std::max(light.intensity, 0.0f), facing = dot(way, light.direction);
    switch (light.type) {
        case LightType::Point: return lumens / (2.0f * kTwoPi * d2);
        case LightType::Spot: {
            const float outer = std::cos(light.outerAngle), inner = std::cos(std::min(light.innerAngle, light.outerAngle - 1e-3f));
            const float t = std::clamp((facing - outer) / std::max(inner - outer, 1e-4f), 0.0f, 1.0f);
            return lumens / (2.0f * kTwoPi * d2) * t * t;
        }
        case LightType::Rect:
        case LightType::Disc: {  // as bright from everywhere in front of it, seen smaller from the side
            const float cosine = light.twoSided ? std::abs(facing) * 0.5f : std::max(facing, 0.0f);
            return lumens * cosine / (0.5f * kTwoPi * d2);
        }
        case LightType::Directional: return lumens;  // (lux)
    }
    return 0.0f;
}

float fogTransmittance(const FogSettings& fog, const Vec3& from, const Vec3& direction, float distance) {
    if (!fog.enabled) return 1.0f;
    const float length = std::min(distance, std::max(fog.maxDistance, 0.0f));
    const float density = 1.0f / std::max(fog.meanFreePath, 0.01f), base = fog.baseHeight, fall = std::max(fog.maxHeight - fog.baseHeight, 0.01f);
    if (length <= 0.0f) return 1.0f;
    const float dy = direction.y, y = from.y;
    if (std::abs(dy) < 1e-4f) return std::exp(-density * length * std::exp(-std::max(y - base, 0.0f) / fall));
    // the part below the base height is even, the part above thins out
    const float cross = (base - y) / dy;  // where the ray passes the base height
    const float firstPart = std::clamp(cross, 0.0f, length);
    const float below = dy > 0.0f ? firstPart : length - firstPart;
    const float a = dy > 0.0f ? firstPart : 0.0f, b = dy > 0.0f ? length : firstPart;  // the part above
    float depth = density * below;
    if (b > a) depth += density * fall / dy * (std::exp(-(y + dy * a - base) / fall) - std::exp(-(y + dy * b - base) / fall));
    return std::exp(-std::max(depth, 0.0f));
}

// ================================================================================== resources

bool LensLight::init(rhi::Device& context, PostProcess* post) {
    ctx_ = &context;
    post_ = post;
    return post_ != nullptr;
}

void LensLight::shutdown() {
    if (!ctx_) return;
    for (auto& [key, p] : pipelines_)
        if (p) ctx_->destroyPipeline(p);
    pipelines_.clear();
    if (post_)
        for (FrameBuffers& f : frames_) {
            for (PostProcess::Buffer& b : f.buffers) post_->destroyBuffer(b);
            f = {};
        }
    ctx_ = nullptr;
    post_ = nullptr;
}

void LensLight::prewarm(rhi::Format color) {
    if (!post_) return;
    for (const char* e : {"lens.csShaftMask", "lens.csShaftBlur", "lens.csFlareVisibility"}) post_->computePipeline(e);
    post_->graphicsPipeline("lens.psFlareApply", color);
    additive("post", "vsPost", "psShafts", color);
    additive("lens", "vsFlare", "psFlare", rhi::Format::RGBA16Float);
}

rhi::Pipeline LensLight::additive(const char* vertexFile, const char* vertex, const char* fragment, rhi::Format format) {
    const std::string key = std::string(fragment) + "/" + std::to_string(static_cast<int>(format));
    if (auto it = pipelines_.find(key); it != pipelines_.end()) return it->second;
    rhi::ShaderModule vs = post_->module(std::string(vertexFile) + "." + vertex), ps = post_->module(std::string("lens.") + fragment);
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pci;
        pci.vertex = vs;
        pci.vertexEntry = vertex;
        pci.fragment = ps;
        pci.fragmentEntry = fragment;
        pci.topology = rhi::Topology::TriangleList;
        pci.cull = rhi::CullMode::None;
        pci.samples = 1;
        rhi::BlendState blend;
        blend.enable = true;
        blend.srcColor = rhi::BlendFactor::One;
        blend.dstColor = rhi::BlendFactor::One;
        blend.colorOp = rhi::BlendOp::Add;
        blend.srcAlpha = rhi::BlendFactor::Zero;
        blend.dstAlpha = rhi::BlendFactor::One;
        blend.alphaOp = rhi::BlendOp::Add;
        blend.writeMask = rhi::kColorAll;
        pci.blend = std::span<const rhi::BlendState>(&blend, 1);
        pci.colorFormats = std::span<const rhi::Format>(&format, 1);
        pci.layout = post_->layout_;
        if (!(pipeline = ctx_->createGraphicsPipeline(pci))) logError("lens effects: the pipeline of {} failed", fragment);
    }
    pipelines_[key] = pipeline;
    return pipeline;
}

const PostProcess::Buffer* LensLight::upload(uint32_t frameIndex, const std::vector<float>& data) {
    FrameBuffers& f = frames_[frameIndex];
    if (f.frame != ctx_->frameNumber()) {
        f.frame = ctx_->frameNumber();
        f.used = 0;
    }
    if (f.used == f.buffers.size()) f.buffers.emplace_back();
    PostProcess::Buffer& b = f.buffers[f.used];
    const size_t bytes = data.size() * sizeof(float);
    if (b.size < bytes) {
        post_->destroyBuffer(b);
        if (!post_->createBuffer(b, "Lens Flares", std::max<size_t>(bytes * 3 / 2, 4096), rhi::buffer_usage::Storage, true)) return nullptr;
    }
    ++f.used;
    std::memcpy(b.mapped, data.data(), bytes);
    ctx_->flush(b.buffer, 0, bytes);
    return &b;
}

// ================================================================================== light shafts

void LensLight::recordShafts(const Frame& f, RGTexture color) {
    const LightShaftsSettings& s = f.env->lightShafts;
    const SceneLighting& l = *f.lighting;
    if (!post_ || s.intensity <= 0.0f || l.sunIntensity <= 0.0f || !color || !f.depth) return;
    RenderGraph& g = *f.graph;
    const RGTextureDesc full = g.desc(color);
    const float aspect = static_cast<float>(full.width) / static_cast<float>(full.height);
    const Vec3 sun = normalize(l.sunDirection);
    float u, v;
    if (!projectDirection(f.viewProj, sun, u, v)) return;
    const float fade = 1.0f - smoothstep(0.0f, 0.75f, outside(u, v, aspect));
    const Vec3 air = f.sunTransmittance;
    const float strength = l.sunIntensity * f.preExposure * s.intensity * fade;
    const Vec3 light{l.sunColor[0] * air.x * s.tint[0] * strength, l.sunColor[1] * air.y * s.tint[1] * strength, l.sunColor[2] * air.z * s.tint[2] * strength};
    if (largest(light) <= 1e-6f) return;
    const rhi::Pipeline mask = post_->computePipeline("lens.csShaftMask"), blur = post_->computePipeline("lens.csShaftBlur");
    const rhi::Pipeline apply = additive("post", "vsPost", "psShafts", full.format);
    if (!mask || !blur || !apply) return;
    ME_PROFILE_SCOPE("Render: light shafts");
    RGGroup group(g, "Light Shafts");
    post_->beginFrame(f.frameIndex);

    const RGTextureDesc depthDesc = g.desc(f.depth);
    const uint32_t w = std::max((full.width + 3) / 4, 1u), h = std::max((full.height + 3) / 4, 1u);
    LensParams p{};
    const Mat4 inv = inverse(f.viewProj);
    std::memcpy(p.invViewProj, inv.m, sizeof(p.invViewProj));
    p.camera[0] = f.cameraPosition.x;
    p.camera[1] = f.cameraPosition.y;
    p.camera[2] = f.cameraPosition.z;
    size4(p.target, w, h);
    size4(p.source, depthDesc.width, depthDesc.height);
    p.sun[0] = u;
    p.sun[1] = v;
    p.sun[3] = f.clouds ? 1.0f : 0.0f;
    p.sunDirection[0] = sun.x;
    p.sunDirection[1] = sun.y;
    p.sunDirection[2] = sun.z;
    p.sunDirection[3] = std::clamp(s.anisotropy, 0.0f, 0.95f);
    p.sunLight[0] = light.x;
    p.sunLight[1] = light.y;
    p.sunLight[2] = light.z;
    p.sunLight[3] = 1.0f / std::max(s.hazeDistance, 1.0f);
    p.shafts[0] = std::max(s.range, 0.0f);
    const float length = std::clamp(s.length, 0.0f, 1.0f);

    PostProcess* kit = post_;
    const uint32_t frameIndex = f.frameIndex;
    const RGTexture depth = f.depth, clouds = f.clouds;
    const auto compute = [&](const char* name, rhi::Pipeline pipeline, RGTexture a, RGTexture b2, RGTexture out) {
        rhi::Buffer ub;
        uint64_t uo;
        if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return false;
        g.addPass(name, RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.read(a);
            if (b2) b.read(b2);
            b.write(out);
            return [=](RGContext& c) {
                const rhi::ResourceSet set = kit->allocateSet(frameIndex);
                if (!set) return;
                PostProcess::SetBindings sb;
                sb.uniform = ub;
                sb.uniformOffset = uo;
                sb.uniformSize = sizeof(LensParams);
                sb.textures[0] = c.view(a);
                if (b2) sb.textures[1] = c.view(b2);
                sb.storage = c.view(out);
                kit->writeSet(set, sb);
                c.cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
                c.cmd.bindSets(rhi::BindPoint::Compute, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
                c.cmd.dispatch((w + 7) / 8, (h + 7) / 8, 1);
            };
        });
        return true;
    };
    const RGTextureDesc small{w, h, rhi::Format::RGBA16Float};
    RGTexture open = g.createTexture("Light Shafts: Sky", small);
    if (!compute("Light Shafts: Sky", mask, depth, clouds, open)) return;
    float step = length / 512.0f;
    for (int i = 0; i < 3; ++i, step *= 8.0f) {
        p.sun[2] = step;
        const RGTexture next = g.createTexture("Light Shafts", small);
        if (!compute("Light Shafts: Blur", blur, open, {}, next)) return;
        open = next;
    }
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    g.addPass("Light Shafts", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.read(open);
        b.setColor(0, color, RGLoad::Load);
        return [=](RGContext& c) {
            const rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(LensParams);
            sb.textures[0] = c.view(depth);
            sb.textures[1] = c.view(open);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Graphics, apply);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
}

// ================================================================================== lens flares

void LensLight::collectSources(const Frame& f) {
    const LensFlareSettings& s = f.env->lensFlare;
    const SceneLighting& l = *f.lighting;
    const RGTextureDesc d = f.graph->desc(f.depth);
    const float aspect = static_cast<float>(d.width) / static_cast<float>(d.height);
    const float reach = std::max(s.reach, 0.0f), pixel = 1.0f / static_cast<float>(d.height);
    constexpr float kFaint = 0.0005f;  // of what the screen shows as white: not seen
    sources_.clear();
    std::shared_ptr<const LensFlareLook> own;
    bool ownAsked = false;
    const auto lookOf = [&](const LightFlare& flare) {
        if (flare.look) return lensFlareLook(flare.look);
        if (!ownAsked) own = lensFlareLook(s.look);
        ownAsked = true;
        return own;
    };
    const auto add = [&](Source src, const LightFlare& flare, float outsideBy) {
        src.strength = reach > 0.0f ? 1.0f - smoothstep(0.0f, reach, outsideBy) : outsideBy > 0.0f ? 0.0f : 1.0f;
        src.light = src.light * (std::max(s.intensity, 0.0f) * f.preExposure * (flare.set ? flare.intensity : 1.0f));
        if (src.strength <= 0.0f || largest(src.light) <= 0.0f) return;
        src.look = lookOf(flare);
        if (!src.look) return;
        src.score = largest(src.light) * src.strength * brightest(*src.look);
        if (!(src.score > kFaint)) return;
        src.strength *= smoothstep(kFaint, 2.0f * kFaint, src.score);
        sources_.push_back(std::move(src));
    };
    const auto wanted = [&](const LightFlare& flare) { return flare.set ? flare.intensity > 0.0f : s.lights == 0; };
    const auto addSun = [&](const Vec3& towards, const float color[3], float lux, const Vec3& air, float diskDegrees, const LightFlare& flare) {
        if (lux <= 0.0f || s.sun <= 0.0f || !wanted(flare)) return;
        Source src;
        src.sky = true;
        if (!projectDirection(f.viewProjNoJitter, towards, src.u, src.v)) return;
        src.radius = std::max(std::tan(std::max(diskDegrees, 0.0f) * kTwoPi / 720.0f) * f.focal, 2.0f * pixel);
        const float through = lux * s.sun * fogTransmittance(f.env->fog, f.cameraPosition, towards, 1e9f);
        src.light = {color[0] * air.x * through, color[1] * air.y * through, color[2] * air.z * through};
        add(std::move(src), flare, outside(src.u, src.v, aspect));
    };
    addSun(normalize(l.sunDirection), l.sunColor, l.sunIntensity, f.sunTransmittance, f.env->physicalSky.sunDiskSize, l.sunFlare);
    for (const SceneLight& light : l.lights) {
        if (light.type == LightType::Directional) {
            addSun(light.direction * -1.0f, light.color, light.intensity, {1, 1, 1}, 0.5f, light.flare);
            continue;
        }
        if (s.lamps <= 0.0f || !wanted(light.flare)) continue;
        const Vec3 position = light.position, away = position - f.cameraPosition;
        const float distance = std::sqrt(dot(away, away));
        if (distance < 1e-3f) continue;
        Source src;
        float raw;
        if (!projectToScreen(f.viewProjNoJitter, position, src.u, src.v, raw)) continue;
        const float beyond = outside(src.u, src.v, aspect);
        if (beyond > reach) continue;
        const float lux = lampIlluminance(light, away * -1.0f) * s.lamps;
        if (lux <= 0.0f) continue;
        // what is more than the lamp's size in front of its middle covers it
        const float size = light.flare.set ? std::max(light.flare.size, 0.01f) : 0.1f;
        const bool area = light.type == LightType::Rect || light.type == LightType::Disc;
        const float extent = area ? 0.5f * std::max(light.width, light.type == LightType::Rect ? light.height : light.width) : 0.5f * size;
        float near = 1.0f, nu, nv;
        const float back = std::max(size, 0.002f * distance);
        if (back < distance && projectToScreen(f.viewProjNoJitter, position - away * (back / distance), nu, nv, raw)) near = raw;
        src.covered = near;
        src.radius = std::clamp(extent / distance * f.focal, 1.5f * pixel, 0.25f);
        const float through = lux * fogTransmittance(f.env->fog, f.cameraPosition, away * (1.0f / distance), distance);
        src.light = {light.color[0] * through, light.color[1] * through, light.color[2] * through};
        add(std::move(src), light.flare, beyond);
    }
    const size_t most = static_cast<size_t>(std::max(s.maxLights, 0));
    if (sources_.size() > most) {
        std::stable_sort(sources_.begin(), sources_.end(), [](const Source& a, const Source& b) { return a.score > b.score; });
        // the last ones fade before another light takes their place
        const float next = sources_[most].score;
        sources_.resize(most);
        for (Source& src : sources_) src.strength *= smoothstep(1.0f, 1.5f, src.score / std::max(next, 1e-12f));
    }
}

RGTexture LensLight::recordFlares(const Frame& f, RGTexture color) {
    const LensFlareSettings& s = f.env->lensFlare;
    if (!post_ || s.intensity <= 0.0f || !color || !f.depth) return color;
    collectSources(f);
    if (sources_.empty()) return color;
    RenderGraph& g = *f.graph;
    const RGTextureDesc full = g.desc(color);
    const rhi::Pipeline see = post_->computePipeline("lens.csFlareVisibility"), draw = additive("lens", "vsFlare", "psFlare", rhi::Format::RGBA16Float);
    const rhi::Pipeline apply = post_->graphicsPipeline("lens.psFlareApply", full.format);
    if (!see || !draw || !apply) return color;
    ME_PROFILE_SCOPE("Render: lens flares");
    RGGroup group(g, "Lens Flares");
    const uint32_t w = std::max((full.width + 1) / 2, 1u), h = std::max((full.height + 1) / 2, 1u);
    const float aspect = static_cast<float>(full.width) / static_cast<float>(full.height);

    // ---- what the shaders read: the lights, then the elements, those of one texture together
    struct Element {
        uint32_t source;
        const LensFlareElement* e;
    };
    struct Batch {
        rhi::TextureView texture;
        uint32_t width = 1, height = 1, first = 0, count = 0;
        std::vector<Element> elements;
    };
    std::map<uint64_t, Batch> batches;
    for (uint32_t i = 0; i < sources_.size(); ++i)
        for (const LensFlareElement& e : sources_[i].look->elements) {
            if (!e.enabled || e.intensity <= 0.0f || e.size <= 0.0f) continue;
            const bool textured = e.shape == static_cast<int32_t>(LensFlareShape::Texture);
            Batch& b = batches[textured ? e.texture : 0];
            if (textured && !b.texture) {
                if (e.texture && f.texture) b.texture = f.texture(e.texture, &b.width, &b.height);
                if (!b.texture) continue;
            }
            b.elements.push_back({i, &e});
        }
    records_.clear();
    const auto put = [&](float a, float b, float c, float d) { records_.insert(records_.end(), {a, b, c, d}); };
    for (const Source& src : sources_) {
        put(src.u, src.v, src.covered, src.radius);
        put(src.strength, src.sky ? 1.0f : 0.0f, 0, 0);
    }
    const float scale = std::max(s.scale, 0.0f);
    uint32_t count = 0;
    for (auto& [asset, b] : batches) {
        b.first = count;
        for (const Element& element : b.elements) {
            const LensFlareElement& e = *element.e;
            const Source& src = sources_[element.source];
            const LensFlareLook& look = *src.look;
            // in heights of the picture, from its middle
            const float sx = (src.u - 0.5f) * aspect, sy = src.v - 0.5f;
            const float x = sx * (1.0f - e.position), y = sy * (1.0f - e.position);
            const float halfW = e.size * scale * std::max(e.stretch, 1e-3f), halfH = e.size * scale;
            const float line = std::atan2(-sy, -sx);
            const float angle = e.rotation * kTwoPi / 360.0f + (e.turnsWithLine ? line : 0.0f);
            const float co = std::cos(angle), si = std::sin(angle);
            const auto local = [&](float px, float py, float& lx, float& ly) {
                lx = (px * co + py * si) / halfW;
                ly = (-px * si + py * co) / halfH;
            };
            float shiftX, shiftY, clipX, clipY;
            local(-sx * e.colorPosition, -sy * e.colorPosition, shiftX, shiftY);
            local(sx * (e.position - e.clipPosition), sy * (e.position - e.clipPosition), clipX, clipY);
            const float spread = 1.0f + 0.5f * std::abs(e.colorSize);
            float reachX = spread + 0.5f * std::abs(shiftX), reachY = spread + 0.5f * std::abs(shiftY);
            const auto shape = static_cast<LensFlareShape>(e.shape);
            const float softness = std::clamp(e.softness, 0.0f, 1.0f);
            if (shape == LensFlareShape::Streak) reachY = std::min(3.0f * std::max(softness, 1e-4f) * spread, 1.0f) + 0.5f * std::abs(shiftY);
            const float mip = shape == LensFlareShape::Texture
                                  ? std::max(std::log2(static_cast<float>(b.height) / std::max(2.0f * halfH * static_cast<float>(h), 1.0f)), 0.0f)
                                  : 0.0f;
            put(x / aspect + 0.5f, y + 0.5f, halfW, halfH);
            put(co, si, static_cast<float>(e.shape), static_cast<float>(element.source));
            put(src.light.x * e.intensity * e.color[0], src.light.y * e.intensity * e.color[1], src.light.z * e.intensity * e.color[2], softness);
            put(std::clamp(e.hollow, 0.0f, 1.0f), static_cast<float>(look.blades), std::clamp(look.bladeRoundness, 0.0f, 1.0f), look.bladeRotation * kTwoPi / 360.0f);
            put(shiftX, shiftY, e.colorSize, shape == LensFlareShape::Ghost ? e.clipSize * scale : 0.0f);
            put(clipX, clipY, reachX, reachY);
            put(mip, 0, 0, 0);
            ++count;
        }
        b.count = count - b.first;
    }
    if (!count) return color;
    post_->beginFrame(f.frameIndex);
    const PostProcess::Buffer* uploaded = upload(f.frameIndex, records_);
    if (!uploaded) return color;
    const RGTextureDesc depthDesc = g.desc(f.depth);
    LensParams p{};
    size4(p.target, w, h);
    size4(p.source, depthDesc.width, depthDesc.height);
    p.sun[3] = f.clouds ? 1.0f : 0.0f;
    p.flares[0] = static_cast<float>(sources_.size());
    p.flares[1] = aspect;
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(f.frameIndex, &p, sizeof(p), ub, uo)) return color;

    PostProcess* kit = post_;
    const uint32_t frameIndex = f.frameIndex;
    const rhi::Buffer records = uploaded->buffer;
    const RGTexture depth = f.depth, clouds = f.clouds;
    PostProcess::SetBindings common;
    common.uniform = ub;
    common.uniformOffset = uo;
    common.uniformSize = sizeof(LensParams);
    common.histogram = records;
    RGBuffer seen;
    const uint32_t lights = static_cast<uint32_t>(sources_.size());
    g.addPass("Lens Flare: Visibility", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        if (clouds) b.read(clouds);
        seen = b.createBuffer("Lens Flare: Visibility", lights * 16ull);
        b.write(seen);
        const RGBuffer out = seen;
        return [=](RGContext& c) {
            const rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb = common;
            sb.textures[0] = c.view(depth);
            if (clouds) sb.textures[1] = c.view(clouds);
            sb.exposure = c.buffer(out);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Compute, see);
            c.cmd.bindSets(rhi::BindPoint::Compute, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.dispatch((lights + 15) / 16, 1, 1);
        };
    });
    const RGTexture flares = g.createTexture("Lens Flares", {w, h, rhi::Format::RGBA16Float, 1, 1, 1, rhi::VisualizeHint::HdrColor});
    struct Draw {
        rhi::TextureView texture;
        uint32_t first, count;
    };
    std::vector<Draw> draws;
    for (const auto& [asset, b] : batches)
        if (b.count) draws.push_back({b.texture, b.first, b.count});
    g.addPass("Lens Flares", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(seen);
        b.setColor(0, flares, RGLoad::Clear, {0, 0, 0, 0});
        const RGBuffer in = seen;
        return [=](RGContext& c) {
            c.cmd.bindPipeline(rhi::BindPoint::Graphics, draw);
            for (const Draw& d : draws) {
                const rhi::ResourceSet set = kit->allocateSet(frameIndex);
                if (!set) return;
                PostProcess::SetBindings sb = common;
                sb.textures[0] = d.texture;
                sb.exposure = c.buffer(in);
                kit->writeSet(set, sb);
                c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
                const float push[8] = {static_cast<float>(d.first)};
                c.cmd.pushConstants(kit->layout_, rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex, 0, sizeof(push), push);
                c.cmd.draw(6, d.count, 0, 0);
            }
        };
    });
    const RGTexture out = g.createTexture("Camera Color (flares)", full);
    g.addPass("Lens Flare: Apply", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(flares);
        b.setColor(0, out, RGLoad::DontCare);
        return [=](RGContext& c) {
            const rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb = common;
            sb.textures[0] = c.view(color);
            sb.textures[1] = c.view(flares);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Graphics, apply);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
    return out;
}

}  // namespace me::render

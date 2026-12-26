#include "ImpostorRenderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/render/ScreenEffects.h"

namespace me::render {
namespace {

// Must match ImpostorInstance / ImpostorParams in shaders/impostor.slang.
struct InstanceGpu {
    float position[3], scale;
    float rotation[4];
    uint32_t color;
    float order;
};
static_assert(sizeof(InstanceGpu) == 40);
struct ParamsGpu {
    float origin[4], model[4], params[4], camera[4];
};

constexpr uint32_t kSetsPerPool = 32;
constexpr rhi::Format kPictureFormat = rhi::Format::RGBA8Unorm;
constexpr float kMargin = 1.06f;  // (what lies around a model in its picture: small copies do not mix it with the next one)

void writeInstance(const PlantInstance& p, uint8_t* out) {
    const InstanceGpu one{{p.position.x, p.position.y, p.position.z}, p.scale, {p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w}, p.color, p.order};
    std::memcpy(out, &one, sizeof(one));
}

// The camera of a picture from direction d (impostor.slang: directionOf, basis).
Vec3 pictureDirection(uint32_t x, uint32_t y) {
    const float gx = 2.0f * static_cast<float>(x) / static_cast<float>(ImpostorRenderer::kViews - 1) - 1.0f;
    const float gy = 2.0f * static_cast<float>(y) / static_cast<float>(ImpostorRenderer::kViews - 1) - 1.0f;
    const float px = (gx + gy) * 0.5f, pz = (gx - gy) * 0.5f;
    return normalize(Vec3{px, 1.0f - std::abs(px) - std::abs(pz), pz});
}

Mat4 pictureView(Vec3 d, Vec3 center, float distance) {
    const float l = std::sqrt(d.x * d.x + d.z * d.z);
    const Vec3 right = l > 1e-3f ? Vec3{d.z / l, 0.0f, -d.x / l} : Vec3{1.0f, 0.0f, 0.0f}, up = cross(d, right), eye = center + d * distance;
    Mat4 v = Mat4::identity();
    const Vec3 rows[3] = {right, up, d};
    for (int r = 0; r < 3; ++r) {
        v.m[0][r] = rows[r].x;
        v.m[1][r] = rows[r].y;
        v.m[2][r] = rows[r].z;
        v.m[3][r] = -dot(rows[r], eye);
    }
    return v;
}

uint64_t keyOf(const SceneRenderer& renderer, const std::vector<DrawItem>& parts) {
    uint64_t h = 1469598103934665603ull;
    const auto add = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    for (const DrawItem& p : parts) {
        add(renderer.meshSerial(p.mesh));
        add(p.material);
        add(p.firstIndex);
        add(p.indexCount);
    }
    return h;
}

std::vector<ImpostorRenderer*>& all() {
    static std::vector<ImpostorRenderer*> list;  // the thread that draws only
    return list;
}

}  // namespace

ImpostorRenderer::ImpostorRenderer() : plants_("Impostors", sizeof(InstanceGpu), writeInstance) {}
ImpostorRenderer::~ImpostorRenderer() { std::erase(all(), this); }

ImpostorRenderer* ImpostorRenderer::of(const SceneRenderer& renderer) {
    for (ImpostorRenderer* r : all())
        if (r->renderer_ == &renderer) return r;
    return nullptr;
}

bool ImpostorRenderer::init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) {
    device_ = &renderer.device();
    post_ = in.post;
    if (!post_ || !in.frameSetLayout || !post_->module("impostor.vsImpostor") || !post_->module("impostor.psImpostor") || !post_->module("impostorpack.psPack")) {
        if (error) *error = "impostor shaders (impostor.*.spv, impostorpack.*.spv)";
        return false;
    }
    using rhi::ResourceType;
    constexpr rhi::ShaderStages both = rhi::shader_stage::Vertex | rhi::shader_stage::Fragment;
    const rhi::ResourceBinding drawing[3] = {{0, ResourceType::UniformBuffer, 1, both, {}},
                                             {1, ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, {}},
                                             {2, ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, {}}};
    const rhi::ResourceBinding packing[3] = {{0, ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, {}},
                                             {1, ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, {}},
                                             {2, ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, {}}};
    setLayout_ = device_->createSetLayout(drawing);
    packSetLayout_ = device_->createSetLayout(packing);
    const rhi::ResourceSetLayout sets[2] = {in.frameSetLayout, setLayout_};
    if (setLayout_) layout_ = device_->createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2)});
    if (packSetLayout_) packLayout_ = device_->createPipelineLayout({std::span<const rhi::ResourceSetLayout>(&packSetLayout_, 1)});
    if (!layout_ || !packLayout_) {
        if (error) *error = "impostor layouts";
        return false;
    }
    plants_.init(*device_);
    renderer_ = &renderer;
    all().push_back(this);
    return true;
}

void ImpostorRenderer::shutdown() {
    std::erase(all(), this);
    if (!device_) return;
    invalidate();
    plants_.shutdown();
    for (Frame& f : frames_) {
        for (const rhi::ResourceSetPool p : f.pools) device_->destroySetPool(p);
        f = Frame{};
    }
    for (const auto& [key, p] : pipelines_)
        if (p) device_->destroyPipeline(p);
    pipelines_.clear();
    lean_.destroy(*device_);
    for (rhi::Pipeline& p : packPipelines_) {
        if (p) device_->destroyPipeline(p);
        p = {};
    }
    if (layout_) device_->destroyPipelineLayout(layout_);
    if (packLayout_) device_->destroyPipelineLayout(packLayout_);
    if (setLayout_) device_->destroySetLayout(setLayout_);
    if (packSetLayout_) device_->destroySetLayout(packSetLayout_);
    layout_ = packLayout_ = {};
    setLayout_ = packSetLayout_ = {};
    scenes_.clear();
    renderer_ = nullptr;
    post_ = nullptr;
    device_ = nullptr;
}

// ================================================================================ the pictures

void ImpostorRenderer::free(Pictures& p) {
    if (p.color.image) renderer_->destroyImageLater(p.color);
    if (p.normal.image) renderer_->destroyImageLater(p.normal);
    p.color = p.normal = {};
    p.ready = false;
}

void ImpostorRenderer::invalidate() {
    for (auto& [key, p] : pictures_) free(p);
    pictures_.clear();
}

ImpostorRenderer::Model ImpostorRenderer::model(const std::vector<DrawItem>& parts) {
    if (!renderer_ || parts.empty()) return {};
    for (const DrawItem& p : parts)
        if (p.mesh == GpuResources::kMeshLoading || p.mesh == GpuResources::kMeshNone || renderer_->isErrorMesh(p.mesh)) return {};
    const uint64_t key = keyOf(*renderer_, parts);
    Pictures& p = pictures_[key];
    p.used = device_->frameNumber();
    if (p.parts.empty()) {
        p.parts = parts;
        Vec3 mn{INFINITY, INFINITY, INFINITY}, mx{-INFINITY, -INFINITY, -INFINITY};
        for (const DrawItem& part : parts) {
            Vec3 a, b;
            renderer_->meshBounds(part.mesh, a, b);
            mn = {std::min(mn.x, a.x), std::min(mn.y, a.y), std::min(mn.z, a.z)};
            mx = {std::max(mx.x, b.x), std::max(mx.y, b.y), std::max(mx.z, b.z)};
        }
        p.center = (mn + mx) * 0.5f;
        p.radius = 0.5f * std::sqrt(lengthSq(mx - mn)) * kMargin;
        p.failed = !(p.radius > 1e-4f) || !std::isfinite(p.radius);
    }
    if (!p.ready || p.failed) return {};
    return {key, p.center, p.radius};
}

rhi::ResourceSet ImpostorRenderer::allocateSet(uint32_t frameIndex, rhi::ResourceSetLayout layout) {
    Frame& f = frames_[frameIndex];
    for (;;) {
        bool fresh = false;
        if (f.pool == f.pools.size()) {
            const rhi::PoolSize sizes[2] = {{rhi::ResourceType::UniformBuffer, kSetsPerPool}, {rhi::ResourceType::CombinedTextureSampler, kSetsPerPool * 3}};
            const rhi::ResourceSetPool pool = device_->createSetPool(kSetsPerPool, sizes);
            if (!pool) return {};
            f.pools.push_back(pool);
            fresh = true;
        }
        if (const rhi::ResourceSet set = device_->allocateSet(f.pools[f.pool], layout)) return set;
        if (fresh) return {};
        ++f.pool;
    }
}

rhi::Pipeline ImpostorRenderer::packPipeline(bool shrink) {
    rhi::Pipeline& p = packPipelines_[shrink ? 1 : 0];
    if (p) return p;
    const char* entry = shrink ? "psShrink" : "psPack";
    rhi::GraphicsPipelineDesc d;
    d.vertex = post_->module("impostorpack.vsPicture");
    d.vertexEntry = "vsPicture";
    d.fragment = post_->module(std::string("impostorpack.") + entry);
    d.fragmentEntry = entry;
    if (!d.vertex || !d.fragment) return {};
    d.topology = rhi::Topology::TriangleList;
    d.cull = rhi::CullMode::None;
    rhi::BlendState blend[2];
    blend[0].writeMask = blend[1].writeMask = rhi::kColorAll;
    const rhi::Format formats[2] = {kPictureFormat, kPictureFormat};
    d.blend = blend;
    d.colorFormats = formats;
    d.layout = packLayout_;
    d.name = shrink ? "Impostors: smaller pictures" : "Impostors: pictures";
    return p = device_->createGraphicsPipeline(d);
}

void ImpostorRenderer::take(const ExtensionFrame& f, uint64_t key, Pictures& p) {
    constexpr uint32_t size = kViews * kTile;
    SceneRenderer::SurfacePicture picture;
    picture.items = p.parts;
    picture.width = picture.height = size;
    for (uint32_t y = 0; y < kViews; ++y)
        for (uint32_t x = 0; x < kViews; ++x) {
            const Vec3 d = pictureDirection(x, y);
            SceneRenderer::SurfacePicture::View v;
            v.view = pictureView(d, p.center, 2.0f * p.radius);
            v.nearPlane = 0.5f * p.radius;
            v.farPlane = 3.5f * p.radius;
            v.projection = orthographic(-p.radius, p.radius, -p.radius, p.radius, v.nearPlane, v.farPlane);
            v.x = x * kTile;
            v.y = y * kTile;
            v.width = v.height = kTile;
            picture.views.push_back(v);
        }
    constexpr rhi::TextureUsage usage = rhi::texture_usage::ColorAttachment | rhi::texture_usage::Sampled;
    if (!packPipeline(false) || !packPipeline(true) ||
        !renderer_->createImage(p.color, "Impostors: color", kPictureFormat, usage, rhi::aspect::Color, size, size, kMips) ||
        !renderer_->createImage(p.normal, "Impostors: normal", kPictureFormat, usage, rhi::aspect::Color, size, size, kMips) ||
        !renderer_->recordSurfaces(picture)) {  // (no G-buffer stage: the model is drawn at any distance)
        free(p);
        p.failed = true;
        return;
    }
    f.graph->addPass("Impostor Pictures", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
        b.sideEffects();
        for (const RGTexture t : picture.targets) b.read(t);
        return [this, key, frame = f.frameIndex, from = std::to_array(picture.targets)](RGContext& c) {
            const auto it = pictures_.find(key);
            if (it == pictures_.end() || !it->second.color.image) return;
            const RGTexture targets[3] = {from[0], from[1], from[2]};
            pack(c, it->second, targets, frame);
        };
    });
    p.ready = true;
}

void ImpostorRenderer::pack(RGContext& c, const Pictures& p, const RGTexture (&from)[3], uint32_t frameIndex) {
    const rhi::Texture images[2] = {p.color.image, p.normal.image};
    const rhi::Sampler sampler = renderer_->samplerFor(SamplerFilter::Point, SamplerWrap::Clamp);
    const auto barrier = [&](uint32_t mip, bool write) {
        rhi::TextureBarrier b[2];
        for (int i = 0; i < 2; ++i) {
            b[i].texture = images[i];
            b[i].srcStages = write ? rhi::stage::None : rhi::stage::ColorAttachmentOutput;
            b[i].srcAccess = write ? rhi::access::None : rhi::access::ColorAttachmentWrite;
            b[i].dstStages = write ? rhi::stage::ColorAttachmentOutput : rhi::stage::FragmentShader;
            b[i].dstAccess = write ? rhi::access::ColorAttachmentWrite : rhi::access::ShaderSampledRead;
            b[i].oldLayout = write ? rhi::Layout::Undefined : rhi::Layout::ColorAttachment;
            b[i].newLayout = write ? rhi::Layout::ColorAttachment : rhi::Layout::ShaderReadOnly;
            b[i].baseMip = mip;
            b[i].mipCount = 1;
        }
        c.cmd.barrier(b);
    };
    rhi::TextureView views[2], before[2];
    for (uint32_t mip = 0; mip < kMips; ++mip) {
        const uint32_t size = (kViews * kTile) >> mip;
        for (int i = 0; i < 2; ++i) {
            before[i] = views[i];
            rhi::ViewDesc vd;
            vd.aspect = rhi::aspect::Color;
            vd.baseMip = mip;
            vd.mipCount = 1;
            views[i] = device_->createView(images[i], vd);
        }
        const rhi::ResourceSet set = allocateSet(frameIndex, packSetLayout_);
        if (!set || !views[0] || !views[1]) return;
        rhi::ResourceWrite writes[3];
        for (uint32_t i = 0; i < 3; ++i)
            writes[i] = rhi::textureWrite(i, rhi::ResourceType::CombinedTextureSampler, mip == 0 ? c.view(from[i]) : before[std::min(i, 1u)], rhi::Layout::ShaderReadOnly, sampler);
        device_->updateSet(set, writes);
        barrier(mip, true);
        rhi::RenderingInfo ri;
        ri.width = ri.height = size;
        ri.colorCount = 2;
        for (int i = 0; i < 2; ++i) {
            ri.colors[i].view = views[i];
            ri.colors[i].load = rhi::LoadOp::Clear;
            ri.colorFormats[i] = kPictureFormat;
        }
        c.cmd.beginRendering(ri);
        c.cmd.setViewport({0.0f, 0.0f, static_cast<float>(size), static_cast<float>(size), 0.0f, 1.0f});
        c.cmd.setScissor({0, 0, size, size});
        c.cmd.bindPipeline(rhi::BindPoint::Graphics, packPipeline(mip > 0));
        c.cmd.bindSets(rhi::BindPoint::Graphics, packLayout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
        c.cmd.draw(3, 1, 0, 0);
        c.cmd.endRendering();
        barrier(mip, false);
        for (int i = 0; i < 2; ++i)
            if (before[i]) device_->destroyView(before[i]);  // (once the GPU is done with this frame)
    }
    for (const rhi::TextureView v : views) device_->destroyView(v);
}

// ================================================================================ the frame

void ImpostorRenderer::setScene(Scene scene) {
    const auto same = [&](const Scene& s) {
        return s.world == scene.world && s.cameras.size() == scene.cameras.size() &&
               std::equal(s.cameras.begin(), s.cameras.end(), scene.cameras.begin(), [](Vec3 a, Vec3 b) { return distanceSq(a, b) == 0.0f; });
    };
    std::erase_if(scenes_, same);
    if (scenes_.size() >= 8) scenes_.erase(scenes_.begin());  // (the Scene view, the Game view, previews)
    scenes_.push_back(std::move(scene));
}

bool ImpostorRenderer::prepare(const ExtensionFrame& in, const World* world) {
    sets_.clear();
    camera_.clear();
    cascades_.assign(in.cascades ? in.cascades->size() : 0, {});
    drawCalls_ = shadowDrawCalls_ = 0;
    instances_ = shadowInstances_ = 0;
    if (!renderer_ || !in.graph) return false;
    Frame& f = frames_[in.frameIndex];
    const uint64_t now = device_->frameNumber();
    if (f.frame != now) {
        f.frame = now;
        for (const rhi::ResourceSetPool p : f.pools) device_->resetSetPool(p);
        f.pool = 0;
    }
    post_->beginFrame(in.frameIndex);
    plants_.begin(in.frameIndex);

    // new pictures, one model a frame, once nothing it may need is on its way
    if (renderer_->loadingAssets() == 0)
        for (auto& [key, p] : pictures_)
            if (!p.ready && !p.failed) {
                bool sharp = true;  // (with texture streaming: as sharp as a picture shows them)
                for (const DrawItem& part : p.parts) sharp &= renderer_->materialTexturesAtLeast(part.material, 4 * kTile);
                if (!sharp) continue;
                take(in, key, p);
                break;
            }
    if (now % 64 == 0)
        std::erase_if(pictures_, [&](auto& p) {
            if (p.second.used + 1800 > now) return false;
            free(p.second);
            return true;
        });

    // what was left out for this camera
    const Vec3 eye = in.camera + in.origin;
    const Scene* scene = nullptr;
    for (const Scene& s : scenes_)
        if (s.world == world) {
            const bool mine = std::any_of(s.cameras.begin(), s.cameras.end(), [&](Vec3 c) { return distanceSq(c, eye) < 1e-4f; });
            if (mine || !scene) scene = &s;
        }
    if (!scene || scene->groups.empty()) return false;
    ME_PROFILE_SCOPE("Render: impostors");
    const Frustum frustum = Frustum::fromViewProj(in.viewProj, true);
    const rhi::Sampler sampler = renderer_->samplerFor(SamplerFilter::Trilinear, SamplerWrap::Clamp);
    for (const Group& g : scene->groups) {
        const auto it = pictures_.find(g.pictures);
        if (it == pictures_.end() || !it->second.ready) continue;  // (made anew: the models are back in the next frame)
        it->second.used = now;
        const Vec3 origin = g.origin - in.origin;
        const ParamsGpu p{{origin.x, origin.y, origin.z, g.reach},
                          {it->second.center.x, it->second.center.y, it->second.center.z, it->second.radius},
                          {g.density, g.wind, g.shadows, 0.0f},
                          {in.camera.x, in.camera.y, in.camera.z, 0.0f}};
        rhi::Buffer buffer;
        uint64_t offset = 0;
        const rhi::ResourceSet set = allocateSet(in.frameIndex, setLayout_);
        if (!set || !post_->uploadParams(in.frameIndex, &p, sizeof(p), buffer, offset)) break;
        const rhi::ResourceWrite writes[3] = {
            rhi::bufferWrite(0, rhi::ResourceType::UniformBuffer, buffer, offset, sizeof(p)),
            rhi::textureWrite(1, rhi::ResourceType::CombinedTextureSampler, it->second.color.view, rhi::Layout::ShaderReadOnly, sampler),
            rhi::textureWrite(2, rhi::ResourceType::CombinedTextureSampler, it->second.normal.view, rhi::Layout::ShaderReadOnly, sampler)};
        device_->updateSet(set, writes);
        const auto index = static_cast<uint32_t>(sets_.size());
        sets_.push_back(set);
        const auto casts = [&](size_t c) { return (*in.cascades)[c].render; };
        for (const Group::Cell& cell : g.cells) {
            const Vec3 mn = origin + cell.boundsMin, mx = origin + cell.boundsMax;
            const bool seen = frustum.intersectsBox(mn, mx, false);
            uint32_t shadows = 0;
            const float dx = std::max({mn.x - in.camera.x, in.camera.x - mx.x, 0.0f}), dz = std::max({mn.z - in.camera.z, in.camera.z - mx.z, 0.0f});
            if (dx * dx + dz * dz < g.shadows * g.shadows)
                for (size_t c = 0; c < cascades_.size(); ++c)
                    if (casts(c) && (*in.cascades)[c].frustum.intersectsBox(mn, mx, true)) shadows |= 1u << c;
            if (!seen && !shadows) continue;
            const PlantBuffers::Cell* gpu = plants_.cell(*cell.plants);
            if (!gpu) continue;
            const Draw d{index, gpu->buffer, 0, cell.count};
            if (seen) camera_.push_back(d);
            for (size_t c = 0; c < cascades_.size(); ++c)
                if (shadows >> c & 1u) cascades_[c].push_back(d);
        }
        if (!g.single.empty()) {
            Draw d{index, {}, 0, static_cast<uint32_t>(g.single.size())};
            if (uint8_t* out = plants_.temporary(g.single.size(), d.instances, d.offset)) {
                for (size_t i = 0; i < g.single.size(); ++i) writeInstance(g.single[i], out + i * sizeof(InstanceGpu));
                device_->flush(d.instances, d.offset, g.single.size() * sizeof(InstanceGpu));
                camera_.push_back(d);
                if (g.shadows > 0.0f)
                    for (size_t c = 0; c < cascades_.size(); ++c)
                        if (casts(c)) cascades_[c].push_back(d);
            }
        }
    }
    plants_.record(*in.graph);
    return !camera_.empty() || std::any_of(cascades_.begin(), cascades_.end(), [](const auto& c) { return !c.empty(); });
}

// ================================================================================ drawing

rhi::Pipeline ImpostorRenderer::drawPipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples) {
    const rhi::Pipeline full = pipeline(kind, color, depth, samples, false);
    if (kind != 0) return full;
    return post_->lean(lean_, full, "impostor.psImpostor",
                       [&](uint32_t without, rhi::PipelineMode mode) { return pipeline(kind, color, depth, samples, false, without, mode); });
}

rhi::Pipeline ImpostorRenderer::pipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples, bool depthClamp, uint32_t without, rhi::PipelineMode mode) {
    const uint64_t key = (uint64_t(kind) << 60) | (uint64_t(depthClamp) << 59) | (uint64_t(samples & 15) << 52) | (uint64_t(static_cast<uint32_t>(color)) << 24) |
                         static_cast<uint32_t>(depth);
    if (const auto it = pipelines_.find(key); without == 0 && it != pipelines_.end()) return it->second;
    static const char* const kFragment[3] = {"psImpostor", "psImpostorPrepass", "psImpostorShadow"};
    rhi::GraphicsPipelineDesc d;
    d.vertex = post_->module("impostor.vsImpostor");
    d.vertexEntry = "vsImpostor";
    d.fragment = post_->module(std::string("impostor.") + kFragment[kind], without);
    d.fragmentEntry = kFragment[kind];
    rhi::Pipeline pipeline = {};
    if (d.vertex && d.fragment) {
        const rhi::VertexBufferLayout binding{0, sizeof(InstanceGpu), rhi::VertexRate::Instance};
        const rhi::VertexAttribute attributes[4] = {{0, 0, rhi::Format::RGBA32Float, offsetof(InstanceGpu, position)},
                                                    {1, 0, rhi::Format::RGBA32Float, offsetof(InstanceGpu, rotation)},
                                                    {2, 0, rhi::Format::RGBA8Unorm, offsetof(InstanceGpu, color)},
                                                    {3, 0, rhi::Format::R32Float, offsetof(InstanceGpu, order)}};
        d.vertexBuffers = std::span<const rhi::VertexBufferLayout>(&binding, 1);
        d.vertexAttributes = attributes;
        d.topology = rhi::Topology::TriangleList;
        d.cull = rhi::CullMode::None;
        d.depthClamp = depthClamp;
        d.samples = std::max(1u, samples);
        d.depthTest = true;
        d.depthWrite = true;
        d.depthCompare = kind == 2 ? rhi::CompareOp::LessOrEqual : rhi::CompareOp::GreaterOrEqual;  // (the camera's depth is reversed)
        rhi::BlendState blend;
        blend.writeMask = rhi::kColorAll;
        const uint32_t colors = color != rhi::Format::Undefined ? 1 : 0;
        d.blend = std::span<const rhi::BlendState>(&blend, colors);
        d.colorFormats = std::span<const rhi::Format>(&color, colors);
        d.depthFormat = depth;
        d.layout = layout_;
        d.mode = mode;
        d.name = "Impostors";
        pipeline = device_->createGraphicsPipeline(d);
        if (!pipeline) logError("impostors: pipeline {} could not be created", kind);
    }
    if (without == 0) pipelines_[key] = pipeline;  // (a lean one: LeanForms keeps it)
    return pipeline;
}

void ImpostorRenderer::prewarm(const ExtensionPrewarm& p) {
    if (!layout_) return;
    packPipeline(false);
    packPipeline(true);
    if (p.color != rhi::Format::Undefined) pipeline(0, p.color, p.depth, p.samples, false);
    if (p.prepass) pipeline(1, ScreenEffects::kNormalFormat, p.depth, p.samples, false);
    if (p.shadowFormat != rhi::Format::Undefined) pipeline(2, rhi::Format::Undefined, p.shadowFormat, 1, p.depthClamp);
}

void ImpostorRenderer::draw(rhi::CommandList& cmd, const std::vector<Draw>& draws, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset) {
    if (cmd.capturing()) cmd.objectTag(0, 0, {}, "impostors");
    uint32_t bound = UINT32_MAX;
    for (const Draw& d : draws) {
        if (d.set != bound) {
            bound = d.set;
            const uint32_t offsets[2] = {frameOffset, materialOffset};
            const rhi::ResourceSet sets[2] = {frameSet, sets_[d.set]};
            cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(offsets, 2));
        }
        cmd.bindVertexBuffer(0, d.instances, d.offset);
        cmd.draw(6, d.count, 0, 0);
    }
}

void ImpostorRenderer::drawCamera(RGContext& c, const ExtensionDraw& d, int kind) {
    if (camera_.empty() || !d.frameSet) return;
    const rhi::Pipeline p = drawPipeline(kind, c.colorFormats[0], c.depthFormat, c.samples);
    if (!p) return;
    c.cmd.bindPipeline(rhi::BindPoint::Graphics, p);
    draw(c.cmd, camera_, d.frameSet, d.frameOffset, d.materialOffset);
    if (kind != 0) return;
    drawCalls_ += static_cast<uint32_t>(camera_.size());
    for (const Draw& i : camera_) instances_ += i.count;
}

void ImpostorRenderer::drawShadows(const ExtensionShadowDraw& d) {
    if (d.cascade < 0 || static_cast<size_t>(d.cascade) >= cascades_.size() || cascades_[static_cast<size_t>(d.cascade)].empty() || !d.casterSet) return;
    const rhi::Pipeline p = pipeline(2, rhi::Format::Undefined, d.depthFormat, 1, d.depthClamp);
    if (!p) return;
    const std::vector<Draw>& draws = cascades_[static_cast<size_t>(d.cascade)];
    d.cmd->bindPipeline(rhi::BindPoint::Graphics, p);
    draw(*d.cmd, draws, d.casterSet, d.frameOffset, d.materialOffset);
    shadowDrawCalls_ += static_cast<uint32_t>(draws.size());
    for (const Draw& i : draws) shadowInstances_ += i.count;
}

void ImpostorRenderer::addStats(RenderStats& stats) const {
    stats.drawCalls += drawCalls_;
    stats.instances += static_cast<uint32_t>(instances_);
    stats.triangles += instances_ * 2;
    stats.shadowDrawCalls += shadowDrawCalls_;
    stats.shadowTriangles += shadowInstances_ * 2;
}

}  // namespace me::render

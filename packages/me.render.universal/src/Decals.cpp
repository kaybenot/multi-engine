#include "Decals.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

#include "SceneRendererInternal.h"
#include "me/core/Log.h"
#include "me/render/Shadows.h"

namespace me::render {
namespace {

constexpr rhi::Format kFormat = rhi::Format::RGBA8Unorm;
constexpr rhi::Stages kReaders = rhi::stage::VertexShader | rhi::stage::FragmentShader | rhi::stage::ComputeShader;
enum Kind : uint32_t { kColor, kSurface, kEmission };

void set4(float out[4], float x, float y, float z, float w) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

void transition(rhi::CommandList& cmd, rhi::Texture texture, rhi::Layout from, rhi::Layout to, rhi::Stages srcStages, rhi::Access srcAccess, rhi::Stages dstStages,
                rhi::Access dstAccess, uint32_t baseLayer = 0, uint32_t layers = UINT32_MAX) {
    rhi::TextureBarrier b;
    b.texture = texture;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcStages = srcStages;
    b.srcAccess = srcAccess;
    b.dstStages = dstStages;
    b.dstAccess = dstAccess;
    b.baseLayer = baseLayer;
    b.layerCount = layers;
    cmd.barrier(b);
}

}  // namespace

// ================================================================================== resources

bool Decals::init(rhi::Device& context, PostProcess* post, std::string* error) {
    ctx_ = &context;
    post_ = post;
    maxLayers_ = context.caps().backend == rhi::Backend::WebGPU ? 256 : 2048;  // (layers every device has)
    rhi::TextureDesc td;
    td.format = kFormat;
    td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
    td.name = "Decals: placeholder";
    placeholder_ = ctx_->createTexture(td);
    rhi::ViewDesc vd;
    vd.type = rhi::ViewType::Tex2DArray;
    if (placeholder_) placeholderView_ = ctx_->createView(placeholder_, vd);
    if (!placeholderView_) {
        if (error) *error = "decals: no texture";
        return false;
    }
    ctx_->immediate([&](rhi::CommandList& cmd) {
        const float white[4] = {1, 1, 1, 1};
        transition(cmd, placeholder_, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0, rhi::stage::Clear, rhi::access::TransferWrite);
        cmd.clearColor(placeholder_, rhi::Layout::TransferDst, white, 0, 1, 0, 1);
        transition(cmd, placeholder_, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Clear, rhi::access::TransferWrite, rhi::stage::AllCommands,
                   rhi::access::ShaderSampledRead);
    });
    if (!post_ || !post_->computePipeline("decal.csDecalMap") || !post_->computePipeline("decal.csDecalMip")) {
        if (error) *error = post_ ? "shaders (decal.*)" : "no post-processing";
        return false;
    }
    ready_ = true;
    return true;
}

void Decals::destroyArray() {
    if (arrayView_) ctx_->destroyView(arrayView_);
    if (array_) ctx_->destroyTexture(array_);
    arrayView_ = {};
    array_ = {};
    used_.clear();
}

void Decals::shutdown() {
    if (!ctx_) return;
    destroyArray();
    if (placeholderView_) ctx_->destroyView(placeholderView_);
    if (placeholder_) ctx_->destroyTexture(placeholder_);
    placeholderView_ = {};
    placeholder_ = {};
    entries_.clear();
    patterns_.clear();
    ready_ = false;
    ctx_ = nullptr;
    post_ = nullptr;
}

// An array of `layers` layers, with what the last one held.
bool Decals::ensureArray(rhi::CommandList& cmd, uint32_t layers) {
    layers = std::min(layers, maxLayers_);
    if (used_.size() >= layers) return true;
    const uint32_t mips = static_cast<uint32_t>(std::bit_width(resolution_));
    rhi::TextureDesc td;
    td.format = kFormat;
    td.width = td.height = resolution_;
    td.mips = mips;
    td.layers = layers;
    td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::Storage | rhi::texture_usage::TransferDst | rhi::texture_usage::TransferSrc;
    td.name = "Decal Maps";
    const rhi::Texture bigger = ctx_->createTexture(td);
    rhi::ViewDesc vd;
    vd.type = rhi::ViewType::Tex2DArray;
    vd.mipCount = mips;
    vd.layerCount = layers;
    const rhi::TextureView view = bigger ? ctx_->createView(bigger, vd) : rhi::TextureView{};
    if (!view) {
        if (bigger) ctx_->destroyTexture(bigger);
        logWarn("decals: no memory for {} maps of {} x {} pixels", layers, resolution_, resolution_);
        maxLayers_ = static_cast<uint32_t>(used_.size());
        return false;
    }
    transition(cmd, bigger, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0, rhi::stage::AllTransfer, rhi::access::TransferWrite);
    if (array_) {
        std::vector<rhi::TextureCopy> regions;
        for (uint32_t m = 0; m < mips; ++m) {
            rhi::TextureCopy c;
            c.src.mip = m;
            c.src.layerCount = static_cast<uint32_t>(used_.size());
            c.src.width = c.src.height = resolution_ >> m;
            c.dst = c.src;
            regions.push_back(c);
        }
        transition(cmd, array_, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferSrc, kReaders, 0, rhi::stage::AllTransfer, rhi::access::TransferRead);
        cmd.copyTexture(array_, rhi::Layout::TransferSrc, bigger, rhi::Layout::TransferDst, regions);
    }
    transition(cmd, bigger, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::AllTransfer, rhi::access::TransferWrite, kReaders,
               rhi::access::ShaderSampledRead);
    std::vector<uint8_t> used = std::move(used_);
    destroyArray();
    used.resize(layers, 0);
    used_ = std::move(used);
    array_ = bigger;
    arrayView_ = view;
    return true;
}

void Decals::release(Entry& e) {
    for (int32_t& layer : e.layers) {
        if (layer >= 0) used_[static_cast<size_t>(layer)] = 0;
        layer = -1;
    }
    e.made = {};
    e.ready = false;
}

// A free layer: of a bigger array, or of the material not seen for the longest time. -1: none.
int32_t Decals::takeLayer(rhi::CommandList& cmd) {
    auto unused = [&]() -> int32_t {
        const auto it = std::find(used_.begin(), used_.end(), uint8_t{0});
        if (it == used_.end()) return -1;
        *it = 1;
        return static_cast<int32_t>(it - used_.begin());
    };
    if (const int32_t layer = unused(); layer >= 0) return layer;
    const uint32_t before = static_cast<uint32_t>(used_.size());
    if (before < maxLayers_ && ensureArray(cmd, std::max(before * 2, 8u))) return unused();
    Entry* oldest = nullptr;
    for (auto* map : {&entries_, &patterns_})
        for (auto& [asset, e] : *map)
            if (e.seen + 2 < frame_ && std::any_of(e.layers.begin(), e.layers.end(), [](int32_t l) { return l >= 0; }) && (!oldest || e.seen < oldest->seen)) oldest = &e;
    if (!oldest) return -1;
    release(*oldest);
    return unused();
}

void Decals::dispatch(rhi::CommandList& cmd, uint32_t frameIndex, const char* kernel, const PostProcess::SetBindings& bindings, const float push[8], uint32_t size) {
    const rhi::Pipeline pipeline = post_->computePipeline(kernel);
    const rhi::ResourceSet set = post_->allocateSet(frameIndex);
    PostProcess::SetBindings sb = bindings;
    const float none[8] = {};
    if (!pipeline || !set || !post_->uploadParams(frameIndex, none, sizeof(none), sb.uniform, sb.uniformOffset)) return;
    post_->writeSet(set, sb);
    cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
    cmd.bindSets(rhi::BindPoint::Compute, post_->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
    cmd.pushConstants(post_->layout_, rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex, 0, 32, push);
    cmd.dispatch((size + 7) / 8, (size + 7) / 8, 1);
}

// The pictures into one layer, then its mips one from another.
void Decals::fill(rhi::CommandList& cmd, uint32_t frameIndex, uint32_t layer, uint32_t kind, const Picture& a, const Picture& b) {
    const uint32_t mips = static_cast<uint32_t>(std::bit_width(resolution_));
    std::vector<rhi::TextureView> views;  // of one mip each: written, then read for the next one
    for (uint32_t m = 0; m < mips; ++m) {
        rhi::ViewDesc vd;
        vd.baseMip = m;
        vd.mipCount = 1;
        vd.baseLayer = layer;
        vd.layerCount = 1;
        views.push_back(ctx_->createView(array_, vd));
    }
    // a smaller picture is read as it is; a larger one from the mip that is up to four times finer than the layer, 4 x 4 texels of it
    auto sampling = [&](const Picture& p, float& mip, float& samples) {
        const float ratio = static_cast<float>(std::max(p.width, p.height)) / static_cast<float>(resolution_);
        mip = std::max(std::floor(std::log2(std::max(ratio, 1.0f)) - 1.99f), 0.0f);
        samples = ratio > 1.0f ? 4.0f : 1.0f;
    };
    float push[8] = {static_cast<float>(resolution_), static_cast<float>(kind), a.view ? 1.0f : 0.0f, b.view ? 1.0f : 0.0f, 0, 1, 0, 1};
    if (a.view) sampling(a, push[4], push[5]);
    if (b.view) sampling(b, push[6], push[7]);
    transition(cmd, array_, rhi::Layout::Undefined, rhi::Layout::General, kReaders, 0, rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, layer, 1);
    PostProcess::SetBindings sb;
    sb.textures[0] = a.view;
    sb.textures[1] = b.view;
    sb.storage = views[0];
    dispatch(cmd, frameIndex, "decal.csDecalMap", sb, push, resolution_);
    rhi::MemoryBarrier written;
    written.srcStages = written.dstStages = rhi::stage::ComputeShader;
    written.srcAccess = rhi::access::ShaderStorageWrite;
    written.dstAccess = rhi::access::ShaderSampledRead;
    for (uint32_t m = 1; m < mips; ++m) {
        cmd.barrier(written);
        const float mipPush[8] = {static_cast<float>(resolution_ >> m), 0, 0, 0, 0, 0, 0, 0};
        PostProcess::SetBindings mb;
        mb.textures[0] = views[m - 1];
        mb.layouts[0] = rhi::Layout::General;
        mb.storage = views[m];
        dispatch(cmd, frameIndex, "decal.csDecalMip", mb, mipPush, resolution_ >> m);
    }
    transition(cmd, array_, rhi::Layout::General, rhi::Layout::ShaderReadOnly, rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, kReaders,
               rhi::access::ShaderSampledRead, layer, 1);
    for (rhi::TextureView v : views)
        if (v) ctx_->destroyView(v);  // (once the GPU is done with them)
    ++filledThisFrame_;
    ++packed_;
}

// ================================================================================== a view

// The maps of a material in the array. False: they are not there yet.
bool Decals::prepare(rhi::CommandList& cmd, uint32_t frameIndex, Entry& e, const Material& m, const Source& source) {
    const uint64_t maps[3][2] = {{m.baseMap, 0}, {m.normalMap, m.ormMap}, {m.emissionMap, 0}};
    std::array<std::array<Picture, 2>, 3> pictures;
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < 2; ++i)
            if (maps[k][i]) {
                pictures[k][i] = source.picture(maps[k][i]);
                if (pictures[k][i].loading) return e.ready;  // (the old ones until then)
            }
    for (int k = 0; k < 3; ++k) {
        const std::array<uint64_t, 2> wanted{pictures[k][0].serial, pictures[k][1].serial};
        if (e.made[k] == wanted) continue;
        if (wanted[0] == 0 && wanted[1] == 0) {
            if (e.layers[k] >= 0) used_[static_cast<size_t>(e.layers[k])] = 0;
            e.layers[k] = -1;
        } else {
            if (filledThisFrame_ >= kMapsPerFrame) return e.ready;
            if (e.layers[k] < 0) e.layers[k] = takeLayer(cmd);
            if (e.layers[k] < 0) {
                if (!std::exchange(full_, true)) logWarn("decals: more maps in sight than fit ({} layers): some decals are not shown", used_.size());
                return false;
            }
            fill(cmd, frameIndex, static_cast<uint32_t>(e.layers[k]), static_cast<uint32_t>(k), pictures[k][0], pictures[k][1]);
        }
        e.made[k] = wanted;
    }
    e.ready = true;
    return true;
}

// Before layers are asked for: what nobody showed for long goes, and the array follows the quality setting.
void Decals::beginFrame(uint32_t frameIndex, const QualityLevel& quality) {
    if (frame_ != ctx_->frameNumber()) {
        frame_ = ctx_->frameNumber();
        filledThisFrame_ = 0;
        for (auto* map : {&entries_, &patterns_})
            std::erase_if(*map, [&](auto& item) {
                if (item.second.seen + kKeepFrames >= frame_) return false;
                release(item.second);
                return true;
            });
    }
    const uint32_t resolution = std::bit_floor(std::max(quality.decalResolution, 16u));
    if (resolution != resolution_) {
        destroyArray();
        entries_.clear();
        patterns_.clear();
        resolution_ = resolution;
        full_ = patternsFull_ = false;
    }
    post_->beginFrame(frameIndex);
}

void Decals::beginPatterns(rhi::CommandList& cmd, uint32_t frameIndex, const SceneLighting& lighting, const QualityLevel& quality,
                           const std::function<Picture(uint64_t asset)>& picture) {
    if (!ready_) return;
    std::vector<uint64_t> wanted;
    if (lighting.sunCookie) wanted.push_back(lighting.sunCookie);
    for (const SceneLight& l : lighting.lights)
        if (l.cookie && l.type != LightType::Rect && l.type != LightType::Disc) wanted.push_back(l.cookie);
    if (wanted.empty()) return;
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
    beginFrame(frameIndex, quality);
    for (const uint64_t asset : wanted) patterns_[asset].seen = frame_;  // (before a layer is taken from one that is not)
    constexpr size_t kLayer = kEmission;  // a color without alpha, as the shader reads it
    for (const uint64_t asset : wanted) {
        const Picture p = picture(asset);
        Entry& e = patterns_[asset];
        if (p.loading) continue;  // (the old one until then)
        if (!p.view) {
            release(e);
            continue;
        }
        if (e.made[kLayer][0] == p.serial && !p.changing) continue;
        if (e.layers[kLayer] < 0) e.layers[kLayer] = takeLayer(cmd);
        if (e.layers[kLayer] < 0) {
            if (!std::exchange(patternsFull_, true)) logWarn("light patterns: more in sight than fit ({} layers): some lights shine without", used_.size());
            continue;
        }
        fill(cmd, frameIndex, static_cast<uint32_t>(e.layers[kLayer]), kEmission, p, {});  // (not kMapsPerFrame: a lamp must not flash without its pattern)
        e.made[kLayer][0] = p.serial;
        e.profile = p.lightProfile;
        e.ready = true;
    }
}

Decals::Pattern Decals::pattern(uint64_t asset) const {
    const auto it = asset ? patterns_.find(asset) : patterns_.end();
    if (it == patterns_.end() || !it->second.ready) return {};
    return {it->second.layers[kEmission], it->second.profile};
}

void Decals::beginView(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, const Mat4& viewProj, uint32_t height, const QualityLevel& quality,
                       const Source& source) {
    records_.clear();
    materials_.clear();
    if (!ready_) return;
    if (view.lighting.decals.empty() || quality.maxDecals == 0) return;
    beginFrame(frameIndex, quality);

    struct Shown {
        const SceneDecal* decal;
        float distance, opacity;
        uint32_t order;
    };
    std::vector<Shown> shown;
    const Frustum frustum = Frustum::fromViewProj(viewProj, true);
    const float pixels = std::abs(view.projection.m[1][1]) * static_cast<float>(height) * 0.5f;  // of a meter, a meter away
    for (uint32_t i = 0; i < view.lighting.decals.size(); ++i) {
        const SceneDecal& d = view.lighting.decals[i];
        if (!(d.size.x > 0.0f && d.size.y > 0.0f && d.size.z > 0.0f) || d.layers == 0) continue;
        const Vec3 center = d.position;
        const float radius = std::sqrt(lengthSq(d.size)) * 0.5f;
        const float distance = std::max(std::sqrt(lengthSq(center - view.cameraPosition)) - radius, 0.0f);
        float opacity = std::clamp(d.opacity, 0.0f, 1.0f);
        if (d.drawDistance > 0.0f) opacity *= std::clamp((d.drawDistance - distance) / (d.drawDistance * 0.1f), 0.0f, 1.0f);
        // smaller than a pixel: nothing to see
        const float across = std::max(d.size.x, d.size.y) * pixels / (view.orthographic ? 1.0f : std::max(distance, 0.01f));
        opacity *= std::clamp(across - 1.0f, 0.0f, 1.0f);
        if (opacity < 0.5f / 255.0f || !frustum.intersects(Sphere{center, radius}, false)) continue;
        shown.push_back({&d, distance, opacity, i});
    }
    if (shown.size() > quality.maxDecals) {
        std::nth_element(shown.begin(), shown.begin() + quality.maxDecals, shown.end(), [](const Shown& a, const Shown& b) { return a.distance < b.distance; });
        shown.resize(quality.maxDecals);
    }
    // the ones that cover others last: priority, then the order they came in (the newest placed ones at the end)
    std::sort(shown.begin(), shown.end(), [](const Shown& a, const Shown& b) {
        return a.decal->priority != b.decal->priority ? a.decal->priority < b.decal->priority : a.order < b.order;
    });
    for (auto& [asset, e] : entries_) e.record = -1;
    for (const Shown& s : shown) entries_[s.decal->material].seen = frame_;  // (before a layer is taken from one that is not)
    std::unordered_map<uint64_t, bool> prepared;
    for (const Shown& s : shown) {
        const SceneDecal& d = *s.decal;
        Entry& e = entries_[d.material];
        if (const auto [it, fresh] = prepared.try_emplace(d.material, false); fresh) {
            const Material m = source.material(d.material);
            it->second = prepare(cmd, frameIndex, e, m, source);
            if (it->second) {
                GpuDecalMaterial g{};
                for (int i = 0; i < 4; ++i) g.baseColor[i] = m.baseColor[i];
                set4(g.maps, static_cast<float>(e.layers[kColor]), static_cast<float>(e.layers[kSurface]), static_cast<float>(e.layers[kEmission]), 0.0f);
                set4(g.surface, m.metallic, m.smoothness, e.layers[kSurface] >= 0 && e.made[kSurface][0] ? m.normalStrength : 0.0f, 0.0f);
                set4(g.emission, m.emission[0], m.emission[1], m.emission[2], 0.0f);
                e.record = static_cast<int32_t>(materials_.size());
                materials_.push_back(g);
            }
        }
        if (e.record < 0) continue;
        GpuLight g{};
        const Vec3 half = d.size * 0.5f, c = d.position;
        set4(g.positionRange, c.x, c.y, c.z, std::sqrt(lengthSq(half)) + 0.001f);
        const float opacity = std::round(s.opacity * 255.0f);
        const uint32_t affects = (d.affectsColor ? 1u : 0u) | (d.affectsNormal ? 2u : 0u) | (d.affectsSmoothness ? 4u : 0u);
        set4(g.colorType, static_cast<float>(e.record), opacity * 65536.0f + static_cast<float>(d.layers & 0xFFFFu), std::max(d.emission, 0.0f), kGpuLightDecal);
        // the angle fades over 0.2 of its cosine before the limit
        const float steepest = d.maxAngle >= 180.0f ? -2.0f : std::cos(std::max(d.maxAngle, 0.0f) * 3.14159265f / 180.0f);
        set4(g.directionCos, d.color[0], d.color[1], d.color[2], std::min(steepest, 0.8f));
        set4(g.params, half.x, half.y, half.z, std::clamp(d.depthFade, 0.0f, 1.0f));
        set4(g.right, d.right.x, d.right.y, d.right.z, static_cast<float>((d.layers >> 16) << 3 | affects));
        set4(g.up, d.up.x, d.up.y, d.up.z, 0.0f);  // (w: shadows of lights)
        records_.push_back(g);
    }
}

Decals::Stats Decals::stats() const {
    Stats s;
    s.shown = static_cast<uint32_t>(records_.size());
    s.capacity = static_cast<uint32_t>(used_.size());
    s.layers = static_cast<uint32_t>(std::count(used_.begin(), used_.end(), uint8_t{1}));
    s.packed = packed_;
    return s;
}

// ================================================================================== the renderer's side

void SceneRenderer::updateDecals(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, const Mat4& viewProj, uint32_t height) {
    if (!decals_) return;
    Decals::Source source;
    source.material = [this](uint64_t asset) {
        Decals::Material out;
        const MaterialHandle handle = materialFor(asset);
        if (handle == 0) return out;  // the default material: white
        const GpuMaterial& m = materials_[handle];
        const CompiledShader* shader = m.shader < shaders_.size() ? shaders_[m.shader].meta.get() : nullptr;
        if (handle == errorMaterial_ || !shader) {
            out.baseColor[1] = 0.0f;  // none, or a broken one: magenta, like a Model's
            return out;
        }
        auto value = [&](const char* name, std::array<float, 4> otherwise) {
            const ShaderProperty* p = shader->find(name);
            if (!p) return otherwise;
            const auto set = m.values.values.find(name);
            return shaderValue(*p, set != m.values.values.end() ? set->second : p->value);
        };
        auto texture = [&](const char* name) -> uint64_t {
            const ShaderProperty* p = shader->find(name);
            if (!p || p->type != ShaderPropertyType::Texture2D) return 0;
            const auto set = m.values.textures.find(name);
            return set != m.values.textures.end() && set->second ? set->second : p->texture;
        };
        const std::array<float, 4> base = value("_BaseColor", {1, 1, 1, 1}), emission = value("_EmissionColor", {0, 0, 0, 0});
        for (int i = 0; i < 4; ++i) out.baseColor[i] = base[i];
        for (int i = 0; i < 3; ++i) out.emission[i] = std::max(emission[i], 0.0f);
        out.baseMap = texture("_BaseMap");
        out.normalMap = texture("_NormalMap");
        out.ormMap = texture("_OrmMap");
        out.emissionMap = out.emission[0] + out.emission[1] + out.emission[2] > 0.0f ? texture("_EmissionMap") : 0;
        out.metallic = value("_Metallic", {0, 0, 0, 0})[0];
        out.smoothness = value("_Smoothness", {0.5f, 0, 0, 0})[0];
        out.normalStrength = value("_NormalStrength", {1, 0, 0, 0})[0];
        return out;
    };
    source.picture = [this](uint64_t asset) {
        Decals::Picture p;
        p.view = textureAtLeast(asset, quality_.decalResolution, &p.width, &p.height);
        p.serial = p.view ? textureSerial(asset) : 0;
        p.loading = !p.view && textureLoading(asset);
        return p;
    };
    decals_->beginView(cmd, frameIndex, view, viewProj, height, quality_, source);
}

SceneRenderer::DecalStats SceneRenderer::decalStats() const {
    if (!decals_) return {};
    const Decals::Stats s = decals_->stats();
    return {s.shown, s.layers, s.capacity, s.packed};
}

}  // namespace me::render

// Debugging records of RHI objects (me/rhi/Debug.h): the registry every device keeps, the
// non-virtual create / destroy wrappers of rhi::Device that fill it, and shader reflection read
// straight from SPIR-V words (names, bindings, block layouts) or WGSL declarations.
#include "me/rhi/Debug.h"

#include "PipelineLibrary.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <map>

#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::rhi {

// ============================================================================== names

const char* visualizeHintName(VisualizeHint hint) {
    switch (hint) {
        case VisualizeHint::None: return "None";
        case VisualizeHint::HdrColor: return "HDR color";
        case VisualizeHint::Depth: return "Depth";
        case VisualizeHint::DepthReversed: return "Depth (reversed)";
        case VisualizeHint::NormalsView: return "Normals (view space)";
        case VisualizeHint::NormalsWorld: return "Normals (world space)";
        case VisualizeHint::MotionVectors: return "Motion vectors";
        case VisualizeHint::ShYCoCg: return "SH L1 (YCoCg)";
        case VisualizeHint::TileAtlas: return "Tile atlas";
        case VisualizeHint::Mask: return "Mask";
        case VisualizeHint::Integer: return "Integer ids";
    }
    return "?";
}

const char* bindingKindName(BindingKind kind) {
    switch (kind) {
        case BindingKind::UniformBuffer: return "uniform buffer";
        case BindingKind::StorageBuffer: return "storage buffer";
        case BindingKind::SampledTexture: return "texture";
        case BindingKind::StorageTexture: return "storage texture";
        case BindingKind::Sampler: return "sampler";
        case BindingKind::CombinedTextureSampler: return "texture + sampler";
        case BindingKind::AccelerationStructure: return "acceleration structure";
        case BindingKind::Unknown: break;
    }
    return "?";
}

const char* objectTypeName(ObjectType type) {
    switch (type) {
        case ObjectType::Buffer: return "buffer";
        case ObjectType::Texture: return "texture";
        case ObjectType::TextureView: return "texture view";
        case ObjectType::Sampler: return "sampler";
        case ObjectType::Shader: return "shader";
        case ObjectType::SetLayout: return "resource set layout";
        case ObjectType::PipelineLayout: return "pipeline layout";
        case ObjectType::Pipeline: return "pipeline";
        case ObjectType::SetPool: return "resource set pool";
        case ObjectType::ResourceSet: return "resource set";
        case ObjectType::QueryPool: return "query pool";
        case ObjectType::AccelerationStructure: return "acceleration structure";
    }
    return "?";
}

std::string whereText(const std::source_location& where) {
    std::string_view file = where.file_name() ? where.file_name() : "";
    const size_t slash = file.find_last_of("/\\");
    if (slash != std::string_view::npos) file = file.substr(slash + 1);
    return std::format("{}:{}", file, where.line());
}

// ============================================================================== Device wrappers

Device::Device() : pipelines_(std::make_unique<PipelineLibrary>()), debug_(std::make_unique<DebugRegistry>()) { pipelines_->device = this; }
Device::~Device() { stopPipelineThreads(); }

// PipelineLibrary.cpp
uint64_t shaderCodeHash(const ShaderCode& code);
uint64_t setLayoutContentHash(std::span<const ResourceBinding> bindings);

Buffer Device::createBuffer(const BufferDesc& desc, std::source_location where) {
    BufferDesc d = desc;
    if (caps_.frameCapture && d.memory != Memory::Readback) d.usage |= buffer_usage::TransferSrc;  // snapshots copy it
    const Buffer b = createBufferImpl(d);
    if (b) {
        debug_->addBuffer(b, d, where);
        if (caps_.debugMarkers && desc.name) nameObject(ObjectType::Buffer, b.value, desc.name);
    }
    return b;
}
void Device::destroyBuffer(Buffer buffer) {
    if (!buffer) return;
    debug_->remove(ObjectType::Buffer, buffer.value);
    destroyBufferImpl(buffer);
}

Texture Device::createTexture(const TextureDesc& desc, std::source_location where) {
    TextureDesc d = desc;
    // Frame captures copy any texture (snapshots); on desktop GPUs TransferSrc keeps compression.
    if (caps_.frameCapture) d.usage |= texture_usage::TransferSrc;
    const Texture t = createTextureImpl(d);
    if (t) {
        debug_->addTexture(t, d, where);
        if (caps_.debugMarkers && desc.name) nameObject(ObjectType::Texture, t.value, desc.name);
    }
    return t;
}
void Device::destroyTexture(Texture texture) {
    if (!texture) return;
    debug_->remove(ObjectType::Texture, texture.value);
    destroyTextureImpl(texture);
}

TextureView Device::createView(Texture texture, const ViewDesc& desc) {
    const TextureView v = createViewImpl(texture, desc);
    if (v) debug_->addView(v, texture, desc);
    return v;
}
void Device::destroyView(TextureView view) {
    if (!view) return;
    debug_->remove(ObjectType::TextureView, view.value);
    destroyViewImpl(view);
}

ShaderModule Device::createShader(const ShaderCode& code, const char* name) {
    const ShaderModule m = createShaderImpl(code, name);
    if (m) {
        const uint64_t hash = shaderCodeHash(code);
        {
            std::lock_guard lock(pipelines_->keyMutex);
            pipelines_->shaderHash[m.value] = hash;
        }
        debug_->addShader(m, code, name);
        if (caps_.debugMarkers && name) nameObject(ObjectType::Shader, m.value, name);
    }
    return m;
}
void Device::destroyShader(ShaderModule module) {
    if (!module) return;
    {
        std::lock_guard lock(pipelines_->keyMutex);
        pipelines_->shaderHash.erase(module.value);
    }
    debug_->remove(ObjectType::Shader, module.value);
    destroyShaderImpl(module);
}

ResourceSetLayout Device::createSetLayout(std::span<const ResourceBinding> bindings, const char* name) {
    const ResourceSetLayout l = createSetLayoutImpl(bindings);
    if (l) {
        {
            std::lock_guard lock(pipelines_->keyMutex);
            pipelines_->setLayoutHash[l.value] = setLayoutContentHash(bindings);
        }
        debug_->addSetLayout(l, bindings, name);
        if (caps_.debugMarkers && name) nameObject(ObjectType::SetLayout, l.value, name);
    }
    return l;
}
void Device::destroySetLayout(ResourceSetLayout layout) {
    if (!layout) return;
    {
        std::lock_guard lock(pipelines_->keyMutex);
        pipelines_->setLayoutHash.erase(layout.value);
    }
    debug_->remove(ObjectType::SetLayout, layout.value);
    destroySetLayoutImpl(layout);
}

PipelineLayout Device::createPipelineLayout(const PipelineLayoutDesc& desc) {
    const PipelineLayout l = createPipelineLayoutImpl(desc);
    if (l) {
        {
            std::lock_guard lock(pipelines_->keyMutex);
            uint64_t h = 0x4c41594full;
            for (ResourceSetLayout set : desc.sets) {
                auto it = pipelines_->setLayoutHash.find(set.value);
                h = hashCombine(h, it != pipelines_->setLayoutHash.end() ? it->second : 0);
            }
            for (const PushConstantRange& r : desc.pushConstants) {
                h = hashCombine(h, r.stages);
                h = hashCombine(h, (uint64_t{r.offset} << 32) | r.size);
            }
            pipelines_->layoutHash[l.value] = h;
        }
        debug_->addPipelineLayout(l, desc);
        if (caps_.debugMarkers && desc.name) nameObject(ObjectType::PipelineLayout, l.value, desc.name);
    }
    return l;
}
void Device::destroyPipelineLayout(PipelineLayout layout) {
    if (!layout) return;
    {
        std::lock_guard lock(pipelines_->keyMutex);
        pipelines_->layoutHash.erase(layout.value);
    }
    debug_->remove(ObjectType::PipelineLayout, layout.value);
    destroyPipelineLayoutImpl(layout);
}

namespace {
bool backgroundMode(PipelineMode mode, int scopes, bool supported) {
    if (!supported || mode == PipelineMode::Immediate) return false;
    return mode == PipelineMode::Background || scopes > 0;
}
}  // namespace

Pipeline Device::createGraphicsPipeline(const GraphicsPipelineDesc& desc, std::source_location where) {
    const uint64_t key = pipelineKey(desc);
    // engine shaders name a pipeline by their entry points when it has no name (as the debug registry does)
    std::string entries;
    if (!desc.name && desc.vertexEntry) {
        entries = desc.vertexEntry;
        if (desc.fragment && desc.fragmentEntry && std::strcmp(desc.fragmentEntry, "main") != 0) entries += std::string(" / ") + desc.fragmentEntry;
    }
    const char* name = desc.name ? desc.name : entries.c_str();
    const bool background = backgroundMode(desc.mode, asyncScopes_, caps_.backgroundPipelines);
    Pipeline p;
    double ms = 0;
    if (background) {
        PipelineEvent& e = pipelines_->pendingEvent;
        e = PipelineEvent{};
        e.name = name;
        e.key = key;
        e.frame = frameNumber();
        e.phase = pipelinePhase();
        e.createdAt = whereText(where);
        p = createGraphicsPipelineAsyncImpl(desc);
    } else {
        ME_PROFILE_SCOPE_TEXT("Pipeline compile", name);
        lastCacheHit_ = -1;
        const auto start = std::chrono::steady_clock::now();
        p = createGraphicsPipelineImpl(desc);
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    notePipeline(p, key, name, background, ms, lastCacheHit_, where);
    if (p) {
        debug_->addGraphicsPipeline(p, desc, where);
        debug_->notePipelineCreation(p, key, frameNumber(), background ? -1.0 : ms, pipelinePhase());
        if (caps_.debugMarkers && desc.name) nameObject(ObjectType::Pipeline, p.value, desc.name);
    }
    return p;
}
Pipeline Device::createComputePipeline(const ComputePipelineDesc& desc, std::source_location where) {
    const uint64_t key = pipelineKey(desc);
    const bool background = backgroundMode(desc.mode, asyncScopes_, caps_.backgroundPipelines);
    Pipeline p;
    double ms = 0;
    if (background) {
        PipelineEvent& e = pipelines_->pendingEvent;
        e = PipelineEvent{};
        e.name = desc.name ? desc.name : (desc.entry ? desc.entry : "");
        e.key = key;
        e.frame = frameNumber();
        e.phase = pipelinePhase();
        e.createdAt = whereText(where);
        p = createComputePipelineAsyncImpl(desc);
    } else {
        ME_PROFILE_SCOPE_TEXT("Pipeline compile", desc.name ? desc.name : (desc.entry ? desc.entry : ""));
        lastCacheHit_ = -1;
        const auto start = std::chrono::steady_clock::now();
        p = createComputePipelineImpl(desc);
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    notePipeline(p, key, desc.name ? desc.name : desc.entry, background, ms, lastCacheHit_, where);
    if (p) {
        debug_->addComputePipeline(p, desc, where);
        debug_->notePipelineCreation(p, key, frameNumber(), background ? -1.0 : ms, pipelinePhase());
        if (caps_.debugMarkers && desc.name) nameObject(ObjectType::Pipeline, p.value, desc.name);
    }
    return p;
}
void Device::destroyPipeline(Pipeline pipeline) {
    if (!pipeline) return;
    debug_->remove(ObjectType::Pipeline, pipeline.value);
    destroyPipelineImpl(pipeline);
}

ResourceSetPool Device::createSetPool(uint32_t maxSets, std::span<const PoolSize> sizes, bool freeable) {
    const ResourceSetPool pool = createSetPoolImpl(maxSets, sizes, freeable);
    if (pool) debug_->addSetPool(pool, freeable);
    return pool;
}
void Device::destroySetPool(ResourceSetPool pool) {
    if (!pool) return;
    debug_->remove(ObjectType::SetPool, pool.value);
    destroySetPoolImpl(pool);
}
void Device::resetSetPool(ResourceSetPool pool) {
    if (!pool) return;
    debug_->resetPool(pool);
    resetSetPoolImpl(pool);
}
ResourceSet Device::allocateSet(ResourceSetPool pool, ResourceSetLayout layout) {
    const ResourceSet set = allocateSetImpl(pool, layout);
    // per-frame pools outside a frame capture: nothing to record (and no lock taken)
    lastSet_ = set;
    lastSetRecorded_ = set && debug_->recordsPool(pool);
    if (lastSetRecorded_) debug_->addSet(set, pool, layout);
    return set;
}
void Device::freeSet(ResourceSetPool pool, ResourceSet set) {
    if (!pool || !set) return;
    debug_->remove(ObjectType::ResourceSet, set.value);
    freeSetImpl(pool, set);
}
void Device::updateSet(ResourceSet set, std::span<const ResourceWrite> writes) {
    if (!set || writes.empty()) return;
    updateSetImpl(set, writes);
    if (set == lastSet_ && !lastSetRecorded_) return;  // the set just allocated, not recorded
    debug_->writeSet(set, writes);
}

ResourceSet Device::createTable(ResourceSetLayout layout, uint32_t size) {
    const ResourceSet set = createTableImpl(layout, size);
    if (set) debug_->addTable(set, layout, size);
    return set;
}
void Device::destroyTable(ResourceSet table) {
    if (!table) return;
    debug_->remove(ObjectType::ResourceSet, table.value);
    destroyTableImpl(table);
}

AccelerationStructure Device::createAccelerationStructure(const AccelerationStructureDesc& desc) {
    if (!caps_.rayQuery) return {};
    const AccelerationStructure s = createAccelerationStructureImpl(desc);
    if (s && caps_.debugMarkers && desc.name) nameObject(ObjectType::AccelerationStructure, s.value, desc.name);
    return s;
}
void Device::destroyAccelerationStructure(AccelerationStructure structure) {
    if (structure) destroyAccelerationStructureImpl(structure);
}

// ============================================================================== registry

namespace {

GraphicsState graphicsState(const GraphicsPipelineDesc& d) {
    GraphicsState s;
    s.topology = d.topology;
    s.polygonMode = d.polygonMode;
    s.cull = d.cull;
    s.frontFace = d.frontFace;
    s.depthClamp = d.depthClamp;
    s.depthBias = d.depthBias;
    s.depthBiasConstant = d.depthBiasConstant;
    s.depthBiasSlope = d.depthBiasSlope;
    s.depthBiasClamp = d.depthBiasClamp;
    s.depthTest = d.depthTest;
    s.depthWrite = d.depthWrite;
    s.depthCompare = d.depthCompare;
    s.samples = d.samples;
    s.colorFormats.assign(d.colorFormats.begin(), d.colorFormats.end());
    s.blend.assign(d.blend.begin(), d.blend.end());
    s.depthFormat = d.depthFormat;
    s.vertexBuffers.assign(d.vertexBuffers.begin(), d.vertexBuffers.end());
    s.vertexAttributes.assign(d.vertexAttributes.begin(), d.vertexAttributes.end());
    return s;
}

}  // namespace

void DebugRegistry::addBuffer(Buffer b, const BufferDesc& desc, const std::source_location& where) {
    BufferInfo info;
    info.name = desc.name ? desc.name : "";
    info.desc = desc;
    info.desc.name = nullptr;
    info.createdAt = whereText(where);
    if (warnUnnamed_ && info.name.empty()) logWarn("rhi: buffer of {} bytes created without a name at {}", desc.size, info.createdAt);
    std::lock_guard lock(mutex_);
    info.serial = ++serial_;
    buffers_[b.value] = std::move(info);
}

void DebugRegistry::addTexture(Texture t, const TextureDesc& desc, const std::source_location& where) {
    TextureInfo info;
    info.name = desc.name ? desc.name : "";
    info.desc = desc;
    info.desc.name = nullptr;
    info.createdAt = whereText(where);
    if (warnUnnamed_ && info.name.empty())
        logWarn("rhi: texture {}x{} created without a name at {}", desc.width, desc.height, info.createdAt);
    std::lock_guard lock(mutex_);
    info.serial = ++serial_;
    textures_[t.value] = std::move(info);
}

void DebugRegistry::addView(TextureView v, Texture t, const ViewDesc& desc) {
    std::lock_guard lock(mutex_);
    ViewInfo& info = views_[v.value];
    info.serial = ++serial_;
    info.texture = t;
    info.desc = desc;
}

void DebugRegistry::addShader(ShaderModule m, const ShaderCode& code, const char* name) {
    ShaderInfo info;
    info.name = name ? name : "";
    if (!code.wgsl.empty()) {
        reflectWgsl(code.wgsl, info.reflection);
    } else if (!code.spirv.empty()) {
        if (code.spirv[0] == 0x07230203u) {
            reflectSpirv(code.spirv, info.reflection);
        } else {  // WGSL text carried in 32-bit words (engine files, compiled assets)
            const char* text = reinterpret_cast<const char*>(code.spirv.data());
            reflectWgsl(std::string_view(text, strnlen(text, code.spirv.size_bytes())), info.reflection);
        }
    }
    // engine shader files have one meaningfully named entry point each
    if (info.name.empty() && info.reflection.entryPoints.size() == 1 && info.reflection.entryPoints[0] != "main")
        info.name = info.reflection.entryPoints[0];
    if (warnUnnamed_ && info.name.empty()) logWarn("rhi: shader module created without a name");
    std::lock_guard lock(mutex_);
    info.serial = ++serial_;
    shaders_[m.value] = std::move(info);
}

void DebugRegistry::addSetLayout(ResourceSetLayout l, std::span<const ResourceBinding> bindings, const char* name) {
    std::lock_guard lock(mutex_);
    SetLayoutInfo& info = setLayouts_[l.value];
    info.serial = ++serial_;
    info.name = name ? name : "";
    info.bindings.assign(bindings.begin(), bindings.end());
}

void DebugRegistry::addPipelineLayout(PipelineLayout l, const PipelineLayoutDesc& desc) {
    std::lock_guard lock(mutex_);
    PipelineLayoutInfo& info = pipelineLayouts_[l.value];
    info.serial = ++serial_;
    info.name = desc.name ? desc.name : "";
    info.sets.assign(desc.sets.begin(), desc.sets.end());
    info.pushConstants.assign(desc.pushConstants.begin(), desc.pushConstants.end());
}

void DebugRegistry::addGraphicsPipeline(Pipeline p, const GraphicsPipelineDesc& desc, const std::source_location& where) {
    PipelineInfo info;
    info.name = desc.name ? desc.name : "";
    info.point = BindPoint::Graphics;
    info.layout = desc.layout;
    info.vertex = desc.vertex;
    info.fragment = desc.fragment;
    info.vertexEntry = desc.vertexEntry ? desc.vertexEntry : "";
    info.fragmentEntry = desc.fragmentEntry ? desc.fragmentEntry : "";
    info.graphics = graphicsState(desc);
    info.asset = desc.asset;
    info.createdAt = whereText(where);
    // engine shaders have meaningful entry point names: they name the pipeline when nothing else does
    if (info.name.empty() && info.vertexEntry != "main" && !info.vertexEntry.empty())
        info.name = info.fragmentEntry.empty() || info.fragmentEntry == "main" ? info.vertexEntry : info.vertexEntry + " / " + info.fragmentEntry;
    if (warnUnnamed_ && info.name.empty()) logWarn("rhi: graphics pipeline created without a name at {}", info.createdAt);
    std::lock_guard lock(mutex_);
    if (auto it = shaders_.find(desc.vertex.value); it != shaders_.end()) info.vertexShader = it->second;
    if (auto it = shaders_.find(desc.fragment.value); it != shaders_.end()) info.fragmentShader = it->second;
    // Pipelines keep the reflection of their shaders: modules are destroyed right after creation.
    info.serial = ++serial_;
    pipelines_[p.value] = std::move(info);
}

void DebugRegistry::notePipelineCreation(Pipeline p, uint64_t key, uint64_t frame, double compileMs, PipelinePhase phase) {
    std::lock_guard lock(mutex_);
    auto it = pipelines_.find(p.value);
    if (it == pipelines_.end()) return;
    it->second.key = key;
    it->second.createdFrame = frame;
    it->second.compileMs = compileMs;
    it->second.phase = phase;
}

void DebugRegistry::addComputePipeline(Pipeline p, const ComputePipelineDesc& desc, const std::source_location& where) {
    PipelineInfo info;
    info.name = desc.name ? desc.name : "";
    info.point = BindPoint::Compute;
    info.layout = desc.layout;
    info.compute = desc.shader;
    info.computeEntry = desc.entry ? desc.entry : "";
    info.asset = desc.asset;
    info.createdAt = whereText(where);
    if (info.name.empty() && info.computeEntry != "main") info.name = info.computeEntry;
    if (warnUnnamed_ && info.name.empty()) logWarn("rhi: compute pipeline created without a name at {}", info.createdAt);
    std::lock_guard lock(mutex_);
    if (auto it = shaders_.find(desc.shader.value); it != shaders_.end()) info.computeShader = it->second;
    info.serial = ++serial_;
    pipelines_[p.value] = std::move(info);
}

void DebugRegistry::addSetPool(ResourceSetPool pool, bool freeable) {
    std::lock_guard lock(mutex_);
    ++others_[static_cast<size_t>(ObjectType::SetPool)];
    if (!freeable) return;
    freeablePools_.push_back(pool.value);
    for (std::atomic<uint64_t>& p : freeableFast_)
        if (p.load(std::memory_order_relaxed) == 0) {
            p.store(pool.value, std::memory_order_relaxed);
            return;
        }
    logWarn("rhi: more than {} freeable resource set pools: sets of the newest are recorded only during frame captures", freeableFast_.size());
}

void DebugRegistry::addSet(ResourceSet set, ResourceSetPool pool, ResourceSetLayout layout) {
    std::lock_guard lock(mutex_);
    const bool persistent = std::find(freeablePools_.begin(), freeablePools_.end(), pool.value) != freeablePools_.end();
    if (!persistent && !trackFrameSets_) return;
    SetInfo& info = sets_[set.value];
    info = {};
    info.serial = ++serial_;
    info.layout = layout;
    info.pool = pool;
    info.persistent = persistent;
    poolSets_[pool.value].push_back(set.value);
}

void DebugRegistry::addTable(ResourceSet set, ResourceSetLayout layout, uint32_t size) {
    std::lock_guard lock(mutex_);
    SetInfo& info = sets_[set.value];
    info = {};
    info.serial = ++serial_;
    info.layout = layout;
    info.persistent = true;
    info.tableSize = size;
}

void DebugRegistry::writeSet(ResourceSet set, std::span<const ResourceWrite> writes) {
    std::lock_guard lock(mutex_);
    auto it = sets_.find(set.value);
    if (it == sets_.end()) return;  // a per-frame set outside a capture: not recorded
    std::vector<ResourceWrite>& out = it->second.writes;
    if (it->second.tableSize) {  // a table has one binding: its elements by their place
        for (const ResourceWrite& w : writes) {
            if (w.arrayElement >= out.size()) {
                ResourceWrite none = w;
                none.view = {};
                for (none.arrayElement = static_cast<uint32_t>(out.size()); none.arrayElement <= w.arrayElement; ++none.arrayElement) out.push_back(none);
            }
            out[w.arrayElement] = w;
        }
        return;
    }
    for (const ResourceWrite& w : writes) {
        auto same = std::find_if(out.begin(), out.end(), [&](const ResourceWrite& o) { return o.binding == w.binding && o.arrayElement == w.arrayElement; });
        if (same != out.end()) *same = w;
        else out.push_back(w);
    }
}

void DebugRegistry::resetPool(ResourceSetPool pool) {
    std::lock_guard lock(mutex_);
    auto it = poolSets_.find(pool.value);
    if (it == poolSets_.end()) return;
    for (uint64_t s : it->second) sets_.erase(s);
    poolSets_.erase(it);
}

void DebugRegistry::setTrackFrameSets(bool on) {
    std::lock_guard lock(mutex_);
    trackFrameSets_.store(on, std::memory_order_relaxed);
}

void DebugRegistry::remove(ObjectType type, uint64_t handle) {
    std::lock_guard lock(mutex_);
    switch (type) {
        case ObjectType::Buffer: buffers_.erase(handle); break;
        case ObjectType::Texture: textures_.erase(handle); break;
        case ObjectType::TextureView: views_.erase(handle); break;
        case ObjectType::Shader: shaders_.erase(handle); break;
        case ObjectType::SetLayout: setLayouts_.erase(handle); break;
        case ObjectType::PipelineLayout: pipelineLayouts_.erase(handle); break;
        case ObjectType::Pipeline: pipelines_.erase(handle); break;
        case ObjectType::ResourceSet: sets_.erase(handle); break;
        case ObjectType::SetPool: {
            --others_[static_cast<size_t>(ObjectType::SetPool)];
            std::erase(freeablePools_, handle);
            for (std::atomic<uint64_t>& p : freeableFast_)
                if (p.load(std::memory_order_relaxed) == handle) p.store(0, std::memory_order_relaxed);
            if (auto it = poolSets_.find(handle); it != poolSets_.end()) {
                for (uint64_t s : it->second) sets_.erase(s);
                poolSets_.erase(it);
            }
            break;
        }
        default: break;
    }
}

namespace {
template <class Map>
std::string nameIn(const Map& map, uint64_t handle) {
    auto it = map.find(handle);
    return it == map.end() ? std::string() : it->second.name;
}
template <class Info, class Map>
std::optional<Info> infoIn(const Map& map, uint64_t handle) {
    auto it = map.find(handle);
    if (it == map.end()) return std::nullopt;
    return it->second;
}
}  // namespace

std::string DebugRegistry::name(Buffer b) const {
    std::lock_guard lock(mutex_);
    return nameIn(buffers_, b.value);
}
std::string DebugRegistry::name(Texture t) const {
    std::lock_guard lock(mutex_);
    return nameIn(textures_, t.value);
}
std::string DebugRegistry::name(Pipeline p) const {
    std::lock_guard lock(mutex_);
    return nameIn(pipelines_, p.value);
}
std::string DebugRegistry::name(ShaderModule m) const {
    std::lock_guard lock(mutex_);
    return nameIn(shaders_, m.value);
}
std::string DebugRegistry::name(ResourceSetLayout l) const {
    std::lock_guard lock(mutex_);
    return nameIn(setLayouts_, l.value);
}
std::string DebugRegistry::name(PipelineLayout l) const {
    std::lock_guard lock(mutex_);
    return nameIn(pipelineLayouts_, l.value);
}
std::optional<BufferInfo> DebugRegistry::buffer(Buffer b) const {
    std::lock_guard lock(mutex_);
    return infoIn<BufferInfo>(buffers_, b.value);
}
std::optional<TextureInfo> DebugRegistry::texture(Texture t) const {
    std::lock_guard lock(mutex_);
    return infoIn<TextureInfo>(textures_, t.value);
}
std::optional<ViewInfo> DebugRegistry::view(TextureView v) const {
    std::lock_guard lock(mutex_);
    return infoIn<ViewInfo>(views_, v.value);
}
std::optional<PipelineInfo> DebugRegistry::pipeline(Pipeline p) const {
    std::lock_guard lock(mutex_);
    return infoIn<PipelineInfo>(pipelines_, p.value);
}
std::optional<ShaderInfo> DebugRegistry::shader(ShaderModule m) const {
    std::lock_guard lock(mutex_);
    return infoIn<ShaderInfo>(shaders_, m.value);
}
std::optional<SetLayoutInfo> DebugRegistry::setLayout(ResourceSetLayout l) const {
    std::lock_guard lock(mutex_);
    return infoIn<SetLayoutInfo>(setLayouts_, l.value);
}
std::optional<PipelineLayoutInfo> DebugRegistry::pipelineLayout(PipelineLayout l) const {
    std::lock_guard lock(mutex_);
    return infoIn<PipelineLayoutInfo>(pipelineLayouts_, l.value);
}
std::optional<SetInfo> DebugRegistry::set(ResourceSet s) const {
    std::lock_guard lock(mutex_);
    return infoIn<SetInfo>(sets_, s.value);
}

bool DebugRegistry::alive(ObjectType type, uint64_t handle) const {
    std::lock_guard lock(mutex_);
    switch (type) {
        case ObjectType::Buffer: return buffers_.contains(handle);
        case ObjectType::Texture: return textures_.contains(handle);
        case ObjectType::TextureView: return views_.contains(handle);
        case ObjectType::Shader: return shaders_.contains(handle);
        case ObjectType::SetLayout: return setLayouts_.contains(handle);
        case ObjectType::PipelineLayout: return pipelineLayouts_.contains(handle);
        case ObjectType::Pipeline: return pipelines_.contains(handle);
        case ObjectType::ResourceSet: return sets_.contains(handle);
        default: return true;
    }
}

uint64_t DebugRegistry::serial(ObjectType type, uint64_t handle) const {
    std::lock_guard lock(mutex_);
    auto of = [&](const auto& map) -> uint64_t {
        auto it = map.find(handle);
        return it == map.end() ? 0 : it->second.serial;
    };
    switch (type) {
        case ObjectType::Buffer: return of(buffers_);
        case ObjectType::Texture: return of(textures_);
        case ObjectType::TextureView: return of(views_);
        case ObjectType::Shader: return of(shaders_);
        case ObjectType::SetLayout: return of(setLayouts_);
        case ObjectType::PipelineLayout: return of(pipelineLayouts_);
        case ObjectType::Pipeline: return of(pipelines_);
        case ObjectType::ResourceSet: return of(sets_);
        default: return 0;
    }
}

bool DebugRegistry::alive(ObjectType type, uint64_t handle, uint64_t serialNumber) const {
    if (!serialNumber) return alive(type, handle);
    switch (type) {
        case ObjectType::Buffer:
        case ObjectType::Texture:
        case ObjectType::TextureView:
        case ObjectType::Shader:
        case ObjectType::SetLayout:
        case ObjectType::PipelineLayout:
        case ObjectType::Pipeline:
        case ObjectType::ResourceSet: return serial(type, handle) == serialNumber;
        default: return true;  // not recorded (samplers, pools): no identity to compare
    }
}

std::vector<std::pair<Buffer, BufferInfo>> DebugRegistry::buffers() const {
    std::lock_guard lock(mutex_);
    std::vector<std::pair<Buffer, BufferInfo>> out;
    out.reserve(buffers_.size());
    for (const auto& [h, info] : buffers_) out.emplace_back(Buffer{h}, info);
    return out;
}

std::vector<std::pair<Texture, TextureInfo>> DebugRegistry::textures() const {
    std::lock_guard lock(mutex_);
    std::vector<std::pair<Texture, TextureInfo>> out;
    out.reserve(textures_.size());
    for (const auto& [h, info] : textures_) out.emplace_back(Texture{h}, info);
    return out;
}

size_t DebugRegistry::count(ObjectType type) const {
    std::lock_guard lock(mutex_);
    switch (type) {
        case ObjectType::Buffer: return buffers_.size();
        case ObjectType::Texture: return textures_.size();
        case ObjectType::TextureView: return views_.size();
        case ObjectType::Shader: return shaders_.size();
        case ObjectType::SetLayout: return setLayouts_.size();
        case ObjectType::PipelineLayout: return pipelineLayouts_.size();
        case ObjectType::Pipeline: return pipelines_.size();
        case ObjectType::ResourceSet: return sets_.size();
        default: return others_[static_cast<size_t>(type)];
    }
}

// ============================================================================== SPIR-V reflection

namespace {

enum SpvOp : uint16_t {
    OpName = 5,
    OpMemberName = 6,
    OpEntryPoint = 15,
    OpTypeVoid = 19,
    OpTypeBool = 20,
    OpTypeInt = 21,
    OpTypeFloat = 22,
    OpTypeVector = 23,
    OpTypeMatrix = 24,
    OpTypeImage = 25,
    OpTypeSampler = 26,
    OpTypeSampledImage = 27,
    OpTypeAccelerationStructure = 5341,
    OpTypeArray = 28,
    OpTypeRuntimeArray = 29,
    OpTypeStruct = 30,
    OpTypePointer = 32,
    OpConstant = 43,
    OpVariable = 59,
    OpDecorate = 71,
    OpMemberDecorate = 72,
};
enum SpvDecoration : uint32_t {
    DecNonWritable = 24,
    DecBlock = 2,
    DecBufferBlock = 3,
    DecArrayStride = 6,
    DecMatrixStride = 7,
    DecBinding = 33,
    DecDescriptorSet = 34,
    DecOffset = 35,
};
enum SpvStorage : uint32_t { StUniformConstant = 0, StUniform = 2, StPushConstant = 9, StStorageBuffer = 12 };

struct SpvType {
    uint16_t op = 0;
    std::vector<uint32_t> args;  // the instruction's words after the result id
};

struct SpvModule {
    std::unordered_map<uint32_t, std::string> names;
    std::map<std::pair<uint32_t, uint32_t>, std::string> memberNames;
    std::unordered_map<uint32_t, uint32_t> binding, set, arrayStride, matrixStride;
    std::unordered_map<uint32_t, bool> block, bufferBlock, nonWritable;
    std::map<std::pair<uint32_t, uint32_t>, bool> memberNonWritable;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> memberOffset, memberMatrixStride;
    std::unordered_map<uint32_t, SpvType> types;
    std::unordered_map<uint32_t, uint32_t> constants;
    struct Var {
        uint32_t id, type, storage;
    };
    std::vector<Var> variables;
};

std::string literal(const uint32_t* words, size_t count) {
    const char* text = reinterpret_cast<const char*>(words);
    return std::string(text, strnlen(text, count * 4));
}

uint32_t scalarBytes(const SpvModule& m, uint32_t type) {
    auto it = m.types.find(type);
    if (it == m.types.end()) return 4;
    if (it->second.op == OpTypeBool) return 4;
    return it->second.args.empty() ? 4 : it->second.args[0] / 8;
}

void describe(const SpvModule& m, uint32_t typeId, ReflectedField& f, uint32_t matrixStride, int depth) {
    auto it = m.types.find(typeId);
    if (it == m.types.end() || depth > 16) return;
    const SpvType& t = it->second;
    switch (t.op) {
        case OpTypeBool:
            f.scalar = ScalarType::Bool;
            f.size = 4;
            break;
        case OpTypeInt:
            f.scalar = t.args.size() > 1 && t.args[1] ? ScalarType::Int : ScalarType::Uint;
            f.size = t.args.empty() ? 4 : t.args[0] / 8;
            break;
        case OpTypeFloat:
            f.scalar = !t.args.empty() && t.args[0] == 16 ? ScalarType::Half : ScalarType::Float;
            f.size = t.args.empty() ? 4 : t.args[0] / 8;
            break;
        case OpTypeVector: {
            ReflectedField c;
            describe(m, t.args[0], c, 0, depth + 1);
            f.scalar = c.scalar;
            f.components = static_cast<uint8_t>(t.args[1]);
            f.size = c.size * t.args[1];
            break;
        }
        case OpTypeMatrix: {
            ReflectedField col;
            describe(m, t.args[0], col, 0, depth + 1);
            f.scalar = col.scalar;
            f.components = col.components;
            f.columns = static_cast<uint8_t>(t.args[1]);
            f.matrixStride = matrixStride ? matrixStride : col.size;
            f.size = f.matrixStride * t.args[1];
            break;
        }
        case OpTypeArray:
        case OpTypeRuntimeArray: {
            describe(m, t.args[0], f, matrixStride, depth + 1);
            const auto stride = m.arrayStride.find(typeId);
            f.arrayStride = stride != m.arrayStride.end() ? stride->second : f.size;
            if (t.op == OpTypeArray) {
                const auto len = m.constants.find(t.args[1]);
                f.arrayCount = len != m.constants.end() ? len->second : 1;
                f.size = f.arrayStride * f.arrayCount;
            } else {
                f.arrayCount = UINT32_MAX;
                f.size = 0;
            }
            break;
        }
        case OpTypeStruct: {
            f.scalar = ScalarType::Unknown;
            uint32_t end = 0;
            for (uint32_t i = 0; i < t.args.size(); ++i) {
                ReflectedField member;
                auto n = m.memberNames.find({typeId, i});
                member.name = n != m.memberNames.end() ? n->second : std::format("member{}", i);
                auto off = m.memberOffset.find({typeId, i});
                member.offset = off != m.memberOffset.end() ? off->second : end;
                auto ms = m.memberMatrixStride.find({typeId, i});
                describe(m, t.args[i], member, ms != m.memberMatrixStride.end() ? ms->second : 0, depth + 1);
                end = std::max(end, member.offset + member.size);
                f.members.push_back(std::move(member));
            }
            f.size = end;
            break;
        }
        default: break;
    }
}

}  // namespace

bool reflectSpirv(std::span<const uint32_t> words, ShaderReflection& out) {
    out = {};
    if (words.size() < 5 || words[0] != 0x07230203u) return false;
    SpvModule m;
    for (size_t i = 5; i < words.size();) {
        const uint32_t count = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xFFFF);
        if (count == 0 || i + count > words.size()) return false;
        const uint32_t* w = &words[i];
        switch (op) {
            case OpName:
                if (count > 2) m.names[w[1]] = literal(w + 2, count - 2);
                break;
            case OpMemberName:
                if (count > 3) m.memberNames[{w[1], w[2]}] = literal(w + 3, count - 3);
                break;
            case OpEntryPoint:
                if (count > 3) out.entryPoints.push_back(literal(w + 3, count - 3));
                break;
            case OpDecorate:
                if (count >= 3) {
                    switch (w[2]) {
                        case DecBlock: m.block[w[1]] = true; break;
                        case DecBufferBlock: m.bufferBlock[w[1]] = true; break;
                        case DecBinding:
                            if (count > 3) m.binding[w[1]] = w[3];
                            break;
                        case DecDescriptorSet:
                            if (count > 3) m.set[w[1]] = w[3];
                            break;
                        case DecArrayStride:
                            if (count > 3) m.arrayStride[w[1]] = w[3];
                            break;
                        case DecMatrixStride:
                            if (count > 3) m.matrixStride[w[1]] = w[3];
                            break;
                        case DecNonWritable: m.nonWritable[w[1]] = true; break;
                        default: break;
                    }
                }
                break;
            case OpMemberDecorate:
                if (count >= 5) {
                    if (w[3] == DecOffset) m.memberOffset[{w[1], w[2]}] = w[4];
                    else if (w[3] == DecMatrixStride) m.memberMatrixStride[{w[1], w[2]}] = w[4];
                } else if (count >= 4 && w[3] == DecNonWritable) {
                    m.memberNonWritable[{w[1], w[2]}] = true;
                }
                break;
            case OpTypeVoid:
            case OpTypeBool:
            case OpTypeInt:
            case OpTypeFloat:
            case OpTypeVector:
            case OpTypeMatrix:
            case OpTypeImage:
            case OpTypeSampler:
            case OpTypeSampledImage:
            case OpTypeArray:
            case OpTypeRuntimeArray:
            case OpTypeStruct:
            case OpTypePointer:
                if (count >= 2) m.types[w[1]] = {op, std::vector<uint32_t>(w + 2, w + count)};
                break;
            case OpConstant:
                if (count >= 4) m.constants[w[2]] = w[3];
                break;
            case OpVariable:
                if (count >= 4) m.variables.push_back({w[2], w[1], w[3]});
                break;
            default: break;
        }
        i += count;
    }

    for (const SpvModule::Var& v : m.variables) {
        auto ptr = m.types.find(v.type);
        if (ptr == m.types.end() || ptr->second.op != OpTypePointer || ptr->second.args.size() < 2) continue;
        uint32_t typeId = ptr->second.args[1];
        if (v.storage == StPushConstant) {
            out.hasPushConstants = true;
            auto n = m.names.find(v.id);
            out.pushConstants.name = n != m.names.end() ? n->second : "push constants";
            describe(m, typeId, out.pushConstants, 0, 0);
            continue;
        }
        if (v.storage != StUniformConstant && v.storage != StUniform && v.storage != StStorageBuffer) continue;
        auto b = m.binding.find(v.id);
        if (b == m.binding.end()) continue;
        ReflectedBinding rb;
        rb.binding = b->second;
        auto s = m.set.find(v.id);
        rb.set = s != m.set.end() ? s->second : 0;
        // arrays of resources
        auto t = m.types.find(typeId);
        if (t != m.types.end() && (t->second.op == OpTypeArray || t->second.op == OpTypeRuntimeArray)) {
            if (t->second.op == OpTypeArray) {
                auto len = m.constants.find(t->second.args[1]);
                rb.count = len != m.constants.end() ? len->second : 1;
            } else {
                rb.count = 0;
            }
            typeId = t->second.args[0];
            t = m.types.find(typeId);
        }
        if (t == m.types.end()) continue;
        switch (t->second.op) {
            case OpTypeStruct: {
                rb.kind = (v.storage == StStorageBuffer || m.bufferBlock.contains(typeId)) ? BindingKind::StorageBuffer : BindingKind::UniformBuffer;
                describe(m, typeId, rb.block, 0, 0);
                if (auto tn = m.names.find(typeId); tn != m.names.end()) rb.block.name = tn->second;
                // read-only: the variable, or every member of its block, is NonWritable
                bool allMembers = !t->second.args.empty();
                for (uint32_t i = 0; i < t->second.args.size(); ++i) allMembers &= m.memberNonWritable.contains({typeId, i});
                rb.readOnly = rb.kind == BindingKind::UniformBuffer || m.nonWritable.contains(v.id) || allMembers;
                break;
            }
            case OpTypeImage:
                rb.kind = t->second.args.size() > 5 && t->second.args[5] == 2 ? BindingKind::StorageTexture : BindingKind::SampledTexture;
                rb.readOnly = rb.kind == BindingKind::SampledTexture || m.nonWritable.contains(v.id);
                break;
            case OpTypeSampler:
                rb.kind = BindingKind::Sampler;
                rb.readOnly = true;
                break;
            case OpTypeSampledImage:
                rb.kind = BindingKind::CombinedTextureSampler;
                rb.readOnly = true;
                break;
            case OpTypeAccelerationStructure:
                rb.kind = BindingKind::AccelerationStructure;
                rb.readOnly = true;
                break;
            default: break;
        }
        auto n = m.names.find(v.id);
        rb.name = n != m.names.end() ? n->second : (rb.block.name.empty() ? std::format("binding {}", rb.binding) : rb.block.name);
        out.bindings.push_back(std::move(rb));
    }
    std::sort(out.bindings.begin(), out.bindings.end(), [](const ReflectedBinding& a, const ReflectedBinding& b) {
        return a.set != b.set ? a.set < b.set : a.binding < b.binding;
    });
    out.valid = true;
    return true;
}

// ============================================================================== WGSL reflection

bool reflectWgsl(std::string_view src, ShaderReflection& out) {
    out = {};
    auto number = [&](size_t at, uint32_t& value) {
        value = 0;
        bool any = false;
        while (at < src.size() && src[at] >= '0' && src[at] <= '9') {
            value = value * 10 + static_cast<uint32_t>(src[at++] - '0');
            any = true;
        }
        return any;
    };
    for (size_t pos = src.find("@group("); pos != std::string_view::npos; pos = src.find("@group(", pos + 1)) {
        ReflectedBinding rb;
        if (!number(pos + 7, rb.set)) continue;
        const size_t b = src.find("@binding(", pos);
        const size_t end = src.find(';', pos);
        if (b == std::string_view::npos || end == std::string_view::npos || b > end || !number(b + 9, rb.binding)) continue;
        std::string_view decl = src.substr(b, end - b);
        const size_t var = decl.find("var");
        if (var == std::string_view::npos) continue;
        std::string_view rest = decl.substr(var + 3);
        const size_t gt = rest.find('>');
        if (rest.starts_with("<uniform")) {
            rb.kind = BindingKind::UniformBuffer;
            rb.readOnly = true;
        } else if (rest.starts_with("<storage")) {
            rb.kind = BindingKind::StorageBuffer;
            rb.readOnly = rest.substr(0, gt).find("read_write") == std::string_view::npos;
        }
        if (rb.kind != BindingKind::Unknown && gt != std::string_view::npos) rest = rest.substr(gt + 1);
        const size_t colon = rest.find(':');
        if (colon == std::string_view::npos) continue;
        std::string_view name = rest.substr(0, colon);
        while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.remove_prefix(1);
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.remove_suffix(1);
        std::string_view type = rest.substr(colon + 1);
        while (!type.empty() && type.front() == ' ') type.remove_prefix(1);
        if (rb.kind == BindingKind::Unknown) {
            if (type.starts_with("texture_storage")) {
                rb.kind = BindingKind::StorageTexture;
                rb.readOnly = type.find("write") == std::string_view::npos;
            } else if (type.starts_with("texture")) {
                rb.kind = BindingKind::SampledTexture;
                rb.readOnly = true;
            } else if (type.starts_with("sampler")) {
                rb.kind = BindingKind::Sampler;
                rb.readOnly = true;
            }
        }
        rb.name = std::string(name);
        out.bindings.push_back(std::move(rb));
    }
    out.valid = true;
    return true;
}

// ============================================================================== values

namespace {

float halfToFloat(uint16_t h) {
    const uint32_t sign = (h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1F;
    uint32_t mant = h & 0x3FF;
    uint32_t bits;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {  // subnormal
            exp = 127 - 15 + 1;
            while (!(mant & 0x400)) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x3FF;
            bits = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
    }
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

std::string scalarText(ScalarType type, uint32_t bytes, const uint8_t* p) {
    switch (type) {
        case ScalarType::Float: {
            if (bytes == 8) {
                double d;
                std::memcpy(&d, p, 8);
                return std::format("{:.6g}", d);
            }
            float f;
            std::memcpy(&f, p, 4);
            return std::format("{:.6g}", f);
        }
        case ScalarType::Half: {
            uint16_t h;
            std::memcpy(&h, p, 2);
            return std::format("{:.4g}", halfToFloat(h));
        }
        case ScalarType::Int: {
            int32_t i;
            std::memcpy(&i, p, 4);
            return std::to_string(i);
        }
        case ScalarType::Uint: {
            uint32_t u;
            std::memcpy(&u, p, 4);
            return std::to_string(u);
        }
        case ScalarType::Bool: {
            uint32_t u;
            std::memcpy(&u, p, 4);
            return u ? "true" : "false";
        }
        case ScalarType::Unknown: break;
    }
    return "?";
}

const char* scalarName(ScalarType type) {
    switch (type) {
        case ScalarType::Float: return "float";
        case ScalarType::Half: return "half";
        case ScalarType::Int: return "int";
        case ScalarType::Uint: return "uint";
        case ScalarType::Bool: return "bool";
        case ScalarType::Unknown: break;
    }
    return "struct";
}

}  // namespace

std::string formatField(const ReflectedField& f, std::span<const uint8_t> data) {
    if (f.arrayCount) {
        const std::string count = f.arrayCount == UINT32_MAX ? std::string("runtime") : std::to_string(f.arrayCount);
        return std::format("[{} x {}{}]", count, scalarName(f.scalar), f.components > 1 ? std::to_string(f.components) : "");
    }
    if (!f.members.empty()) return std::format("{{{} members}}", f.members.size());
    if (f.scalar == ScalarType::Unknown) return "?";
    const uint32_t comp = f.components ? f.components : 1;
    const uint32_t scalarSize = f.scalar == ScalarType::Half ? 2 : (f.columns > 1 ? f.matrixStride / comp : f.size / comp);
    const uint32_t bytes = scalarSize ? scalarSize : 4;
    auto at = [&](uint32_t offset) -> const uint8_t* { return offset + bytes <= data.size() ? data.data() + offset : nullptr; };
    std::string out;
    if (f.columns > 1) {
        out = "(";
        for (uint32_t c = 0; c < f.columns; ++c) {
            out += c ? "; " : "";
            for (uint32_t r = 0; r < comp; ++r) {
                const uint8_t* p = at(f.offset + c * f.matrixStride + r * bytes);
                out += (r ? ", " : "") + (p ? scalarText(f.scalar, bytes, p) : std::string("?"));
            }
        }
        return out + ")";
    }
    if (comp == 1) {
        const uint8_t* p = at(f.offset);
        return p ? scalarText(f.scalar, bytes, p) : "?";
    }
    out = "(";
    for (uint32_t i = 0; i < comp; ++i) {
        const uint8_t* p = at(f.offset + i * bytes);
        out += (i ? ", " : "") + (p ? scalarText(f.scalar, bytes, p) : std::string("?"));
    }
    return out + ")";
}

// ============================================================================== texels

namespace {

float texelHalf(uint16_t h) {
    const uint32_t sign = (h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1F, mant = h & 0x3FF, bits;
    if (exp == 0) {
        if (!mant) bits = sign;
        else {
            exp = 113;
            while (!(mant & 0x400)) {
                mant <<= 1;
                --exp;
            }
            bits = sign | (exp << 23) | ((mant & 0x3FF) << 13);
        }
    } else if (exp == 31) bits = sign | 0x7F800000u | (mant << 13);
    else bits = sign | ((exp + 112) << 23) | (mant << 13);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

// unsigned float with `mant` mantissa bits and 5 exponent bits (R11G11B10)
float smallFloat(uint32_t v, int mant) {
    const uint32_t e = (v >> mant) & 0x1F, m = v & ((1u << mant) - 1);
    if (e == 0) return std::ldexp(static_cast<float>(m), -14 - mant);
    if (e == 31) return m ? NAN : INFINITY;
    return std::ldexp(1.0f + static_cast<float>(m) / static_cast<float>(1u << mant), static_cast<int>(e) - 15);
}

}  // namespace

bool decodeTexel(Format format, const uint8_t* p, float out[4]) {
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    using F = Format;
    switch (format) {
        case F::R8Unorm: out[0] = p[0] / 255.0f; return true;
        case F::R8Uint: out[0] = p[0]; return true;
        case F::RG8Unorm: out[0] = p[0] / 255.0f; out[1] = p[1] / 255.0f; return true;
        case F::RGBA8Unorm:
            for (int i = 0; i < 4; ++i) out[i] = p[i] / 255.0f;
            return true;
        case F::RGBA8Srgb:
            for (int i = 0; i < 3; ++i) out[i] = srgbToLinear(p[i] / 255.0f);
            out[3] = p[3] / 255.0f;
            return true;
        case F::BGRA8Unorm:
            out[0] = p[2] / 255.0f;
            out[1] = p[1] / 255.0f;
            out[2] = p[0] / 255.0f;
            out[3] = p[3] / 255.0f;
            return true;
        case F::BGRA8Srgb:
            out[0] = srgbToLinear(p[2] / 255.0f);
            out[1] = srgbToLinear(p[1] / 255.0f);
            out[2] = srgbToLinear(p[0] / 255.0f);
            out[3] = p[3] / 255.0f;
            return true;
        case F::RGB10A2Unorm: {
            uint32_t v;
            std::memcpy(&v, p, 4);
            out[0] = (v & 1023) / 1023.0f;
            out[1] = ((v >> 10) & 1023) / 1023.0f;
            out[2] = ((v >> 20) & 1023) / 1023.0f;
            out[3] = (v >> 30) / 3.0f;
            return true;
        }
        case F::RG11B10Float: {
            uint32_t v;
            std::memcpy(&v, p, 4);
            out[0] = smallFloat(v & 0x7FF, 6);
            out[1] = smallFloat((v >> 11) & 0x7FF, 6);
            out[2] = smallFloat(v >> 22, 5);
            return true;
        }
        case F::RGB9E5Float: {
            uint32_t v;
            std::memcpy(&v, p, 4);
            const float scale = std::ldexp(1.0f, static_cast<int>(v >> 27) - 24);
            for (int i = 0; i < 3; ++i) out[i] = static_cast<float>((v >> (i * 9)) & 511) * scale;
            return true;
        }
        case F::R16Float:
        case F::RG16Float:
        case F::RGBA16Float: {
            const int n = format == F::R16Float ? 1 : format == F::RG16Float ? 2 : 4;
            for (int i = 0; i < n; ++i) {
                uint16_t h;
                std::memcpy(&h, p + i * 2, 2);
                out[i] = texelHalf(h);
            }
            return true;
        }
        case F::R32Float:
        case F::RG32Float:
        case F::RGB32Float:
        case F::RGBA32Float:
        case F::D32Float:
        case F::D32FloatS8Uint: {
            const int n = format == F::RG32Float ? 2 : format == F::RGB32Float ? 3 : format == F::RGBA32Float ? 4 : 1;
            std::memcpy(out, p, static_cast<size_t>(n) * 4);
            return true;
        }
        case F::RGBA16Uint: {
            uint16_t v[4];
            std::memcpy(v, p, 8);
            for (int i = 0; i < 4; ++i) out[i] = static_cast<float>(v[i]);
            return true;
        }
        case F::R32Uint: {
            uint32_t v;
            std::memcpy(&v, p, 4);
            out[0] = static_cast<float>(v);
            return true;
        }
        case F::D16Unorm:
        case F::D16UnormS8Uint: {
            uint16_t v;
            std::memcpy(&v, p, 2);
            out[0] = v / 65535.0f;
            return true;
        }
        case F::X8D24Unorm:
        case F::D24UnormS8Uint: {
            uint32_t v;
            std::memcpy(&v, p, 4);
            out[0] = (v & 0xFFFFFF) / 16777215.0f;
            return true;
        }
        default: return false;
    }
}

}  // namespace me::rhi

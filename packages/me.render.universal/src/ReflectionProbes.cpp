#include "ReflectionProbes.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/rendering/RenderingAssets.h"

namespace me::render {
namespace {

constexpr rhi::Format kFormat = rhi::Format::RGBA16Float;
constexpr rhi::Stages kReaders = rhi::stage::VertexShader | rhi::stage::FragmentShader | rhi::stage::ComputeShader;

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

rhi::BufferTextureCopy sidesOf(uint32_t mip, uint32_t size, uint32_t baseLayer, uint64_t offset) {
    rhi::BufferTextureCopy c;
    c.bufferOffset = offset;
    c.texture.mip = mip;
    c.texture.baseLayer = baseLayer;
    c.texture.layerCount = 6;
    c.texture.width = c.texture.height = size;
    return c;
}

// The camera of each side of a cube: a cube is seen from inside, so its picture comes out mirrored (csProbeFace turns it).
struct CubeSide {
    Vec3 forward, up;  // along right, up, back of the box
};
constexpr CubeSide kSides[6] = {{{1, 0, 0}, {0, 1, 0}},  {{-1, 0, 0}, {0, 1, 0}}, {{0, 1, 0}, {0, 0, -1}},
                                {{0, -1, 0}, {0, 0, 1}}, {{0, 0, 1}, {0, 1, 0}},  {{0, 0, -1}, {0, 1, 0}}};

}  // namespace

// ================================================================================== resources

bool ReflectionProbes::init(rhi::Device& context, PostProcess* post, std::string* error) {
    ctx_ = &context;
    post_ = post;
    maxSlots_ = context.caps().backend == rhi::Backend::WebGPU ? 256 / 6 : 2048 / 6;  // (layers every device has)
    rhi::TextureDesc td;
    td.type = rhi::TextureType::Cube;
    td.format = kFormat;
    td.layers = 6;
    td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
    td.name = "Reflection probes: placeholder";
    placeholder_ = ctx_->createTexture(td);
    rhi::ViewDesc vd;
    vd.type = rhi::ViewType::CubeArray;
    vd.aspect = rhi::aspect::Color;
    vd.mipCount = 1;
    vd.layerCount = 6;
    if (placeholder_) placeholderView_ = ctx_->createView(placeholder_, vd);
    if (!placeholderView_) {
        if (error) *error = "reflection probes: no cube arrays on this device";
        return false;
    }
    ctx_->immediate([&](rhi::CommandList& cmd) {
        const float black[4] = {0, 0, 0, 0};
        transition(cmd, placeholder_, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0, rhi::stage::Clear, rhi::access::TransferWrite);
        cmd.clearColor(placeholder_, rhi::Layout::TransferDst, black, 0, 1, 0, 6);
        transition(cmd, placeholder_, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Clear, rhi::access::TransferWrite, rhi::stage::AllCommands,
                   rhi::access::ShaderSampledRead);
    });
    if (!post_) {
        if (error) *error = "no post-processing";
        return false;
    }
    if (!post_->computePipeline("reflectionprobe.csProbeFace") || !post_->computePipeline("reflectionprobe.csProbeMip") ||
        !post_->computePipeline("reflectionprobe.csProbePrefilter")) {
        if (error) *error = "shaders (reflectionprobe.*)";
        return false;
    }
    ready_ = true;
    return true;
}

void ReflectionProbes::destroyArray() {
    for (Slot& s : slots_)
        for (rhi::TextureView v : s.mips)
            if (v) ctx_->destroyView(v);
    slots_.clear();
    if (arrayView_) ctx_->destroyView(arrayView_);
    if (array_) ctx_->destroyTexture(array_);
    arrayView_ = {};
    array_ = {};
}

void ReflectionProbes::destroyWork() {
    for (rhi::TextureView v : workMips_) ctx_->destroyView(v);
    for (rhi::TextureView v : workSources_) ctx_->destroyView(v);
    workMips_.clear();
    workSources_.clear();
    if (workView_) ctx_->destroyView(workView_);
    if (work_) ctx_->destroyTexture(work_);
    workView_ = {};
    work_ = {};
    workResolution_ = 0;
    workWritten_ = false;
}

void ReflectionProbes::shutdown() {
    if (!ctx_) return;
    destroyArray();
    destroyWork();
    for (rhi::TextureView v : bakedSlot_.mips)
        if (v) ctx_->destroyView(v);
    bakedSlot_ = Slot{};
    if (baked_) ctx_->destroyTexture(baked_);
    baked_ = {};
    if (placeholderView_) ctx_->destroyView(placeholderView_);
    if (placeholder_) ctx_->destroyTexture(placeholder_);
    placeholderView_ = {};
    placeholder_ = {};
    entries_.clear();
    ready_ = false;
    ctx_ = nullptr;
    post_ = nullptr;
}

// An array with room for `slots` probes, with what the last one held (cmd: null when it held nothing).
bool ReflectionProbes::ensureArray(rhi::CommandList* cmd, uint32_t slots) {
    slots = std::min(slots, maxSlots_);
    if (array_ && slots_.size() >= slots) return true;
    const uint32_t mips = reflectionProbeMips(resolution_);
    rhi::TextureDesc td;
    td.type = rhi::TextureType::Cube;
    td.format = kFormat;
    td.width = td.height = resolution_;
    td.mips = mips;
    td.layers = slots * 6;
    td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::Storage | rhi::texture_usage::TransferDst | rhi::texture_usage::TransferSrc;
    td.name = "Reflection Probes";
    td.visualize = rhi::VisualizeHint::HdrColor;
    const rhi::Texture bigger = ctx_->createTexture(td);
    rhi::ViewDesc vd;
    vd.type = rhi::ViewType::CubeArray;
    vd.aspect = rhi::aspect::Color;
    vd.mipCount = mips;
    vd.layerCount = slots * 6;
    const rhi::TextureView view = bigger ? ctx_->createView(bigger, vd) : rhi::TextureView{};
    if (!view) {
        if (bigger) ctx_->destroyTexture(bigger);
        logWarn("reflection probes: no memory for {} probes of {} x {} pixels", slots, resolution_, resolution_);
        maxSlots_ = static_cast<uint32_t>(slots_.size());
        return false;
    }
    transition(*cmd, bigger, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0, rhi::stage::AllTransfer, rhi::access::TransferWrite);
    std::vector<rhi::TextureCopy> regions;
    for (uint32_t s = 0; s < slots_.size(); ++s)
        for (uint32_t m = 0; slots_[s].used && m < mips; ++m) {
            rhi::TextureCopy c;
            c.src.mip = m;
            c.src.baseLayer = s * 6;
            c.src.layerCount = 6;
            c.src.width = c.src.height = resolution_ >> m;
            c.dst = c.src;
            regions.push_back(c);
        }
    if (!regions.empty()) {
        transition(*cmd, array_, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferSrc, kReaders, 0, rhi::stage::AllTransfer, rhi::access::TransferRead);
        cmd->copyTexture(array_, rhi::Layout::TransferSrc, bigger, rhi::Layout::TransferDst, regions);
    }
    transition(*cmd, bigger, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::AllTransfer, rhi::access::TransferWrite, kReaders,
               rhi::access::ShaderSampledRead);
    std::vector<Slot> kept = std::move(slots_);
    for (Slot& s : kept) {  // (views of the old texture)
        for (rhi::TextureView v : s.mips)
            if (v) ctx_->destroyView(v);
        s.mips.clear();
    }
    slots_.clear();
    destroyArray();
    slots_ = std::move(kept);
    slots_.resize(slots);
    array_ = bigger;
    arrayView_ = view;
    return true;
}

bool ReflectionProbes::ensureWork(uint32_t resolution) {
    if (workResolution_ == resolution) return true;
    destroyWork();
    const uint32_t mips = static_cast<uint32_t>(std::bit_width(resolution));
    rhi::TextureDesc td;
    td.type = rhi::TextureType::Cube;
    td.format = kFormat;
    td.width = td.height = resolution;
    td.mips = mips;
    td.layers = 6;
    td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::Storage;
    td.name = "Reflection Probe (drawn)";
    td.visualize = rhi::VisualizeHint::HdrColor;
    work_ = ctx_->createTexture(td);
    if (!work_) return false;
    rhi::ViewDesc vd;
    vd.type = rhi::ViewType::Cube;
    vd.aspect = rhi::aspect::Color;
    vd.mipCount = mips;
    vd.layerCount = 6;
    workView_ = ctx_->createView(work_, vd);
    bool made = static_cast<bool>(workView_);
    for (uint32_t m = 0; m < mips; ++m) {
        vd.baseMip = m;
        vd.mipCount = 1;
        vd.type = rhi::ViewType::Cube;
        workSources_.push_back(ctx_->createView(work_, vd));
        vd.type = rhi::ViewType::Tex2DArray;
        workMips_.push_back(ctx_->createView(work_, vd));
        made = made && workSources_.back() && workMips_.back();
    }
    if (!made) {
        destroyWork();
        return false;
    }
    workResolution_ = resolution;
    return true;
}

rhi::TextureView ReflectionProbes::slotMip(Slot& slot, int32_t index, rhi::Texture array, uint32_t mip) {
    if (slot.mips.size() <= mip) slot.mips.resize(mip + 1);
    if (!slot.mips[mip]) {
        rhi::ViewDesc vd;
        vd.type = rhi::ViewType::Tex2DArray;
        vd.aspect = rhi::aspect::Color;
        vd.baseMip = mip;
        vd.mipCount = 1;
        vd.baseLayer = static_cast<uint32_t>(index) * 6;
        vd.layerCount = 6;
        slot.mips[mip] = ctx_->createView(array, vd);
    }
    return slot.mips[mip];
}

// A place in the array: a free one, one of a probe not seen for a while, or a bigger array. -1: none.
int32_t ReflectionProbes::takeSlot(rhi::CommandList& cmd, uint64_t id) {
    auto take = [&](size_t i) {
        slots_[i].used = true;
        slots_[i].owner = id;
        return static_cast<int32_t>(i);
    };
    for (size_t i = 0; i < slots_.size(); ++i)
        if (!slots_[i].used) return take(i);
    size_t oldest = SIZE_MAX;
    uint64_t oldestSeen = UINT64_MAX;
    for (size_t i = 0; i < slots_.size(); ++i) {
        const auto e = entries_.find(slots_[i].owner);
        const uint64_t seen = e == entries_.end() ? 0 : e->second.seen;
        if (seen < oldestSeen) {
            oldestSeen = seen;
            oldest = i;
        }
    }
    const size_t before = slots_.size();
    const bool stale = oldest != SIZE_MAX && oldestSeen + kKeepFrames < frame_;
    if (!stale && before < maxSlots_ && ensureArray(&cmd, static_cast<uint32_t>(std::max<size_t>(before * 2, 4))) && slots_.size() > before) return take(before);
    if (oldest == SIZE_MAX || oldestSeen + 2 >= frame_) return -1;  // (all of them are shown now)
    if (const auto e = entries_.find(slots_[oldest].owner); e != entries_.end()) entries_.erase(e);
    return take(oldest);
}

// ================================================================================== a view

bool ReflectionProbes::moved(const Place& a, const Place& b) {
    const Vec3 d = a.position - b.position;
    const float far = std::max({std::abs(a.position.x), std::abs(a.position.y), std::abs(a.position.z)});
    const float slack = 0.01f + far * 1e-6f;  // (what floats of a place far away are apart)
    return dot(d, d) > slack * slack || dot(a.right, b.right) < 0.9999f || dot(a.up, b.up) < 0.9999f;
}

void ReflectionProbes::beginView(rhi::CommandList& cmd, const SceneView& view, const QualityLevel& quality) {
    records_.clear();
    visible_.clear();
    origin_ = view.renderOrigin;
    if (frame_ != ctx_->frameNumber()) {
        frame_ = ctx_->frameNumber();
        sidesThisFrame_ = 0;
        if (entries_.size() > 64)  // probes of worlds that are gone
            std::erase_if(entries_, [&](const auto& e) { return e.second.slot < 0 && e.second.seen + 3600 < frame_; });
    }
    faces_ = quality.reflectionProbeFaces;
    const uint32_t resolution = quality.reflectionProbeResolution == 0 ? 0 : std::max(std::bit_floor(quality.reflectionProbeResolution), kReflectionProbeMinResolution);
    if (!ready_) return;
    if (resolution != resolution_) {
        destroyArray();
        entries_.clear();
        job_ = Job{};
        resolution_ = resolution;
    }
    if (resolution_ == 0 || view.lighting.reflectionProbes.empty()) return;

    for (const SceneReflectionProbe& p : view.lighting.reflectionProbes) {
        Visible v;
        v.probe = &p;
        const Vec3 offset = Vec3(p.position) - view.cameraPosition;
        const Vec3 back = p.forward * -1.0f;
        const Vec3 local{dot(offset, p.right), dot(offset, p.up), dot(offset, back)};
        const Vec3 away{std::max(std::abs(local.x) - p.size.x * 0.5f, 0.0f), std::max(std::abs(local.y) - p.size.y * 0.5f, 0.0f),
                        std::max(std::abs(local.z) - p.size.z * 0.5f, 0.0f)};
        v.distance = std::sqrt(lengthSq(away));
        if (p.drawDistance > 0.0f) {  // the last tenth of the way fades
            v.fade = std::clamp((p.drawDistance - v.distance) / (p.drawDistance * 0.1f), 0.0f, 1.0f);
            if (v.fade <= 0.0f) continue;
        }
        if (p.intensity < 0.0f || p.size.x <= 0.0f || p.size.y <= 0.0f || p.size.z <= 0.0f) continue;
        v.volume = p.size.x * p.size.y * p.size.z;
        v.place = {Vec3(p.capturePosition()) + origin_, p.right, p.up};
        visible_.push_back(v);
    }
    // nearest first: they get their pictures first, and the places when there are too few
    std::stable_sort(visible_.begin(), visible_.end(), [](const Visible& a, const Visible& b) { return a.distance < b.distance; });
    uint32_t uploads = 0;
    const uint64_t generation = AssetManager::instance().generation<ReflectionProbeAsset>();
    for (const Visible& v : visible_) {
        const SceneReflectionProbe& p = *v.probe;
        Entry& known = entries_[p.id];
        known.seen = frame_;
        if (known.asset != p.baked) {
            known.asset = p.baked;
            known.file = {};
            known.fileVersion = 0;
            if (known.fromFile) known.valid = known.fromFile = false;
            if (p.baked) {
                registerRenderingAssetLoaders();
                known.file = AssetManager::instance().load<ReflectionProbeAsset>(p.baked);
            }
            known.generation = generation;
        } else if (known.generation != generation) {
            // baked again, or imported again: the manager may have another file for the id now. Its picture replaces the old one
            // once it is read (until then `file` is not ready and the old one stays)
            known.generation = generation;
            if (p.baked) known.file = AssetManager::instance().load<ReflectionProbeAsset>(p.baked);
        }
        const bool wantsFile = p.mode == ReflectionProbeMode::Baked && known.asset && known.file.state() != AssetState::Failed;
        if (wantsFile && known.file.ready() && known.fileVersion != known.file.version() && uploads < 4) {
            const uint64_t version = known.file.version();
            const std::shared_ptr<const ReflectionProbeAsset> asset = known.file.get();
            if (known.slot < 0) {
                const int32_t slot = takeSlot(cmd, p.id);
                entries_[p.id].slot = slot;
            }
            Entry& e = entries_[p.id];  // (takeSlot may have erased others)
            if (e.slot >= 0 && asset) {
                upload(cmd, e, *asset);
                ++uploads;
                e.fileVersion = version;
                e.valid = e.fromFile = true;
                e.request = p.refreshRequest;
                e.again = 0;
                e.taken = v.place;
            }
        }
    }
    // the ones that cover others first: priority, then the smaller box
    std::vector<const Visible*> order;
    for (const Visible& v : visible_) order.push_back(&v);
    std::stable_sort(order.begin(), order.end(), [](const Visible* a, const Visible* b) {
        return a->probe->priority != b->probe->priority ? a->probe->priority > b->probe->priority : a->volume < b->volume;
    });
    for (const Visible* v : order) {
        const auto found = entries_.find(v->probe->id);
        if (found == entries_.end() || !found->second.valid || found->second.slot < 0) continue;
        const SceneReflectionProbe& p = *v->probe;
        GpuLight g{};
        const Vec3 half = p.size * 0.5f;
        const Vec3 c = p.position;
        set4(g.positionRange, c.x, c.y, c.z, std::sqrt(lengthSq(half)) + p.blendDistance + 0.01f);
        set4(g.colorType, static_cast<float>(found->second.slot), p.intensity, p.brightnessAdaptation, kGpuLightProbe);
        set4(g.directionCos, p.captureOffset.x, p.captureOffset.y, p.captureOffset.z, p.blendDistance);
        set4(g.params, half.x, half.y, half.z, p.boxProjection ? 1.0f : 0.0f);
        set4(g.right, p.right.x, p.right.y, p.right.z, v->fade);
        set4(g.up, p.up.x, p.up.y, p.up.z, 0.0f);
        records_.push_back(g);
    }
}

void ReflectionProbes::frameData(float preExposure, float out[4]) const {
    if (records_.empty() || !arrayView_) return;
    set4(out, 1.0f, preExposure / kReflectionProbeScale, static_cast<float>(reflectionProbeMips(resolution_) - 1), 0.0f);
}

void ReflectionProbes::upload(rhi::CommandList& cmd, Entry& e, const ReflectionProbeAsset& asset) {
    const ReflectionProbeAsset* source = &asset;
    ReflectionProbeAsset resized;
    if (asset.resolution != resolution_) {
        resized = asset;
        resizeReflectionProbe(resized, resolution_);
        source = &resized;
    }
    uint64_t bytes = 0;
    for (const auto& mip : source->mips) bytes += mip.size() * 2;
    const rhi::Buffer staging = ctx_->createBuffer({bytes, rhi::buffer_usage::TransferSrc, rhi::Memory::Upload, "Reflection probe upload"});
    if (!staging) return;
    auto* mapped = static_cast<uint8_t*>(ctx_->mapped(staging));
    std::vector<rhi::BufferTextureCopy> regions;
    uint64_t at = 0;
    const uint32_t layer = static_cast<uint32_t>(e.slot) * 6;
    for (uint32_t m = 0; m < source->mips.size(); ++m) {
        std::memcpy(mapped + at, source->mips[m].data(), source->mips[m].size() * 2);
        regions.push_back(sidesOf(m, resolution_ >> m, layer, at));
        at += source->mips[m].size() * 2;
    }
    ctx_->flush(staging, 0, bytes);
    transition(cmd, array_, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferDst, kReaders, 0, rhi::stage::Copy, rhi::access::TransferWrite, layer, 6);
    cmd.copyBufferToTexture(staging, array_, rhi::Layout::TransferDst, regions);
    transition(cmd, array_, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Copy, rhi::access::TransferWrite, kReaders, rhi::access::ShaderSampledRead,
               layer, 6);
    ctx_->destroyBuffer(staging);  // (once the GPU is done with it)
}

// ================================================================================== pictures

std::optional<ReflectionProbes::Side> ReflectionProbes::nextSide(rhi::CommandList& cmd, bool loading) {
    if (!ready_) return std::nullopt;
    if (!baking_) {
        if (resolution_ == 0 || faces_ == 0 || sidesThisFrame_ >= faces_) return std::nullopt;
        // the probe being drawn goes on while a view shows it
        if (job_.active) {
            const bool shown = std::any_of(visible_.begin(), visible_.end(), [&](const Visible& v) { return v.probe->id == job_.id; });
            if (!shown) {
                const auto e = entries_.find(job_.id);
                if (e != entries_.end() && e->second.seen + 8 >= frame_) return std::nullopt;  // (another view's: its turn comes)
                job_ = Job{};
            }
        }
        if (!job_.active) {
            // without a picture first (nearest first), then what was asked for, then the live ones in turn
            const Visible* best = nullptr;
            int bestRank = 3;
            uint64_t bestCaptured = 0;
            for (const Visible& v : visible_) {
                const SceneReflectionProbe& p = *v.probe;
                const auto found = entries_.find(p.id);
                if (found == entries_.end()) continue;
                Entry& e = found->second;
                int rank = 3;
                if (!e.valid) {
                    if (p.mode == ReflectionProbeMode::Baked && e.asset && e.file.state() == AssetState::Loading) continue;
                    if (p.mode == ReflectionProbeMode::Baked && e.asset && e.file.ready() && e.fileVersion != e.file.version()) continue;
                    if (loading && e.waited < kWaitForAssets) {
                        ++e.waited;
                        continue;
                    }
                    rank = 0;
                } else if (e.request != p.refreshRequest || e.again > 0 || (e.fromFile ? p.mode == ReflectionProbeMode::OnDemand : moved(e.taken, v.place) && p.mode != ReflectionProbeMode::Live)) {
                    rank = 1;
                } else if (p.mode == ReflectionProbeMode::Live) {
                    rank = 2;
                }
                if (rank < bestRank || (rank == 2 && bestRank == 2 && e.captured < bestCaptured)) {
                    best = &v;
                    bestRank = rank;
                    bestCaptured = e.captured;
                }
            }
            if (!best) return std::nullopt;
            if (int32_t& slot = entries_[best->probe->id].slot; slot < 0) {
                slot = takeSlot(cmd, best->probe->id);
                if (slot < 0) return std::nullopt;  // more probes in sight than fit: the nearest have theirs
            }
            job_ = Job{};
            job_.active = true;
            job_.id = best->probe->id;
            job_.place = best->place;
            job_.request = best->probe->refreshRequest;
            job_.baked = best->probe->mode == ReflectionProbeMode::Baked;
            job_.still = best->probe->mode != ReflectionProbeMode::Live;
        }
        ++sidesThisFrame_;
    } else if (!job_.active) {
        return std::nullopt;
    }
    const uint32_t resolution = baking_ ? bakeResolution_ : resolution_;
    if (!ensureWork(resolution)) {
        job_ = Job{};
        return std::nullopt;
    }
    const Vec3 back = cross(job_.place.right, job_.place.up);
    auto world = [&](const Vec3& d) { return job_.place.right * d.x + job_.place.up * d.y + back * d.z; };
    Side s;
    s.position = job_.place.position - origin_;
    s.forward = world(kSides[job_.side].forward);
    s.up = world(kSides[job_.side].up);
    s.size = resolution * kSupersampling;
    s.still = job_.still;
    s.first = job_.side == 0;
    return s;
}

void ReflectionProbes::dispatch(rhi::CommandList& cmd, uint32_t frameIndex, const char* kernel, const PostProcess::SetBindings& bindings, const float push[8],
                                uint32_t size, uint32_t sides) {
    const rhi::Pipeline pipeline = post_->computePipeline(kernel);
    const rhi::ResourceSet set = post_->allocateSet(frameIndex);
    PostProcess::SetBindings sb = bindings;
    const float none[8] = {};
    if (!pipeline || !set || !post_->uploadParams(frameIndex, none, sizeof(none), sb.uniform, sb.uniformOffset)) return;
    post_->writeSet(set, sb);
    cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
    cmd.bindSets(rhi::BindPoint::Compute, post_->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
    cmd.pushConstants(post_->layout_, rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex, 0, 32, push);
    cmd.dispatch((size + 7) / 8, (size + 7) / 8, sides);
}

void ReflectionProbes::recordSide(RenderGraph& graph, uint32_t frameIndex, RGTexture color, RGTexture depth, float preExposure) {
    if (!job_.active) return;
    post_->beginFrame(frameIndex);
    RGGroup group(graph, "Reflection Probe");
    const uint32_t side = job_.side;
    const uint32_t resolution = workResolution_;
    RGImportedTexture state;  // (between frames it stays as the passes write it)
    state.image = work_;
    state.view = workView_;
    state.layout = workWritten_ ? rhi::Layout::General : rhi::Layout::Undefined;
    state.stages = rhi::stage::ComputeShader;
    state.access = rhi::access::ShaderStorageWrite;
    state.finalLayout = rhi::Layout::General;
    state.finalStages = rhi::stage::ComputeShader;
    state.finalAccess = rhi::access::ShaderStorageWrite | rhi::access::ShaderSampledRead;
    const RGTexture cube = graph.importTexture("Reflection Probe (drawn)", {resolution, resolution, kFormat, 6, static_cast<uint32_t>(workMips_.size()), 1, rhi::VisualizeHint::HdrColor}, state);
    workWritten_ = true;
    graph.addPass("Reflection Probe Side", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(depth);
        b.readWrite(cube, RGUsage::StorageReadWrite);  // (the other sides stay)
        b.sideEffects();
        return [=, this](RGContext& c) {
            const float push[8] = {static_cast<float>(side), static_cast<float>(resolution), static_cast<float>(kSupersampling),
                                   kReflectionProbeScale / std::max(preExposure, 1e-30f), 0, 0, 0, 0};
            PostProcess::SetBindings sb;
            sb.textures[0] = c.view(color);
            sb.textures[1] = c.view(depth);
            sb.storage = workMips_[0];
            dispatch(c.cmd, frameIndex, "reflectionprobe.csProbeFace", sb, push, resolution, 1);
        };
    });
    if (++job_.side < 6) return;

    // ---- all sides are there: the cube filtered into its place
    Slot* slot = &bakedSlot_;
    int32_t index = 0;
    rhi::Texture array = baked_;
    if (!baking_) {
        const auto found = entries_.find(job_.id);
        if (found == entries_.end()) {
            job_ = Job{};
            return;
        }
        Entry& e = found->second;
        if (e.slot < 0) {  // (lost since the first side was drawn)
            job_ = Job{};
            return;
        }
        const bool fresh = !e.valid;
        slot = &slots_[static_cast<size_t>(e.slot)];
        index = e.slot;
        array = array_;
        if (fresh) e.again = 1;  // once more, now with this picture in what is shiny
        else if (e.request != job_.request) e.again = 1;
        else if (e.again > 0) --e.again;
        e.valid = true;
        e.fromFile = false;
        if (!job_.baked) e.fileVersion = 0;  // (Baked again: from its file again)
        e.request = job_.request;
        e.taken = job_.place;
        e.captured = frame_;
        ++captures_;
    }
    graph.addPass("Reflection Probe Filter", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.readWrite(cube, RGUsage::StorageReadWrite);
        b.sideEffects();  // writes the array of all probes, which the graph does not track
        return [=, this](RGContext& c) { filter(c, frameIndex, *slot, index, array, resolution); };
    });
    job_ = Job{};
}

void ReflectionProbes::filter(RGContext& c, uint32_t frameIndex, Slot& slot, int32_t index, rhi::Texture array, uint32_t resolution) {
    rhi::MemoryBarrier written;
    written.srcStages = written.dstStages = rhi::stage::ComputeShader;
    written.srcAccess = rhi::access::ShaderStorageWrite;
    written.dstAccess = rhi::access::ShaderSampledRead;
    for (uint32_t m = 1; m < workMips_.size(); ++m) {
        c.cmd.barrier(written);
        const float push[8] = {static_cast<float>(resolution >> m), 0, 0, 0, 0, 0, 0, 0};
        PostProcess::SetBindings sb;
        sb.textures[3] = workSources_[m - 1];
        sb.layouts[3] = rhi::Layout::General;
        sb.storage = workMips_[m];
        dispatch(c.cmd, frameIndex, "reflectionprobe.csProbeMip", sb, push, resolution >> m, 6);
    }
    c.cmd.barrier(written);
    const uint32_t layer = static_cast<uint32_t>(index) * 6;
    transition(c.cmd, array, rhi::Layout::Undefined, rhi::Layout::General, kReaders, 0, rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, layer, 6);
    for (uint32_t m = 0; m < reflectionProbeMips(resolution); ++m) {
        const uint32_t size = resolution >> m;
        const float push[8] = {reflectionProbeRoughness(size), static_cast<float>(size), static_cast<float>(resolution), static_cast<float>(workMips_.size()), 0, 0, 0, 0};
        PostProcess::SetBindings sb;
        sb.textures[3] = workView_;
        sb.layouts[3] = rhi::Layout::General;
        sb.storage = slotMip(slot, index, array, m);
        dispatch(c.cmd, frameIndex, "reflectionprobe.csProbePrefilter", sb, push, size, 6);
    }
    transition(c.cmd, array, rhi::Layout::General, rhi::Layout::ShaderReadOnly, rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, kReaders,
               rhi::access::ShaderSampledRead, layer, 6);
}

ReflectionProbes::Stats ReflectionProbes::stats() const {
    Stats s;
    s.shown = static_cast<uint32_t>(records_.size());
    s.waiting = static_cast<uint32_t>(visible_.size() - records_.size());
    s.slots = static_cast<uint32_t>(slots_.size());
    s.captures = captures_;
    return s;
}

// ================================================================================== baking

void ReflectionProbes::beginBake(const SceneReflectionProbe& probe, const Vec3& renderOrigin, uint32_t resolution) {
    resolution = std::max(std::bit_floor(resolution), kReflectionProbeMinResolution);
    if (baked_ && bakeResolution_ != resolution) {
        for (rhi::TextureView v : bakedSlot_.mips)
            if (v) ctx_->destroyView(v);
        bakedSlot_ = Slot{};
        ctx_->destroyTexture(baked_);
        baked_ = {};
    }
    bakeResolution_ = resolution;
    if (!baked_) {
        rhi::TextureDesc td;
        td.type = rhi::TextureType::Cube;
        td.format = kFormat;
        td.width = td.height = resolution;
        td.mips = reflectionProbeMips(resolution);
        td.layers = 6;
        td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::Storage | rhi::texture_usage::TransferSrc;
        td.name = "Reflection Probe (baked)";
        baked_ = ctx_->createTexture(td);
    }
    origin_ = renderOrigin;
    job_ = Job{};
    job_.active = ready_ && baked_;
    job_.id = probe.id;
    job_.place = {Vec3(probe.capturePosition()) + renderOrigin, probe.right, probe.up};
    baking_ = true;
}

bool ReflectionProbes::readBack(ReflectionProbeAsset& out) {
    baking_ = false;
    job_ = Job{};
    if (!baked_) return false;
    ReflectionProbeAsset asset;
    asset.resolution = bakeResolution_;
    std::vector<rhi::BufferTextureCopy> regions;
    uint64_t bytes = 0;
    for (uint32_t m = 0; m < reflectionProbeMips(bakeResolution_); ++m) {
        const uint32_t size = bakeResolution_ >> m;
        regions.push_back(sidesOf(m, size, 0, bytes));
        asset.mips.emplace_back(ReflectionProbeAsset::mipBytes(size) / 2);
        bytes += ReflectionProbeAsset::mipBytes(size);
    }
    const rhi::Buffer buffer = ctx_->createBuffer({bytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Reflection probe readback"});
    if (!buffer) return false;
    ctx_->immediate([&](rhi::CommandList& cmd) {
        transition(cmd, baked_, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferSrc, kReaders, 0, rhi::stage::Copy, rhi::access::TransferRead);
        cmd.copyTextureToBuffer(baked_, rhi::Layout::TransferSrc, buffer, regions);
        transition(cmd, baked_, rhi::Layout::TransferSrc, rhi::Layout::ShaderReadOnly, rhi::stage::Copy, 0, kReaders, rhi::access::ShaderSampledRead);
    });
    ctx_->invalidate(buffer, 0, bytes);
    const auto* mapped = static_cast<const uint8_t*>(ctx_->mapped(buffer));
    if (mapped)
        for (size_t m = 0; m < regions.size(); ++m) std::memcpy(asset.mips[m].data(), mapped + regions[m].bufferOffset, asset.mips[m].size() * 2);
    ctx_->destroyBuffer(buffer);
    if (mapped) out = std::move(asset);
    return mapped != nullptr;
}

}  // namespace me::render

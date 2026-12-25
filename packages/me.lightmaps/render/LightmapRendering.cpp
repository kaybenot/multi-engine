#include "LightmapRendering.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/core/Hash.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/lightmaps/LightmapComponents.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/render/TextureUpload.h"
#include "me/rendering/RenderComponents.h"
#include "me/rhi/CommandList.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

namespace me::render {
namespace {

using namespace me::lightmaps;
using Clock = std::chrono::steady_clock;
constexpr const char* kId = "me.lightmaps";

// ================================================================================== the bakes

// Where an object can be found by its mesh and place: cells of 1 m, so that a place that differs in the last bits is found too.
uint64_t cellKey(uint64_t mesh, int64_t x, int64_t y, int64_t z) {
    uint64_t h = hashCombine(0x4c4d4150ull, mesh);
    h = hashCombine(h, static_cast<uint64_t>(x));
    h = hashCombine(h, static_cast<uint64_t>(y));
    return hashCombine(h, static_cast<uint64_t>(z));
}

struct Bake {
    std::filesystem::path path;
    // written by the job, read once it is done
    std::shared_ptr<const LightmapHeader> header;
    std::unordered_multimap<uint64_t, uint32_t> places;  // cellKey -> object
    std::string error;
    JobSystem::Handle job;
    bool reported = false;

    void read() {
        const std::unique_ptr<vfs::File> f = vfs::open(path, &error);
        auto h = std::make_shared<LightmapHeader>();
        if (!f || !readLightmapHeader(*f, *h, &error)) {
            if (error.empty()) error = "the file cannot be read";
            return;
        }
        places.reserve(h->objects.size());
        for (uint32_t i = 0; i < h->objects.size(); ++i) {
            const WorldPosition& p = h->objects[i].position;
            places.emplace(cellKey(h->objects[i].mesh, std::llround(p.exactX()), std::llround(p.exactY()), std::llround(p.exactZ())), i);
        }
        header = std::move(h);
    }

    // The object with this mesh at this place, or -1.
    int64_t find(uint64_t mesh, const WorldPosition& position, const float (&axes)[9]) const {
        constexpr double kNear = 2e-3;
        const double at[3] = {position.exactX(), position.exactY(), position.exactZ()};
        int64_t cells[3][2];
        for (int c = 0; c < 3; ++c) cells[c][0] = std::llround(at[c] - kNear), cells[c][1] = std::llround(at[c] + kNear);
        float size = 0.0f;
        for (float a : axes) size = std::max(size, std::fabs(a));
        for (int i = 0; i < 8; ++i) {
            const int x = i & 1, y = (i >> 1) & 1, z = i >> 2;
            if ((x && cells[0][0] == cells[0][1]) || (y && cells[1][0] == cells[1][1]) || (z && cells[2][0] == cells[2][1])) continue;
            const auto [first, last] = places.equal_range(cellKey(mesh, cells[0][x], cells[1][y], cells[2][z]));
            for (auto it = first; it != last; ++it) {
                const LightmapObject& o = header->objects[it->second];
                if (o.mesh != mesh || lengthSq(o.position - position) > static_cast<float>(kNear * kNear)) continue;
                bool same = true;
                for (int k = 0; k < 9 && same; ++k) same = std::fabs(o.axes[k] - axes[k]) <= 1e-3f * size + 1e-6f;
                if (same) return it->second;
            }
        }
        return -1;
    }
};

std::unordered_map<uint64_t, std::shared_ptr<Bake>> g_bakes;
uint64_t g_generation = 1;  // changes with reloadLightmaps()

// Null: not read yet, or broken.
std::shared_ptr<const Bake> bakeOf(uint64_t asset, std::string* error = nullptr) {
    if (!asset) return nullptr;
    std::shared_ptr<Bake>& bake = g_bakes[asset];
    if (!bake) {
        const AssetDatabase* assets = activeAssets();
        const AssetInfo* info = assets ? assets->find(asset) : nullptr;
        if (!info) {  // (it may still come: asked for again next time)
            if (error) *error = "the file is not in the project";
            return nullptr;
        }
        bake = std::make_shared<Bake>();
        bake->path = info->path;
        bake->job = JobSystem::instance().run([bake] { bake->read(); }, JobSystem::Priority::Background);
    }
    if (!bake->job.done()) return nullptr;
    if (!bake->error.empty()) {
        if (error) *error = bake->error;
        if (!bake->reported) logWarn("lightmap {}: {}", AssetDatabase::idToString(asset), bake->error);
        bake->reported = true;
        return nullptr;
    }
    return bake;
}

const Lightmaps* lightmapsOf(const World& world, EntityId e, ComponentId id) { return static_cast<const Lightmaps*>(world.get(id, e)); }

// The bakes a component shows, with their weights.
struct Shares {
    uint64_t asset[2] = {};
    float weight[2] = {};
    int count = 0;
};
Shares sharesOf(const Lightmaps& l) {
    Shares s;
    const float blend = l.next ? std::clamp(l.blend, 0.0f, 1.0f) : 0.0f;
    if (l.data && blend < 1.0f) s.asset[s.count] = l.data, s.weight[s.count++] = 1.0f - blend;
    if (l.next && blend > 0.0f) s.asset[s.count] = l.next, s.weight[s.count++] = blend;
    return s;
}

// ================================================================================== the GPU's side

// A texture of a bake: a page, or small versions of 16.
struct Slot {
    uint64_t asset = 0;
    uint32_t texture = UINT32_MAX;
    Clock::time_point since;  // when it was there
};
struct Texture {  // what is known of one texture of a bake this renderer shows
    int layer = -1;           // on the GPU
    bool broken = false;
    float distance = 1e30f;   // to the nearest camera, this round
};
struct Loading {
    struct Data {
        TextureData layers[kLightmapLayers];
        bool ok = false;
    };
    uint64_t asset = 0;
    uint32_t texture = 0;
    std::shared_ptr<const Bake> bake;
    std::shared_ptr<Data> data;
    JobSystem::Handle job;
};
struct Shown {  // a bake this renderer shows
    std::shared_ptr<const Bake> bake;
    std::vector<Texture> textures;
    uint64_t round = 0;  // when it was last asked for
};
// What an entity's items get. Its address stays the same: DrawItem::light points to it.
struct ObjectLight {
    SurfaceLight light;
    // what it was made from
    MeshHandle mesh = 0;
    SceneInstance instance{};
    Vec3 rest;
    uint64_t bakes = 0;  // hash of the bakes that were ready
    struct Place {
        uint64_t asset = 0;
        LightmapRect rect;
    };
    Place places[2];
    int count = 0;
    uint64_t round = 0;
};
struct WorldLights {
    std::unordered_map<uint32_t, std::unique_ptr<ObjectLight>> objects;
    uint64_t round = 0;
};

class LightmapExtension;
std::unordered_map<const SceneRenderer*, LightmapExtension*> g_extensions;

class LightmapExtension final : public RendererExtension {
public:
    bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string*) override {
        renderer_ = &renderer;
        device_ = in.device;
        g_extensions[&renderer] = this;
        return true;
    }
    void shutdown() override {
        for (Loading& l : loading_) JobSystem::instance().wait(l.job);
        loading_.clear();
        dropTextures();
        if (renderer_) g_extensions.erase(renderer_);
        renderer_ = nullptr;
    }
    bool lightmaps(ExtensionLightmaps& out) const override {
        if (!data_.view) return false;
        out.light = light_.view;
        out.data = data_.view;
        return true;
    }

    void lightItems(const World& world, const std::vector<ItemView>& views, std::vector<DrawItem>& items) {
        const ComponentId id = world.registry().idOf(kLightmapsName);
        if (id == kInvalidComponent) return;
        const std::vector<EntityId>& with = world.entitiesWith(id);
        if (with.empty() && shown_.empty()) return;
        ME_PROFILE_SCOPE("Lightmaps");
        // Loading and dropping pages changes what layers hold, so it happens between frames: before the first world of one gets its
        // light. (Several views of one world share a frame. Pictures made without presenting frames: the same world a fifth time.)
        if (const uint64_t frame = device_->frameNumber(); frame != frame_ || served_[&world] >= 4) {
            frame_ = frame;
            served_.clear();
            endRound();
        }
        ++served_[&world];
        if (with.empty()) return;
        WorldLights& lights = worlds_[&world];
        lights.round = round_;

        struct Active {
            Shares shares;
            float strength;
        };
        std::vector<Active> active;
        uint64_t ready = hashCombine(g_generation, 7);
        for (EntityId e : with) {
            const Lightmaps* l = lightmapsOf(world, e, id);
            if (!l) continue;
            memoryMB_ = std::max(memoryMB_, l->memoryMB);
            fade_ = std::max(l->fade, 0.0f);
            const Shares wanted = sharesOf(*l);
            Shares s;
            for (int i = 0; i < wanted.count; ++i) {
                const Shown* shown = show(wanted.asset[i], views);
                if (!shown) continue;
                s.asset[s.count] = wanted.asset[i];
                s.weight[s.count++] = wanted.weight[i];
                ready = hashCombine(ready, wanted.asset[i]);
            }
            if (!s.count) continue;
            // (one of the two still comes: all of the other)
            const float sum = s.weight[0] + (s.count > 1 ? s.weight[1] : 0.0f);
            for (int i = 0; i < s.count; ++i) s.weight[i] /= std::max(sum, 1e-6f);
            active.push_back({s, l->strength});
        }
        if (active.empty() || !data_.view) return;

        const ComponentHandle<Model> model(world.registry(), kModelName);
        const auto now = Clock::now();
        uint32_t lastEntity = 0;
        ObjectLight* last = nullptr;
        for (DrawItem& item : items) {
            if (!item.entity || item.light || item.boneCount || item.vertices) continue;
            if (item.entity != lastEntity) {  // (the parts of a model follow each other)
                lastEntity = item.entity;
                std::unique_ptr<ObjectLight>& o = lights.objects[item.entity];
                if (!o) o = std::make_unique<ObjectLight>();
                last = o.get();
                if (last->round != round_ || last->bakes != ready) {
                    if (last->bakes != ready || !sameObject(*last, item)) find(*last, world, model, item, active, ready);
                    last->round = round_;
                    fill(*last, active, now);
                    if (last->light.mapCount) ++counting_;
                }
            }
            if (!last->light.mapCount) continue;
            item.light = &last->light;
            item.waitsForBake = false;
        }
    }

    LightmapStats stats() const {
        LightmapStats s;
        for (const auto& [asset, shown] : shown_) {
            s.pages += static_cast<uint32_t>(shown.bake->header->pages.size());
            for (size_t i = 0; i < shown.bake->header->pages.size(); ++i) s.loadedPages += shown.textures[i].layer >= 0;
        }
        s.loading = static_cast<uint32_t>(loading_.size());
        s.objects = counted_;
        s.gpuBytes = gpuBytes_;
        return s;
    }

private:
    struct Array {
        rhi::Texture texture;
        rhi::TextureView view;
    };

    static bool sameObject(const ObjectLight& o, const DrawItem& item) {
        const SceneInstance &a = o.instance, &b = item.instance;
        return o.mesh == item.mesh && std::memcmp(a.position, b.position, sizeof(a.position)) == 0 && a.yaw == b.yaw && a.pitch == b.pitch && a.roll == b.roll &&
               std::memcmp(a.scale, b.scale, sizeof(a.scale)) == 0 && std::memcmp(&o.rest, &item.positionRest, sizeof(Vec3)) == 0;
    }

    void find(ObjectLight& o, const World& world, const ComponentHandle<Model>& modelId, const DrawItem& item, const auto& active, uint64_t ready) {
        o.mesh = item.mesh;
        o.instance = item.instance;
        o.rest = item.positionRest;
        o.bakes = ready;
        o.count = 0;
        const auto* model = modelId.id != kInvalidComponent ? static_cast<const Model*>(world.get(modelId.id, item.entity)) : nullptr;
        if (!model || !model->mesh) return;
        const SceneInstance& in = item.instance;
        WorldPosition position{in.position[0], in.position[1], in.position[2]};
        position.rest = item.positionRest;
        const Quat rotation = quatFromYawPitchRoll(in.yaw, in.pitch, in.roll);
        float axes[9];
        for (int k = 0; k < 3; ++k) {
            const Vec3 axis = rotate(rotation, Vec3{k == 0 ? in.scale[0] : 0.0f, k == 1 ? in.scale[1] : 0.0f, k == 2 ? in.scale[2] : 0.0f});
            axes[k * 3] = axis.x, axes[k * 3 + 1] = axis.y, axes[k * 3 + 2] = axis.z;
        }
        for (const auto& a : active) {
            for (int i = 0; i < a.shares.count; ++i) {
                const Shown& shown = shown_.at(a.shares.asset[i]);
                const int64_t object = shown.bake->find(model->mesh, position, axes);
                if (object < 0) continue;
                o.places[o.count++] = {a.shares.asset[i], shown.bake->header->objects[static_cast<size_t>(object)].rect};
            }
            if (o.count) return;  // (each object belongs to one component's bakes)
        }
    }

    // The layers it is on right now.
    void fill(ObjectLight& o, const auto& active, Clock::time_point now) {
        SurfaceLight& l = o.light;
        l.source = SurfaceLightSource::Lightmap;
        l.mapCount = 0;
        l.complete = true;
        float sum = 0.0f;
        for (int i = 0; i < o.count; ++i) {
            const ObjectLight::Place& place = o.places[i];
            float weight = 0.0f;
            for (const auto& a : active)
                for (int k = 0; k < a.shares.count; ++k)
                    if (a.shares.asset[k] == place.asset) weight = a.shares.weight[k], l.strength = a.strength;
            if (weight <= 0.0f) continue;
            const Shown& shown = shown_.at(place.asset);
            const LightmapHeader& h = *shown.bake->header;
            if (!h.has[static_cast<size_t>(LightmapLayer::Light)]) l.complete = false;
            const int page = shown.textures[place.rect.page].layer;
            const int low = shown.textures[h.pages.size() + place.rect.page / kLowsPerLayer].layer;
            float full = page >= 0 ? 1.0f : 0.0f;
            if (page >= 0 && low >= 0 && fade_ > 0.0f)
                full = std::clamp(std::chrono::duration<float>(now - slots_[static_cast<size_t>(page)].since).count() / fade_, 0.0f, 1.0f);
            const auto add = [&](int layer, bool small, float share) {
                if (layer < 0 || share <= 0.0f) return;
                const LightmapTransform t = lightmapTransform(place.rect, h.pageSize, small);
                LightmapPlace& m = l.maps[l.mapCount++];
                std::copy(t.scale, t.scale + 2, m.scale);
                std::copy(t.offset, t.offset + 2, m.offset);
                m.light = h.has[static_cast<size_t>(LightmapLayer::Light)] ? layer : -1;
                const int data = layer * dataLayers();
                m.direction = h.has[static_cast<size_t>(LightmapLayer::Direction)] ? data : -1;
                m.mask = h.has[static_cast<size_t>(LightmapLayer::Mask)] ? data + 1 : -1;
                m.weight = share;
                sum += share;
            };
            add(page, false, weight * full);
            add(low, true, weight * (1.0f - full));
        }
        for (uint32_t i = 0; i < l.mapCount; ++i) l.maps[i].weight /= std::max(sum, 1e-6f);
    }

    int dataLayers() const { return masks_ ? 2 : 1; }

    const Shown* show(uint64_t asset, const std::vector<ItemView>& views) {
        const std::shared_ptr<const Bake> bake = bakeOf(asset);
        if (!bake) return nullptr;
        const LightmapHeader& h = *bake->header;
        auto it = shown_.find(asset);
        if (it == shown_.end() || it->second.bake != bake) {
            if (it != shown_.end()) forget(asset);
            if (pageSize_ && h.pageSize != pageSize_ && !shown_.empty()) {
                if (refused_.insert(asset).second)
                    logWarn("lightmap {}: its pages are {} texels wide, those of the bakes shown already {}: bake them with one size", AssetDatabase::idToString(asset),
                            h.pageSize, pageSize_);
                return nullptr;
            }
            Shown s;
            s.bake = bake;
            s.textures.resize(h.textures());
            it = shown_.insert_or_assign(asset, std::move(s)).first;
        }
        Shown& s = it->second;
        s.round = round_;
        for (size_t i = 0; i < h.pages.size(); ++i)
            for (const ItemView& v : views) {
                const Vec3 below = h.pages[i].min - v.position, above = WorldPosition(v.position) - h.pages[i].max;
                const Vec3 d{std::max({below.x, above.x, 0.0f}), std::max({below.y, above.y, 0.0f}), std::max({below.z, above.z, 0.0f})};
                s.textures[i].distance = std::min(s.textures[i].distance, std::sqrt(lengthSq(d)) / std::max(v.lodScale, 1e-3f));
            }
        for (size_t i = h.pages.size(); i < s.textures.size(); ++i) s.textures[i].distance = -1.0f;  // small versions: first
        return &s;
    }

    void forget(uint64_t asset) {
        for (Slot& slot : slots_)
            if (slot.asset == asset) slot = {};
        shown_.erase(asset);
    }

    // Between two frames: what has been read goes to the GPU, what is wanted next is read.
    void endRound() {
        counted_ = std::exchange(counting_, 0);
        std::vector<uint64_t> gone;
        for (const auto& [asset, shown] : shown_)
            if (shown.round != round_) gone.push_back(asset);
        for (uint64_t asset : gone) forget(asset);
        std::erase_if(worlds_, [&](const auto& entry) { return entry.second.round + 60 < round_; });
        if (round_ % 256 == 0)  // entities that are gone
            for (auto& [world, lights] : worlds_) std::erase_if(lights.objects, [&](const auto& entry) { return entry.second->round + 256 < round_; });
        makeRoom();
        upload();
        request();
        for (auto& [asset, shown] : shown_)
            for (Texture& t : shown.textures) t.distance = 1e30f;
        memoryMB_ = 0.0f;
        ++round_;
    }

    uint64_t layerBytes() const {
        const auto of = [&](LightmapLayer layer) { return textureLevelBytes(gpuFormat(layer), pageSize_, pageSize_); };
        return (light_wanted_ ? of(LightmapLayer::Light) : 0) + of(LightmapLayer::Direction) * static_cast<uint64_t>(dataLayers());
    }
    TextureFormat gpuFormat(LightmapLayer layer) const {
        if (deviceBlockSupport(device_->caps()) != BlockSupport::None) return lightmapFormat(layer);
        return layer == LightmapLayer::Light ? TextureFormat::RGB9E5 : TextureFormat::RGBA8;
    }

    // The arrays, as large as what is shown needs and memoryMB allows. A change loads everything again.
    void makeRoom() {
        size_t textures = 0, lows = 0;
        uint32_t size = 0;
        bool masks = false, light = false;
        for (const auto& [asset, shown] : shown_) {
            const LightmapHeader& h = *shown.bake->header;
            size = h.pageSize;
            textures += h.textures();
            lows += h.lowTextures();
            light |= h.has[static_cast<size_t>(LightmapLayer::Light)];
            masks |= h.has[static_cast<size_t>(LightmapLayer::Mask)];
        }
        if (!textures) {
            if (data_.view && ++idle_ > 300) dropTextures();  // (a map change shows none for a moment)
            return;
        }
        idle_ = 0;
        if (size != pageSize_ || masks != masks_ || light != light_wanted_) {
            dropTextures();
            pageSize_ = size;
            masks_ = masks;
            light_wanted_ = light;
        }
        // (WebGPU promises 256 layers, every desktop GPU has 2048)
        const size_t most = (device_->caps().backend == rhi::Backend::WebGPU ? 256u : 2048u) / static_cast<size_t>(dataLayers());
        const double budget = std::max(static_cast<double>(memoryMB_), 0.0) * 1048576.0 / static_cast<double>(layerBytes());
        const size_t wanted = std::min({textures, most, std::max(lows + 1, static_cast<size_t>(std::min(budget, 1e6)))});
        if (wanted == slots_.size() || (wanted < slots_.size() && slots_.size() <= wanted + wanted / 2)) return;
        dropTextures();
        for (size_t count = wanted; count > 0; count /= 2) {
            if ((!light_wanted_ || create(light_, LightmapLayer::Light, count, "Lightmaps: light")) &&
                create(data_, LightmapLayer::Direction, count * static_cast<size_t>(dataLayers()), "Lightmaps: directions, masks")) {
                slots_.assign(count, {});
                gpuBytes_ = layerBytes() * count;
                return;
            }
            dropTextures();
        }
        logError("lightmaps: no graphics memory for them");
    }

    bool create(Array& a, LightmapLayer layer, size_t layers, const char* name) {
        rhi::TextureDesc td;
        td.format = gpuTextureFormat(gpuFormat(layer), false);
        td.width = td.height = pageSize_;
        td.layers = static_cast<uint32_t>(layers);
        td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
        td.name = name;
        a.texture = device_->createTexture(td);
        rhi::ViewDesc vd;
        vd.type = rhi::ViewType::Tex2DArray;
        if (a.texture) a.view = device_->createView(a.texture, vd);
        if (!a.view) return false;
        device_->submitAsync([&](rhi::CommandList& cmd) { barrier(cmd, a.texture, 0, td.layers, false, true); });
        return true;
    }

    void dropTextures() {
        for (Array* a : {&light_, &data_}) {
            if (a->view) device_->destroyView(a->view);
            if (a->texture) device_->destroyTexture(a->texture);
            *a = {};
        }
        slots_.clear();
        gpuBytes_ = 0;
        for (auto& [asset, shown] : shown_)
            for (Texture& t : shown.textures) t.layer = -1;
    }

    // fresh: nothing in it is kept. toShaders: from a copy (or nothing) to what shaders read; else the other way.
    static void barrier(rhi::CommandList& cmd, rhi::Texture texture, uint32_t layer, uint32_t count, bool toCopy, bool fresh) {
        rhi::TextureBarrier b;
        b.texture = texture;
        b.baseLayer = layer;
        b.layerCount = count;
        b.mipCount = 1;
        const rhi::Stages shaders = rhi::stage::AllCommands;
        b.srcStages = toCopy ? shaders : fresh ? rhi::stage::None : rhi::stage::AllTransfer;
        b.srcAccess = toCopy || fresh ? 0 : rhi::access::TransferWrite;
        b.dstStages = toCopy ? rhi::stage::AllTransfer : shaders;
        b.dstAccess = toCopy ? rhi::access::TransferWrite : rhi::access::ShaderSampledRead;
        b.oldLayout = toCopy || fresh ? rhi::Layout::Undefined : rhi::Layout::TransferDst;
        b.newLayout = toCopy ? rhi::Layout::TransferDst : rhi::Layout::ShaderReadOnly;
        cmd.barrier(b);
    }

    // A layer for a texture: a free one, or that of a page farther away (with some margin, so that two do not swap back and forth).
    int takeLayer(float distance) {
        int farthest = -1;
        float most = distance < 0.0f ? -1.0f : distance * 1.25f + 1.0f;
        for (size_t i = 0; i < slots_.size(); ++i) {
            if (!slots_[i].asset) return static_cast<int>(i);
            const float d = shown_.at(slots_[i].asset).textures[slots_[i].texture].distance;
            if (d > most) most = d, farthest = static_cast<int>(i);
        }
        if (farthest >= 0) {
            Slot& s = slots_[static_cast<size_t>(farthest)];
            shown_.at(s.asset).textures[s.texture].layer = -1;
            s = {};
        }
        return farthest;
    }

    void upload() {
        int uploads = 0;
        for (size_t i = 0; i < loading_.size() && uploads < 2;) {
            Loading& l = loading_[i];
            if (!l.job.done()) {
                ++i;
                continue;
            }
            const Loading done = std::move(l);
            loading_.erase(loading_.begin() + static_cast<std::ptrdiff_t>(i));
            const auto shown = shown_.find(done.asset);
            if (shown == shown_.end() || shown->second.bake != done.bake) continue;
            Texture& t = shown->second.textures[done.texture];
            if (!done.data->ok) {
                logWarn("lightmap {}: a page cannot be read", AssetDatabase::idToString(done.asset));
                t.broken = true;
                continue;
            }
            const int layer = t.layer < 0 && !slots_.empty() ? takeLayer(t.distance) : -1;
            if (layer < 0 || !copy(*done.data, static_cast<uint32_t>(layer))) continue;
            t.layer = layer;
            slots_[static_cast<size_t>(layer)] = {done.asset, done.texture, Clock::now()};
            ++uploads;
        }
    }

    bool copy(const Loading::Data& data, uint32_t layer) {
        uint64_t total = 0;
        for (const TextureData& d : data.layers)
            if (!d.mips.empty()) total += d.mips[0].size();
        const rhi::Buffer staging = device_->createBuffer({total, rhi::buffer_usage::TransferSrc, rhi::Memory::Upload, "Lightmap upload"});
        auto* mapped = staging ? static_cast<uint8_t*>(device_->mapped(staging)) : nullptr;
        if (!mapped) {
            if (staging) device_->destroyBuffer(staging);
            return false;
        }
        struct Part {
            rhi::Texture texture;
            rhi::BufferTextureCopy copy;
        };
        std::vector<Part> parts;
        uint64_t at = 0;
        for (uint32_t k = 0; k < kLightmapLayers; ++k) {
            if (data.layers[k].mips.empty()) continue;
            const std::vector<uint8_t>& bytes = data.layers[k].mips[0];
            std::memcpy(mapped + at, bytes.data(), bytes.size());
            Part p;
            const bool light = k == static_cast<uint32_t>(LightmapLayer::Light);
            p.texture = light ? light_.texture : data_.texture;
            p.copy.bufferOffset = at;
            p.copy.texture.width = p.copy.texture.height = pageSize_;
            p.copy.texture.baseLayer = light ? layer : layer * static_cast<uint32_t>(dataLayers()) + (k == static_cast<uint32_t>(LightmapLayer::Mask) ? 1 : 0);
            p.copy.texture.layerCount = 1;
            at += bytes.size();
            parts.push_back(p);
        }
        device_->flush(staging, 0, total);
        device_->submitAsync([&](rhi::CommandList& cmd) {
            for (const Part& p : parts) {
                barrier(cmd, p.texture, p.copy.texture.baseLayer, 1, true, false);
                cmd.copyBufferToTexture(staging, p.texture, rhi::Layout::TransferDst, std::span<const rhi::BufferTextureCopy>(&p.copy, 1));
                barrier(cmd, p.texture, p.copy.texture.baseLayer, 1, false, false);
            }
        });
        device_->destroyBuffer(staging);
        return true;
    }

    // Starts reading what is nearest and would get a layer.
    void request() {
        constexpr size_t kReading = 4;
        if (loading_.size() >= kReading || slots_.empty()) return;
        struct Wanted {
            float distance;
            uint64_t asset;
            uint32_t texture;
        };
        std::vector<Wanted> wanted;
        size_t better = 0;  // layers that hold something worth keeping are found by takeLayer(); here only a first choice
        for (const auto& [asset, shown] : shown_)
            for (uint32_t i = 0; i < shown.textures.size(); ++i) {
                const Texture& t = shown.textures[i];
                if (t.layer >= 0 || t.broken || t.distance >= 1e30f) continue;
                if (std::any_of(loading_.begin(), loading_.end(), [&, a = asset](const Loading& l) { return l.asset == a && l.texture == i; })) continue;
                wanted.push_back({t.distance, asset, i});
            }
        size_t free = 0;
        float farthest = -1.0f;
        for (const Slot& s : slots_) {
            if (!s.asset) ++free;
            else farthest = std::max(farthest, shown_.at(s.asset).textures[s.texture].distance);
        }
        const size_t take = std::min(wanted.size(), kReading - loading_.size());
        std::partial_sort(wanted.begin(), wanted.begin() + static_cast<std::ptrdiff_t>(take), wanted.end(), [](const Wanted& a, const Wanted& b) {
            return a.distance != b.distance ? a.distance < b.distance : a.asset != b.asset ? a.asset < b.asset : a.texture < b.texture;
        });
        const size_t underway = loading_.size();
        for (size_t i = 0; i < take; ++i) {
            const Wanted& w = wanted[i];
            if (better + underway >= free && farthest <= (w.distance < 0.0f ? -1.0f : w.distance * 1.25f + 1.0f)) break;
            ++better;
            Loading l;
            l.asset = w.asset;
            l.texture = w.texture;
            l.bake = shown_.at(w.asset).bake;
            l.data = std::make_shared<Loading::Data>();
            const bool unpack = deviceBlockSupport(device_->caps()) == BlockSupport::None;
            l.job = JobSystem::instance().run(
                [data = l.data, bake = l.bake, texture = w.texture, unpack] {
                    const std::unique_ptr<vfs::File> f = vfs::open(bake->path);
                    if (!f) return;
                    for (uint32_t k = 0; k < kLightmapLayers; ++k) {
                        if (!bake->header->has[k]) continue;
                        if (!readLightmapTexture(*f, *bake->header, texture, static_cast<LightmapLayer>(k), data->layers[k])) return;
                        if (unpack && !decompressTexture(data->layers[k])) return;
                    }
                    data->ok = true;
                },
                JobSystem::Priority::Background);
            loading_.push_back(std::move(l));
        }
    }

    SceneRenderer* renderer_ = nullptr;
    rhi::Device* device_ = nullptr;
    std::map<uint64_t, Shown> shown_;
    std::unordered_map<const World*, WorldLights> worlds_;
    std::unordered_map<const World*, int> served_;  // this frame
    uint64_t frame_ = 0;
    std::unordered_set<uint64_t> refused_;
    uint64_t round_ = 1;
    std::vector<Slot> slots_;  // layers of light_; data_ has dataLayers() for each
    std::vector<Loading> loading_;
    Array light_, data_;
    uint32_t pageSize_ = 0;
    bool masks_ = false, light_wanted_ = true;
    float memoryMB_ = 0.0f, fade_ = 0.5f;
    uint32_t idle_ = 0, counting_ = 0, counted_ = 0;
    uint64_t gpuBytes_ = 0;
};

// ================================================================================== what the renderer calls

bool sameLight(const LightmapLight& baked, uint32_t type, const WorldPosition& position, Vec3 direction) {
    if (baked.type != type) return false;
    if (type != static_cast<uint32_t>(LightType::Point) && dot(baked.direction, direction) < 0.99999f) return false;
    return type == static_cast<uint32_t>(LightType::Directional) || lengthSq(baked.position - position) < 1e-4f;
}

// The bakes of the world hold its Baked lights and the bounces of its Mixed ones; and which channel of the masks a light has.
void collect(const World& world, const WorldHost*, SceneLighting& lighting, std::shared_ptr<void>&) {
    const ComponentId id = world.registry().idOf(kLightmapsName);
    if (id == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(id)) {
        const Lightmaps* l = lightmapsOf(world, e, id);
        if (!l) continue;
        const Shares s = sharesOf(*l);
        std::shared_ptr<const Bake> main;
        float most = 0.0f;
        for (int i = 0; i < s.count; ++i) {
            const std::shared_ptr<const Bake> bake = bakeOf(s.asset[i]);
            if (!bake) continue;
            if (bake->header->has[static_cast<size_t>(LightmapLayer::Light)]) lighting.baked = true;
            if (s.weight[i] > most) most = s.weight[i], main = bake;
        }
        if (!main) continue;
        for (const LightmapLight& baked : main->header->lights) {
            if (lighting.sunMode == LightMode::Mixed && sameLight(baked, static_cast<uint32_t>(LightType::Directional), {}, normalize(lighting.sunDirection) * -1.0f)) {
                lighting.sunMaskChannel = static_cast<int>(baked.channel);
                continue;
            }
            for (SceneLight& light : lighting.lights)
                if (light.mode == LightMode::Mixed && sameLight(baked, static_cast<uint32_t>(light.type), light.position, normalize(light.direction)))
                    light.maskChannel = static_cast<int>(baked.channel);
        }
    }
}

int g_registered = 0;

}  // namespace

void registerLightmapRendering() {
    if (g_registered++ > 0) return;
    ExtensionType type;
    type.id = kId;
    type.order = -10;  // (before probes: what is exact for a surface first)
    type.create = [] { return std::make_unique<LightmapExtension>(); };
    type.collect = collect;
    type.light = [](const World& world, SceneRenderer& renderer, const std::vector<ItemView>& views, std::vector<DrawItem>& items) {
        if (const auto it = g_extensions.find(&renderer); it != g_extensions.end()) it->second->lightItems(world, views, items);
    };
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterLightmapRendering() {
    if (g_registered == 0 || --g_registered > 0) return;
    RendererExtensionRegistry::instance().remove(kId);
    g_bakes.clear();
}

void reloadLightmaps() {
    g_bakes.clear();
    ++g_generation;
}

std::shared_ptr<const LightmapHeader> lightmapTable(uint64_t asset, std::string* error) {
    const std::shared_ptr<const Bake> bake = bakeOf(asset, error);
    return bake ? bake->header : nullptr;
}

LightmapStats lightmapStats(const SceneRenderer& renderer) {
    const auto it = g_extensions.find(&renderer);
    return it != g_extensions.end() ? it->second->stats() : LightmapStats{};
}

}  // namespace me::render

#include "me/terrain/LiveTerrains.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "me/assets/AssetAliases.h"
#include "me/core/Hash.h"
#include "me/core/Profiler.h"
#include "me/physics/HeightFieldCollision.h"
#include "me/physics/LiveHeightFields.h"
#include "me/terrain/TerrainStore.h"

namespace me {

namespace {

constexpr int kSamples = TerrainPatch::kSamples;

// What was under a patch before it was applied for the first time.
struct Under {
    TerrainRect samples, texels;
    std::vector<float> heights;
    std::vector<uint8_t> holes;
    std::vector<uint8_t> paint[TerrainData::kPlanes];  // RGBA (empty: that plane had nothing anywhere)
};

// The texels whose nearest sample is one of these (every texel belongs to one patch).
TerrainRect texelsOf(const TerrainData& d, const TerrainRect& samples) {
    const int n = static_cast<int>(d.resolution()), pn = static_cast<int>(d.paintResolution());
    const auto first = [&](int sample) {
        int t = std::clamp(static_cast<int>((static_cast<float>(sample) - 0.5f) * static_cast<float>(pn) / static_cast<float>(n - 1)) - 2, 0, pn);
        while (t < pn && LiveTerrains::sampleOfTexel(t, d.resolution(), d.paintResolution()) < sample) ++t;
        return t;
    };
    return {first(samples.x0), first(samples.z0), first(samples.x1), first(samples.z1)};
}

bool paints(const TerrainPatch& p) {
    return std::any_of(&p.paint[0][0], &p.paint[0][0] + sizeof(p.paint), [](uint8_t v) { return (v >> 4) != 0; });
}

uint64_t patchKey(int px, int pz) { return (uint64_t{static_cast<uint32_t>(px)} << 32) | static_cast<uint32_t>(pz); }

}  // namespace

struct LiveTerrains::Live {
    uint64_t original = 0;
    std::shared_ptr<TerrainData> data;
    TerrainInfo info;
    TerrainRect touched;  // samples under any patch so far
    std::unordered_map<uint64_t, Under> under;
    std::vector<std::shared_ptr<TerrainData>> lods;  // by level; made when asked for
    mutable std::shared_mutex mutex;
};

struct LiveTerrains::Impl final : LiveHeightFields {
    mutable std::shared_mutex mutex;
    std::unordered_map<uint64_t, std::shared_ptr<Live>> live;
    std::atomic<size_t> count{0};
    uint64_t serial = 0;

    std::shared_ptr<Live> get(uint64_t id) const {
        if (count.load(std::memory_order_acquire) == 0) return nullptr;
        std::shared_lock lock(mutex);
        const auto it = live.find(id);
        return it == live.end() ? nullptr : it->second;
    }
    // for physics
    bool find(uint64_t asset, LiveHeightField& out) const override {
        const std::shared_ptr<Live> l = get(asset);
        if (!l) return false;
        std::shared_lock lock(l->mutex);
        out = {l->original, l->data->version(), l->data->minHeight(), l->data->maxHeight()};
        return true;
    }
    void changes(uint64_t asset, uint64_t since, uint32_t align, HeightFieldPatch& out) const override {
        out = {};
        const std::shared_ptr<Live> l = get(asset);
        if (!l) return;
        std::shared_lock lock(l->mutex);
        const TerrainData& d = *l->data;
        TerrainRect rect, paint;
        if (since == 0 || !d.changesSince(since, rect, paint)) rect = l->touched;
        const int n = static_cast<int>(d.resolution()), a = static_cast<int>(std::max(align, 1u));
        rect = rect.clamped(n, n);
        if (rect.empty()) return;
        rect = {rect.x0 / a * a, rect.z0 / a * a, (rect.x1 + a - 1) / a * a, (rect.z1 + a - 1) / a * a};
        out.x = static_cast<uint32_t>(rect.x0);
        out.z = static_cast<uint32_t>(rect.z0);
        out.width = static_cast<uint32_t>(rect.width());
        out.height = static_cast<uint32_t>(rect.height());
        out.heights.resize(size_t{out.width} * out.height, kHeightFieldHole);
        for (int z = rect.z0; z < std::min(rect.z1, n); ++z)
            for (int x = rect.x0; x < std::min(rect.x1, n); ++x) {
                const size_t from = static_cast<size_t>(z) * d.resolution() + static_cast<size_t>(x);
                if (!d.holes()[from]) out.heights[static_cast<size_t>(z - rect.z0) * out.width + static_cast<size_t>(x - rect.x0)] = d.heights()[from];
            }
    }
    bool read(uint64_t asset, HeightFieldPatch& out) const override {
        const std::shared_ptr<Live> l = get(asset);
        if (!l) return false;
        std::shared_lock lock(l->mutex);
        const TerrainData& d = *l->data;
        out.heights.assign(size_t{out.width} * out.height, kHeightFieldHole);
        for (uint32_t z = 0; z < out.height && out.z + z < d.resolution(); ++z)
            for (uint32_t x = 0; x < out.width && out.x + x < d.resolution(); ++x) {
                const size_t from = size_t{out.z + z} * d.resolution() + out.x + x;
                if (!d.holes()[from]) out.heights[size_t{z} * out.width + x] = d.heights()[from];
            }
        return true;
    }
    bool touched(uint64_t asset, uint32_t x, uint32_t z, uint32_t width, uint32_t height) const override {
        const std::shared_ptr<Live> l = get(asset);
        if (!l || width == 0 || height == 0) return false;
        std::shared_lock lock(l->mutex);
        for (uint32_t pz = z / kSamples; pz <= (z + height - 1) / kSamples; ++pz)
            for (uint32_t px = x / kSamples; px <= (x + width - 1) / kSamples; ++px)
                if (l->under.count(patchKey(static_cast<int>(px), static_cast<int>(pz)))) return true;
        return false;
    }
};

LiveTerrains::LiveTerrains() : impl_(std::make_unique<Impl>()) { setLiveHeightFields(impl_.get()); }
LiveTerrains::~LiveTerrains() = default;

LiveTerrains& LiveTerrains::instance() {
    static LiveTerrains* live = new LiveTerrains();  // lives until exit, like the store
    return *live;
}

std::shared_ptr<LiveTerrains::Live> LiveTerrains::find(uint64_t id) const { return impl_->get(id); }
bool LiveTerrains::has(uint64_t id) const { return find(id) != nullptr; }

uint64_t LiveTerrains::make(uint64_t original, const TerrainInfo& info, const TerrainData& data) {
    if (!original || !data.valid()) return 0;
    ME_PROFILE_SCOPE("Terrain: copy to change");
    auto live = std::make_shared<Live>();
    live->original = original;
    live->data = std::make_shared<TerrainData>(data);
    live->info = info;
    live->info.lods = TerrainData::lodCount(data.resolution());
    live->lods.resize(live->info.lods);
    std::unique_lock lock(impl_->mutex);
    uint64_t id = 0;
    do id = hashCombine(original, 0x4C49564554455252ull + ++impl_->serial);
    while (id == 0 || impl_->live.count(id));
    impl_->live.emplace(id, std::move(live));
    impl_->count.store(impl_->live.size(), std::memory_order_release);
    setAssetAlias(id, original);
    return id;
}

void LiveTerrains::remove(uint64_t id) {
    std::unique_lock lock(impl_->mutex);
    if (!impl_->live.erase(id)) return;
    impl_->count.store(impl_->live.size(), std::memory_order_release);
    removeAssetAlias(id);
}

std::shared_ptr<TerrainData> LiveTerrains::data(uint64_t id) const {
    const std::shared_ptr<Live> l = find(id);
    return l ? l->data : nullptr;
}

std::shared_ptr<const TerrainData> LiveTerrains::lod(uint64_t id, uint32_t level) {
    const std::shared_ptr<Live> l = find(id);
    if (!l || level == 0 || level >= l->lods.size()) return nullptr;
    std::unique_lock lock(l->mutex);
    if (!l->lods[level]) l->lods[level] = std::make_shared<TerrainData>(l->data->lod(level));
    return l->lods[level];
}

bool LiveTerrains::info(uint64_t id, TerrainInfo& out) const {
    const std::shared_ptr<Live> l = find(id);
    if (!l) return false;
    std::shared_lock lock(l->mutex);
    out = l->info;
    return true;
}

LiveTerrains::Reading LiveTerrains::reading(uint64_t id) const {
    const std::shared_ptr<Live> l = find(id);
    if (!l) return {};
    return {l, std::shared_lock(l->mutex)};
}

int LiveTerrains::sampleOfTexel(int texel, uint32_t resolution, uint32_t paintResolution) {
    const float at = (static_cast<float>(texel) + 0.5f) * static_cast<float>(resolution - 1) / static_cast<float>(paintResolution);
    return static_cast<int>(std::floor(at + 0.5f));
}

LiveTerrains::Original LiveTerrains::original(uint64_t id, int x, int z) const {
    const std::shared_ptr<Live> l = find(id);
    if (!l) return {};
    std::shared_lock lock(l->mutex);
    if (const auto it = l->under.find(patchKey(x / kSamples, z / kSamples)); it != l->under.end()) {
        const Under& u = it->second;
        const size_t i = static_cast<size_t>(z - u.samples.z0) * static_cast<size_t>(u.samples.width()) + static_cast<size_t>(x - u.samples.x0);
        return {u.heights[i], u.holes[i] != 0};
    }
    return {l->data->heightAt(x, z), l->data->holeAt(x, z)};
}

void LiveTerrains::apply(uint64_t id, int px, int pz, const TerrainPatch* patch) {
    const std::shared_ptr<Live> l = find(id);
    if (!l) return;
    std::unique_lock lock(l->mutex);
    TerrainData& d = *l->data;
    // Terrains nobody painted on (generated ones) have hardly any texels: the first paint gives them one per cell.
    if (patch && d.paintPlanes() == 0 && d.paintResolution() < d.resolution() - 1 && paints(*patch) && d.setEmptyPaintResolution(d.resolution() - 1)) {
        for (auto& [key, there] : l->under) there.texels = texelsOf(d, there.samples);
        for (auto& lod : l->lods) lod.reset();
    }
    const int n = static_cast<int>(d.resolution()), pn = static_cast<int>(d.paintResolution());
    const TerrainRect samples = TerrainRect{px * kSamples, pz * kSamples, (px + 1) * kSamples, (pz + 1) * kSamples}.clamped(n, n);
    if (samples.empty()) return;
    auto [it, added] = l->under.try_emplace(patchKey(px, pz));
    Under& u = it->second;
    if (added) {
        if (!patch) {  // nothing was changed here
            l->under.erase(it);
            return;
        }
        u.samples = samples;
        u.texels = texelsOf(d, samples);
        for (int z = samples.z0; z < samples.z1; ++z) {
            const auto row = static_cast<std::ptrdiff_t>(z) * n;
            u.heights.insert(u.heights.end(), d.heights().begin() + row + samples.x0, d.heights().begin() + row + samples.x1);
            u.holes.insert(u.holes.end(), d.holes().begin() + row + samples.x0, d.holes().begin() + row + samples.x1);
        }
        if (!u.texels.empty())
            for (uint32_t p = 0; p < TerrainData::kPlanes; ++p) {
                if (d.finalPaint()[p].empty()) continue;
                for (int z = u.texels.z0; z < u.texels.z1; ++z) {
                    const uint8_t* row = d.paint(true, p) + (static_cast<size_t>(z) * static_cast<size_t>(pn) + static_cast<size_t>(u.texels.x0)) * 4;
                    u.paint[p].insert(u.paint[p].end(), row, row + static_cast<size_t>(u.texels.width()) * 4);
                }
            }
    }
    TerrainRect heightsChanged, texelsChanged;
    size_t at = 0;
    for (int z = samples.z0; z < samples.z1; ++z)
        for (int x = samples.x0; x < samples.x1; ++x, ++at) {
            float h = u.heights[at];
            uint8_t hole = u.holes[at];
            if (patch) {
                const int lx = x - samples.x0, lz = z - samples.z0;
                if (const int steps = patch->height(lx, lz)) h += static_cast<float>(steps) * patch->step;
                if (const uint8_t ground = patch->groundAt(lx, lz)) hole = ground == 1 ? 1 : 0;
            }
            const size_t i = static_cast<size_t>(z) * static_cast<size_t>(n) + static_cast<size_t>(x);
            float& to = d.finalHeights()[i];
            uint8_t& toHole = d.holes()[i];
            if (to == h && (toHole != 0) == (hole != 0)) continue;
            to = h;
            toHole = hole;
            heightsChanged.merge({x, z, x + 1, z + 1});
        }
    if (!u.texels.empty()) {
        const auto painted = [&](int tx, int tz) -> uint8_t {
            if (!patch) return 0;
            const int x = sampleOfTexel(tx, d.resolution(), d.paintResolution()) - samples.x0, z = sampleOfTexel(tz, d.resolution(), d.paintResolution()) - samples.z0;
            return patch->paintAt(std::clamp(x, 0, kSamples - 1), std::clamp(z, 0, kSamples - 1));
        };
        // a layer nothing was painted with so far: its plane is made
        if (patch)
            for (const auto& block : patch->paint)
                for (const uint8_t v : block)
                    if (v >> 4)
                        if (std::vector<uint8_t>& plane = d.finalPaint()[(v & 15) / 4]; plane.empty()) {
                            plane.assign(static_cast<size_t>(pn) * static_cast<size_t>(pn) * 4, 0);
                            texelsChanged = {0, 0, pn, pn};
                        }
        for (uint32_t p = 0; p < TerrainData::kPlanes; ++p) {
            if (d.finalPaint()[p].empty()) continue;
            size_t from = 0;
            for (int z = u.texels.z0; z < u.texels.z1; ++z)
                for (int x = u.texels.x0; x < u.texels.x1; ++x, from += 4) {
                    const uint8_t v = painted(x, z);
                    const uint32_t cover = v >> 4, layer = v & 15;
                    uint8_t* to = d.paint(true, p) + (static_cast<size_t>(z) * static_cast<size_t>(pn) + static_cast<size_t>(x)) * 4;
                    for (uint32_t c = 0; c < 4; ++c) {
                        const uint32_t was = u.paint[p].empty() ? 0 : u.paint[p][from + c];
                        uint32_t value = (was * (15 - cover) + 7) / 15;
                        if (cover && layer == p * 4 + c) value = std::min(255u, value + 17 * cover);
                        if (to[c] == value) continue;
                        to[c] = static_cast<uint8_t>(value);
                        texelsChanged.merge({x, z, x + 1, z + 1});
                    }
                }
        }
    }
    if (!patch) l->under.erase(it);
    if (heightsChanged.empty() && texelsChanged.empty()) return;
    l->touched.merge(samples);
    d.finalChanged(heightsChanged, texelsChanged);
    l->info.minHeight = std::min(l->info.minHeight, d.minHeight());
    l->info.maxHeight = std::max(l->info.maxHeight, d.maxHeight());
    for (uint32_t level = 1; level < l->lods.size(); ++level)
        if (l->lods[level]) d.updateLod(*l->lods[level], level, heightsChanged, texelsChanged);
}

}  // namespace me

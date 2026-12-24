#include "me/terrain/TerrainChanges.h"

#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/terrain/LiveTerrains.h"
#include "me/terrain/TerrainStore.h"
#include "me/world/World.h"

namespace me {

namespace {

constexpr int kSamples = TerrainPatch::kSamples;
constexpr float kUnderPlayer = 8.0f;  // m around a client's own character: its changed ground is waited for

struct Components {
    Components() = default;
    explicit Components(const ComponentRegistry& r) : terrain(r, kTerrainName), patch(r, kTerrainPatchName), transform(r, kTransformName), relevance(r.idOf("MultiEngine.Relevance")) {}
    ComponentHandle<Terrain> terrain;
    ComponentHandle<TerrainPatch> patch;
    ComponentHandle<Transform> transform;
    ComponentId relevance = kInvalidComponent;  // package me.netcode
};

float distanceTo(const WorldPosition& origin, float size, const WorldPosition& p) {
    const Vec3 at = p - origin;
    const float dx = std::max({-at.x, 0.0f, at.x - size}), dz = std::max({-at.z, 0.0f, at.z - size});
    return std::sqrt(dx * dx + dz * dz);
}

bool empty(const TerrainPatch& p) {
    const auto zero = [](const auto& values) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(&values);
        return std::all_of(bytes, bytes + sizeof(values), [](uint8_t v) { return v == 0; });
    };
    return zero(p.heights) && zero(p.ground) && zero(p.paint);
}

// How much of an edit a sample gets: 1 inside, fading out over the soft part of the radius.
float weight(float distance, float radius, float softness) {
    if (distance > radius) return 0.0f;
    const float soft = radius * std::clamp(softness, 0.0f, 1.0f), inner = radius - soft;
    if (distance <= inner || soft <= 0.0f) return 1.0f;
    const float t = 1.0f - (distance - inner) / soft;
    return t * t * (3.0f - 2.0f * t);
}

}  // namespace

TerrainChanges::~TerrainChanges() {
    for (const auto& [e, t] : tiles_)
        if (t.live) LiveTerrains::instance().remove(t.live);
}

size_t TerrainChanges::KeyHash::operator()(const Key& k) const {
    return static_cast<size_t>(hashCombine(hashCombine(static_cast<uint64_t>(k.x), static_cast<uint64_t>(k.z)), k.cell));
}

TerrainChanges::Key TerrainChanges::keyOf(const WorldPosition& corner, float cell) {
    return {std::llround(corner.exactX() / cell), std::llround(corner.exactZ() / cell), static_cast<uint32_t>(std::lround(cell * 1000.0f))};
}

bool TerrainChanges::over(const Tile& t, const WorldPosition& corner, float cell, int& px, int& pz) {
    if (t.samples == 0 || !(std::abs(t.cell - cell) <= cell * 1e-3f)) return false;
    const Vec3 from = corner - t.origin;
    const float x = from.x / t.cell / static_cast<float>(kSamples), z = from.z / t.cell / static_cast<float>(kSamples);
    const float last = static_cast<float>(t.samples - 1) / static_cast<float>(kSamples) + 0.02f;  // (its last samples are the first ones of the next patch)
    if (!(x > -0.5f && z > -0.5f && x <= last && z <= last)) return false;
    px = static_cast<int>(std::lround(x));
    pz = static_cast<int>(std::lround(z));
    return std::abs(x - static_cast<float>(px)) < 0.02f && std::abs(z - static_cast<float>(pz)) < 0.02f;
}

// The terrains there are now, and what their entities say.
void TerrainChanges::scan(World& world) {
    const Components& c = resolvedComponents<Components>(world.registry());
    TerrainStore& store = TerrainStore::instance();
    LiveTerrains& live = LiveTerrains::instance();
    for (auto& [e, t] : tiles_) t.seen = false;
    world.forEachWith(c.terrain.id, [&](EntityId e, void* data) {
        auto* terrain = static_cast<Terrain*>(data);
        const auto* transform = world.get(c.transform, e);
        if (!transform || !terrain->data) return;
        Tile& t = tiles_[e];
        t.seen = true;
        const WorldPosition at = transform->position;
        const bool moved = t.origin.exactX() != at.exactX() || t.origin.exactZ() != at.exactZ();
        if (t.live && terrain->data == t.original) terrain->data = t.live;  // (written by replication, which sends the original)
        if ((t.live ? t.live : t.original) == terrain->data && !moved && t.samples) {
            t.origin = at;
            return;
        }
        if (t.live) {
            live.remove(t.live);
            if (terrain->data == t.live) terrain->data = t.original;
        }
        const TerrainInfo info = store.info(terrain->data);
        t = {};
        t.seen = true;
        t.original = terrain->data;
        t.origin = at;
        t.size = info.size;
        t.samples = static_cast<int>(info.resolution);
        t.cell = info.resolution > 1 ? info.size / static_cast<float>(info.resolution - 1) : 0.0f;
    });
    for (auto it = tiles_.begin(); it != tiles_.end();) {
        if (it->second.seen) {
            ++it;
            continue;
        }
        if (it->second.live) live.remove(it->second.live);
        it = tiles_.erase(it);
    }
}

bool TerrainChanges::copy(World& world, EntityId e, Tile& t, bool wait) {
    if (t.live) return true;
    TerrainStore& store = TerrainStore::instance();
    const std::shared_ptr<TerrainData> data = wait ? store.data(t.original) : store.request(t.original);
    if (!data || !data->valid()) return false;
    t.live = LiveTerrains::instance().make(t.original, store.info(t.original), *data);
    if (Terrain* terrain = t.live ? world.get(resolvedComponents<Components>(world.registry()).terrain, e) : nullptr) terrain->data = t.live;
    return t.live != 0;
}

// On every terrain under it. False: one of them is not in memory yet; it is `fresh` again.
bool TerrainChanges::layOver(World& world, const WorldPosition& corner, float cell, const TerrainPatch* patch) {
    bool all = true;
    for (auto& [e, t] : tiles_) {
        int px = 0, pz = 0;
        if (t.fresh || !over(t, corner, cell, px, pz)) continue;
        if (!patch && !t.live) continue;
        if (!copy(world, e, t, host_.hostIsServer())) {
            t.fresh = true;
            all = false;
            continue;
        }
        LiveTerrains::instance().apply(t.live, px, pz, patch);
    }
    return all;
}

void TerrainChanges::update(World& world, float) {
    const Components& c = resolvedComponents<Components>(world.registry());
    if (!c.patch || !c.terrain || !c.transform || (tiles_.empty() && world.entitiesWith(c.patch.id).empty())) return;  // (most games: nothing is ever changed)
    refresh(world);
}

void TerrainChanges::refresh(World& world) {
    ME_PROFILE_SCOPE("Terrain: changed ground");
    const Components& c = resolvedComponents<Components>(world.registry());
    scan(world);

    for (auto& [e, p] : patches_) p.seen = false;
    std::vector<EntityId> changed;
    world.forEachWith(c.patch.id, [&](EntityId e, const void* data) {
        const auto* patch = static_cast<const TerrainPatch*>(data);
        const auto* transform = world.get(c.transform, e);
        if (!transform || !(patch->cell > 0.0f) || !std::isfinite(patch->cell) || !std::isfinite(transform->position.x) || !std::isfinite(transform->position.z)) return;
        auto [it, added] = patches_.try_emplace(e);
        Patch& p = it->second;
        p.seen = true;
        if (!added && p.version == patch->version) return;
        p.version = patch->version;
        p.cell = patch->cell;
        p.corner = transform->position;
        byPlace_[keyOf(p.corner, p.cell)] = e;
        changed.push_back(e);
    });
    for (auto it = patches_.begin(); it != patches_.end();) {
        if (it->second.seen) {
            ++it;
            continue;
        }
        // gone (the server restored the ground, or it is too far away for this client now)
        const Patch gone = it->second;
        const auto place = byPlace_.find(keyOf(gone.corner, gone.cell));
        const bool last = place != byPlace_.end() && place->second == it->first;
        if (last) byPlace_.erase(place);
        it = patches_.erase(it);
        if (last) layOver(world, gone.corner, gone.cell, nullptr);
    }
    for (const EntityId e : changed) {
        const Patch& p = patches_[e];
        layOver(world, p.corner, p.cell, world.get(c.patch, e));
    }
    // terrains that just came: every patch over them
    if (std::none_of(tiles_.begin(), tiles_.end(), [](const auto& t) { return t.second.fresh; })) return;
    players_.clear();
    host_.hostPlayers(players_);
    for (auto& [e, t] : tiles_) {
        if (!t.fresh) continue;
        std::vector<std::pair<EntityId, std::pair<int, int>>> mine;
        for (const auto& [id, p] : patches_)
            if (int px = 0, pz = 0; over(t, p.corner, p.cell, px, pz)) mine.push_back({id, {px, pz}});
        if (!mine.empty()) {
            const bool wait = host_.hostIsServer() || std::any_of(players_.begin(), players_.end(), [&](Vec3 p) { return distanceTo(t.origin, t.size, p) <= kUnderPlayer; });
            if (!copy(world, e, t, wait)) continue;  // it is being read: the next frame
            for (const auto& [id, at] : mine) LiveTerrains::instance().apply(t.live, at.first, at.second, world.get(c.patch, id));
        }
        t.fresh = false;
    }
}

float TerrainChanges::edit(World& world, const TerrainEdit& edit) {
    const Components& c = resolvedComponents<Components>(world.registry());
    if (!host_.hostIsServer() || !c.patch || !c.terrain || !c.transform) return 0.0f;
    const WorldPosition middle = edit.position;
    if (!std::isfinite(middle.x) || !std::isfinite(middle.y) || !std::isfinite(middle.z) || !(edit.radius > 0.0f) || !std::isfinite(edit.radius) || !std::isfinite(edit.amount)) return 0.0f;
    ME_PROFILE_SCOPE("Terrain: change the ground");
    refresh(world);  // (what came since the last tick)
    using Kind = TerrainEdit::Kind;
    const float share = std::clamp(edit.amount, 0.0f, 1.0f);
    const bool heights = edit.kind == Kind::Raise || edit.kind == Kind::Flatten || edit.kind == Kind::Smooth || edit.kind == Kind::Restore;

    struct Work {
        WorldPosition corner;
        float cell = 1.0f;
        TerrainPatch patch;
        EntityId entity = kInvalidEntity;
        std::bitset<kSamples * kSamples> done;  // (samples on the edge of two terrains: once)
        float delta[kSamples * kSamples];       // m from the original
        bool changed = false;
    };
    std::unordered_map<Key, Work, KeyHash> work;
    float moved = 0.0f;
    LiveTerrains& live = LiveTerrains::instance();
    std::vector<EntityId> near;
    for (const auto& [e, t] : tiles_)
        if (t.samples && distanceTo(t.origin, t.size, middle) <= edit.radius) near.push_back(e);
    std::sort(near.begin(), near.end());
    for (const EntityId e : near) {
        Tile& t = tiles_[e];
        if (!copy(world, e, t, true)) continue;
        const std::shared_ptr<TerrainData> data = live.data(t.live);
        const Vec3 center = middle - t.origin;
        const float cx = center.x, cz = center.z;
        const auto sample = [&](float m, bool up) { return static_cast<int>(std::clamp(up ? std::ceil(m / t.cell) : std::floor(m / t.cell), 0.0f, static_cast<float>(t.samples - 1))); };
        const int x0 = sample(cx - edit.radius, true), x1 = sample(cx + edit.radius, false), z0 = sample(cz - edit.radius, true), z1 = sample(cz + edit.radius, false);
        for (int pz = z0 / kSamples; pz <= z1 / kSamples; ++pz)
            for (int px = x0 / kSamples; px <= x1 / kSamples; ++px) {
                const float side = t.cell * static_cast<float>(kSamples);
                const WorldPosition corner = t.origin + Vec3{static_cast<float>(px) * side, 0.0f, static_cast<float>(pz) * side};
                const Key key = keyOf(corner, t.cell);
                Work* w = nullptr;
                for (int z = std::max(z0, pz * kSamples); z <= std::min(z1, pz * kSamples + kSamples - 1); ++z)
                    for (int x = std::max(x0, px * kSamples); x <= std::min(x1, px * kSamples + kSamples - 1); ++x) {
                        const float dx = static_cast<float>(x) * t.cell - cx, dz = static_cast<float>(z) * t.cell - cz;
                        const float part = weight(std::sqrt(dx * dx + dz * dz), edit.radius, edit.softness);
                        if (part <= 0.0f) continue;
                        if (!w) {
                            auto [it, added] = work.try_emplace(key);
                            w = &it->second;
                            if (added) {
                                w->corner = corner;
                                w->cell = t.cell;
                                w->patch.cell = t.cell;
                                if (const auto place = byPlace_.find(key); place != byPlace_.end())
                                    if (const TerrainPatch* there = world.get(c.patch, place->second)) {
                                        w->patch = *there;
                                        w->entity = place->second;
                                    }
                                for (int i = 0; i < kSamples * kSamples; ++i) w->delta[i] = static_cast<float>(w->patch.height(i % kSamples, i / kSamples)) * w->patch.step;
                            }
                        }
                        const int lx = x - px * kSamples, lz = z - pz * kSamples, i = lz * kSamples + lx;
                        if (w->done[static_cast<size_t>(i)]) continue;
                        w->done[static_cast<size_t>(i)] = true;
                        const float area = t.cell * t.cell, was = w->delta[i], now = data->heightAt(x, z);
                        float to = was;
                        switch (edit.kind) {
                            case Kind::Raise: to = was + edit.amount * part; break;
                            case Kind::Flatten: to = was + (center.y - now) * share * part; break;
                            case Kind::Smooth: {
                                float sum = 0.0f;
                                for (int oz = -1; oz <= 1; ++oz)
                                    for (int ox = -1; ox <= 1; ++ox) sum += data->heightAt(x + ox, z + oz);
                                to = was + (sum / 9.0f - now) * share * part;
                                break;
                            }
                            case Kind::Restore: to = was * (1.0f - share * part); break;
                            default: break;
                        }
                        if (heights && to != was) {
                            // small things that remain of a Restore go too
                            if (edit.kind == Kind::Restore && std::abs(to) < w->patch.step) to = 0.0f;
                            moved += (to - was) * area;
                            w->delta[i] = to;
                            w->changed = true;
                        }
                        if (edit.kind == Kind::Hole || edit.kind == Kind::Fill || (edit.kind == Kind::Restore && share * part >= 0.5f)) {
                            const bool original = live.original(t.live, x, z).hole, hole = edit.kind == Kind::Restore ? original : edit.kind == Kind::Hole;
                            const uint8_t ground = hole == original ? 0 : hole ? 1 : 2;
                            if (w->patch.groundAt(lx, lz) != ground) {
                                w->patch.setGround(lx, lz, ground);
                                w->changed = true;
                                if (!heights) moved += area;
                            }
                        }
                        uint8_t& paint = w->patch.paint[TerrainPatch::block(lx, lz)][TerrainPatch::inBlock(lx, lz)];
                        if (edit.kind == Kind::Paint) {
                            const auto layer = static_cast<uint8_t>(std::clamp(edit.layer, 0, static_cast<int32_t>(TerrainData::kMaxLayers) - 1));
                            const float cover = share * part;
                            const int there = paint >> 4;
                            uint8_t next = paint;
                            if ((paint & 15) == layer || there == 0) {  // more of it (a step at least: little by little gets there, too)
                                const int more = static_cast<int>(std::ceil(static_cast<float>(15 - there) * cover - 0.25f));
                                if (more > 0) next = static_cast<uint8_t>(std::min(15, there + more) << 4 | layer);
                            } else {  // another layer first fades, then this one grows
                                const int left = static_cast<int>(std::floor(static_cast<float>(there) * (1.0f - cover)));
                                const int grown = static_cast<int>(std::lround(15.0f * cover));
                                next = grown >= left ? static_cast<uint8_t>(std::max(grown, 1) << 4 | layer) : static_cast<uint8_t>(left << 4 | (paint & 15));
                            }
                            if (next != paint) {
                                paint = next;
                                w->changed = true;
                                moved += area;
                            }
                        } else if (edit.kind == Kind::Restore && paint) {
                            const int left = static_cast<int>(std::floor(static_cast<float>(paint >> 4) * (1.0f - share * part)));
                            paint = left ? static_cast<uint8_t>(left << 4 | (paint & 15)) : uint8_t{0};
                            w->changed = true;
                        }
                    }
            }
    }
    for (auto& [key, w] : work) {
        if (!w.changed) continue;
        TerrainPatch& p = w.patch;
        if (heights) {
            float deepest = 0.0f;
            for (const float d : w.delta) deepest = std::max(deepest, std::abs(d));
            while (deepest / p.step > 32767.0f && p.step < 1e6f) p.step *= 2.0f;  // coarser rather than a limit
            for (int i = 0; i < kSamples * kSamples; ++i)
                p.heights[TerrainPatch::block(i % kSamples, i / kSamples)][TerrainPatch::inBlock(i % kSamples, i / kSamples)] =
                    static_cast<int16_t>(std::clamp(std::lround(w.delta[i] / p.step), -32767l, 32767l));
        }
        if (empty(p)) {  // the ground is as it was
            if (w.entity != kInvalidEntity) {
                world.destroy(w.entity);
                patches_.erase(w.entity);
                byPlace_.erase(key);
                layOver(world, w.corner, w.cell, nullptr);
            }
            continue;
        }
        ++p.version;
        if (w.entity == kInvalidEntity) {
            w.entity = world.create();
            Transform* transform = world.add(c.transform, w.entity);
            *transform = Transform{};
            transform->position = w.corner;
            const float seen = TerrainStore::instance().settings().changesDistance;
            if (c.relevance != kInvalidComponent && seen > 0.0f) std::memcpy(world.add(c.relevance, w.entity), &seen, sizeof(seen));  // (its only field)
            byPlace_[key] = w.entity;
        }
        *world.add(c.patch, w.entity) = p;
        patches_[w.entity] = {w.corner, w.cell, p.version, true};
        layOver(world, w.corner, w.cell, &p);
    }
    return moved;
}

void TerrainChanges::describe(nlohmann::json& out) const {
    if (patches_.empty()) return;
    const auto copies = std::count_if(tiles_.begin(), tiles_.end(), [](const auto& t) { return t.second.live != 0; });
    out["changes"] = {{"title", "Changed ground"}, {"values", nlohmann::json::array({{"patches", patches_.size()}, {"terrains changed", copies}})}};
}

}  // namespace me

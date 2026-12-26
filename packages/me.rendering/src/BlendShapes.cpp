#include "me/rendering/BlendShapes.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "me/assets/Mesh.h"
#include "me/world/World.h"

namespace me {

const float* BlendShapes::find(uint32_t name) const {
    if (name == 0) return nullptr;
    for (uint32_t i = 0; i < kSlots; ++i)
        if (names[i] == name) return &weights[i];
    return nullptr;
}

bool BlendShapes::set(uint32_t name, float weight) {
    if (name == 0) return false;
    int free = -1;
    for (uint32_t i = 0; i < kSlots; ++i) {
        if (names[i] == name) {
            weights[i] = weight;
            return true;
        }
        if (free < 0 && names[i] == 0) free = static_cast<int>(i);
    }
    if (free < 0) return false;
    names[free] = name;
    weights[free] = weight;
    return true;
}

void BlendShapes::clear(uint32_t name) {
    for (uint32_t i = 0; i < kSlots; ++i)
        if (name != 0 && names[i] == name) {
            names[i] = 0;
            weights[i] = 0.0f;
        }
}

uint32_t blendShapeHash(std::string_view name) {
    uint32_t h = 2166136261u;
    for (const char c : name) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
    return h;
}

BlendShapeSet::BlendShapeSet(const MeshData& mesh) {
    for (const BlendShape& shape : mesh.shapes) {
        byHash.emplace(blendShapeHash(shape.name), static_cast<uint32_t>(names.size()));
        names.push_back(shape.name);
        defaults.push_back(shape.weight);
    }
}

int BlendShapeSet::find(uint32_t hash) const {
    const auto it = byHash.find(hash);
    return it == byHash.end() ? -1 : static_cast<int>(it->second);
}

namespace {
struct Published {
    std::mutex mutex;
    std::unordered_map<uint64_t, std::shared_ptr<const BlendShapeSet>> sets;
};
Published& published() {
    static Published p;
    return p;
}
}  // namespace

std::shared_ptr<const BlendShapeSet> blendShapesOf(uint64_t mesh) {
    Published& p = published();
    std::lock_guard lock(p.mutex);
    const auto it = p.sets.find(mesh);
    return it == p.sets.end() ? nullptr : it->second;
}

void publishBlendShapes(uint64_t mesh, std::shared_ptr<const BlendShapeSet> shapes) {
    Published& p = published();
    std::lock_guard lock(p.mutex);
    if (shapes) p.sets[mesh] = std::move(shapes);
    else p.sets.erase(mesh);
}

BlendShapeWeights& BlendShapeWeights::instance() {
    static BlendShapeWeights weights;
    return weights;
}

const BlendShapeWeights::Entry* BlendShapeWeights::find(const World* world, EntityId entity) const {
    const auto w = worlds_.find(world);
    if (w == worlds_.end()) return nullptr;
    const auto e = w->second.find(entity);
    return e == w->second.end() ? nullptr : &e->second;
}

void BlendShapeWeights::remove(std::vector<Entry::Weight>& list, uint32_t shape) {
    std::erase_if(list, [&](const Entry::Weight& w) { return w.shape == shape; });
}

void BlendShapeWeights::put(std::vector<Entry::Weight>& list, uint32_t shape, float weight, float share) {
    for (Entry::Weight& w : list)
        if (w.shape == shape) {
            w.weight = weight;
            w.share = share;
            return;
        }
    list.push_back({shape, weight, share});
}

void BlendShapeWeights::drop(const World* world, EntityId entity, bool code, uint32_t shape, bool all) {
    const auto w = worlds_.find(world);
    if (w == worlds_.end()) return;
    const auto e = w->second.find(entity);
    if (e == w->second.end()) return;
    std::vector<Entry::Weight>& list = code ? e->second.code : e->second.clip;
    if (all) list.clear();
    else remove(list, shape);
    if (e->second.code.empty() && e->second.clip.empty()) w->second.erase(e);
    if (w->second.empty()) worlds_.erase(w);
}

void BlendShapeWeights::set(const World* world, EntityId entity, uint32_t shape, float weight) {
    std::lock_guard lock(mutex_);
    put(worlds_[world][entity].code, shape, weight, 1.0f);
}

void BlendShapeWeights::clear(const World* world, EntityId entity, uint32_t shape) {
    std::lock_guard lock(mutex_);
    drop(world, entity, true, shape, false);
}

void BlendShapeWeights::clearAll(const World* world, EntityId entity) {
    std::lock_guard lock(mutex_);
    drop(world, entity, true, 0, true);
}

bool BlendShapeWeights::get(const World* world, EntityId entity, uint32_t shape, float& weight) const {
    std::lock_guard lock(mutex_);
    if (const Entry* e = find(world, entity))
        for (const Entry::Weight& w : e->code)
            if (w.shape == shape) {
                weight = w.weight;
                return true;
            }
    return false;
}

void BlendShapeWeights::setClip(const World* world, EntityId entity, uint32_t shape, float weight, float share) {
    std::lock_guard lock(mutex_);
    if (share > 0.0f) put(worlds_[world][entity].clip, shape, weight, std::min(share, 1.0f));
    else drop(world, entity, false, shape, false);
}

bool BlendShapeWeights::getClip(const World* world, EntityId entity, uint32_t shape, float& weight) const {
    std::lock_guard lock(mutex_);
    if (const Entry* e = find(world, entity))
        for (const Entry::Weight& w : e->clip)
            if (w.shape == shape) {
                weight = w.weight;
                return true;
            }
    return false;
}

void BlendShapeWeights::active(const World* world, EntityId entity, const BlendShapeSet& set, const BlendShapes* own, std::vector<ActiveBlendShape>& out) const {
    static thread_local std::vector<float> weights;
    weights = set.defaults;
    if (own)
        for (uint32_t i = 0; i < BlendShapes::kSlots; ++i)
            if (own->names[i])
                if (const int s = set.find(own->names[i]); s >= 0) weights[static_cast<size_t>(s)] = own->weights[i];
    {
        std::lock_guard lock(mutex_);
        if (const Entry* e = find(world, entity)) {
            for (const Entry::Weight& w : e->clip)
                if (const int s = set.find(w.shape); s >= 0) {
                    float& to = weights[static_cast<size_t>(s)];
                    to += (w.weight - to) * w.share;
                }
            for (const Entry::Weight& w : e->code)
                if (const int s = set.find(w.shape); s >= 0) weights[static_cast<size_t>(s)] = w.weight;
        }
    }
    out.clear();
    for (size_t s = 0; s < weights.size(); ++s)
        if (std::isfinite(weights[s]) && std::fabs(weights[s]) > 1e-4f) out.push_back({static_cast<uint32_t>(s), weights[s]});
}

float BlendShapeWeights::weightOf(const World* world, EntityId entity, const BlendShapeSet& set, const BlendShapes* own, uint32_t shape) const {
    const int at = set.find(shape);
    if (at < 0) return 0.0f;
    std::vector<ActiveBlendShape> shapes;
    active(world, entity, set, own, shapes);
    for (const ActiveBlendShape& s : shapes)
        if (s.shape == static_cast<uint32_t>(at)) return s.weight;
    return 0.0f;
}

void BlendShapeWeights::forget(const World* world) {
    std::lock_guard lock(mutex_);
    worlds_.erase(world);
}

void BlendShapeWeights::prune(const World& world) {
    std::lock_guard lock(mutex_);
    const auto it = worlds_.find(&world);
    if (it == worlds_.end()) return;
    std::erase_if(it->second, [&](const auto& e) { return !world.alive(e.first); });
    if (it->second.empty()) worlds_.erase(it);
}

}  // namespace me

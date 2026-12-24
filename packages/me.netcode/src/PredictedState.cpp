#include "me/netcode/PredictedState.h"

#include <cmath>
#include <cstring>

#include "me/replication/Protocol.h"
#include "me/world/Builtins.h"

namespace me {

void PredictedComponents::init(const ComponentRegistry& registry) {
    registry_ = &registry;
    predicted_.clear();
    list_.clear();
    transform_ = registry.idOf(kTransformName);
    character_ = registry.idOf("MultiEngine.CharacterController");
    for (ComponentId c = 0; c < registry.count(); ++c)
        if (registry.get(c).predicted) predicted_.push_back(c);
    if (predicted_.empty()) return;
    if (transform_ != kInvalidComponent) list_.push_back(transform_);
    list_.insert(list_.end(), predicted_.begin(), predicted_.end());
}

bool PredictedComponents::isPredicted(const World& world, EntityId e) const {
    for (ComponentId c : predicted_)
        if (world.has(c, e)) return true;
    return false;
}

bool PredictedComponents::takesPart(const World& world, EntityId e, ComponentId c) const {
    if (predicted_.empty()) return false;
    if (c == transform_) return !(character_ != kInvalidComponent && world.has(character_, e)) && isPredicted(world, e);
    return registry_ && c < registry_->count() && registry_->get(c).predicted;
}

void PredictedComponents::capture(const World& world, EntityId e, std::vector<uint8_t>& out) const {
    out.clear();
    out.resize(8);
    uint64_t mask = 0;
    const bool character = character_ != kInvalidComponent && world.has(character_, e);
    for (size_t i = 0; i < list_.size() && i < 64; ++i) {
        const ComponentId c = list_[i];
        if (c == transform_ && character) continue;
        const auto* data = static_cast<const uint8_t*>(world.get(c, e));
        if (!data) continue;
        mask |= uint64_t{1} << i;
        out.insert(out.end(), data, data + registry_->get(c).size);
    }
    std::memcpy(out.data(), &mask, 8);
}

void PredictedComponents::restore(World& world, EntityId e, std::span<const uint8_t> state) const {
    if (state.size() < 8) return;
    uint64_t mask;
    std::memcpy(&mask, state.data(), 8);
    size_t at = 8;
    for (size_t i = 0; i < list_.size() && i < 64; ++i) {
        const ComponentId c = list_[i];
        const uint32_t size = registry_->get(c).size;
        if (!(mask & (uint64_t{1} << i))) {
            if (c != transform_ && world.has(c, e)) world.remove(c, e);  // the server's state had none
            continue;
        }
        if (at + size > state.size()) return;
        void* data = world.add(c, e);
        std::memcpy(data, state.data() + at, size);
        at += size;
    }
}

bool PredictedComponents::equal(std::span<const uint8_t> a, std::span<const uint8_t> b, float tolerance) const {
    if (a.size() != b.size() || a.size() < 8) return false;
    if (std::memcmp(a.data(), b.data(), 8) != 0) return false;
    uint64_t mask;
    std::memcpy(&mask, a.data(), 8);
    size_t at = 8;
    for (size_t i = 0; i < list_.size() && i < 64; ++i) {
        if (!(mask & (uint64_t{1} << i))) continue;
        const ComponentDesc& desc = registry_->get(list_[i]);
        for (const FieldDesc& f : desc.fields) {
            const uint8_t* pa = a.data() + at + f.offset;
            const uint8_t* pb = b.data() + at + f.offset;
            const bool floats = (f.kind == FieldKind::Float && f.size == 4) || f.kind == FieldKind::Vec3 || f.kind == FieldKind::Quat;
            if (!floats) {
                if (std::memcmp(pa, pb, f.size) != 0) return false;
                continue;
            }
            if (isWorldPosition(f)) {  // (the same place can be rounded either way)
                WorldPosition x, y;
                std::memcpy(&x, pa, sizeof(x));
                std::memcpy(&y, pb, sizeof(y));
                const Vec3 d = x - y;
                if (!(std::abs(d.x) <= tolerance && std::abs(d.y) <= tolerance && std::abs(d.z) <= tolerance)) return false;
                continue;
            }
            for (uint32_t k = 0; k + 4 <= f.size; k += 4) {
                float x, y;
                std::memcpy(&x, pa + k, 4);
                std::memcpy(&y, pb + k, 4);
                if (!(std::abs(x - y) <= tolerance)) return false;
            }
        }
        at += desc.size;
    }
    return true;
}

bool PredictedComponents::position(std::span<const uint8_t> state, WorldPosition& out) const {
    if (state.size() < 8 || list_.empty() || list_[0] != transform_) return false;
    uint64_t mask;
    std::memcpy(&mask, state.data(), 8);
    if (!(mask & 1)) return false;
    if (state.size() < 8 + sizeof(Transform)) return false;
    Transform t;
    std::memcpy(&t, state.data() + 8, sizeof(Transform));
    out = t.position;
    return true;
}

void PredictedComponents::write(BitWriter& w, std::span<const uint8_t> state) const {
    uint64_t mask = 0;
    if (state.size() >= 8) std::memcpy(&mask, state.data(), 8);
    w.writeVarUInt(mask);
    size_t at = 8;
    for (size_t i = 0; i < list_.size() && i < 64; ++i) {
        if (!(mask & (uint64_t{1} << i))) continue;
        const ComponentDesc& desc = registry_->get(list_[i]);
        // raw bytes of every field: the client compares them with what it predicted, quantization would differ
        for (const FieldDesc& f : desc.fields) w.writeBytes(state.data() + at + f.offset, f.size);
        at += desc.size;
    }
}

bool PredictedComponents::read(BitReader& r, std::vector<uint8_t>& out) const {
    const uint64_t mask = r.readVarUInt();
    if (!r.ok()) return false;
    out.assign(8, 0);
    std::memcpy(out.data(), &mask, 8);
    for (size_t i = 0; i < list_.size() && i < 64; ++i) {
        if (!(mask & (uint64_t{1} << i))) continue;
        const ComponentDesc& desc = registry_->get(list_[i]);
        const size_t at = out.size();
        out.resize(at + desc.size, 0);
        if (!desc.defaults.empty()) std::memcpy(out.data() + at, desc.defaults.data(), std::min<size_t>(desc.size, desc.defaults.size()));
        for (const FieldDesc& f : desc.fields)
            if (!r.readBytes(out.data() + at + f.offset, f.size)) return false;
    }
    if (mask >> list_.size()) return false;  // components this side does not know
    return r.ok();
}

}  // namespace me

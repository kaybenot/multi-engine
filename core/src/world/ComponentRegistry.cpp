#include "me/world/ComponentRegistry.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#include "me/core/Hash.h"
#include "me/core/Log.h"

namespace me {

uint32_t detail::nativeTypeSlot(std::type_index type) {
    // Never destroyed: asked for from static initializers and destructors of any library.
    static std::mutex* mutex = new std::mutex();
    static auto* slots = new std::unordered_map<std::type_index, uint32_t>();
    std::lock_guard lock(*mutex);
    return slots->try_emplace(type, static_cast<uint32_t>(slots->size())).first->second;
}


namespace {
bool validateField(const ComponentDesc& c, const FieldDesc& f) {
    auto bad = [&](const char* why) {
        logError("component '{}' field '{}': {}", c.name, f.name, why);
        return false;
    };
    if (f.size == 0 || f.offset + f.size > c.size) return bad("offset/size outside of the component");
    switch (f.kind) {
        case FieldKind::Raw: break;
        case FieldKind::Bool:
            if (f.size != 1) return bad("Bool must be 1 byte");
            break;
        case FieldKind::Int:
        case FieldKind::UInt:
            if (f.size != 1 && f.size != 2 && f.size != 4 && f.size != 8) return bad("Int/UInt must be 1, 2, 4 or 8 bytes");
            break;
        case FieldKind::Float:
            if (f.size != 4 && f.size != 8) return bad("Float must be 4 or 8 bytes");
            if (f.size == 8 && f.quantBits) return bad("only 32-bit floats can be quantized");
            break;
        case FieldKind::Vec3:
            if (f.size != 12 && f.size != sizeof(WorldPosition)) return bad("Vec3 must be 3 x float32 (or a WorldPosition)");
            break;
        case FieldKind::Asset:
            if (f.size != 8) return bad("Asset must be 8 bytes (uint64 asset id)");
            break;
        case FieldKind::String:
            if (f.size < 2) return bad("String must be at least 2 bytes");
            break;
        case FieldKind::Quat:
            if (f.size != 16) return bad("Quat must be 4 x float32");
            if (f.quantBits && (f.quantBits < 6 || f.quantBits > 20)) return bad("Quat takes 6 to 20 bits per component");
            if (f.flags & kFieldAngle) return bad("Quat takes no angle flag");  // [Transient] is fine
            break;
        case FieldKind::Curve:
            if (f.size != 8) return bad("Curve must be 8 bytes (CurveId)");
            break;
        default: return bad("unknown field kind");
    }
    if (f.quantBits > (isWorldPosition(f) ? 48 : 32)) return bad("quantBits must be <= 32 (a WorldPosition: 48)");
    if (f.quantBits && f.kind != FieldKind::Quat && !(f.quantMax > f.quantMin)) return bad("quantMax must be > quantMin");
    if ((f.flags & kFieldAngle) && !f.quantBits) return bad("an angle field must be quantized");
    if (f.flags & ~(kFieldAngle | kFieldTransient | kFieldUniqueOnCopy | kFieldEntity)) return bad("unknown field flags");
    if ((f.flags & kFieldEntity) && (f.kind != FieldKind::UInt || f.size != sizeof(EntityId))) return bad("an entity field must be a 4-byte UInt");
    if ((f.flags & kFieldUniqueOnCopy) && (f.kind != FieldKind::UInt || f.size != 8)) return bad("a unique-on-copy field must be an 8-byte UInt");
    if (static_cast<int>(f.mode) > static_cast<int>(SyncMode::OwnerOnly)) return bad("unknown sync mode");
    return true;
}
}  // namespace

bool ComponentRegistry::add(ComponentDesc desc) {
    if (finalized_) {
        logError("component '{}': registry is already finalized", desc.name);
        return false;
    }
    if (desc.name.empty() || desc.size == 0) {
        logError("component with empty name or zero size");
        return false;
    }
    if (byName_.count(desc.name)) {
        logError("component '{}' registered twice", desc.name);
        return false;
    }
    if (!desc.defaults.empty() && desc.defaults.size() != desc.size) {
        logError("component '{}': defaults size does not match the component size", desc.name);
        return false;
    }
    if (desc.fields.size() > kMaxFieldsPerComponent) {
        logError("component '{}' has more than {} fields", desc.name, kMaxFieldsPerComponent);
        return false;
    }
    for (const auto& f : desc.fields)
        if (!validateField(desc, f)) return false;

    desc.stride = (desc.size + 7u) & ~7u;
    desc.unreliableMask = desc.reliableMask = desc.ownerOnlyMask = 0;
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        uint64_t bit = uint64_t{1} << i;
        switch (desc.fields[i].mode) {
            case SyncMode::Unreliable: desc.unreliableMask |= bit; break;
            case SyncMode::Reliable: desc.reliableMask |= bit; break;
            case SyncMode::OwnerOnly: desc.ownerOnlyMask |= bit; break;
            default: break;
        }
    }
    byName_[desc.name] = 0;
    components_.push_back(std::move(desc));
    return true;
}

bool ComponentRegistry::setAlwaysRelevant(std::string_view name) {
    if (finalized_) return false;
    for (ComponentDesc& c : components_)
        if (c.name == name) {
            c.alwaysRelevant = true;
            return true;
        }
    return false;
}

bool ComponentRegistry::setServerStatic(std::string_view name) {
    if (finalized_) return false;
    for (ComponentDesc& c : components_)
        if (c.name == name) {
            c.serverStatic = true;
            return true;
        }
    return false;
}

bool ComponentRegistry::setCategory(std::string_view name, std::string category) {
    for (ComponentDesc& c : components_)
        if (c.name == name) {
            c.category = std::move(category);
            return true;
        }
    return false;
}

bool ComponentRegistry::setNetPriority(std::string_view name, float priority) {
    if (!(priority > 0.0f) || !std::isfinite(priority)) return false;
    for (ComponentDesc& c : components_)
        if (c.name == name) {
            c.netPriority = priority;
            return true;
        }
    return false;
}

bool ComponentRegistry::setCrowdLook(std::string_view name) {
    for (ComponentDesc& c : components_)
        if (c.name == name) {
            c.crowdLook = true;
            return true;
        }
    return false;
}

bool ComponentRegistry::setTransient(std::string_view name) {
    if (finalized_) return false;
    for (ComponentDesc& c : components_)
        if (c.name == name) {
            c.transient = true;
            return true;
        }
    return false;
}

bool ComponentRegistry::setUnsaved(std::string_view name) {
    if (finalized_) return false;
    for (ComponentDesc& c : components_)
        if (c.name == name) {
            c.unsaved = true;
            return true;
        }
    return false;
}

bool ComponentRegistry::setPredicted(std::string_view name) {
    if (finalized_) return false;
    for (ComponentDesc& c : components_)
        if (c.name == name) {
            c.predicted = true;
            return true;
        }
    return false;
}

void ComponentRegistry::finalize() {
    if (finalized_) return;
    // Replicated components first (sorted by name), then server/local-only ones. Wire ids are
    // therefore identical on server and client even if the server has extra server-only
    // components (e.g. AI state living in Game.Server.dll that clients never load).
    std::sort(components_.begin(), components_.end(), [](const ComponentDesc& a, const ComponentDesc& b) {
        if (a.replicated() != b.replicated()) return a.replicated();
        return a.name < b.name;
    });
    uint64_t h = fnv1a64("me-components-v1");
    for (size_t i = 0; i < components_.size(); ++i) {
        auto& c = components_[i];
        c.id = static_cast<ComponentId>(i);
        byName_[c.name] = c.id;
        if (!c.replicated()) continue;  // only what goes over the wire is part of the schema
        h = hashCombine(h, fnv1a64(c.name));
        h = hashCombine(h, c.size);
        for (const auto& f : c.fields) {
            uint32_t qmin, qmax;
            std::memcpy(&qmin, &f.quantMin, 4);
            std::memcpy(&qmax, &f.quantMax, 4);
            h = hashCombine(h, fnv1a64(f.name));
            h = hashCombine(h, (uint64_t{f.offset} << 32) | f.size);
            h = hashCombine(h, (uint64_t{static_cast<uint8_t>(f.kind)} << 16) | (uint64_t{static_cast<uint8_t>(f.mode)} << 8) | f.quantBits);
            h = hashCombine(h, (uint64_t{qmin} << 32) | qmax);
            if (f.flags) h = hashCombine(h, f.flags);
        }
    }
    for (auto& [type, name] : nativeTypes_) {
        const ComponentId id = byName_[name];
        nativeIds_[type] = id;
        const uint32_t slot = detail::nativeTypeSlot(type);
        if (slot >= nativeBySlot_.size()) nativeBySlot_.resize(size_t{slot} + 1, kInvalidComponent);
        nativeBySlot_[slot] = id;
    }
    schemaHash_ = h;
    static std::atomic<uint64_t> stamps{0};
    stamp_ = stamps.fetch_add(1, std::memory_order_relaxed) + 1;
    finalized_ = true;
}

const ComponentDesc* ComponentRegistry::find(std::string_view name) const {
    if (!finalized_) return nullptr;
    auto it = byName_.find(name);
    return it == byName_.end() ? nullptr : &components_[it->second];
}

const ComponentDesc* ComponentRegistry::findRegistered(std::string_view name) const {
    for (const ComponentDesc& c : components_)
        if (c.name == name) return &c;
    return nullptr;
}

ComponentId ComponentRegistry::idOf(std::string_view name) const {
    const ComponentDesc* d = find(name);
    return d ? d->id : kInvalidComponent;
}

}  // namespace me

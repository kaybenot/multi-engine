#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <typeindex>
#include <unordered_map>
#include <vector>

#include "me/core/Types.h"

namespace me {

namespace detail {
// A small number for a C++ type, the same in every library of the process (ComponentRegistry::id<T>()
// asks once per type and library, then reads an array).
uint32_t nativeTypeSlot(std::type_index type);
// Looks names up by string_view (no std::string made for a lookup).
struct NameHash {
    using is_transparent = void;
    size_t operator()(std::string_view s) const { return std::hash<std::string_view>{}(s); }
};
struct NameEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const { return a == b; }
};
}  // namespace detail

// How a field is encoded on the wire. Values must match MultiEngine.FieldKind in C#.
enum class FieldKind : uint8_t {
    Raw = 0,    // bytes copied as-is (any POD struct)
    Bool = 1,   // 1 bit
    Int = 2,    // signed, size 1/2/4/8 -> zigzag varint
    UInt = 3,   // unsigned, size 1/2/4/8 -> varint
    Float = 4,  // size 4 or 8; quantized if quantBits > 0 (size 4 only)
    Vec3 = 5,   // 3 x float32; each axis quantized if quantBits > 0
    Asset = 6,  // 64-bit asset id (a model, prefab, ... from the project's AssetDatabase)
    String = 7, // fixed-size UTF-8 buffer, zero terminated (names, short labels)
    Quat = 8,   // rotation, 4 x float32 (x, y, z, w): "smallest three" - 2 bits + 3 x quantBits (0 = 10)
};

// How (and to whom) a field is replicated. Values must match MultiEngine.SyncMode in C#.
enum class SyncMode : uint8_t {
    None = 0,        // server-only / local data, never sent
    Unreliable = 1,  // sent on change over the unreliable channel; resent until acknowledged
    Reliable = 2,    // sent on change over the reliable channel (ordered, guaranteed)
    OwnerOnly = 3,   // like Reliable, but only to the client that owns the entity
};

// FieldDesc::flags
// An angle (Float / Vec3 with quantBits): the value is wrapped into [quantMin, quantMax) before it is
// quantized, so an angle that keeps growing on the server (yaw += x) arrives as the same angle
// modulo the range instead of being clamped at its end.
inline constexpr uint8_t kFieldAngle = 1;
// Not part of a saved game (C# [Transient]: momentary state, caches): saved games skip it and a loaded
// one leaves its default value. Scene files keep it (they are authoring data).
inline constexpr uint8_t kFieldTransient = 2;
// An identifier of a part that must stay unique where the entity is copied (package me.animation's
// AnimationTarget): the editor gives a duplicated entity a new random value in such a field (when it is not 0).
// Loading a scene or instantiating a prefab keeps the stored value. 8-byte UInt fields only.
inline constexpr uint8_t kFieldUniqueOnCopy = 4;

struct FieldDesc {
    std::string name;
    uint32_t offset = 0;
    uint32_t size = 0;
    FieldKind kind = FieldKind::Raw;
    SyncMode mode = SyncMode::None;
    uint8_t quantBits = 0;
    float quantMin = 0.0f;
    float quantMax = 0.0f;
    // FieldKind::Asset: which kinds of files it takes, bits (1 << AssetType); 0 = any. Only the
    // editor reads it (the inspector's picker); see ME_FIELD_ASSET.
    uint32_t assetTypes = 0;
    uint8_t flags = 0;  // kField* bits
};

inline constexpr size_t kMaxFieldsPerComponent = 64;  // field masks are uint64_t

struct ComponentDesc {
    std::string name;
    ComponentId id = kInvalidComponent;
    uint32_t size = 0;
    uint32_t stride = 0;  // size rounded up for storage alignment
    std::vector<FieldDesc> fields;
    std::vector<uint8_t> defaults;  // initial bytes of a freshly added component (empty = zeros)
    // Entities with this component reach every client regardless of distance (the sun, the
    // ambient light, global objects): set with ComponentRegistry::setAlwaysRelevant().
    bool alwaysRelevant = false;
    // Static entities (package me.netcode's Static marker: rocks, buildings, terrain) are loaded
    // by the server only when they have a component the server simulates with (collision,
    // terrain): set with ComponentRegistry::setServerStatic(). Without one they are decoration
    // that only clients load.
    bool serverStatic = false;
    // Not part of a saved game (C# [Transient] on the struct): set with ComponentRegistry::setTransient().
    bool transient = false;
    // Computed by predicted game code on both sides (C# [Predicted]; package me.netcode, PredictedState.h): the
    // owner's client computes it itself and gets it only through the server's confirmations. setPredicted().
    bool predicted = false;
    // Where the editor lists it (Add Component, the Component menu): a group path like "Rendering/Lights" or
    // "Combat/Weapons" (C# [Component(Category = ...)]); empty = "Other". Editor metadata only: not part of the
    // schema hash, the network or saved scenes.
    std::string category;

    uint64_t unreliableMask = 0;
    uint64_t reliableMask = 0;  // Reliable fields
    uint64_t ownerOnlyMask = 0;
    bool replicated() const { return (unreliableMask | reliableMask | ownerOnlyMask) != 0; }
    uint64_t allFieldsMask() const { return fields.size() >= 64 ? ~uint64_t{0} : (uint64_t{1} << fields.size()) - 1; }
};

// Describes every component type known to the game. Server and client must register the
// same set (they do, because it comes from shared code); the schema hash is exchanged on
// connect and a mismatch is rejected.
//
// Registration order does not matter: finalize() sorts and assigns ids. Only replicated
// components take part in the schema hash, so server-only components may exist on the
// server alone.
class ComponentRegistry {
public:
    // Returns false (and logs why) if the description is invalid.
    bool add(ComponentDesc desc);

    template <class T>
    bool add(std::string name, std::vector<FieldDesc> fields) {
        ComponentDesc d;
        d.name = std::move(name);
        d.size = static_cast<uint32_t>(sizeof(T));
        d.fields = std::move(fields);
        const T defaults{};
        d.defaults.assign(reinterpret_cast<const uint8_t*>(&defaults), reinterpret_cast<const uint8_t*>(&defaults) + sizeof(T));
        std::string key = d.name;
        if (!add(std::move(d))) return false;
        nativeTypes_.emplace(std::type_index(typeid(T)), std::move(key));
        return true;
    }

    // Marks a registered component as always relevant (see ComponentDesc). Before finalize().
    bool setAlwaysRelevant(std::string_view name);
    // Marks a registered component as one the server needs on static entities (see ComponentDesc).
    bool setServerStatic(std::string_view name);
    // Marks a registered component as one saved games leave out (see ComponentDesc). Before finalize().
    bool setTransient(std::string_view name);
    bool setPredicted(std::string_view name);  // before finalize()
    // The editor's group of a registered component (see ComponentDesc::category). Any time: it changes nothing
    // but where the editor lists it.
    bool setCategory(std::string_view name, std::string category);

    void finalize();
    bool finalized() const { return finalized_; }

    size_t count() const { return components_.size(); }
    const ComponentDesc& get(ComponentId id) const { return components_[id]; }
    // A component added so far, also before finalize() (registration code that mirrors another's).
    const ComponentDesc* findRegistered(std::string_view name) const;
    const ComponentDesc* find(std::string_view name) const;
    ComponentId idOf(std::string_view name) const;
    uint64_t schemaHash() const { return schemaHash_; }

    // For components registered from C++ with add<T>().
    template <class T>
    ComponentId id() const {
        static const uint32_t slot = detail::nativeTypeSlot(std::type_index(typeid(T)));
        return slot < nativeBySlot_.size() ? nativeBySlot_[slot] : kInvalidComponent;
    }

private:
    std::vector<ComponentDesc> components_;
    std::unordered_map<std::string, ComponentId, detail::NameHash, detail::NameEqual> byName_;
    std::unordered_map<std::type_index, std::string> nativeTypes_;
    std::unordered_map<std::type_index, ComponentId> nativeIds_;
    std::vector<ComponentId> nativeBySlot_;  // by detail::nativeTypeSlot (kInvalidComponent: not registered here)
    uint64_t schemaHash_ = 0;
    bool finalized_ = false;
};

// A component type resolved once: code that runs every frame keeps one instead of asking the registry by type
// or by name each time (World::get(handle, e), World::view(handles...)).
//
//   const ComponentHandle<Transform> transform(registry);              // registered from C++ (add<T>())
//   const ComponentHandle<Light> light(registry, "MultiEngine.Light");   // by name (also C# components)
template <class T>
struct ComponentHandle {
    ComponentId id = kInvalidComponent;
    ComponentHandle() = default;
    explicit ComponentHandle(const ComponentRegistry& registry) : id(registry.id<T>()) {}
    ComponentHandle(const ComponentRegistry& registry, std::string_view name) : id(registry.idOf(name)) {}
    bool valid() const { return id != kInvalidComponent; }
    explicit operator bool() const { return valid(); }
};

}  // namespace me

// Helpers for describing C++ components:
//   reg.add<Health>("Health", { ME_FIELD(Health, current, Int, Reliable), ... });
#define ME_FIELD(Type, member, kind, mode)                                                          \
    ::me::FieldDesc {                                                                                \
        #member, static_cast<uint32_t>(offsetof(Type, member)), static_cast<uint32_t>(sizeof(Type::member)), \
            ::me::FieldKind::kind, ::me::SyncMode::mode                                              \
    }

// An asset field that takes only some kinds of files: ME_FIELD_ASSET(Model, mesh, Reliable, ME_ASSET_TYPE(Model))
#define ME_ASSET_TYPE(type) (1u << static_cast<uint32_t>(::me::AssetType::type))
#define ME_FIELD_ASSET(Type, member, mode, types)                                                   \
    ::me::FieldDesc {                                                                                \
        #member, static_cast<uint32_t>(offsetof(Type, member)), static_cast<uint32_t>(sizeof(Type::member)), \
            ::me::FieldKind::Asset, ::me::SyncMode::mode, 0, 0.0f, 0.0f, (types)                     \
    }

// An angle in radians, wrapped into [-pi, pi) and sent with `bits` bits (see kFieldAngle).
#define ME_FIELD_ANGLE(Type, member, kind, mode, bits)                                                  ::me::FieldDesc {                                                                                        #member, static_cast<uint32_t>(offsetof(Type, member)), static_cast<uint32_t>(sizeof(Type::member)),             ::me::FieldKind::kind, ::me::SyncMode::mode, static_cast<uint8_t>(bits), -3.14159265f, 3.14159265f, 0,             ::me::kFieldAngle                                                                            }

#define ME_FIELD_Q(Type, member, kind, mode, bits, minValue, maxValue)                              \
    ::me::FieldDesc {                                                                                \
        #member, static_cast<uint32_t>(offsetof(Type, member)), static_cast<uint32_t>(sizeof(Type::member)), \
            ::me::FieldKind::kind, ::me::SyncMode::mode, static_cast<uint8_t>(bits), (minValue), (maxValue)  \
    }

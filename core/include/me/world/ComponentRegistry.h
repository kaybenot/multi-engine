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
    Vec3 = 5,   // 3 x float32; each axis quantized if quantBits > 0. 24 bytes: a WorldPosition (isWorldPosition)
    Asset = 6,  // 64-bit asset id (a model, prefab, ... from the project's AssetDatabase)
    String = 7, // fixed-size UTF-8 buffer, zero terminated (names, short labels)
    Quat = 8,   // rotation, 4 x float32 (x, y, z, w): "smallest three" - 2 bits + 3 x quantBits (0 = 10)
    Curve = 9,  // a CurveId (me/core/Curve.h), 8 bytes; scenes and the network carry its keys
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
// Another entity of the same world (Attachment::parent, Joint::connected): placing a prefab or pasting a group of
// entities under new ids points such a field to the entity created for the stored one. 4-byte UInt fields only.
inline constexpr uint8_t kFieldEntity = 8;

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

// A Vec3 field that holds a WorldPosition: three floats as in any Vec3, then what their rounding left out.
inline bool isWorldPosition(const FieldDesc& f) { return f.kind == FieldKind::Vec3 && f.size == sizeof(WorldPosition); }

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
    // Entities with this component are not part of a saved game at all: something makes them again when the game goes on
    // (the terrains of a generated world). setUnsaved().
    bool unsaved = false;
    // Computed by predicted game code on both sides (C# [Predicted]; package me.netcode, PredictedState.h): the
    // owner's client computes it itself and gets it only through the server's confirmations. setPredicted().
    bool predicted = false;
    // Where the editor lists it (Add Component, the Component menu): a group path like "Rendering/Lights" or
    // "Combat/Weapons" (C# [Component(Category = ...)]); empty = "Other". Editor metadata only: not part of the
    // schema hash, the network or saved scenes.
    std::string category;
    // How much its changes matter when a client's snapshot budget runs out (package me.netcode: entities whose changed
    // components have a higher priority are sent first; 1 = normal). setNetPriority(); a project can override it per
    // type (Project Settings > Network > Crowds). Server only: not part of the schema hash.
    float netPriority = 1.0f;
    // Part of how an entity looks: far members of a crowd (package me.netcode, CrowdMember) keep only such components
    // on a client. setCrowdLook(); a project can name more (Project Settings > Network > Crowds). Server only: not part
    // of the schema hash.
    bool crowdLook = false;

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
    bool setUnsaved(std::string_view name);  // before finalize()
    bool setPredicted(std::string_view name);  // before finalize()
    // The editor's group of a registered component (see ComponentDesc::category). Any time: it changes nothing
    // but where the editor lists it.
    bool setCategory(std::string_view name, std::string category);
    // The replication priority of a registered component (see ComponentDesc::netPriority). Any time before a server
    // starts with it; any number above 0 (another one is refused). C#: [Component(NetPriority = ...)].
    bool setNetPriority(std::string_view name, float priority);
    // Marks a registered component as part of an entity's look (see ComponentDesc::crowdLook). Any time before a server
    // starts with it.
    bool setCrowdLook(std::string_view name);

    void finalize();
    bool finalized() const { return finalized_; }

    size_t count() const { return components_.size(); }
    const ComponentDesc& get(ComponentId id) const { return components_[id]; }
    // A component added so far, also before finalize() (registration code that mirrors another's).
    const ComponentDesc* findRegistered(std::string_view name) const;
    const ComponentDesc* find(std::string_view name) const;
    ComponentId idOf(std::string_view name) const;
    uint64_t schemaHash() const { return schemaHash_; }
    // A number no other finalized registry of the process has (0 before finalize()). Ids never change once a
    // registry is finalized, so code that keeps ids or handles of "the registry at this address" compares it
    // (resolvedComponents() below): a new project or rebuilt scripts make a registry with another stamp.
    uint64_t stamp() const { return stamp_; }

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
    uint64_t stamp_ = 0;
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

// The handles a piece of code needs, resolved once per registry instead of by name every frame. `Set` is a
// struct of ComponentHandles that can be made from a registry (and from nothing):
//
//   struct WaterComponents {
//       WaterComponents() = default;
//       explicit WaterComponents(const ComponentRegistry& r) : surface(r, kWaterSurfaceName), transform(r, kTransformName) {}
//       ComponentHandle<WaterSurface> surface;
//       ComponentHandle<Transform> transform;
//   };
//   const WaterComponents& c = resolvedComponents<WaterComponents>(world.registry());   // a few compares
//
// For free functions and code without an object to keep handles in; a system keeps them as members. The
// calling thread remembers the sets of the last few registries it saw (a process has one or two: the
// project's, a test's).
template <class Set>
const Set& resolvedComponents(const ComponentRegistry& registry) {
    struct Entry {
        const ComponentRegistry* registry = nullptr;
        uint64_t stamp = 0;
        Set set;
    };
    constexpr unsigned kEntries = 4;
    thread_local Entry entries[kEntries];
    thread_local unsigned next = 0;
    const uint64_t stamp = registry.stamp();
    for (Entry& e : entries)
        if (e.registry == &registry && e.stamp == stamp && stamp != 0) return e.set;
    Entry& e = entries[next++ % kEntries];
    e.registry = &registry;
    e.stamp = stamp;
    e.set = Set(registry);
    return e.set;
}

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

// An entity id of the same world (see kFieldEntity).
#define ME_FIELD_ENTITY(Type, member, mode)                                                         \
    ::me::FieldDesc {                                                                                \
        #member, static_cast<uint32_t>(offsetof(Type, member)), static_cast<uint32_t>(sizeof(Type::member)), \
            ::me::FieldKind::UInt, ::me::SyncMode::mode, 0, 0.0f, 0.0f, 0, ::me::kFieldEntity          \
    }

#define ME_FIELD_Q(Type, member, kind, mode, bits, minValue, maxValue)                              \
    ::me::FieldDesc {                                                                                \
        #member, static_cast<uint32_t>(offsetof(Type, member)), static_cast<uint32_t>(sizeof(Type::member)), \
            ::me::FieldKind::kind, ::me::SyncMode::mode, static_cast<uint8_t>(bits), (minValue), (maxValue)  \
    }

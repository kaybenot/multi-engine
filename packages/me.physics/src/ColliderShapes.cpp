#include "ColliderShapes.h"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/TaperedCapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/TaperedCylinderShape.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "me/assets/AssetManager.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/HeightFieldCollision.h"
#include "me/physics/JoltPhysics.h"

namespace me {

namespace {

JPH::Vec3 toJ(Vec3 v) { return JPH::Vec3(v.x, v.y, v.z); }
JPH::Quat toJ(const Quat& q) {
    const Quat n = me::normalize(q);
    return JPH::Quat(n.x, n.y, n.z, n.w);
}
bool isZero(Vec3 v) { return lengthSq(v) <= 1e-12f; }
bool isIdentity(const Quat& q) { return std::abs(q.x) <= 1e-6f && std::abs(q.y) <= 1e-6f && std::abs(q.z) <= 1e-6f; }

// Mesh colliders: the shapes made from a model's collision file (Library/Imported/<id>.col),
// shared by every body using that model and every physics world of the process; made again when
// the file changes (the model was edited or reimported). They are assets of the AssetManager
// (me/assets/AssetManager.h): the triangle mesh and the convex hull of a file are two of them, each made
// when a body first needs it.
struct MeshShapeAsset {
    JPH::RefConst<JPH::Shape> shape;
};
struct HullShapeAsset {
    JPH::RefConst<JPH::Shape> shape;
};
// Terrains (package me.terrain): static height fields made from their collision files
// (Library/Imported/<id>.hcol, written by the editor), shared like mesh shapes and made again
// when the file changes (the terrain was sculpted and saved).
struct HeightFieldShapeAsset {
    JPH::RefConst<JPH::Shape> shape;
};

// The triangles of a collision file (hull: their convex hull, for dynamic bodies).
JPH::RefConst<JPH::Shape> buildMeshShape(const std::filesystem::path& file, bool hull, std::string* error) {
    ensureJolt();  // (a job thread may be the first to make a shape after a file changed)
    CollisionMesh mesh;
    if (!readCollisionMesh(file, mesh, error)) return nullptr;
    if (mesh.indices.empty()) {
        if (error) *error = file.filename().string() + " has no triangles";
        return nullptr;
    }
    JPH::ShapeSettings::ShapeResult result;
    if (hull) {
        JPH::Array<JPH::Vec3> points;
        points.reserve(mesh.vertices.size());
        for (const Vec3& v : mesh.vertices) points.push_back(JPH::Vec3(v.x, v.y, v.z));
        result = JPH::ConvexHullShapeSettings(points).Create();
    } else {
        JPH::VertexList vertices;
        vertices.reserve(mesh.vertices.size());
        for (const Vec3& v : mesh.vertices) vertices.push_back(JPH::Float3(v.x, v.y, v.z));
        JPH::IndexedTriangleList triangles;
        triangles.reserve(mesh.indices.size() / 3);
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const uint32_t a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
            if (a == b || b == c || a == c) continue;
            triangles.push_back(JPH::IndexedTriangle(a, b, c));
        }
        if (triangles.empty()) {
            if (error) *error = file.filename().string() + " has no triangles";
            return nullptr;
        }
        result = JPH::MeshShapeSettings(std::move(vertices), std::move(triangles)).Create();
    }
    if (result.HasError()) {
        if (error) *error = "mesh collider of " + file.filename().string() + ": " + result.GetError().c_str();
        return nullptr;
    }
    return result.Get();
}

JPH::RefConst<JPH::Shape> buildHeightField(const std::filesystem::path& file, std::string* error) {
    ensureJolt();
    HeightFieldCollision hf;
    if (!readHeightFieldCollision(file, hf, error)) return nullptr;
    JPH::HeightFieldShapeSettings settings(hf.heights.data(), JPH::Vec3::sZero(), JPH::Vec3(hf.cellSize, 1.0f, hf.cellSize), hf.samples);
    settings.mBlockSize = 4;
    settings.mBitsPerSample = settings.CalculateBitsPerSampleForError(0.01f);
    JPH::ShapeSettings::ShapeResult result = settings.Create();
    if (result.HasError()) {
        if (error) *error = "terrain collider of " + file.filename().string() + ": " + result.GetError().c_str();
        return nullptr;
    }
    return result.Get();
}

template <class T>
size_t shapeBytes(const T& asset) {
    return sizeof(T) + (asset.shape ? asset.shape->GetStats().mSizeBytes : 0);
}

AssetLoaderSet& shapeLoaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions options;
            options.importedExtension = ".col";
            options.optional = true;  // not imported yet: no shape (the body is made when the file appears)
            options.label = "physics";
            manager.registerLoader<MeshShapeAsset>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<MeshShapeAsset> {
                    auto asset = std::make_shared<MeshShapeAsset>();
                    asset->shape = buildMeshShape(file, false, error);
                    return asset->shape ? asset : nullptr;
                },
                shapeBytes<MeshShapeAsset>, options);
            manager.registerLoader<HullShapeAsset>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<HullShapeAsset> {
                    auto asset = std::make_shared<HullShapeAsset>();
                    asset->shape = buildMeshShape(file, true, error);
                    return asset->shape ? asset : nullptr;
                },
                shapeBytes<HullShapeAsset>, options);
            options.importedExtension = ".hcol";
            manager.registerLoader<HeightFieldShapeAsset>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<HeightFieldShapeAsset> {
                    auto asset = std::make_shared<HeightFieldShapeAsset>();
                    asset->shape = buildHeightField(file, error);
                    return asset->shape ? asset : nullptr;
                },
                shapeBytes<HeightFieldShapeAsset>, options);
        },
        [](AssetManager& manager) {
            manager.unregisterLoader<MeshShapeAsset>();
            manager.unregisterLoader<HullShapeAsset>();
            manager.unregisterLoader<HeightFieldShapeAsset>();
        });
    return set;
}

// The triangles of a model (hull: their convex hull, for dynamic bodies). Null when there is no
// collision file (not imported yet, or no asset database in this process). While a project is worked on
// the file is looked at whenever a shape is asked for (AssetManager::loadFresh); a built game looks once.
JPH::RefConst<JPH::Shape> meshShape(uint64_t asset, bool hull) {
    if (!asset) return nullptr;
    shapeLoaders().ensure();
    AssetManager& manager = AssetManager::instance();
    if (hull) {
        const auto loaded = manager.loadFresh<HullShapeAsset>(asset).get();
        return loaded ? loaded->shape : nullptr;
    }
    const auto loaded = manager.loadFresh<MeshShapeAsset>(asset).get();
    return loaded ? loaded->shape : nullptr;
}

// A hash of floats, two at a time: it runs for every collider every tick (fnv1a64 goes byte by byte).
template <size_t N>
uint64_t hashFloats(const float (&values)[N]) {
    static_assert(N % 2 == 0);
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (size_t i = 0; i < N; i += 2) {
        uint64_t two;
        std::memcpy(&two, values + i, sizeof(two));
        h = (h ^ two) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    return h;
}

JPH::Vec3 safeScale(Vec3 scale) {
    auto safe = [](float s) { return std::abs(s) < 1e-4f ? 1e-4f : s; };
    return JPH::Vec3(safe(scale.x), safe(scale.y), safe(scale.z));
}

// A shape moved and turned; the shape itself when it stays where it is.
JoltShape placed(JoltShape shape, Vec3 position, const Quat& rotation) {
    if (isZero(position) && isIdentity(rotation)) return shape;
    auto moved = JPH::RotatedTranslatedShapeSettings(toJ(position), toJ(rotation), shape).Create();
    return moved.HasError() ? shape : moved.Get();
}

JPH::ShapeSettings::ShapeResult makeBox(Vec3 h) {
    const JPH::Vec3 half = toJ(h);
    return JPH::BoxShapeSettings(half, std::min(JPH::cDefaultConvexRadius, 0.5f * half.ReduceMin())).Create();
}
JPH::ShapeSettings::ShapeResult makeCapsule(float radius, float height) {
    const float halfCylinder = 0.5f * height - radius;
    if (halfCylinder < 1e-3f) return JPH::SphereShapeSettings(radius).Create();
    return JPH::CapsuleShapeSettings(halfCylinder, radius).Create();
}

// A box, sphere, ... of a collider (no model): made anew.
JoltShape makePrimitive(const Collider& c, Vec3 scale, ShapeUse use) {
    const ColliderMeasures m = measureCollider(c, scale);
    const float halfHeight = 0.5f * m.height;
    Vec3 center = m.center;
    JPH::ShapeSettings::ShapeResult inner;
    switch (static_cast<ColliderShape>(c.shape)) {
        case ColliderShape::Sphere: inner = JPH::SphereShapeSettings(m.radius).Create(); break;
        case ColliderShape::Capsule: inner = makeCapsule(m.radius, m.height); break;
        case ColliderShape::Cylinder:
            inner = JPH::CylinderShapeSettings(halfHeight, m.radius, std::min(JPH::cDefaultConvexRadius, 0.5f * std::min(halfHeight, m.radius))).Create();
            break;
        case ColliderShape::TaperedCylinder:  // (Jolt lowers the convex radius itself where the shape is too thin for it)
            inner = JPH::TaperedCylinderShapeSettings(halfHeight, m.topRadius, m.radius, std::min(JPH::cDefaultConvexRadius, 0.5f * halfHeight)).Create();
            break;
        case ColliderShape::TaperedCapsule: {
            const float between = m.height - m.radius - m.topRadius;  // of the centers of its two round ends
            if (between <= std::abs(m.radius - m.topRadius) + 1e-3f) {  // one end holds the other: the bigger one is all there is
                const bool top = m.topRadius > m.radius;
                const float r = top ? m.topRadius : m.radius;
                inner = JPH::SphereShapeSettings(r).Create();
                center = center + rotate(m.rotation, {0.0f, top ? halfHeight - r : r - halfHeight, 0.0f});
            } else {  // Jolt's origin is halfway between the two centers, the collider's halfway up
                inner = JPH::TaperedCapsuleShapeSettings(0.5f * between, m.topRadius, m.radius).Create();
                center = center + rotate(m.rotation, {0.0f, 0.5f * (m.radius - m.topRadius), 0.0f});
            }
            break;
        }
        case ColliderShape::Plane:
            if (use == ShapeUse::Fixed) {
                inner = JPH::PlaneShapeSettings(JPH::Plane(JPH::Vec3::sAxisY(), 0.0f), nullptr, std::max(m.half.x, m.half.z)).Create();
            } else {
                logWarn("physics: a plane cannot move: a thin box collides instead");
                const float half = 0.05f;
                inner = makeBox({m.half.x, half, m.half.z});
                center = center - rotate(m.rotation, {0.0f, half, 0.0f});
            }
            break;
        default: inner = makeBox(m.half); break;
    }
    if (inner.HasError()) {
        logError("physics: bad collider: {}", inner.GetError().c_str());
        inner = JPH::BoxShapeSettings(JPH::Vec3::sReplicate(0.5f)).Create();
    }
    return placed(inner.Get(), center, m.rotation);
}

// Colliders without a model: one shape per size, shared by every body and every physics world of the
// process (instances of a map have the same static colliders). Shapes are immutable.
std::mutex g_primitiveShapesMutex;
std::unordered_map<uint64_t, JoltShape> g_primitiveShapes;

template <class Settings>
void addParts(Settings& settings, const std::vector<ColliderPart>& parts, ShapeUse use) {
    for (const ColliderPart& p : parts) settings.AddShape(toJ(p.place.position), toJ(p.place.rotation), colliderShape(p.collider, p.scale, use), p.entity);
}

}  // namespace

JoltShape colliderShape(const Collider& c, Vec3 scale, ShapeUse use) {
    ensureJolt();
    if (usesModel(c)) {  // (shared by file)
        const bool hull = use == ShapeUse::Dynamic || static_cast<ColliderShape>(c.shape) == ColliderShape::ConvexHull;
        if (const JoltShape shape = meshShape(c.mesh, hull)) {
            const JPH::Vec3 s = safeScale(scale);
            if (s.IsClose(JPH::Vec3::sReplicate(1.0f), 1e-12f)) return shape;
            auto scaled = JPH::ScaledShapeSettings(shape, s).Create();
            return scaled.HasError() ? shape : scaled.Get();
        }
        return colliderShape(Collider{}, scale, use);  // no collision file (yet): a 1 m box, like a missing mesh draws a cube
    }
    const uint64_t key = hashCombine(colliderKey(c, scale), static_cast<ColliderShape>(c.shape) == ColliderShape::Plane && use != ShapeUse::Fixed ? 1u : 0u);
    std::lock_guard lock(g_primitiveShapesMutex);
    if (auto it = g_primitiveShapes.find(key); it != g_primitiveShapes.end()) return it->second;
    if (g_primitiveShapes.size() >= 4096) g_primitiveShapes.clear();  // many sizes (scaled at runtime): start over
    JoltShape shape = makePrimitive(c, scale, use);
    g_primitiveShapes.emplace(key, shape);
    return shape;
}

JoltShape compoundShape(const std::vector<ColliderPart>& parts, ShapeUse use) {
    ensureJolt();
    if (parts.empty()) return colliderShape(Collider{}, {1, 1, 1}, use);
    const auto first = [&] { return placed(colliderShape(parts[0].collider, parts[0].scale, use), parts[0].place.position, parts[0].place.rotation); };
    if (parts.size() == 1) return first();
    JPH::StaticCompoundShapeSettings settings;
    addParts(settings, parts, use);
    auto result = settings.Create();
    if (result.HasError()) {
        logError("physics: a body of {} shapes: {}", parts.size(), result.GetError().c_str());
        return first();
    }
    return result.Get();
}

JPH::Ref<JPH::MutableCompoundShape> movableCompoundShape(const std::vector<ColliderPart>& parts, ShapeUse use) {
    ensureJolt();
    if (parts.size() < 2) return nullptr;
    JPH::MutableCompoundShapeSettings settings;
    addParts(settings, parts, use);
    auto result = settings.Create();
    return result.HasError() ? nullptr : static_cast<JPH::MutableCompoundShape*>(result.Get().GetPtr());
}

void movePartsTo(JPH::MutableCompoundShape& shape, const std::vector<ColliderPart>& parts) {
    thread_local std::vector<JPH::Vec3> positions;
    thread_local std::vector<JPH::Quat> rotations;
    positions.clear();
    rotations.clear();
    for (const ColliderPart& p : parts) {
        positions.push_back(toJ(p.place.position));
        rotations.push_back(toJ(p.place.rotation));
    }
    shape.ModifyShapes(0, static_cast<JPH::uint>(parts.size()), positions.data(), rotations.data());
}

EntityId partAt(const JPH::Shape* shape, JPH::SubShapeID id, EntityId single) {
    while (shape && shape->GetType() == JPH::EShapeType::Decorated) shape = static_cast<const JPH::DecoratedShape*>(shape)->GetInnerShape();
    if (!shape || shape->GetType() != JPH::EShapeType::Compound) return single;
    const auto* compound = static_cast<const JPH::CompoundShape*>(shape);
    JPH::SubShapeID rest;
    const JPH::uint32 index = compound->GetSubShapeIndexFromID(id, rest);
    return index < compound->GetNumSubShapes() ? static_cast<EntityId>(compound->GetCompoundUserData(index)) : single;
}

uint64_t colliderKey(const Collider& c, Vec3 scale) {
    // field by field: the struct has padding, and only what makes the shape counts
    const auto shape = static_cast<float>(c.shape);
    if (usesModel(c)) return hashFloats({scale.x, scale.y, scale.z, shape}) ^ (c.mesh * 0x9E3779B97F4A7C15ull);
    return hashFloats({c.size.x, c.size.y, c.size.z, c.radius, c.height, c.topRadius, c.center.x, c.center.y, c.center.z, c.rotation.x, c.rotation.y,
                       c.rotation.z, c.rotation.w, scale.x, scale.y, scale.z, shape, 0.0f});
}

uint64_t placeKey(const ColliderPlace& place) {
    return hashFloats({place.position.x, place.position.y, place.position.z, place.rotation.x, place.rotation.y, place.rotation.z, place.rotation.w, 0.0f});
}

// Capsule standing on the entity origin (feet at y = 0).
JoltShape characterShape(float radius, float height) {
    radius = std::max(0.05f, radius);
    height = std::max(2.0f * radius, height);
    float halfCylinder = 0.5f * height - radius;
    JPH::ShapeSettings::ShapeResult inner =
        halfCylinder < 1e-3f ? JPH::SphereShapeSettings(radius).Create() : JPH::CapsuleShapeSettings(halfCylinder, radius).Create();
    return JPH::RotatedTranslatedShapeSettings(JPH::Vec3(0, 0.5f * height, 0), JPH::Quat::sIdentity(), inner.Get()).Create().Get();
}

// `version` changes when the shape was made again (a body made from the old one is replaced).
JoltShape heightFieldShape(uint64_t asset, uint64_t& version) {
    if (!asset) return nullptr;
    shapeLoaders().ensure();
    const AssetRef<HeightFieldShapeAsset> ref = AssetManager::instance().loadFresh<HeightFieldShapeAsset>(asset);
    version = ref.version();
    const auto loaded = ref.get();
    return loaded ? loaded->shape : nullptr;
}

void registerPhysicsAssetLoaders() { shapeLoaders().ensure(); }
void unregisterPhysicsAssetLoaders() { shapeLoaders().remove(); }

}  // namespace me

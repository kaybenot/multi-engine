#include "ColliderShapes.h"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/TaperedCapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/TaperedCylinderShape.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/JoltPhysics.h"

#include "GroundSeams.h"
#include "TerrainBodies.h"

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
// when a body first needs it, and the box around its vertices is a third (ColliderShapes.h).

// The triangles of a mesh; null with `error` when there are none that count.
JPH::RefConst<JPH::Shape> trianglesOf(const CollisionMesh& mesh, std::string* error) {
    const JPH::MeshShapeSettings settings = physics::meshSettings(mesh);
    if (settings.mIndexedTriangles.empty()) {
        if (error) *error = "no triangles";
        return nullptr;
    }
    const JPH::ShapeSettings::ShapeResult result = settings.Create();
    if (result.HasError()) {
        if (error) *error = result.GetError().c_str();
        return nullptr;
    }
    return result.Get();
}

// The triangles of a collision file (hull: their convex hull, for dynamic bodies).
JPH::RefConst<JPH::Shape> buildMeshShape(const std::filesystem::path& file, bool hull, std::string* error) {
    ensureJolt();  // (a job thread may be the first to make a shape after a file changed)
    CollisionMesh mesh;
    if (!readCollisionMesh(file, mesh, error)) return nullptr;
    if (mesh.indices.empty()) {
        if (error) *error = file.filename().string() + " has no triangles";
        return nullptr;
    }
    if (!hull) {
        auto shape = trianglesOf(mesh, error);
        if (!shape && error) *error = "mesh collider of " + file.filename().string() + ": " + *error;
        return shape;
    }
    JPH::Array<JPH::Vec3> points;
    points.reserve(mesh.vertices.size());
    for (const Vec3& v : mesh.vertices) points.push_back(JPH::Vec3(v.x, v.y, v.z));
    const JPH::ShapeSettings::ShapeResult result = JPH::ConvexHullShapeSettings(points).Create();
    if (result.HasError()) {
        if (error) *error = "mesh collider of " + file.filename().string() + ": " + result.GetError().c_str();
        return nullptr;
    }
    return result.Get();
}

// Only the vertices of a collision file (CollisionMesh.h).
std::shared_ptr<MeshBoundsAsset> readMeshBounds(const std::filesystem::path& file, std::string* error) {
    constexpr size_t kHeader = 6 + 2 * sizeof(uint32_t);
    std::string bytes;
    if (!vfs::read(file, bytes, error)) return nullptr;
    uint32_t count = 0;
    if (bytes.size() >= kHeader) std::memcpy(&count, bytes.data() + 6, sizeof(count));
    if (count == 0 || bytes.compare(0, 5, "MECOL") != 0 || static_cast<uint8_t>(bytes[5]) != kCollisionMeshVersion || bytes.size() < kHeader + size_t{count} * 12) {
        if (error) *error = file.string() + ": not a collision mesh";
        return nullptr;
    }
    auto bounds = std::make_shared<MeshBoundsAsset>();
    float low[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, high[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    const char* at = bytes.data() + kHeader;
    for (uint32_t i = 0; i < count; ++i, at += 12) {
        float v[3];
        std::memcpy(v, at, sizeof(v));
        for (int a = 0; a < 3; ++a) {
            low[a] = std::min(low[a], v[a]);
            high[a] = std::max(high[a], v[a]);
        }
    }
    bounds->low = {low[0], low[1], low[2]};
    bounds->high = {high[0], high[1], high[2]};
    return bounds;
}

template <class T>
size_t shapeBytes(const T& asset) {
    return sizeof(T) + (asset.shape ? asset.shape->GetStats().mSizeBytes : 0);
}

// Bodies keep Jolt's shape, not the asset it came in: Jolt's count says whether anything but the asset holds it.
template <class T>
bool shapeInUse(const T& asset) {
    return asset.shape && asset.shape->GetRefCount() > 1;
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
                shapeBytes<MeshShapeAsset>, options, shapeInUse<MeshShapeAsset>);
            manager.registerLoader<HullShapeAsset>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<HullShapeAsset> {
                    auto asset = std::make_shared<HullShapeAsset>();
                    asset->shape = buildMeshShape(file, true, error);
                    return asset->shape ? asset : nullptr;
                },
                shapeBytes<HullShapeAsset>, options, shapeInUse<HullShapeAsset>);
            manager.registerLoader<MeshBoundsAsset>(readMeshBounds, [](const MeshBoundsAsset& a) { return sizeof(a); }, options);
            physics::registerHeightFieldLoaders(manager, ensureJolt);
        },
        [](AssetManager& manager) {
            manager.unregisterLoader<MeshShapeAsset>();
            manager.unregisterLoader<HullShapeAsset>();
            manager.unregisterLoader<MeshBoundsAsset>();
            physics::unregisterHeightFieldLoaders(manager);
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

bool wantsHull(const Collider& c, ShapeUse use) { return use == ShapeUse::Dynamic || static_cast<ColliderShape>(c.shape) == ColliderShape::ConvexHull; }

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

JoltShape scaledShape(JoltShape shape, JPH::Vec3 scale) {
    if (scale.IsClose(JPH::Vec3::sReplicate(1.0f), 1e-12f)) return shape;
    auto scaled = JPH::ScaledShapeSettings(shape, scale).Create();
    return scaled.HasError() ? shape : scaled.Get();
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

void setShapeMemory(uint32_t megabytes) {
    shapeLoaders().ensure();
    const size_t bytes = size_t{megabytes} << 20;
    AssetManager::instance().setBudget<MeshShapeAsset>(bytes);
    AssetManager::instance().setBudget<HullShapeAsset>(bytes);  // (of its own: hulls are a few hundred points at most)
}

size_t shapeMemoryUsed() {
    const AssetManager& manager = AssetManager::instance();
    return manager.typeStats<MeshShapeAsset>().bytes + manager.typeStats<HullShapeAsset>().bytes;
}

JoltShape colliderShape(const Collider& c, Vec3 scale, ShapeUse use) {
    ensureJolt();
    if (usesModel(c)) {  // (shared by file)
        if (const JoltShape shape = meshShape(c.mesh, wantsHull(c, use))) {
            return scaledShape(shape, safeScale(scale));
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

CutResult cutMeshShape(const ColliderPart& part, const std::vector<JPH::AABox>& boxes, JoltShape& out) {
    ensureJolt();
    constexpr size_t kSmall = 1024;  // triangles: the whole shape takes about half a millisecond
    const uint64_t id = part.collider.mesh;
    const AssetDatabase* assets = activeAssets();
    CollisionMesh mesh;
    if (!isRuntimeMesh(id) && !assets) return CutResult::Whole;
    if (!readCollisionMesh(isRuntimeMesh(id) ? RuntimeMeshes::file(id, ".col") : assets->importedPath(id, ".col"), mesh)) return CutResult::Whole;
    if (mesh.indices.size() / 3 <= kSmall) return CutResult::Whole;

    const JPH::Vec3 scale = safeScale(part.scale);
    CollisionMesh cut;
    std::vector<uint32_t> at(mesh.vertices.size(), UINT32_MAX);
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        JPH::AABox box;
        for (size_t k = 0; k < 3; ++k) box.Encapsulate(toJ(mesh.vertices[mesh.indices[i + k]]) * scale);
        if (std::none_of(boxes.begin(), boxes.end(), [&](const JPH::AABox& b) { return b.Overlaps(box); })) continue;
        for (size_t k = 0; k < 3; ++k) {
            uint32_t& to = at[mesh.indices[i + k]];
            if (to == UINT32_MAX) {
                to = static_cast<uint32_t>(cut.vertices.size());
                cut.vertices.push_back(mesh.vertices[mesh.indices[i + k]]);
            }
            cut.indices.push_back(to);
        }
    }
    if (cut.indices.empty()) return CutResult::Nothing;
    if (cut.indices.size() * 2 > mesh.indices.size()) return CutResult::Whole;
    std::string error;
    const JoltShape shape = trianglesOf(cut, &error);
    if (!shape) return CutResult::Whole;  // (says what is wrong with it)
    out = scaledShape(shape, scale);
    return CutResult::Made;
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

bool shapesReady(const std::vector<ColliderPart>& parts, ShapeUse use, ShapesLoading& loading) {
    if (std::none_of(parts.begin(), parts.end(), [](const ColliderPart& p) { return p.collider.background != 0 && usesModel(p.collider); })) return true;
    shapeLoaders().ensure();
    AssetManager& manager = AssetManager::instance();
    bool ready = true;
    for (const ColliderPart& p : parts) {
        if (!usesModel(p.collider) || !p.collider.mesh) continue;
        // the box first: it is read before the shape is made
        AssetRef<MeshBoundsAsset> bounds = manager.load<MeshBoundsAsset>(p.collider.mesh);
        AssetState state;
        if (wantsHull(p.collider, use)) {
            loading.hulls.push_back(manager.load<HullShapeAsset>(p.collider.mesh));
            state = loading.hulls.back().state();
        } else {
            loading.meshes.push_back(manager.load<MeshShapeAsset>(p.collider.mesh));
            state = loading.meshes.back().state();
        }
        loading.bounds.push_back(std::move(bounds));
        ready = ready && state != AssetState::Loading;  // (no such file: nothing to wait for)
    }
    return ready;
}

bool shapesBounds(const std::vector<ColliderPart>& parts, ShapeUse use, bool now, Vec3& low, Vec3& high) {
    AssetManager& manager = AssetManager::instance();
    JPH::AABox all;
    for (const ColliderPart& p : parts) {
        JPH::AABox box;
        if (usesModel(p.collider) && p.collider.mesh) {
            const auto bounds = (now ? manager.loadNow<MeshBoundsAsset>(p.collider.mesh) : manager.load<MeshBoundsAsset>(p.collider.mesh)).get();
            if (!bounds) return false;
            box = JPH::AABox(toJ(bounds->low), toJ(bounds->high)).Scaled(safeScale(p.scale));
        } else {
            box = colliderShape(p.collider, p.scale, use)->GetLocalBounds();
            box.Translate(colliderShape(p.collider, p.scale, use)->GetCenterOfMass());
        }
        all.Encapsulate(box.Transformed(JPH::Mat44::sRotationTranslation(toJ(p.place.rotation), toJ(p.place.position))));
    }
    if (!all.IsValid()) return false;
    low = {all.mMin.GetX(), all.mMin.GetY(), all.mMin.GetZ()};
    high = {all.mMax.GetX(), all.mMax.GetY(), all.mMax.GetZ()};
    return true;
}

void MissingShape::load() const {
    if (hull) AssetManager::instance().loadNow<HullShapeAsset>(mesh);
    else AssetManager::instance().loadNow<MeshShapeAsset>(mesh);
}

void missingShapes(const std::vector<ColliderPart>& parts, ShapeUse use, std::vector<MissingShape>& out) {
    for (const ColliderPart& p : parts) {
        if (!usesModel(p.collider) || !p.collider.mesh) continue;
        const MissingShape m{p.collider.mesh, wantsHull(p.collider, use)};
        if (!collisionLoaded(m.mesh, m.hull) && std::find(out.begin(), out.end(), m) == out.end()) out.push_back(m);
    }
}

void preloadCollision(uint64_t mesh, bool hull) {
    if (!mesh) return;
    shapeLoaders().ensure();
    AssetManager& manager = AssetManager::instance();
    manager.load<MeshBoundsAsset>(mesh);
    if (hull) manager.load<HullShapeAsset>(mesh);
    else manager.load<MeshShapeAsset>(mesh);
}

bool collisionSettled(uint64_t mesh, bool hull) {
    const AssetManager& manager = AssetManager::instance();
    return !mesh || (hull ? manager.find<HullShapeAsset>(mesh).state() : manager.find<MeshShapeAsset>(mesh).state()) != AssetState::Loading;
}

bool collisionLoaded(uint64_t mesh, bool hull) {
    const AssetManager& manager = AssetManager::instance();
    return mesh && (hull ? manager.find<HullShapeAsset>(mesh).ready() : manager.find<MeshShapeAsset>(mesh).ready());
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

bool isAbsent(const Collider& c) { return usesModel(c) && isRuntimeMesh(c.mesh) && RuntimeMeshes::instance().collisionRevision(c.mesh) == 0; }

uint64_t colliderKey(const Collider& c, Vec3 scale) {
    // field by field: the struct has padding, and only what makes the shape counts
    const auto shape = static_cast<float>(c.shape);
    if (usesModel(c)) return hashFloats({scale.x, scale.y, scale.z, shape}) ^ ((c.mesh + RuntimeMeshes::instance().collisionRevision(c.mesh)) * 0x9E3779B97F4A7C15ull);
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

void registerPhysicsAssetLoaders() { shapeLoaders().ensure(); }
void unregisterPhysicsAssetLoaders() { shapeLoaders().remove(); }

}  // namespace me

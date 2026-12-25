// Baking navigation meshes with Recast: what a world is made of (gatherBakeInput) and the tiles of
// every agent type (bakeNavMesh), in parallel and incrementally (input hash per tile).
#include "me/core/JobSystem.h"
#include "me/navigation/NavMeshBuild.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourTileCacheBuilder.h>
#include <Recast.h>
#include <RecastAlloc.h>

#include "me/assets/AssetDatabase.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavigationComponents.h"
#include "me/physics/ColliderParts.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/ConvexHull.h"
#include "me/physics/PhysicsComponents.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::nav {

namespace {

constexpr uint64_t kAlgorithmVersion = 4;  // bump when the tile building changes: every tile is built again

uint64_t hashBytes(const void* data, size_t size, uint64_t h) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}
template <class T>
uint64_t hashValue(const T& v, uint64_t h) {
    return hashBytes(&v, sizeof(T), h);
}
uint64_t hashPosition(const WorldPosition& p, uint64_t h) {
    const double exact[3] = {p.exactX(), p.exactY(), p.exactZ()};
    return hashBytes(exact, sizeof(exact), h);
}

// ---------------------------------------------------------------- primitives (their positions are from the source's origin)

void addTriangle(MeshSource& m, Vec3 a, Vec3 b, Vec3 c) {
    const auto base = static_cast<int32_t>(m.vertices.size() / 3);
    for (Vec3 v : {a, b, c}) {
        m.vertices.push_back(v.x);
        m.vertices.push_back(v.y);
        m.vertices.push_back(v.z);
    }
    m.triangles.push_back(base);
    m.triangles.push_back(base + 1);
    m.triangles.push_back(base + 2);
}

// Sphere / capsule as a coarse mesh (they are obstacles; nobody walks on top of a ball).
void appendCapsule(MeshSource& m, Vec3 center, float radius, float halfCylinder, const Quat& rotation) {
    m.solid = m.triangles.empty();  // one closed convex shape
    const int rings = 6, segments = 12;
    auto point = [&](int ring, int seg) {
        // ring 0 = top pole, rings = bottom pole; the upper half is lifted, the lower lowered
        const float phi = 3.14159265f * static_cast<float>(ring) / rings;
        const float theta = 6.2831853f * static_cast<float>(seg) / segments;
        Vec3 p{radius * std::sin(phi) * std::cos(theta), radius * std::cos(phi), radius * std::sin(phi) * std::sin(theta)};
        p.y += ring <= rings / 2 ? halfCylinder : -halfCylinder;
        return center + rotate(rotation, p);
    };
    for (int r = 0; r < rings; ++r)
        for (int s = 0; s < segments; ++s) {
            const Vec3 a = point(r, s), b = point(r, s + 1), c = point(r + 1, s + 1), d = point(r + 1, s);
            addTriangle(m, a, b, c);
            addTriangle(m, a, c, d);
        }
    // the cylinder between the halves is covered by the two rings at the equator (same angle, shifted)
    for (int s = 0; s < segments; ++s) {
        const float t0 = 6.2831853f * static_cast<float>(s) / segments, t1 = 6.2831853f * static_cast<float>(s + 1) / segments;
        const Vec3 a = center + rotate(rotation, {radius * std::cos(t0), halfCylinder, radius * std::sin(t0)});
        const Vec3 b = center + rotate(rotation, {radius * std::cos(t1), halfCylinder, radius * std::sin(t1)});
        const Vec3 c = center + rotate(rotation, {radius * std::cos(t1), -halfCylinder, radius * std::sin(t1)});
        const Vec3 d = center + rotate(rotation, {radius * std::cos(t0), -halfCylinder, radius * std::sin(t0)});
        addTriangle(m, a, b, c);
        addTriangle(m, a, c, d);
    }
}

// A cylinder with its own radius at each end (0: a cone).
void appendCylinder(MeshSource& m, Vec3 center, float radius, float topRadius, float halfHeight, const Quat& rotation) {
    m.solid = m.triangles.empty();  // one closed convex shape
    const int segments = 16;
    auto point = [&](int s, float r, float y) {
        const float t = 6.2831853f * static_cast<float>(s % segments) / segments;
        return center + rotate(rotation, Vec3{r * std::cos(t), y, r * std::sin(t)});
    };
    const Vec3 top = center + rotate(rotation, Vec3{0.0f, halfHeight, 0.0f}), bottom = center - rotate(rotation, Vec3{0.0f, halfHeight, 0.0f});
    for (int s = 0; s < segments; ++s) {
        const Vec3 a = point(s, radius, -halfHeight), b = point(s + 1, radius, -halfHeight);
        addTriangle(m, bottom, a, b);
        if (topRadius <= 0.0f) {
            addTriangle(m, a, top, b);
            continue;
        }
        const Vec3 c = point(s + 1, topRadius, halfHeight), d = point(s, topRadius, halfHeight);
        addTriangle(m, top, c, d);
        addTriangle(m, a, d, c);
        addTriangle(m, a, c, b);
    }
}

// The convex hull of points; false when they have none (flat).
bool appendHull(MeshSource& m, const std::vector<Vec3>& points) {
    const std::vector<uint32_t> hull = convexHull(points);
    if (hull.empty()) return false;
    m.solid = m.triangles.empty();
    for (size_t i = 0; i + 2 < hull.size(); i += 3) addTriangle(m, points[hull[i]], points[hull[i + 1]], points[hull[i + 2]]);
    return true;
}

// ---------------------------------------------------------------- reading the world

uint32_t fieldOffset(const ComponentRegistry& reg, ComponentId c, const char* name, uint32_t size) {
    if (c == kInvalidComponent) return UINT32_MAX;
    for (const FieldDesc& f : reg.get(c).fields)
        if (f.name == name && f.size == size) return f.offset;
    return UINT32_MAX;
}
template <class T>
T readField(const void* component, uint32_t offset, T fallback) {
    if (!component || offset == UINT32_MAX) return fallback;
    T v;
    std::memcpy(&v, static_cast<const uint8_t*>(component) + offset, sizeof(T));
    return v;
}

// A Mesh collider's triangles, read once per asset during one gather (or as long as the caller keeps them).
const CollisionMeshes::Entry& collisionMesh(CollisionMeshes& cache, const AssetDatabase* assets, uint64_t asset, std::vector<std::string>& notes) {
    auto [it, added] = cache.meshes.try_emplace(asset);
    CollisionMeshes::Entry& entry = it->second;
    if (!added || !assets || !asset || isBuiltinAsset(asset)) return entry;  // a built-in shape (the cube of a new Model) has no collision file
    auto m = std::make_shared<CollisionMesh>();
    std::string error;
    if (readCollisionMesh(assets->importedPath(asset, ".col"), *m, &error)) {
        for (const Vec3& v : m->vertices) entry.reach = std::max(entry.reach, std::sqrt(dot(v, v)));
        entry.mesh = std::move(m);
    } else if (!isRuntimeMesh(asset)) {
        notes.push_back("collision mesh of asset " + AssetDatabase::idToString(asset) + ": " + error);
    }
    return entry;
}

}  // namespace

void appendBox(MeshSource& m, const WorldPosition& at, Vec3 h, const Quat& rotation) {
    if (m.vertices.empty()) m.origin = at;
    const Vec3 center = at - m.origin;
    m.solid = m.triangles.empty();  // one closed convex shape
    Vec3 p[8];
    for (int i = 0; i < 8; ++i) p[i] = center + rotate(rotation, Vec3{(i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z});
    // faces as quads; both windings are walkable (rasterization below), so the order only has to be a quad
    const int faces[6][4] = {{2, 6, 7, 3}, {0, 1, 5, 4}, {0, 2, 3, 1}, {4, 5, 7, 6}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    for (const auto& f : faces) {
        addTriangle(m, p[f[0]], p[f[1]], p[f[2]]);
        addTriangle(m, p[f[0]], p[f[2]], p[f[3]]);
    }
}

void finishSource(MeshSource& m) {
    m.bounds = Bounds{};
    for (size_t i = 0; i + 2 < m.vertices.size(); i += 3) m.bounds.add(m.origin.exactX() + m.vertices[i], m.origin.exactY() + m.vertices[i + 1], m.origin.exactZ() + m.vertices[i + 2]);
    uint64_t h = hashPosition(m.origin, 14695981039346656037ull);
    h = hashBytes(m.vertices.data(), m.vertices.size() * sizeof(float), h);
    h = hashBytes(m.triangles.data(), m.triangles.size() * sizeof(int32_t), h);
    h = hashValue(static_cast<uint32_t>(m.solid), h);
    m.hash = h;
}

BakeInput gatherBakeInput(const World& world, const NavigationSettings& settings, const AssetDatabase* assets, const GatherOptions& options) {
    BakeInput in;
    in.settings = settings;
    const ComponentRegistry& reg = world.registry();
    const ComponentId transformId = reg.idOf(kTransformName);
    if (transformId == kInvalidComponent) return in;
    const ComponentId colliderId = reg.idOf(kColliderName), bodyId = reg.idOf(kRigidBodyName), characterId = reg.idOf(kCharacterControllerName);
    const ComponentId staticId = reg.idOf("MultiEngine.Static"), modelId = reg.idOf("MultiEngine.Model");
    const ComponentId terrainId = reg.idOf("MultiEngine.Terrain"), waterId = reg.idOf("MultiEngine.WaterSurface");
    const ComponentId modifierId = reg.idOf(kNavModifierName), linkId = reg.idOf(kNavLinkName), obstacleId = reg.idOf(kNavObstacleName);
    const uint32_t modelMesh = fieldOffset(reg, modelId, "mesh", 8);
    CollisionMeshes read;
    CollisionMeshes& files = options.meshes ? *options.meshes : read;
    const auto outside = [&](const WorldPosition& center, float reach) {
        const Bounds* a = options.area;
        const double x = center.exactX(), z = center.exactZ();
        return a && (x + reach < a->min[0] || x - reach > a->max[0] || z + reach < a->min[2] || z - reach > a->max[2]);
    };

    // colliders of Static entities: what the level is made of
    if (colliderId != kInvalidComponent) {
        std::vector<EntityId> entities(world.entitiesWith(colliderId).begin(), world.entitiesWith(colliderId).end());
        std::sort(entities.begin(), entities.end());  // the same order every time (hashes, notes)
        const ColliderComponents parts(reg);
        const auto has = [&](ComponentId id, EntityId e) { return id != kInvalidComponent && world.has(id, e); };
        std::unordered_map<EntityId, uint32_t> firstPartLayer;  // of a body without a collider of its own, as in physics
        for (EntityId e : entities) {
            const auto* c = static_cast<const Collider*>(world.get(colliderId, e));
            // a shape of another entity's body (Collider.body) is part of the level when that body is
            const EntityId body = colliderBody(world, parts, e);
            if (body == kInvalidEntity || !world.alive(body)) continue;
            const auto* own = static_cast<const Collider*>(world.get(colliderId, body));
            const auto* t = static_cast<const Transform*>(world.get(transformId, body));
            if (!t || c->trigger || (own && own->trigger)) continue;
            if (has(characterId, e) || has(characterId, body)) continue;
            if (has(obstacleId, e) || has(obstacleId, body)) continue;  // dynamic obstacles are not baked
            if (const auto* rb = bodyId != kInvalidComponent ? static_cast<const RigidBody*>(world.get(bodyId, body)) : nullptr;
                rb && rb->motion != static_cast<uint32_t>(BodyMotion::Static))
                continue;
            const uint32_t layer = own ? own->layer : firstPartLayer.try_emplace(body, c->layer).first->second;
            if (layer < 32 && !(settings.bake.physicsLayers >> layer & 1u)) continue;
            if (staticId != kInvalidComponent && !world.has(staticId, body)) {
                ++in.skippedNotStatic;
                continue;
            }
            const ColliderPlace place = colliderPlace(world, parts, e);
            const Quat bodyRotation = normalize(t->rotation), entityRotation = normalize(bodyRotation * place.rotation);
            const WorldPosition position = t->position + rotate(bodyRotation, place.position);  // (the source's origin)
            const auto* sized = static_cast<const Transform*>(world.get(transformId, e));
            const Vec3 s = sized ? sized->scale : Vec3{1.0f, 1.0f, 1.0f};
            const ColliderMeasures size = measureCollider(*c, s);
            const Quat rot = normalize(entityRotation * size.rotation);
            const Vec3 center = rotate(entityRotation, size.center);
            const auto shape = static_cast<ColliderShape>(c->shape);
            const bool fromModel = shape == ColliderShape::ConvexHull || shape == ColliderShape::Mesh;
            if (options.area && !fromModel &&
                outside(position + center, std::sqrt(dot(size.half, size.half)) + std::abs(size.height) + std::max(std::abs(size.radius), std::abs(size.topRadius))))
                continue;
            MeshSource m;
            m.origin = position;
            switch (shape) {
                case ColliderShape::ConvexHull:
                case ColliderShape::Mesh: {
                    uint64_t asset = c->mesh;
                    if (!asset) asset = readField<uint64_t>(world.get(modelId, e), modelMesh, 0);
                    CollisionMeshes::Entry entry;
                    if (asset) entry = collisionMesh(files, assets, asset, in.notes);
                    const std::shared_ptr<const CollisionMesh>& mesh = entry.mesh;
                    if (outside(position, std::max({std::abs(s.x), std::abs(s.y), std::abs(s.z)}) * (mesh ? entry.reach : 1.5f))) break;
                    if (!mesh && isRuntimeMesh(asset)) break;  // like physics: nothing there until game code has made it
                    if (!mesh) {  // like physics: a 1 m box until the model has a collision file
                        appendBox(m, position + rotate(entityRotation, Vec3{0.0f, 0.5f * s.y, 0.0f}), Vec3{0.5f * std::abs(s.x), 0.5f * std::abs(s.y), 0.5f * std::abs(s.z)},
                                  entityRotation);
                        break;
                    }
                    std::vector<Vec3> points;
                    points.reserve(mesh->vertices.size());
                    for (const Vec3& v : mesh->vertices) points.push_back(rotate(entityRotation, Vec3{v.x * s.x, v.y * s.y, v.z * s.z}));
                    if (shape == ColliderShape::ConvexHull && appendHull(m, points)) break;
                    m.vertices.reserve(points.size() * 3);
                    for (const Vec3& w : points) {
                        m.vertices.push_back(w.x);
                        m.vertices.push_back(w.y);
                        m.vertices.push_back(w.z);
                    }
                    m.triangles.reserve(mesh->indices.size());
                    for (uint32_t i : mesh->indices) m.triangles.push_back(static_cast<int32_t>(i));
                    break;
                }
                case ColliderShape::Sphere: appendCapsule(m, center, size.radius, 0.0f, rot); break;
                case ColliderShape::Capsule: appendCapsule(m, center, size.radius, 0.5f * size.height - size.radius, rot); break;
                case ColliderShape::Cylinder: appendCylinder(m, center, size.radius, size.radius, 0.5f * size.height, rot); break;
                case ColliderShape::TaperedCylinder: appendCylinder(m, center, size.radius, size.topRadius, 0.5f * size.height, rot); break;
                case ColliderShape::TaperedCapsule: {  // the hull of its two ends
                    MeshSource ends;
                    appendCapsule(ends, center - rotate(rot, Vec3{0.0f, 0.5f * size.height - size.radius, 0.0f}), size.radius, 0.0f, rot);
                    appendCapsule(ends, center + rotate(rot, Vec3{0.0f, 0.5f * size.height - size.topRadius, 0.0f}), size.topRadius, 0.0f, rot);
                    std::vector<Vec3> points;
                    for (size_t i = 0; i + 2 < ends.vertices.size(); i += 3) points.push_back({ends.vertices[i], ends.vertices[i + 1], ends.vertices[i + 2]});
                    if (!appendHull(m, points)) ends.origin = position, m = std::move(ends);
                    break;
                }
                case ColliderShape::Plane: {
                    const Vec3 x = rotate(rot, Vec3{size.half.x, 0.0f, 0.0f}), z = rotate(rot, Vec3{0.0f, 0.0f, size.half.z});
                    addTriangle(m, center - x - z, center - x + z, center + x + z);
                    addTriangle(m, center - x - z, center + x + z, center + x - z);
                    break;
                }
                default: appendBox(m, position + center, size.half, rot); break;
            }
            if (m.triangles.empty()) continue;
            finishSource(m);
            in.bounds.add(m.bounds);
            in.meshes.push_back(std::move(m));
        }
    }

    // terrains (package me.terrain): their collision height fields
    if (terrainId != kInvalidComponent && options.terrains) {
        const uint32_t dataOffset = fieldOffset(reg, terrainId, "data", 8), collisionOffset = fieldOffset(reg, terrainId, "collision", 4);
        std::vector<EntityId> entities(world.entitiesWith(terrainId).begin(), world.entitiesWith(terrainId).end());
        std::sort(entities.begin(), entities.end());
        for (EntityId e : entities) {
            if (colliderId != kInvalidComponent && world.has(colliderId, e)) continue;  // its own collider counts instead (as in physics)
            const void* terrain = world.get(terrainId, e);
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            const uint64_t asset = readField<uint64_t>(terrain, dataOffset, 0);
            if (!t || !asset || !readField<uint32_t>(terrain, collisionOffset, 1)) continue;
            if (!assets) continue;
            auto field = std::make_shared<HeightFieldCollision>();
            std::string error;
            if (!readHeightFieldCollision(assets->importedPath(asset, ".hcol"), *field, &error)) {
                in.notes.push_back("terrain " + std::to_string(e) + ": " + error + " (save the terrain to write its collision)");
                continue;
            }
            HeightFieldSource hf;
            hf.origin = t->position;
            float lo = 1e30f, hi = -1e30f;
            for (float h : field->heights)
                if (h != kHeightFieldHole) {
                    lo = std::min(lo, h);
                    hi = std::max(hi, h);
                }
            if (lo > hi) continue;
            const float extent = field->cellSize * static_cast<float>(field->samples - 1);
            hf.bounds = Bounds{};
            hf.bounds.add(t->position + Vec3{0.0f, lo, 0.0f});
            hf.bounds.add(t->position + Vec3{extent, hi, extent});
            hf.hash = hashPosition(t->position, hashValue(field->cellSize, hashValue(field->samples, 0x1234567ull)));
            hf.field = std::move(field);
            in.bounds.add(hf.bounds);
            in.heightFields.push_back(std::move(hf));
        }
    }

    // what stands on the ground without being an entity: trees (package me.vegetation)
    for (const auto& [id, source] : staticColliderSources())
        if (std::shared_ptr<const StaticColliderField> field = source(world, nullptr)) {
            if (std::shared_ptr<const StaticColliderField> saved = options.playing ? nullptr : field->saved()) field = std::move(saved);
            in.placed.push_back(std::move(field));
        }

    // area volumes
    if (modifierId != kInvalidComponent) {
        std::vector<EntityId> entities(world.entitiesWith(modifierId).begin(), world.entitiesWith(modifierId).end());
        std::sort(entities.begin(), entities.end());
        for (EntityId e : entities) {
            const auto* mod = static_cast<const NavModifier*>(world.get(modifierId, e));
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!mod || !t) continue;
            VolumeSource v;
            v.shape = mod->shape;
            v.center = t->position;
            const Vec3 s = t->scale;
            if (mod->shape == static_cast<uint32_t>(NavShape::Cylinder))
                v.halfSize = {0.5f * std::abs(mod->size.x * std::max(s.x, s.z)), 0.5f * std::abs(mod->size.y * s.y), 0.0f};
            else
                v.halfSize = {0.5f * std::abs(mod->size.x * s.x), 0.5f * std::abs(mod->size.y * s.y), 0.5f * std::abs(mod->size.z * s.z)};
            v.yaw = yawOf(t->rotation);
            v.area = mod->mode == static_cast<uint32_t>(NavModifierMode::Cut) ? kNavAreaNotWalkable : std::min<uint32_t>(mod->area, 31);
            v.agentTypes = mod->agentTypes;
            const float r = mod->shape == static_cast<uint32_t>(NavShape::Cylinder) ? v.halfSize.x : std::sqrt(v.halfSize.x * v.halfSize.x + v.halfSize.z * v.halfSize.z);
            v.bounds.add(v.center - Vec3{r, v.halfSize.y, r});
            v.bounds.add(v.center + Vec3{r, v.halfSize.y, r});
            uint64_t h = hashValue(v.shape, 0x51ull);
            h = hashPosition(v.center, h);
            h = hashValue(v.halfSize, h);
            h = hashValue(v.yaw, h);
            h = hashValue(v.area, h);
            v.hash = hashValue(v.agentTypes, h);
            in.volumes.push_back(v);
        }
    }

    // links
    if (linkId != kInvalidComponent) {
        std::vector<EntityId> entities(world.entitiesWith(linkId).begin(), world.entitiesWith(linkId).end());
        std::sort(entities.begin(), entities.end());
        for (EntityId e : entities) {
            const auto* link = static_cast<const NavLink*>(world.get(linkId, e));
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!link || !t) continue;
            LinkSource l;
            l.entity = e;
            const Quat rot = normalize(t->rotation);
            l.start = t->position + rotate(rot, link->start);
            l.end = t->position + rotate(rot, link->end);
            l.width = std::max(0.0f, link->width);
            l.bidirectional = link->bidirectional != 0;
            l.area = std::min<uint32_t>(link->area, 31);
            l.agentTypes = link->agentTypes;
            l.bounds.add(l.start);
            l.bounds.add(l.end);
            uint64_t h = hashValue(l.entity, 0x77ull);
            h = hashPosition(l.start, h);
            h = hashPosition(l.end, h);
            h = hashValue(l.width, h);
            h = hashValue(l.bidirectional, h);
            h = hashValue(l.area, h);
            l.hash = hashValue(l.agentTypes, h);
            in.links.push_back(l);
        }
    }

    // water (package me.water): read by field names, like physics reads terrains
    if (waterId != kInvalidComponent) {
        const uint32_t typeOffset = fieldOffset(reg, waterId, "type", 4), sizeOffset = fieldOffset(reg, waterId, "size", 12);
        std::vector<EntityId> entities(world.entitiesWith(waterId).begin(), world.entitiesWith(waterId).end());
        std::sort(entities.begin(), entities.end());
        for (EntityId e : entities) {
            const void* water = world.get(waterId, e);
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!water || !t) continue;
            WaterSource w;
            w.ocean = readField<uint32_t>(water, typeOffset, 0) == 0;
            w.height = t->position.y;
            w.center = t->position;
            if (!w.ocean) {
                const Vec3 size = readField<Vec3>(water, sizeOffset, Vec3{50.0f, 10.0f, 50.0f});
                w.halfX = 0.5f * std::abs(size.x * t->scale.x);
                w.halfZ = 0.5f * std::abs(size.z * t->scale.z);
                w.depth = std::abs(size.y * t->scale.y);
                w.yaw = yawOf(t->rotation);
                const float r = std::sqrt(w.halfX * w.halfX + w.halfZ * w.halfZ);
                w.bounds.add(w.center - Vec3{r, w.depth, r});
                w.bounds.add(w.center + Vec3{r, 0.0f, r});
            }
            uint64_t h = hashValue(w.ocean, 0x99ull);
            h = hashPosition(w.center, h);
            h = hashValue(w.halfX, h);
            h = hashValue(w.halfZ, h);
            h = hashValue(w.depth, h);
            w.hash = hashValue(w.yaw, h);
            in.waters.push_back(w);
        }
    }
    if (in.skippedNotStatic)
        in.notes.push_back(std::to_string(in.skippedNotStatic) + " colliders are not marked Static and are not part of the navigation mesh");
    return in;
}

uint64_t bakeInputStamp(const World& world, const NavigationSettings& settings, const AssetDatabase* assets) {
    uint64_t stamp = hashValue(kAlgorithmVersion, 14695981039346656037ull);
    for (uint32_t a = 0; a < settings.agentTypes.size(); ++a) {
        stamp = hashValue(settings.bakeHash(a), stamp);
        stamp = hashBytes(settings.agentTypes[a].name.data(), settings.agentTypes[a].name.size(), stamp);
    }
    stamp = hashValue(settings.bake.physicsLayers, stamp);
    const ComponentRegistry& reg = world.registry();
    const ComponentId transformId = reg.idOf(kTransformName);
    if (transformId == kInvalidComponent) return stamp;
    const ComponentId colliderId = reg.idOf(kColliderName), bodyId = reg.idOf(kRigidBodyName), characterId = reg.idOf(kCharacterControllerName);
    const ComponentId staticId = reg.idOf("MultiEngine.Static"), modelId = reg.idOf("MultiEngine.Model");
    const ComponentId terrainId = reg.idOf("MultiEngine.Terrain"), waterId = reg.idOf("MultiEngine.WaterSurface");
    const ComponentId modifierId = reg.idOf(kNavModifierName), linkId = reg.idOf(kNavLinkName), obstacleId = reg.idOf(kNavObstacleName);
    const uint32_t modelMesh = fieldOffset(reg, modelId, "mesh", 8);

    // when an asset's collision file was written (0: none), asked once per asset
    std::unordered_map<uint64_t, int64_t> times;
    auto fileTime = [&](uint64_t asset, const char* extension) -> int64_t {
        if (!assets || !asset || isBuiltinAsset(asset)) return 0;
        if (isRuntimeMesh(asset)) return static_cast<int64_t>(RuntimeMeshes::instance().collisionRevision(asset));
        if (auto it = times.find(asset); it != times.end()) return it->second;
        std::error_code ec;
        const auto written = std::filesystem::last_write_time(assets->importedPath(asset, extension), ec);
        const int64_t time = ec ? 0 : static_cast<int64_t>(written.time_since_epoch().count());
        times[asset] = time;
        return time;
    };
    auto has = [&](ComponentId c, EntityId e) { return c != kInvalidComponent && world.has(c, e); };
    // Each kind of entity adds the sum of its entities' hashes: the same whatever order the world keeps them in.

    // colliders (gatherBakeInput decides from these which ones count and what their triangles are)
    if (colliderId != kInvalidComponent) {
        uint64_t sum = 0;
        const ColliderComponents parts(reg);
        for (EntityId e : world.entitiesWith(colliderId)) {
            const auto* c = static_cast<const Collider*>(world.get(colliderId, e));
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!c || (!t && (c->body == kInvalidEntity || c->body == e))) continue;
            uint64_t h = hashValue(e, 0x11ull);
            h = hashValue(t ? *t : Transform{}, h);
            h = hashValue(c->shape, h);
            h = hashValue(c->size, h);
            h = hashValue(c->radius, h);
            h = hashValue(c->topRadius, h);
            h = hashValue(c->height, h);
            h = hashValue(c->center, h);
            h = hashValue(c->rotation, h);
            h = hashValue(c->trigger, h);
            h = hashValue(c->layer, h);
            const auto add = [&](EntityId of) {
                const auto* rb = bodyId != kInvalidComponent ? static_cast<const RigidBody*>(world.get(bodyId, of)) : nullptr;
                const uint32_t motion = rb ? rb->motion : 0xFFFFFFFFu;
                h = hashValue(motion, h);
                const uint32_t flags = (has(staticId, of) ? 1u : 0u) | (has(characterId, of) ? 2u : 0u) | (has(obstacleId, of) ? 4u : 0u);
                h = hashValue(flags, h);
            };
            add(e);
            if (c->body != kInvalidEntity && c->body != e) {  // a shape of another entity's body
                const EntityId body = colliderBody(world, parts, e);
                h = hashValue(body, h);
                if (body == kInvalidEntity || !world.alive(body)) continue;  // not baked
                if (const Transform* at = world.get(parts.transform, body)) h = hashValue(*at, h);
                const ColliderPlace place = colliderPlace(world, parts, e);
                h = hashValue(place.position, h);
                h = hashValue(place.rotation, h);
                add(body);  // (its own collider is hashed as itself)
            }
            if (usesModel(*c)) {
                uint64_t asset = c->mesh;
                if (!asset && modelId != kInvalidComponent) asset = readField<uint64_t>(world.get(modelId, e), modelMesh, 0);
                h = hashValue(asset, h);
                h = hashValue(fileTime(asset, ".col"), h);
            }
            sum += h;
        }
        stamp = hashValue(sum, stamp);
    }

    // terrains
    if (terrainId != kInvalidComponent) {
        const uint32_t dataOffset = fieldOffset(reg, terrainId, "data", 8), collisionOffset = fieldOffset(reg, terrainId, "collision", 4);
        uint64_t sum = 0;
        for (EntityId e : world.entitiesWith(terrainId)) {
            const void* terrain = world.get(terrainId, e);
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!terrain || !t) continue;
            const uint64_t asset = readField<uint64_t>(terrain, dataOffset, 0);
            uint64_t h = hashValue(e, 0x22ull);
            h = hashValue(*t, h);
            h = hashValue(asset, h);
            h = hashValue(readField<uint32_t>(terrain, collisionOffset, 1), h);
            const uint32_t ownCollider = has(colliderId, e) ? 1u : 0u;
            h = hashValue(ownCollider, h);
            h = hashValue(fileTime(asset, ".hcol"), h);
            sum += h;
        }
        stamp = hashValue(sum, stamp);
    }

    for (const auto& [id, source] : staticColliderSources())
        if (const std::shared_ptr<const StaticColliderField> field = source(world, nullptr)) stamp = hashValue(field->savedStamp(), stamp);

    // area volumes and links
    if (modifierId != kInvalidComponent) {
        uint64_t sum = 0;
        for (EntityId e : world.entitiesWith(modifierId)) {
            const auto* mod = static_cast<const NavModifier*>(world.get(modifierId, e));
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!mod || !t) continue;
            sum += hashValue(*mod, hashValue(*t, hashValue(e, 0x33ull)));
        }
        stamp = hashValue(sum, stamp);
    }
    if (linkId != kInvalidComponent) {
        uint64_t sum = 0;
        for (EntityId e : world.entitiesWith(linkId)) {
            const auto* link = static_cast<const NavLink*>(world.get(linkId, e));
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!link || !t) continue;
            sum += hashValue(*link, hashValue(*t, hashValue(e, 0x44ull)));
        }
        stamp = hashValue(sum, stamp);
    }

    // water
    if (waterId != kInvalidComponent) {
        const uint32_t typeOffset = fieldOffset(reg, waterId, "type", 4), sizeOffset = fieldOffset(reg, waterId, "size", 12);
        uint64_t sum = 0;
        for (EntityId e : world.entitiesWith(waterId)) {
            const void* water = world.get(waterId, e);
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!water || !t) continue;
            uint64_t h = hashValue(e, 0x55ull);
            h = hashValue(*t, h);
            h = hashValue(readField<uint32_t>(water, typeOffset, 0), h);
            h = hashValue(readField<Vec3>(water, sizeOffset, Vec3{50.0f, 10.0f, 50.0f}), h);
            sum += h;
        }
        stamp = hashValue(sum, stamp);
    }
    return stamp;
}

// ---------------------------------------------------------------- tiles

const TileData* AgentMesh::find(int32_t x, int32_t z) const {
    auto it = std::lower_bound(tiles.begin(), tiles.end(), std::pair{z, x}, [](const TileData& t, const std::pair<int32_t, int32_t>& k) {
        return t.z != k.first ? t.z < k.first : t.x < k.second;
    });
    return it != tiles.end() && it->x == x && it->z == z ? &*it : nullptr;
}

const AgentMesh* NavMeshBake::find(const std::string& agentName) const {
    for (const AgentMesh& a : agents)
        if (a.type.name == agentName) return &a;
    return nullptr;
}

namespace {

// Recast's view of one agent type.
struct AgentConfig {
    rcConfig cfg{};
    float tileSize = 32.0f;
    uint64_t settingsHash = 0;
    const NavAgentType* type = nullptr;
    uint32_t index = 0;
};

AgentConfig agentConfig(const NavigationSettings& s, uint32_t agentIndex) {
    AgentConfig a;
    a.type = &s.agentTypes[agentIndex];
    a.index = agentIndex;
    const NavBakeSettings& b = s.bake;
    rcConfig& c = a.cfg;
    c.cs = std::clamp(b.cellSize, 0.05f, 2.0f);
    c.ch = std::clamp(b.cellHeight, 0.02f, 1.0f);
    c.walkableSlopeAngle = std::clamp(a.type->maxSlope, 0.0f, 1.55f) * 180.0f / 3.14159265f;
    c.walkableHeight = static_cast<int>(std::ceil(a.type->height / c.ch));
    c.walkableClimb = static_cast<int>(std::floor(a.type->maxClimb / c.ch));
    c.walkableRadius = static_cast<int>(std::ceil(a.type->radius / c.cs));
    c.maxEdgeLen = static_cast<int>(b.maxEdgeLength / c.cs);
    c.maxSimplificationError = b.maxSimplificationError;
    c.minRegionArea = static_cast<int>(b.minRegionArea / (c.cs * c.cs));
    c.mergeRegionArea = static_cast<int>(b.mergeRegionArea / (c.cs * c.cs));
    c.maxVertsPerPoly = DT_VERTS_PER_POLYGON;
    c.borderSize = c.walkableRadius + 3;
    // a tile with its border fits a TileCache layer (at most 255 cells a side)
    int tileCells = std::max(16, static_cast<int>(std::round(b.tileSize / c.cs)));
    tileCells = std::min(tileCells, 255 - 2 * c.borderSize);
    c.tileSize = tileCells;
    c.width = c.height = tileCells + 2 * c.borderSize;
    c.detailSampleDist = b.detailSampleDistance < 0.9f ? 0.0f : c.cs * b.detailSampleDistance;
    c.detailSampleMaxError = c.ch * b.detailSampleMaxError;
    a.tileSize = static_cast<float>(tileCells) * c.cs;
    a.settingsHash = hashCombine(s.bakeHash(agentIndex), kAlgorithmVersion);
    return a;
}

// Which sources touch which tiles (an index, so a tile looks at its own sources only).
struct TileIndex {
    std::unordered_map<uint64_t, std::vector<uint32_t>> meshes, fields, volumes, links, waters;
    std::vector<uint32_t> oceans;
};

template <class List>
void indexSources(const List& list, std::unordered_map<uint64_t, std::vector<uint32_t>>& out, float tileSize, float margin, const Bounds* clamp) {
    for (uint32_t i = 0; i < list.size(); ++i) {
        const Bounds& b = list[i].bounds;
        if (b.empty()) continue;
        double x0 = b.min[0] - margin, x1 = b.max[0] + margin, z0 = b.min[2] - margin, z1 = b.max[2] + margin;
        if (clamp) {  // a link far outside every walkable thing touches no tile worth building
            x0 = std::max(x0, clamp->min[0] - tileSize);
            z0 = std::max(z0, clamp->min[2] - tileSize);
            x1 = std::min(x1, clamp->max[0] + tileSize);
            z1 = std::min(z1, clamp->max[2] + tileSize);
            if (x0 > x1 || z0 > z1) continue;
        }
        const auto tx0 = static_cast<int32_t>(std::floor(x0 / tileSize)), tx1 = static_cast<int32_t>(std::floor(x1 / tileSize));
        const auto tz0 = static_cast<int32_t>(std::floor(z0 / tileSize)), tz1 = static_cast<int32_t>(std::floor(z1 / tileSize));
        for (int32_t z = tz0; z <= tz1; ++z)
            for (int32_t x = tx0; x <= tx1; ++x) out[tileKey(x, z)].push_back(i);
    }
}

TileIndex buildIndex(const BakeInput& in, float tileSize, float margin) {
    TileIndex ix;
    indexSources(in.meshes, ix.meshes, tileSize, margin, nullptr);
    indexSources(in.heightFields, ix.fields, tileSize, margin, nullptr);
    indexSources(in.volumes, ix.volumes, tileSize, margin, &in.bounds);
    indexSources(in.links, ix.links, tileSize, margin, &in.bounds);
    for (uint32_t i = 0; i < in.waters.size(); ++i)
        if (in.waters[i].ocean) ix.oceans.push_back(i);
    // (box waters through the same index: their bounds)
    for (uint32_t i = 0; i < in.waters.size(); ++i) {
        if (in.waters[i].ocean) continue;
        const Bounds& b = in.waters[i].bounds;
        const auto tx0 = static_cast<int32_t>(std::floor((b.min[0] - margin) / tileSize)), tx1 = static_cast<int32_t>(std::floor((b.max[0] + margin) / tileSize));
        const auto tz0 = static_cast<int32_t>(std::floor((b.min[2] - margin) / tileSize)), tz1 = static_cast<int32_t>(std::floor((b.max[2] + margin) / tileSize));
        for (int32_t z = tz0; z <= tz1; ++z)
            for (int32_t x = tx0; x <= tx1; ++x) ix.waters[tileKey(x, z)].push_back(i);
    }
    return ix;
}

const std::vector<uint32_t>& sourcesOf(const std::unordered_map<uint64_t, std::vector<uint32_t>>& map, uint64_t key) {
    static const std::vector<uint32_t> none;
    auto it = map.find(key);
    return it == map.end() ? none : it->second;
}

// A tile: everything it is built from is brought near its corner first (floats are exact enough there).
struct TileBox {
    WorldPosition origin;  // its corner; y: near the ground, in steps of 4096 m (0 in most worlds)
    float emin = 0.0f, emax = 0.0f;  // with the border (what is rasterized), from `origin`, the same along x and z
};
TileBox tileBox(const AgentConfig& a, int32_t tx, int32_t tz, const Bounds& all) {
    TileBox b;
    b.origin = WorldPosition::at(static_cast<double>(tx) * a.tileSize, std::round(all.min[1] / 4096.0) * 4096.0, static_cast<double>(tz) * a.tileSize);
    const float border = static_cast<float>(a.cfg.borderSize) * a.cfg.cs;
    b.emin = -border;
    b.emax = a.tileSize + border;
    return b;
}

// The samples of a height field around a tile (with its border): their index range, clamped.
bool sampleRange(const HeightFieldSource& hf, const TileBox& box, int& sx0, int& sx1, int& sz0, int& sz1) {
    const HeightFieldCollision& f = *hf.field;
    const int n = static_cast<int>(f.samples);
    const Vec3 at = hf.origin - box.origin;
    sx0 = std::max(0, static_cast<int>(std::floor((box.emin - at.x) / f.cellSize)));
    sz0 = std::max(0, static_cast<int>(std::floor((box.emin - at.z) / f.cellSize)));
    sx1 = std::min(n - 1, static_cast<int>(std::ceil((box.emax - at.x) / f.cellSize)));
    sz1 = std::min(n - 1, static_cast<int>(std::ceil((box.emax - at.z) / f.cellSize)));
    return sx0 < sx1 && sz0 < sz1;
}

// The trunks that reach into a tile, with its border.
std::vector<StaticCapsule> placedIn(const BakeInput& in, const TileBox& box) {
    std::vector<StaticCapsule> out;
    for (const auto& field : in.placed) {
        const float x = box.origin.x, z = box.origin.z;
        const float reach = field->reach() + 2.4e-7f * std::max(std::abs(x), std::abs(z));  // (the rectangle is in floats)
        field->collect({x + box.emin - reach, z + box.emin - reach, x + box.emax + reach, z + box.emax + reach}, out);
    }
    return out;
}

uint64_t tileInputHash(const BakeInput& in, const TileIndex& ix, const AgentConfig& a, int32_t tx, int32_t tz, const TileBox& box) {
    const uint64_t key = tileKey(tx, tz);
    uint64_t h = a.settingsHash;
    h = hashValue(tx, h);
    h = hashValue(tz, h);
    for (uint32_t i : sourcesOf(ix.meshes, key)) h = hashValue(in.meshes[i].hash, h);
    for (uint32_t i : sourcesOf(ix.fields, key)) {
        const HeightFieldSource& hf = in.heightFields[i];
        h = hashValue(hf.hash, h);
        int sx0, sx1, sz0, sz1;
        if (!sampleRange(hf, box, sx0, sx1, sz0, sz1)) continue;
        for (int z = sz0; z <= sz1; ++z)
            h = hashBytes(hf.field->heights.data() + static_cast<size_t>(z) * hf.field->samples + sx0, static_cast<size_t>(sx1 - sx0 + 1) * sizeof(float), h);
    }
    for (const StaticCapsule& c : placedIn(in, box))
        h = hashPosition(c.foot, hashValue(c.rotation, hashValue(c.radius, hashValue(c.height, hashValue(c.box, hashValue(c.walkable, h))))));
    for (uint32_t i : sourcesOf(ix.volumes, key))
        if (in.volumes[i].agentTypes >> a.index & 1u) h = hashValue(in.volumes[i].hash, h);
    for (uint32_t i : sourcesOf(ix.links, key))
        if (in.links[i].agentTypes >> a.index & 1u) h = hashValue(in.links[i].hash, h);
    for (uint32_t i : sourcesOf(ix.waters, key)) h = hashValue(in.waters[i].hash, h);
    for (uint32_t i : ix.oceans) h = hashValue(in.waters[i].hash, h);
    return h;
}

// Does the tile have anything to walk on? (height fields and meshes only)
bool tileHasGeometry(const TileIndex& ix, int32_t tx, int32_t tz) {
    const uint64_t key = tileKey(tx, tz);
    return !sourcesOf(ix.meshes, key).empty() || !sourcesOf(ix.fields, key).empty();
}

// Recast's memory during a bake. Every tile allocates and frees its heightfields, regions and contours (up to
// megabytes); with many threads and the finished tiles kept in memory, the process heap became the bottleneck
// (a 4 x 4 km map baked no faster on 16 threads than on one). Freed blocks wait in a cache of their thread, by
// size class, for the next tile. Only the bake uses rcAlloc (the run time uses Detour's and TileCache's own).
class RecastBlocks {
public:
    static constexpr uint32_t kClasses = 31;         // powers of two up to 1 GB
    static constexpr size_t kHeader = 16;            // the size class, before the block (keeps 16-byte alignment)
    static constexpr size_t kMaxCached = 64u << 20;  // per thread
    ~RecastBlocks() { trim(); }
    void* allocate(size_t size) {
        uint32_t cls = 6;
        while (cls < kClasses && (size_t{1} << cls) < size + kHeader) ++cls;
        void* block = nullptr;
        if (cls < kClasses && !free_[cls].empty()) {
            block = free_[cls].back();
            free_[cls].pop_back();
            cached_ -= size_t{1} << cls;
        } else {
            block = std::malloc(cls < kClasses ? size_t{1} << cls : size + kHeader);
            if (!block) return nullptr;
        }
        *static_cast<uint32_t*>(block) = cls;
        return static_cast<uint8_t*>(block) + kHeader;
    }
    void release(void* p) {
        if (!p) return;
        void* block = static_cast<uint8_t*>(p) - kHeader;
        const uint32_t cls = *static_cast<uint32_t*>(block);
        if (cls >= kClasses || cached_ + (size_t{1} << cls) > kMaxCached) {
            std::free(block);
            return;
        }
        free_[cls].push_back(block);
        cached_ += size_t{1} << cls;
    }
    void trim() {
        for (auto& list : free_) {
            for (void* b : list) std::free(b);
            list.clear();
            list.shrink_to_fit();
        }
        cached_ = 0;
    }
    static RecastBlocks& local() {
        thread_local RecastBlocks blocks;
        return blocks;
    }

private:
    std::vector<void*> free_[kClasses];
    size_t cached_ = 0;
};
void* recastAllocate(size_t size, rcAllocHint) { return RecastBlocks::local().allocate(size); }
void recastFree(void* p) { RecastBlocks::local().release(p); }
void useRecastBlocks() {
    static std::once_flag once;
    std::call_once(once, [] { rcAllocSetCustom(recastAllocate, recastFree); });
}

class SilentContext final : public rcContext {
public:
    SilentContext() : rcContext(false) {}
};

// (dx, dz): from its center
bool insideWaterBox(const WaterSource& w, float dx, float dz) {
    const float c = std::cos(w.yaw), s = std::sin(w.yaw);
    // local axes of the box (yaw around Y): rotate the offset back
    const float lx = c * dx - s * dz, lz = s * dx + c * dz;
    return std::abs(lx) <= w.halfX && std::abs(lz) <= w.halfZ;
}

// Water in a rasterized tile: the ground under deep water is not walkable; agent types that swim get
// a walkable span at the surface (area Water); shallow water is walked through (area Water).
void applyWater(const BakeInput& in, const TileIndex& ix, uint64_t key, const AgentConfig& a, const TileBox& box, rcContext& ctx, rcHeightfield& hf) {
    struct Water {
        const WaterSource* source;
        Vec3 at;       // its center from the tile's origin
        float height;  // of its surface
    };
    std::vector<Water> waters;
    const auto add = [&](const WaterSource& w) { waters.push_back({&w, w.center - box.origin, static_cast<float>(w.height - box.origin.exactY())}); };
    for (uint32_t i : sourcesOf(ix.waters, key)) add(in.waters[i]);
    for (uint32_t i : ix.oceans) add(in.waters[i]);
    if (waters.empty()) return;
    const float wade = std::max(a.type->height * 0.5f, a.type->maxClimb);
    const uint8_t water = detourArea(kNavAreaWater);
    for (int z = 0; z < hf.height; ++z)
        for (int x = 0; x < hf.width; ++x) {
            const float wx = hf.bmin[0] + (static_cast<float>(x) + 0.5f) * hf.cs, wz = hf.bmin[2] + (static_cast<float>(z) + 0.5f) * hf.cs;
            const Water* w = nullptr;
            for (const Water& candidate : waters)
                if (candidate.source->ocean || insideWaterBox(*candidate.source, wx - candidate.at.x, wz - candidate.at.z)) {
                    w = &candidate;
                    break;
                }
            if (!w) continue;
            bool deep = false;
            for (rcSpan* s = hf.spans[x + z * hf.width]; s; s = s->next) {
                const float top = hf.bmin[1] + static_cast<float>(s->smax) * hf.ch;
                if (top >= w->height) continue;  // above the water
                if (!w->source->ocean && top < w->height - w->source->depth) continue;  // below a lake's / river's bed box
                if (w->height - top > wade) {
                    s->area = RC_NULL_AREA;
                    deep = true;
                } else if (s->area != RC_NULL_AREA) {
                    s->area = water;
                }
            }
            if (deep && a.type->swim) {
                const float level = (w->height - hf.bmin[1]) / hf.ch;
                if (level <= 1.0f || level >= static_cast<float>(RC_SPAN_MAX_HEIGHT)) continue;
                const auto top = static_cast<unsigned short>(level);
                rcAddSpan(&ctx, hf, x, z, static_cast<unsigned short>(top - 1), top, water, 1);
            }
        }
}

// A closed convex shape (MeshSource::solid) fills the columns it covers from its bottom to its top: rasterizing
// only its faces would leave the ground inside it walkable (under the roof of a building, an unreachable island).
// The added span merges with the faces' spans; its top is not above the top face's, so that face keeps its area.
void fillSolid(const MeshSource& m, const TileBox& box, rcContext& ctx, rcHeightfield& hf) {
    const Vec3 at = m.origin - box.origin;
    const auto cell = [&](double world, double origin, float from) { return static_cast<int>(std::floor((static_cast<float>(world - origin) - from) / hf.cs)); };
    const int x0 = std::max(0, cell(m.bounds.min[0], box.origin.exactX(), hf.bmin[0]));
    const int x1 = std::min(hf.width - 1, cell(m.bounds.max[0], box.origin.exactX(), hf.bmin[0]));
    const int z0 = std::max(0, cell(m.bounds.min[2], box.origin.exactZ(), hf.bmin[2]));
    const int z1 = std::min(hf.height - 1, cell(m.bounds.max[2], box.origin.exactZ(), hf.bmin[2]));
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) {
            // the vertical line through the cell's middle: where it enters and leaves the shape
            const float px = hf.bmin[0] + (static_cast<float>(x) + 0.5f) * hf.cs - at.x, pz = hf.bmin[2] + (static_cast<float>(z) + 0.5f) * hf.cs - at.z;
            float lo = 1e30f, hi = -1e30f;
            for (size_t t = 0; t + 2 < m.triangles.size(); t += 3) {
                const float* a = &m.vertices[3 * static_cast<size_t>(m.triangles[t])];
                const float* b = &m.vertices[3 * static_cast<size_t>(m.triangles[t + 1])];
                const float* c = &m.vertices[3 * static_cast<size_t>(m.triangles[t + 2])];
                const float det = (b[0] - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (b[2] - a[2]);
                if (std::abs(det) < 1e-9f) continue;  // a vertical face: the line does not cross it
                const float u = ((px - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (pz - a[2])) / det;
                const float v = ((b[0] - a[0]) * (pz - a[2]) - (px - a[0]) * (b[2] - a[2])) / det;
                if (u < 0.0f || v < 0.0f || u + v > 1.0f) continue;
                const float y = a[1] + u * (b[1] - a[1]) + v * (c[1] - a[1]);
                lo = std::min(lo, y);
                hi = std::max(hi, y);
            }
            if (hi <= lo) continue;
            const float smin = std::max(0.0f, std::floor((lo + at.y - hf.bmin[1]) / hf.ch));
            const float smax = std::min(static_cast<float>(RC_SPAN_MAX_HEIGHT), std::floor((hi + at.y - hf.bmin[1]) / hf.ch));
            if (smax <= smin) continue;
            rcAddSpan(&ctx, hf, x, z, static_cast<unsigned short>(smin), static_cast<unsigned short>(smax), RC_NULL_AREA, 1);
        }
}

// A trivial "compressor" for TileCache layers: the bytes as they are (layers are small).
class CopyCompressor final : public dtTileCacheCompressor {
public:
    int maxCompressedSize(const int bufferSize) override { return bufferSize; }
    dtStatus compress(const unsigned char* buffer, const int bufferSize, unsigned char* compressed, const int maxCompressedSize, int* compressedSize) override {
        if (bufferSize > maxCompressedSize) return DT_FAILURE | DT_BUFFER_TOO_SMALL;
        std::memcpy(compressed, buffer, static_cast<size_t>(bufferSize));
        *compressedSize = bufferSize;
        return DT_SUCCESS;
    }
    dtStatus decompress(const unsigned char* compressed, const int compressedSize, unsigned char* buffer, const int maxBufferSize, int* bufferSize) override {
        if (compressedSize > maxBufferSize) return DT_FAILURE | DT_BUFFER_TOO_SMALL;
        std::memcpy(buffer, compressed, static_cast<size_t>(compressedSize));
        *bufferSize = compressedSize;
        return DT_SUCCESS;
    }
};

template <class T, void (*Free)(T*)>
struct RcPtr {
    T* p = nullptr;
    ~RcPtr() {
        if (p) Free(p);
    }
};

// One tile of one agent type. False: nothing walkable in it (out stays empty).
bool buildTile(const BakeInput& in, const TileIndex& ix, const AgentConfig& a, int32_t tx, int32_t tz, TileData& out, std::string* error) {
    SilentContext ctx;
    const uint64_t key = tileKey(tx, tz);
    const TileBox box = tileBox(a, tx, tz, in.bounds);
    rcConfig cfg = a.cfg;
    // Recast works in floats: everything it gets is from the tile's corner (box.origin)
    cfg.bmin[0] = cfg.bmin[2] = box.emin;
    cfg.bmax[0] = cfg.bmax[2] = box.emax;

    // the triangles around the tile, with walkable / not by slope (both windings: imported meshes differ)
    // (kept by the thread: the next tile reuses them)
    thread_local std::vector<float> verts;
    thread_local std::vector<int> tris;
    thread_local std::vector<unsigned char> areas;
    verts.clear();
    tris.clear();
    areas.clear();
    const float cosSlope = std::cos(cfg.walkableSlopeAngle * 3.14159265f / 180.0f);
    const uint8_t walkable = detourArea(kNavAreaWalkable);
    auto addTri = [&](const float* p0, const float* p1, const float* p2) {
        const float tminx = std::min({p0[0], p1[0], p2[0]}), tmaxx = std::max({p0[0], p1[0], p2[0]});
        const float tminz = std::min({p0[2], p1[2], p2[2]}), tmaxz = std::max({p0[2], p1[2], p2[2]});
        if (tminx > box.emax || tmaxx < box.emin || tminz > box.emax || tmaxz < box.emin) return;
        float e0[3], e1[3], n[3];
        rcVsub(e0, p1, p0);
        rcVsub(e1, p2, p0);
        rcVcross(n, e0, e1);
        const float len = std::sqrt(rcVdot(n, n));
        const int base = static_cast<int>(verts.size() / 3);
        verts.insert(verts.end(), p0, p0 + 3);
        verts.insert(verts.end(), p1, p1 + 3);
        verts.insert(verts.end(), p2, p2 + 3);
        tris.push_back(base);
        tris.push_back(base + 1);
        tris.push_back(base + 2);
        areas.push_back(len > 0.0f && std::abs(n[1]) / len > cosSlope ? walkable : RC_NULL_AREA);
    };
    auto addSource = [&](const MeshSource& m) {
        const Vec3 at = m.origin - box.origin;
        for (size_t t = 0; t + 2 < m.triangles.size(); t += 3) {
            float p[3][3];
            for (size_t k = 0; k < 3; ++k) {
                const float* v = &m.vertices[3 * static_cast<size_t>(m.triangles[t + k])];
                p[k][0] = v[0] + at.x;
                p[k][1] = v[1] + at.y;
                p[k][2] = v[2] + at.z;
            }
            addTri(p[0], p[1], p[2]);
        }
    };
    for (uint32_t i : sourcesOf(ix.meshes, key)) addSource(in.meshes[i]);
    for (uint32_t i : sourcesOf(ix.fields, key)) {
        const HeightFieldSource& hf = in.heightFields[i];
        const HeightFieldCollision& f = *hf.field;
        const Vec3 at = hf.origin - box.origin;
        int sx0, sx1, sz0, sz1;
        if (!sampleRange(hf, box, sx0, sx1, sz0, sz1)) continue;
        auto sample = [&](int x, int z, float* p) {
            const float h = f.heights[static_cast<size_t>(z) * f.samples + static_cast<size_t>(x)];
            p[0] = at.x + static_cast<float>(x) * f.cellSize;
            p[1] = at.y + h;
            p[2] = at.z + static_cast<float>(z) * f.cellSize;
            return h != kHeightFieldHole;
        };
        for (int z = sz0; z < sz1; ++z)
            for (int x = sx0; x < sx1; ++x) {
                float p00[3], p10[3], p01[3], p11[3];
                if (!sample(x, z, p00) | !sample(x + 1, z, p10) | !sample(x, z + 1, p01) | !sample(x + 1, z + 1, p11)) continue;
                addTri(p00, p01, p10);
                addTri(p10, p01, p11);
            }
    }
    if (tris.empty()) return false;
    std::vector<MeshSource> trunks;
    std::vector<StaticCapsule> placed = placedIn(in, box);
    const auto obstacles = std::stable_partition(placed.begin(), placed.end(), [](const StaticCapsule& c) { return c.walkable; });
    size_t ground = areas.size();
    for (auto it = placed.begin(); it != placed.end(); ++it) {
        const StaticCapsule& c = *it;
        if (it == obstacles) ground = areas.size();
        MeshSource& m = trunks.emplace_back();
        m.origin = c.foot;
        if (c.box.y > 0.0f) {
            appendBox(m, c.foot + rotate(c.rotation, Vec3{0.0f, c.box.y, 0.0f}), c.box, c.rotation);
        } else {
            const float half = std::max(0.5f * c.height, c.radius);
            appendCapsule(m, rotate(c.rotation, Vec3{0.0f, half, 0.0f}), c.radius, half - c.radius, c.rotation);
        }
        finishSource(m);
        addSource(m);
    }
    if (obstacles == placed.end()) ground = areas.size();
    std::fill(areas.begin() + static_cast<std::ptrdiff_t>(ground), areas.end(), static_cast<unsigned char>(RC_NULL_AREA));  // nobody walks on top of a tree
    // the tile's height range from what is in it
    float ymin = 1e30f, ymax = -1e30f;
    for (size_t i = 1; i < verts.size(); i += 3) {
        ymin = std::min(ymin, verts[i]);
        ymax = std::max(ymax, verts[i]);
    }
    for (uint32_t i : sourcesOf(ix.waters, key)) ymax = std::max(ymax, static_cast<float>(in.waters[i].height - box.origin.exactY()));
    for (uint32_t i : ix.oceans) ymax = std::max(ymax, static_cast<float>(in.waters[i].height - box.origin.exactY()));
    cfg.bmin[1] = ymin - 1.0f;
    cfg.bmax[1] = ymax + 1.0f + a.type->height;
    if ((cfg.bmax[1] - cfg.bmin[1]) / cfg.ch >= static_cast<float>(RC_SPAN_MAX_HEIGHT)) cfg.bmax[1] = cfg.bmin[1] + cfg.ch * (RC_SPAN_MAX_HEIGHT - 1);

    RcPtr<rcHeightfield, rcFreeHeightField> solid{rcAllocHeightfield()};
    if (!solid.p || !rcCreateHeightfield(&ctx, *solid.p, cfg.width, cfg.height, cfg.bmin, cfg.bmax, cfg.cs, cfg.ch)) {
        if (error) *error = "out of memory (heightfield)";
        return false;
    }
    if (!rcRasterizeTriangles(&ctx, verts.data(), static_cast<int>(verts.size() / 3), tris.data(), areas.data(), static_cast<int>(areas.size()), *solid.p,
                              cfg.walkableClimb)) {
        if (error) *error = "rasterization failed";
        return false;
    }
    for (uint32_t i : sourcesOf(ix.meshes, key))
        if (in.meshes[i].solid) fillSolid(in.meshes[i], box, ctx, *solid.p);
    for (const MeshSource& m : trunks) fillSolid(m, box, ctx, *solid.p);
    rcFilterLowHangingWalkableObstacles(&ctx, cfg.walkableClimb, *solid.p);
    rcFilterLedgeSpans(&ctx, cfg.walkableHeight, cfg.walkableClimb, *solid.p);
    rcFilterWalkableLowHeightSpans(&ctx, cfg.walkableHeight, *solid.p);
    applyWater(in, ix, key, a, box, ctx, *solid.p);

    RcPtr<rcCompactHeightfield, rcFreeCompactHeightfield> chf{rcAllocCompactHeightfield()};
    if (!chf.p || !rcBuildCompactHeightfield(&ctx, cfg.walkableHeight, cfg.walkableClimb, *solid.p, *chf.p)) {
        if (error) *error = "compact heightfield failed";
        return false;
    }
    if (!rcErodeWalkableArea(&ctx, cfg.walkableRadius, *chf.p)) {
        if (error) *error = "erosion failed";
        return false;
    }
    // NavModifier volumes, in entity order (a later one wins where they overlap)
    for (uint32_t i : sourcesOf(ix.volumes, key)) {
        const VolumeSource& v = in.volumes[i];
        if (!(v.agentTypes >> a.index & 1u)) continue;
        const uint8_t area = detourArea(v.area);
        const Vec3 at = v.center - box.origin;
        if (v.shape == static_cast<uint32_t>(NavShape::Cylinder)) {
            const float pos[3] = {at.x, at.y - v.halfSize.y, at.z};
            rcMarkCylinderArea(&ctx, pos, v.halfSize.x, 2.0f * v.halfSize.y, area, *chf.p);
        } else {
            const float c = std::cos(v.yaw), s = std::sin(v.yaw);
            float poly[12];
            const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
            for (int k = 0; k < 4; ++k) {
                const float lx = corners[k][0] * v.halfSize.x, lz = corners[k][1] * v.halfSize.z;
                // local -> world around Y (the inverse of insideWaterBox's rotation)
                poly[3 * k] = at.x + c * lx + s * lz;
                poly[3 * k + 1] = at.y;
                poly[3 * k + 2] = at.z - s * lx + c * lz;
            }
            rcMarkConvexPolyArea(&ctx, poly, 4, at.y - v.halfSize.y, at.y + v.halfSize.y, area, *chf.p);
        }
    }

    const double origin[3] = {box.origin.exactX(), box.origin.exactY(), box.origin.exactZ()};
    const auto toWorld = [&](const float* local, double* world) {
        for (int k = 0; k < 3; ++k) world[k] = origin[k] + static_cast<double>(local[k]);
    };

    // TileCache layers (rebuilding the tile around carving obstacles at run time) from the same heightfield
    {
        RcPtr<rcHeightfieldLayerSet, rcFreeHeightfieldLayerSet> lset{rcAllocHeightfieldLayerSet()};
        if (lset.p && rcBuildHeightfieldLayers(&ctx, *chf.p, cfg.borderSize, cfg.walkableHeight, *lset.p)) {
            CopyCompressor comp;
            for (int i = 0; i < lset.p->nlayers; ++i) {
                const rcHeightfieldLayer& layer = lset.p->layers[i];
                dtTileCacheLayerHeader header{};
                header.magic = DT_TILECACHE_MAGIC;
                header.version = DT_TILECACHE_VERSION;
                header.tx = tx;
                header.ty = tz;
                header.tlayer = i;
                toWorld(layer.bmin, header.bmin);
                toWorld(layer.bmax, header.bmax);
                header.width = static_cast<unsigned char>(layer.width);
                header.height = static_cast<unsigned char>(layer.height);
                header.minx = static_cast<unsigned char>(layer.minx);
                header.maxx = static_cast<unsigned char>(layer.maxx);
                header.miny = static_cast<unsigned char>(layer.miny);
                header.maxy = static_cast<unsigned char>(layer.maxy);
                header.hmin = static_cast<unsigned short>(layer.hmin);
                header.hmax = static_cast<unsigned short>(layer.hmax);
                unsigned char* data = nullptr;
                int size = 0;
                if (dtStatusFailed(dtBuildTileCacheLayer(&comp, &header, layer.heights, layer.areas, layer.cons, &data, &size))) continue;
                out.layers.emplace_back(data, data + size);
                dtFree(data);
            }
        }
    }

    if (!rcBuildDistanceField(&ctx, *chf.p) || !rcBuildRegions(&ctx, *chf.p, cfg.borderSize, cfg.minRegionArea, cfg.mergeRegionArea)) {
        if (error) *error = "regions failed";
        return false;
    }
    RcPtr<rcContourSet, rcFreeContourSet> cset{rcAllocContourSet()};
    if (!cset.p || !rcBuildContours(&ctx, *chf.p, cfg.maxSimplificationError, cfg.maxEdgeLen, *cset.p)) {
        if (error) *error = "contours failed";
        return false;
    }
    if (cset.p->nconts == 0) return false;
    RcPtr<rcPolyMesh, rcFreePolyMesh> pmesh{rcAllocPolyMesh()};
    if (!pmesh.p || !rcBuildPolyMesh(&ctx, *cset.p, cfg.maxVertsPerPoly, *pmesh.p)) {
        if (error) *error = "polygon mesh failed";
        return false;
    }
    if (pmesh.p->npolys == 0) return false;
    RcPtr<rcPolyMeshDetail, rcFreePolyMeshDetail> dmesh{rcAllocPolyMeshDetail()};
    if (!dmesh.p || !rcBuildPolyMeshDetail(&ctx, *pmesh.p, *chf.p, cfg.detailSampleDist, cfg.detailSampleMaxError, *dmesh.p)) {
        if (error) *error = "detail mesh failed";
        return false;
    }
    if (pmesh.p->nverts >= 0xffff) {
        if (error) *error = "too many vertices in one tile (smaller tiles or bigger voxels)";
        return false;
    }
    for (int i = 0; i < pmesh.p->npolys; ++i) pmesh.p->flags[i] = kPolyFlagWalk;

    // NavLinks starting in this tile (Detour keeps the ones whose start is inside)
    std::vector<double> conVerts, conRad;
    std::vector<unsigned short> conFlags;
    std::vector<unsigned char> conAreas, conDir;
    std::vector<unsigned int> conIds;
    for (uint32_t i : sourcesOf(ix.links, key)) {
        const LinkSource& l = in.links[i];
        if (!(l.agentTypes >> a.index & 1u)) continue;
        conVerts.insert(conVerts.end(), {l.start.exactX(), l.start.exactY(), l.start.exactZ(), l.end.exactX(), l.end.exactY(), l.end.exactZ()});
        conRad.push_back(std::max(0.5f * l.width, a.type->radius));
        conFlags.push_back(kPolyFlagWalk);
        conAreas.push_back(detourArea(l.area));
        conDir.push_back(l.bidirectional ? DT_OFFMESH_CON_BIDIR : 0);
        conIds.push_back(static_cast<unsigned int>(l.entity));
    }

    std::vector<double> detailVerts(static_cast<size_t>(dmesh.p->nverts) * 3);
    for (size_t i = 0; i < detailVerts.size(); i += 3) toWorld(&dmesh.p->verts[i], &detailVerts[i]);

    dtNavMeshCreateParams params{};
    params.verts = pmesh.p->verts;
    params.vertCount = pmesh.p->nverts;
    params.polys = pmesh.p->polys;
    params.polyAreas = pmesh.p->areas;
    params.polyFlags = pmesh.p->flags;
    params.polyCount = pmesh.p->npolys;
    params.nvp = pmesh.p->nvp;
    params.detailMeshes = dmesh.p->meshes;
    params.detailVerts = detailVerts.data();
    params.detailVertsCount = dmesh.p->nverts;
    params.detailTris = dmesh.p->tris;
    params.detailTriCount = dmesh.p->ntris;
    params.offMeshConVerts = conVerts.empty() ? nullptr : conVerts.data();
    params.offMeshConRad = conRad.empty() ? nullptr : conRad.data();
    params.offMeshConFlags = conFlags.empty() ? nullptr : conFlags.data();
    params.offMeshConAreas = conAreas.empty() ? nullptr : conAreas.data();
    params.offMeshConDir = conDir.empty() ? nullptr : conDir.data();
    params.offMeshConUserID = conIds.empty() ? nullptr : conIds.data();
    params.offMeshConCount = static_cast<int>(conRad.size());
    params.walkableHeight = a.type->height;
    params.walkableRadius = a.type->radius;
    params.walkableClimb = a.type->maxClimb;
    params.tileX = tx;
    params.tileY = tz;
    params.tileLayer = 0;
    toWorld(pmesh.p->bmin, params.bmin);
    toWorld(pmesh.p->bmax, params.bmax);
    params.cs = cfg.cs;
    params.ch = cfg.ch;
    params.buildBvTree = true;
    unsigned char* navData = nullptr;
    int navSize = 0;
    if (!dtCreateNavMeshData(&params, &navData, &navSize)) {
        if (error) *error = "dtCreateNavMeshData failed";
        return false;
    }
    out.mesh.assign(navData, navData + navSize);
    dtFree(navData);
    out.polygons = static_cast<uint32_t>(pmesh.p->npolys);
    return true;
}

struct TileJob {
    uint32_t agent = 0;
    int32_t x = 0, z = 0;
    uint64_t hash = 0;
    const TileData* keep = nullptr;
};

}  // namespace

float bakedTileSize(const NavigationSettings& settings) { return settings.agentTypes.empty() ? settings.bake.tileSize : agentConfig(settings, 0).tileSize; }

float tileBorder(const NavigationSettings& settings, uint32_t agentType) {
    const AgentConfig a = agentConfig(settings, agentType);
    return static_cast<float>(a.cfg.borderSize) * a.cfg.cs;
}

bool buildNavTile(const BakeInput& in, uint32_t agentType, int32_t x, int32_t z, TileData& out, std::string* error) {
    useRecastBlocks();
    out = TileData{};
    out.x = x;
    out.z = z;
    if (agentType >= in.settings.agentTypes.size() || in.bounds.empty()) return true;
    const AgentConfig a = agentConfig(in.settings, agentType);
    const TileIndex ix = buildIndex(in, a.tileSize, static_cast<float>(a.cfg.borderSize) * a.cfg.cs);
    if (!tileHasGeometry(ix, x, z)) return true;
    std::string message;
    const bool built = buildTile(in, ix, a, x, z, out, &message);
    if (!built) out.mesh.clear();
    if (error) *error = message;
    return built || message.empty();
}

std::vector<TileHash> tileHashes(const BakeInput& in, uint32_t agentType) {
    std::vector<TileHash> out;
    if (agentType >= in.settings.agentTypes.size() || in.bounds.empty()) return out;
    const AgentConfig a = agentConfig(in.settings, agentType);
    const float margin = static_cast<float>(a.cfg.borderSize) * a.cfg.cs;
    const TileIndex ix = buildIndex(in, a.tileSize, margin);
    const auto tx0 = static_cast<int32_t>(std::floor(in.bounds.min[0] / a.tileSize)), tx1 = static_cast<int32_t>(std::floor(in.bounds.max[0] / a.tileSize));
    const auto tz0 = static_cast<int32_t>(std::floor(in.bounds.min[2] / a.tileSize)), tz1 = static_cast<int32_t>(std::floor(in.bounds.max[2] / a.tileSize));
    for (int32_t z = tz0; z <= tz1; ++z)
        for (int32_t x = tx0; x <= tx1; ++x) {
            if (!tileHasGeometry(ix, x, z)) continue;
            out.push_back({x, z, tileInputHash(in, ix, a, x, z, tileBox(a, x, z, in.bounds))});
        }
    return out;
}

bool bakeNavMesh(const BakeInput& in, const NavMeshBake* previous, NavMeshBake& out, BakeProgress* progress, const BakeOptions& options,
                 std::vector<std::string>* warnings) {
    useRecastBlocks();
    out = NavMeshBake{};
    out.cellSize = in.settings.bake.cellSize;
    out.cellHeight = in.settings.bake.cellHeight;
    out.mapCellSize = in.mapCellSize;
    if (in.settings.agentTypes.empty()) return true;
    out.tileSize = agentConfig(in.settings, 0).tileSize;

    std::vector<AgentConfig> configs;
    std::vector<TileIndex> indexes;
    std::vector<TileJob> jobs;
    for (uint32_t ai = 0; ai < in.settings.agentTypes.size(); ++ai) {
        configs.push_back(agentConfig(in.settings, ai));
        AgentMesh mesh;
        mesh.type = in.settings.agentTypes[ai];
        mesh.settingsHash = configs.back().settingsHash;
        out.agents.push_back(std::move(mesh));
    }
    for (uint32_t ai = 0; ai < configs.size(); ++ai) {
        const AgentConfig& a = configs[ai];
        indexes.push_back(buildIndex(in, a.tileSize, static_cast<float>(a.cfg.borderSize) * a.cfg.cs));
    }
    if (!in.bounds.empty())
        for (uint32_t ai = 0; ai < configs.size(); ++ai) {
            const AgentConfig& a = configs[ai];
            const AgentMesh* before = previous ? previous->find(a.type->name) : nullptr;
            const auto tx0 = static_cast<int32_t>(std::floor(in.bounds.min[0] / a.tileSize)), tx1 = static_cast<int32_t>(std::floor(in.bounds.max[0] / a.tileSize));
            const auto tz0 = static_cast<int32_t>(std::floor(in.bounds.min[2] / a.tileSize)), tz1 = static_cast<int32_t>(std::floor(in.bounds.max[2] / a.tileSize));
            for (int32_t z = tz0; z <= tz1; ++z)
                for (int32_t x = tx0; x <= tx1; ++x) {
                    if (!tileHasGeometry(indexes[ai], x, z)) continue;
                    jobs.push_back({ai, x, z, 0, before && before->settingsHash == a.settingsHash ? before->find(x, z) : nullptr});
                }
        }
    if (progress) {
        progress->tilesTotal = static_cast<uint32_t>(jobs.size());
        progress->tilesDone = 0;
        progress->tilesBuilt = 0;
        progress->tilesKept = 0;
    }

    std::vector<TileData> results(jobs.size());
    std::vector<uint8_t> present(jobs.size(), 0);
    std::vector<std::string> errors;
    std::mutex errorsMutex;
    std::atomic<size_t> next{0};
    auto worker = [&] {
        for (size_t i = next.fetch_add(1); i < jobs.size(); i = next.fetch_add(1)) {
            if (progress && progress->cancel) return;
            TileJob& job = jobs[i];
            job.hash = tileInputHash(in, indexes[job.agent], configs[job.agent], job.x, job.z, tileBox(configs[job.agent], job.x, job.z, in.bounds));
            if (job.keep && job.keep->hash != job.hash) job.keep = nullptr;
            if (job.keep) {
                results[i] = *job.keep;
                present[i] = 1;
                if (progress) ++progress->tilesKept;
            } else {
                TileData tile;
                tile.x = job.x;
                tile.z = job.z;
                tile.hash = job.hash;
                std::string error;
                if (buildTile(in, indexes[job.agent], configs[job.agent], job.x, job.z, tile, &error)) {
                    results[i] = std::move(tile);
                    present[i] = 1;
                } else if (!error.empty()) {
                    std::lock_guard lock(errorsMutex);
                    errors.push_back(configs[job.agent].type->name + " tile " + std::to_string(job.x) + "," + std::to_string(job.z) + ": " + error);
                } else {
                    // nothing walkable: remembered by its hash (an empty tile is not built again)
                    results[i] = std::move(tile);
                    present[i] = 1;
                }
                if (progress) ++progress->tilesBuilt;
            }
            if (progress) ++progress->tilesDone;
        }
    };
    unsigned threads = options.threads ? options.threads : std::max(1u, std::thread::hardware_concurrency());
    threads = static_cast<unsigned>(std::min<size_t>(threads, std::max<size_t>(1, jobs.size())));
    // On the process's job system (me/core/JobSystem.h): `threads` - 1 jobs besides this thread. Its threads
    // live on, so each gives back what Recast allocated on it when its part is done.
    JobSystem& jobSystem = JobSystem::instance();
    std::vector<JobSystem::Handle> helpers;
    for (unsigned t = 1; t < threads; ++t)
        helpers.push_back(jobSystem.run([&worker] {
            worker();
            RecastBlocks::local().trim();
        }, JobSystem::Priority::High));
    worker();
    for (const JobSystem::Handle& helper : helpers) jobSystem.wait(helper);
    RecastBlocks::local().trim();
    if (progress && progress->cancel) return false;
    for (size_t i = 0; i < jobs.size(); ++i)
        if (present[i]) out.agents[jobs[i].agent].tiles.push_back(std::move(results[i]));
    for (AgentMesh& m : out.agents)
        std::sort(m.tiles.begin(), m.tiles.end(), [](const TileData& a, const TileData& b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    // the hierarchical graph of every agent type (long paths): from the whole mesh, so it is made again every bake
    for (AgentMesh& m : out.agents) {
        if (progress && progress->cancel) return false;
        if (NavMeshPtr mesh = createNavMesh(m, out.tileSize, 0)) m.graph = std::make_shared<NavHierarchy>(buildHierarchy(*mesh, in.settings));
    }
    if (warnings) warnings->insert(warnings->end(), errors.begin(), errors.end());
    return true;
}

}  // namespace me::nav

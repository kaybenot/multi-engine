#include "GroundSeams.h"

#include <Jolt/Geometry/ClosestPoint.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/PhysicsMaterial.h>
#include <Jolt/Physics/Collision/Shape/ConvexShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/ScaleHelpers.h>
#include <Jolt/Physics/Collision/TransformedShape.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "ContactRules.h"

namespace me::physics {

namespace {

// What of a triangle is on the border: bits 0..2 its edges (0-1, 1-2, 2-0), bits 3..5 its corners. An edge on the border has
// both of its corners there, which leaves 18 cases: they fit in the 5 bits of a material index.
using Border = uint8_t;
constexpr Border edgeBit(uint32_t edge) { return static_cast<Border>(1u << edge); }
constexpr Border cornerBit(uint32_t corner) { return static_cast<Border>(8u << corner); }

struct BorderCodes {
    std::array<Border, 32> borders{};
    std::array<uint8_t, 64> codes{};
    uint32_t count = 0;
};
constexpr BorderCodes makeCodes() {
    BorderCodes out;
    for (uint32_t b = 0; b < 64; ++b) {
        bool possible = true;
        for (uint32_t e = 0; e < 3; ++e)
            if (b & edgeBit(e)) possible = possible && (b & cornerBit(e)) && (b & cornerBit((e + 1) % 3));
        if (!possible) continue;
        out.borders[out.count] = static_cast<Border>(b);
        out.codes[b] = static_cast<uint8_t>(out.count++);
    }
    return out;
}
constexpr BorderCodes kCodes = makeCodes();
static_assert(kCodes.count == 18 && kCodes.borders[0] == 0);

Border swapped(Border b) {  // corners 1 and 2 changed places
    Border out = static_cast<Border>(b & (edgeBit(1) | cornerBit(0)));
    if (b & edgeBit(0)) out |= edgeBit(2);
    if (b & edgeBit(2)) out |= edgeBit(0);
    if (b & cornerBit(1)) out |= cornerBit(2);
    if (b & cornerBit(2)) out |= cornerBit(1);
    return out;
}

// Of a triangle of a terrain: its corners in Jolt's order.
Border terrainBorder(const JPH::HeightFieldShape& shape, const JPH::SubShapeID& id) {
    const auto last = static_cast<uint32_t>(shape.GetUserData() & 0xFFFFFFFFu) - 1;
    uint32_t x = 0, z = 0, upper = 0;
    shape.GetSubShapeCoordinates(id, x, z, upper);
    const uint32_t xs[3] = {x, upper ? x + 1 : x, x + 1}, zs[3] = {z, z + 1, upper ? z : z + 1};
    Border out = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t j = (i + 1) % 3;
        if (xs[i] == 0 || xs[i] == last || zs[i] == 0 || zs[i] == last) out |= cornerBit(i);
        if ((xs[i] == xs[j] && (xs[i] == 0 || xs[i] == last)) || (zs[i] == zs[j] && (zs[i] == 0 || zs[i] == last))) out |= edgeBit(i);
    }
    return out;
}

// Of the triangle of a body that a hit is on; 0: not on the border, or no piece of ground.
Border borderOf(const JPH::Body& ground, const JPH::SubShapeID& id, const std::unordered_set<EntityId>& meshes) {
    JPH::SubShapeID rest;
    const JPH::Shape* leaf = ground.GetShape()->GetLeafShape(id, rest);
    if (!leaf) return 0;
    Border border = 0;
    if (leaf->GetSubType() == JPH::EShapeSubType::Mesh) {
        if (meshes.empty() || !meshes.count(partOf(ground, id))) return 0;
        border = kCodes.borders[static_cast<const JPH::MeshShape*>(leaf)->GetMaterialIndex(rest)];
    } else if (leaf->GetSubType() == JPH::EShapeSubType::HeightField && (leaf->GetUserData() & kTerrainShape)) {
        border = terrainBorder(*static_cast<const JPH::HeightFieldShape*>(leaf), rest);
    }
    if (!border) return 0;
    const JPH::TransformedShape scaled = ground.GetShape()->GetSubShapeTransformedShape(id, JPH::Vec3::sZero(), JPH::Quat::sIdentity(), JPH::Vec3::sOne(), rest);
    return JPH::ScaleHelpers::IsInsideOut(scaled.GetShapeScale()) ? swapped(border) : border;
}

// Whether a point of a triangle (its corners given from there) is on a part of its border.
bool onBorder(JPH::Vec3Arg v0, JPH::Vec3Arg v1, JPH::Vec3Arg v2, Border border) {
    constexpr float kNear = 1.0e-4f;
    float u = 0.0f, v = 0.0f, w = 0.0f;
    if (!JPH::ClosestPoint::GetBaryCentricCoordinates(v0, v1, v2, u, v, w)) return false;
    if (u > 1.0f - kNear) return (border & cornerBit(0)) != 0;
    if (v > 1.0f - kNear) return (border & cornerBit(1)) != 0;
    if (w > 1.0f - kNear) return (border & cornerBit(2)) != 0;
    if (w < kNear) return (border & edgeBit(0)) != 0;
    if (u < kNear) return (border & edgeBit(1)) != 0;
    if (v < kNear) return (border & edgeBit(2)) != 0;
    return false;
}

// The point of a face (a line, a convex polygon) nearest to another point.
JPH::Vec3 nearestOnFace(const JPH::Shape::SupportingFace& face, JPH::Vec3Arg point) {
    JPH::Vec3 best = face[0];
    float bestSq = FLT_MAX;
    const auto take = [&](JPH::Vec3Arg p) {
        const float sq = (p - point).LengthSq();
        if (sq < bestSq) bestSq = sq, best = p;
    };
    if (face.size() == 2) {
        const JPH::Vec3 along = face[1] - face[0];
        const float sq = along.LengthSq();
        take(face[0] + along * (sq > 0.0f ? std::clamp((point - face[0]).Dot(along) / sq, 0.0f, 1.0f) : 0.0f));
    }
    for (JPH::uint i = 2; i < face.size(); ++i) {
        JPH::uint32 feature = 0;
        take(point + JPH::ClosestPoint::GetClosestPointOnTriangle(face[0] - point, face[i - 1] - point, face[i] - point, feature));
    }
    return best;
}

// Between the collision of two bodies and the solver: a hit on the border of a piece of ground becomes one with its surface.
class SeamCollector final : public JPH::CollideShapeCollector {
public:
    SeamCollector(JPH::CollideShapeCollector& next, const JPH::Body& mover, const JPH::Body& ground, JPH::Mat44Arg moverTransform, JPH::Vec3Arg movement,
                  const std::unordered_set<EntityId>& meshes)
        : JPH::CollideShapeCollector(next), next_(next), mover_(mover), ground_(ground), transform_(moverTransform), movement_(movement), meshes_(meshes) {}

    void Reset() override {
        JPH::CollideShapeCollector::Reset();
        next_.Reset();
    }
    void OnBody(const JPH::Body& body) override { next_.OnBody(body); }
    void OnBodyEnd() override { next_.OnBodyEnd(); }
    void AddHit(const JPH::CollideShapeResult& hit) override {
        JPH::Vec3 axis;
        if (surfaceOf(hit, axis)) {
            JPH::CollideShapeResult on = hit;
            turn(on, axis);
            next_.AddHit(on);
        } else {
            next_.AddHit(hit);
        }
        UpdateEarlyOutFraction(next_.GetEarlyOutFraction());
    }

private:
    // For a hit on the border: the direction into the surface of its triangle.
    bool surfaceOf(const JPH::CollideShapeResult& hit, JPH::Vec3& into) const {
        const auto& face = hit.mShape2Face;
        if (face.size() != 3) return false;
        const JPH::Vec3 normal = (face[1] - face[0]).Cross(face[2] - face[0]).NormalizedOr(JPH::Vec3::sZero());
        const JPH::Vec3 axis = hit.mPenetrationAxis.NormalizedOr(JPH::Vec3::sZero());
        if (normal == JPH::Vec3::sZero() || axis == JPH::Vec3::sZero()) return false;
        const float along = -axis.Dot(normal);
        if (along > 0.999999f || along < -0.1f) return false;  // the surface itself, or from below
        const Border border = borderOf(ground_, hit.mSubShapeID2, meshes_);
        if (!border) return false;
        const JPH::Vec3 p = hit.mContactPointOn2;
        if (!onBorder(face[0] - p, face[1] - p, face[2] - p, border)) return false;
        // What only grazes the edge of something steep goes on past it, as at the edges inside a mesh (Jolt's ActiveEdges::FixNormal)
        if (along < 0.7071f && movement_.Dot(axis) < -movement_.Dot(normal)) return false;
        into = -normal;
        return true;
    }

    // The contact moves to where the body is nearest to the surface: a wheel then rolls on it. Left at the edge, ahead of the
    // wheel, it would hold the rim there, which goes down fast, and throw the wheel up.
    void turn(JPH::CollideShapeResult& hit, JPH::Vec3Arg into) const {
        const JPH::Shape& shape = *mover_.GetShape();
        hit.mPenetrationAxis = into;
        hit.mShape1Face.clear();
        shape.GetSupportingFace(hit.mSubShapeID1, transform_.Multiply3x3Transposed(-into), JPH::Vec3::sOne(), transform_, hit.mShape1Face);
        if (hit.mShape1Face.size() >= 2) {
            hit.mContactPointOn1 = nearestOnFace(hit.mShape1Face, hit.mContactPointOn1);
            // Of a line (a wheel's) Jolt takes the part beside the triangle, also when it lies in front of it: only the point then.
            if (hit.mShape1Face.size() == 2) hit.mShape1Face.clear();
        } else {
            JPH::SubShapeID rest;
            const JPH::Quat rotation = transform_.GetQuaternion();
            const JPH::TransformedShape leaf = shape.GetSubShapeTransformedShape(hit.mSubShapeID1, transform_.GetTranslation(), rotation, JPH::Vec3::sOne(), rest);
            if (leaf.mShape && leaf.mShape->GetType() == JPH::EShapeType::Convex) {
                JPH::ConvexShape::SupportBuffer buffer;
                const JPH::ConvexShape::Support* support = static_cast<const JPH::ConvexShape*>(leaf.mShape.GetPtr())
                                                               ->GetSupportFunction(JPH::ConvexShape::ESupportMode::IncludeConvexRadius, buffer, leaf.GetShapeScale());
                hit.mContactPointOn1 = JPH::Vec3(leaf.mShapePositionCOM) + leaf.mShapeRotation * support->GetSupport(leaf.mShapeRotation.Conjugated() * into);
            }
        }
        hit.mContactPointOn2 = hit.mContactPointOn1 - into * hit.mPenetrationDepth;
    }

    JPH::CollideShapeCollector& next_;
    const JPH::Body& mover_;
    const JPH::Body& ground_;
    JPH::Mat44 transform_;
    JPH::Vec3 movement_;
    const std::unordered_set<EntityId>& meshes_;
};

struct SameBits {
    bool operator()(const Vec3& a, const Vec3& b) const { return a.x == b.x && a.y == b.y && a.z == b.z; }
};
struct HashPlace {
    size_t operator()(const Vec3& v) const {
        uint64_t h = 0x9E3779B97F4A7C15ull;
        for (const float f : {v.x + 0.0f, v.y + 0.0f, v.z + 0.0f}) {  // (-0 is 0)
            uint32_t bits = 0;
            std::memcpy(&bits, &f, sizeof(bits));
            h = (h ^ bits) * 0xFF51AFD7ED558CCDull;
            h ^= h >> 32;
        }
        return static_cast<size_t>(h);
    }
};

}  // namespace

JPH::MeshShapeSettings meshSettings(const CollisionMesh& mesh) {
    // one vertex for each place
    JPH::VertexList vertices;
    vertices.reserve(mesh.vertices.size());
    std::vector<uint32_t> at(mesh.vertices.size());
    {
        std::unordered_map<Vec3, uint32_t, HashPlace, SameBits> places;
        places.reserve(mesh.vertices.size());
        for (size_t i = 0; i < mesh.vertices.size(); ++i) {
            const Vec3& v = mesh.vertices[i];
            const auto [it, added] = places.try_emplace(v, static_cast<uint32_t>(vertices.size()));
            if (added) vertices.push_back(JPH::Float3(v.x, v.y, v.z));
            at[i] = it->second;
        }
    }
    JPH::IndexedTriangleList triangles;
    triangles.reserve(mesh.indices.size() / 3);
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t a = at[mesh.indices[i]], b = at[mesh.indices[i + 1]], c = at[mesh.indices[i + 2]];
        if (a == b || b == c || a == c) continue;
        triangles.push_back(JPH::IndexedTriangle(a, b, c));
    }

    // An edge is on the border when every triangle that has it lies on the same side of it, with the same third corner: one
    // triangle, or the two faces of a mesh made visible from both sides.
    const auto key = [](uint32_t a, uint32_t b) { return static_cast<uint64_t>(std::min(a, b)) << 32 | std::max(a, b); };
    constexpr uint32_t kInner = UINT32_MAX;
    std::unordered_map<uint64_t, uint32_t> edges;  // their third corner, kInner: another triangle goes on there
    edges.reserve(triangles.size() * 2);
    for (const JPH::IndexedTriangle& t : triangles)
        for (uint32_t e = 0; e < 3; ++e) {
            const uint32_t third = t.mIdx[(e + 2) % 3];
            const auto [it, added] = edges.try_emplace(key(t.mIdx[e], t.mIdx[(e + 1) % 3]), third);
            if (!added && it->second != third) it->second = kInner;
        }
    std::vector<bool> corner(vertices.size());
    for (const auto& [edge, third] : edges)
        if (third != kInner) corner[edge >> 32] = corner[edge & 0xFFFFFFFFu] = true;
    for (JPH::IndexedTriangle& t : triangles) {
        Border border = 0;
        for (uint32_t e = 0; e < 3; ++e) {
            if (corner[t.mIdx[e]]) border |= cornerBit(e);
            if (edges.find(key(t.mIdx[e], t.mIdx[(e + 1) % 3]))->second != kInner) border |= edgeBit(e);
        }
        t.mMaterialIndex = kCodes.codes[border];
    }
    return JPH::MeshShapeSettings(std::move(vertices), std::move(triangles), JPH::PhysicsMaterialList(kCodes.count, JPH::PhysicsMaterial::sDefault));
}

bool GroundSeams::walksOver(const JPH::CharacterVirtual& character, const JPH::CharacterContact& contact) const {
    if (contact.mCharacterB != nullptr) return false;
    const JPH::Vec3 up = character.GetUp(), normal = contact.mContactNormal;
    const float upwards = normal.Dot(up);
    if (upwards > 0.999999f || upwards <= 0.0f) return false;
    // only what is ahead (the ground it stands on carries it: at a ridge that is the edge below it), and no step
    if ((character.GetLinearVelocity() - contact.mLinearVelocity).Dot(normal - up * upwards) >= -1.0e-3f) return false;
    if (JPH::Vec3(contact.mPosition - character.GetPosition()).Dot(up) > 0.02f) return false;
    const JPH::Body* ground = system_.GetBodyLockInterfaceNoLock().TryGetBody(contact.mBodyB);
    if (!ground || ground->IsDynamic() || ground->IsSoftBody()) return false;
    const JPH::EShapeType type = ground->GetShape()->GetType();
    if (type == JPH::EShapeType::Convex || (meshes_.empty() && type != JPH::EShapeType::HeightField)) return false;
    const Border border = borderOf(*ground, contact.mSubShapeIDB, meshes_);
    if (!border) return false;
    JPH::Shape::SupportingFace face;
    ground->GetTransformedShape().GetSupportingFace(contact.mSubShapeIDB, up, contact.mPosition, face);
    return face.size() == 3 && onBorder(face[0], face[1], face[2], border);
}

GroundSeams::GroundSeams(JPH::PhysicsSystem& system) : system_(system) {
    system.SetSimCollideBodyVsBody([this](const JPH::Body& a, const JPH::Body& b, JPH::Mat44Arg transformA, JPH::Mat44Arg transformB, JPH::CollideShapeSettings& settings,
                                          JPH::CollideShapeCollector& collector, const JPH::ShapeFilter& filter) {
        // (Jolt puts what moves first: the ground is always `b`)
        const JPH::EShapeType ground = b.GetShape()->GetType();
        if (b.IsDynamic() || ground == JPH::EShapeType::Convex || (meshes_.empty() && ground != JPH::EShapeType::HeightField)) {
            JPH::PhysicsSystem::sDefaultSimCollideBodyVsBody(a, b, transformA, transformB, settings, collector, filter);
            return;
        }
        SeamCollector seams(collector, a, b, transformA, settings.mActiveEdgeMovementDirection, meshes_);
        JPH::PhysicsSystem::sDefaultSimCollideBodyVsBody(a, b, transformA, transformB, settings, seams, filter);
    });
}

}  // namespace me::physics

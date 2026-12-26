#include "me/splines/AlongSpline.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace me {
namespace {

constexpr float kMostObjects = 1.0e6f;  // (a spacing of almost nothing would take all of the memory)
constexpr float kPartMeters = 32.0f;    // of a bent mesh, about: left out of a view as one
constexpr size_t kPartVertices = 60000;

float finite(float v, float otherwise) { return std::isfinite(v) ? v : otherwise; }

// Random numbers of one object (splitmix64), -1..1.
class Random {
public:
    Random(uint32_t seed, uint32_t index) : state_(uint64_t{seed} << 32 | index) {}
    float unit() {
        state_ += 0x9E3779B97F4A7C15ull;
        uint64_t v = state_;
        v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9ull;
        v = (v ^ (v >> 27)) * 0x94D049BB133111EBull;
        return static_cast<float>((v ^ (v >> 31)) >> 40) * (1.0f / 16777216.0f);
    }
    float either() { return unit() * 2.0f - 1.0f; }

private:
    uint64_t state_;
};

struct Frame {
    Vec3 position, right, up, back;
};
Frame frameAt(const SplineCurve& curve, float distance) {
    const SplinePlace p = curve.at(distance);
    return {p.position, normalize(cross(p.tangent, p.up)), p.up, p.tangent * -1.0f};
}
Vec3 placed(const Frame& f, Vec3 v) { return f.position + f.right * v.x + f.up * v.y + f.back * v.z; }

Quat turned(const SplinePlace& place, SplineAlign align, const Quat& keep) {
    if (align == SplineAlign::Along) return place.rotation();
    if (align == SplineAlign::Keep) return keep;
    const float flat = place.tangent.x * place.tangent.x + place.tangent.z * place.tangent.z;
    return flat > 1e-8f ? quatFromYawPitchRoll(std::atan2(-place.tangent.x, -place.tangent.z)) : place.rotation();
}

// The part of the curve that is used.
bool rangeOf(const SplineCurve& curve, float start, float end, float& from, float& length) {
    from = std::max(finite(start, 0.0f), 0.0f);
    length = curve.length() - from - std::max(finite(end, 0.0f), 0.0f);
    return length > 1e-4f;
}

StaticCapsule boxAt(Vec3 center, const Quat& rotation, Vec3 size) {
    StaticCapsule c;
    c.box = Vec3{std::abs(size.x), std::abs(size.y), std::abs(size.z)} * 0.5f;
    c.rotation = rotation;
    c.foot = center - rotate(rotation, {0.0f, c.box.y, 0.0f});
    return c;
}

}  // namespace

// ================================================================================ objects

std::vector<SplineObject> objectsAlong(const SplineCurve& curve, const SplineObjects& s) {
    std::vector<SplineObject> out;
    float from = 0.0f, length = 0.0f;
    if (!rangeOf(curve, s.start, s.end, from, length)) return out;
    const float spacing = std::max(finite(s.spacing, 0.0f), length / kMostObjects);
    if (!(s.spacing > 0.0f)) return out;
    // round a closed curve the last one would stand where the first one does
    const bool round = curve.closed() && from <= 0.0f && length >= curve.length() - 1e-3f;
    const bool keep = (s.flags & kSplineKeepSpacing) != 0;
    const float steps = keep ? std::floor(length / spacing + 1e-3f) : std::max(std::round(length / spacing), 1.0f);
    const float step = keep ? spacing : length / steps;
    size_t count = static_cast<size_t>(steps) + 1;
    if (round && (!keep || steps * spacing > length - 0.5f * spacing)) --count;
    const Quat model = quatFromYawPitchRoll(finite(s.rotation.y, 0.0f), finite(s.rotation.x, 0.0f), finite(s.rotation.z, 0.0f));
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        Random random(s.seed, static_cast<uint32_t>(i));
        const float along = random.either() * s.randomAlong, aside = random.either() * s.randomAside, yaw = random.either() * s.randomYaw, size = random.unit();
        float distance = from + static_cast<float>(i) * step + along;
        if (!curve.closed()) distance = std::clamp(distance, 0.0f, curve.length());
        const SplinePlace place = curve.at(distance);
        SplineObject o;
        o.position = placed(frameAt(curve, distance), {s.offset.x + aside, s.offset.y, s.offset.z});
        o.rotation = turned(place, static_cast<SplineAlign>(s.align), Quat{}) * quatFromYawPitchRoll(yaw) * model;
        o.scale = s.scaleMin + (s.scaleMax - s.scaleMin) * size;
        out.push_back(o);
    }
    return out;
}

// ================================================================================ a bent mesh

float lengthAlong(const MeshData& model, uint32_t axis) { return axis == 1 ? model.boundsMax.x - model.boundsMin.x : model.boundsMax.z - model.boundsMin.z; }

SplinePieces piecesAlong(const SplineCurve& curve, const SplineMesh& s, float modelLength) {
    SplinePieces p;
    float length = 0.0f;
    const float piece = s.length > 0.0f ? s.length : modelLength;
    if (!(piece > 1e-4f) || !rangeOf(curve, s.start, s.end, p.start, length)) return p;
    const bool keep = (s.flags & kSplineKeepSpacing) != 0;
    const float count = std::min(keep ? std::floor(length / piece + 1e-3f) : std::max(std::round(length / piece), 1.0f), kMostObjects);
    p.count = static_cast<uint32_t>(count);
    p.length = keep ? piece : length / count;
    return p;
}

std::vector<BentMesh> bendAlong(const SplineCurve& curve, const SplineMesh& s, const MeshData& model) {
    std::vector<BentMesh> out;
    const SplinePieces pieces = piecesAlong(curve, s, lengthAlong(model, s.axis));
    const float scale = std::abs(finite(s.scale, 0.0f));
    if (pieces.count == 0 || model.vertices.empty() || model.indices.empty() || !(scale > 1e-6f)) return out;

    // the model lying along the curve: right, up and how far along it (0 = its start, 1 = its end)
    const bool x = s.axis == 1;
    const float from = x ? model.boundsMin.x : -model.boundsMax.z, whole = lengthAlong(model, s.axis);
    struct Lying {
        float right, up, along;
        Vec3 normal;   // right, up, back
        Vec3 tangent;  // the same
        bool hasTangent = false, mirrored = false;
    };
    // the full mesh's vertices, then those only its simplified copies use
    const size_t own = model.vertices.size();
    const auto vertexOf = [&](size_t i) -> const MeshVertex& { return i < own ? model.vertices[i] : model.lodVertices[i - own]; };
    std::vector<Lying> lying(own + model.lodVertices.size());
    for (size_t i = 0; i < lying.size(); ++i) {
        const MeshVertex& v = vertexOf(i);
        const float *p = v.position, *n = v.normal;
        // (X: turned about Y so that its +X is the way the curve goes, -Z)
        lying[i] = x ? Lying{p[2], p[1], (p[0] - from) / whole, {n[2], n[1], -n[0]}, {}} : Lying{p[0], p[1], (-p[2] - from) / whole, {n[0], n[1], n[2]}, {}};
        Vec3 t;
        lying[i].hasTangent = unpackTangent(v.tangent, t, lying[i].mirrored);
        lying[i].tangent = x ? Vec3{t.z, t.y, -t.x} : t;
    }
    const float stretch = pieces.length / whole;  // a slanted surface of a longer piece is flatter
    const std::vector<SubMesh> single{{0, static_cast<uint32_t>(model.indices.size()), 0}};
    const std::vector<SubMesh>& parts = model.submeshes.empty() ? single : model.submeshes;

    const size_t perPart = std::max<size_t>(std::min(static_cast<size_t>(std::ceil(kPartMeters / pieces.length)), kPartVertices / std::max<size_t>(own, 1)), 1);
    for (uint32_t first = 0; first < pieces.count; first += static_cast<uint32_t>(perPart)) {
        const uint32_t count = std::min(static_cast<uint32_t>(perPart), pieces.count - first);
        BentMesh bent;
        bent.origin = curve.at(pieces.start + static_cast<float>(first) * pieces.length).position;
        MeshData& m = bent.mesh;
        m.vertices.reserve(own * count);
        m.lodVertices.reserve((lying.size() - own) * count);
        for (uint32_t k = 0; k < count; ++k)
            for (size_t i = 0; i < lying.size(); ++i) {
                const Lying& l = lying[i];
                const Frame f = frameAt(curve, pieces.start + (static_cast<float>(first + k) + l.along) * pieces.length);
                const Vec3 at = f.position + f.right * (l.right * scale + s.offset.x) + f.up * (l.up * scale + s.offset.y) - bent.origin;
                const Vec3 n = normalize(f.right * (l.normal.x / scale) + f.up * (l.normal.y / scale) + f.back * (l.normal.z / stretch));
                MeshVertex v = vertexOf(i);
                v.position[0] = at.x, v.position[1] = at.y, v.position[2] = at.z;
                v.normal[0] = n.x, v.normal[1] = n.y, v.normal[2] = n.z;
                if (l.hasTangent) {
                    const Vec3 t = f.right * (l.tangent.x * scale) + f.up * (l.tangent.y * scale) + f.back * (l.tangent.z * stretch);
                    v.tangent = packTangent(normalize(t), l.mirrored);
                }
                (i < own ? m.vertices : m.lodVertices).push_back(v);
            }
        // all pieces of one material behind each other
        const auto repeat = [&](const std::vector<uint32_t>& indices, const std::vector<SubMesh>& ranges, std::vector<uint32_t>& to, std::vector<SubMesh>& toRanges) {
            to.reserve(indices.size() * count);
            for (const SubMesh& r : ranges) {
                const auto start = static_cast<uint32_t>(to.size());
                for (uint32_t k = 0; k < count; ++k)
                    for (uint32_t i = 0; i < r.indexCount; ++i) {
                        const uint32_t v = indices[r.firstIndex + i];
                        to.push_back(static_cast<uint32_t>(v < own ? v + k * own : own * count + (v - own) + k * (lying.size() - own)));
                    }
                toRanges.push_back({start, static_cast<uint32_t>(to.size()) - start, r.material});
            }
        };
        repeat(model.indices, parts, m.indices, m.submeshes);
        for (const MeshLod& lod : model.lods) {
            const std::vector<SubMesh> all{{0, static_cast<uint32_t>(lod.indices.size()), 0}};
            MeshLod& copy = m.lods.emplace_back();
            copy.error = lod.error * std::max(scale, stretch);
            repeat(lod.indices, lod.parts.empty() ? all : lod.parts, copy.indices, copy.parts);
        }
        if (model.submeshes.empty()) m.submeshes.clear();  // (one part, no material of its own)
        computeBounds(m);
        out.push_back(std::move(bent));
    }
    return out;
}

// ================================================================================ collision

std::vector<StaticCapsule> collidersAlong(const SplineCurve& curve, const SplineObjects& s) {
    std::vector<StaticCapsule> out;
    const auto kind = static_cast<SplineCollision>(s.collision);
    if (kind != SplineCollision::Box && kind != SplineCollision::Capsule) return out;
    for (const SplineObject& o : objectsAlong(curve, s)) {
        const float scale = std::abs(o.scale);
        const Vec3 center = o.position + rotate(o.rotation, s.collisionCenter * o.scale);
        if (kind == SplineCollision::Box) {
            out.push_back(boxAt(center, o.rotation, s.collisionSize * scale));
            continue;
        }
        StaticCapsule c;
        c.radius = 0.5f * std::abs(s.collisionSize.x) * scale;
        c.height = std::max(std::abs(s.collisionSize.y) * scale, 2.0f * c.radius);
        c.rotation = o.rotation;
        c.foot = center - rotate(o.rotation, {0.0f, 0.5f * c.height, 0.0f});
        out.push_back(c);
    }
    return out;
}

std::vector<StaticCapsule> collidersAlong(const SplineCurve& curve, const SplineMesh& s) {
    std::vector<StaticCapsule> out;
    float from = 0.0f, length = 0.0f;
    if (static_cast<SplineCollision>(s.collision) != SplineCollision::Box || !rangeOf(curve, s.start, s.end, from, length)) return out;
    if ((s.flags & kSplineKeepSpacing) && s.length > 0.0f) length = std::floor(length / s.length + 1e-3f) * s.length;
    // Boxes as long as the curve is straight within 2 cm, at most 8 m
    const float end = from + length;
    constexpr float kStep = 0.25f, kLongest = 8.0f, kOff = 0.02f;
    float a = from;
    while (a < end - 1e-4f && out.size() < static_cast<size_t>(kMostObjects)) {
        const SplinePlace start = curve.at(a);
        float b = std::min(a + kStep, end);
        while (b < end) {
            const float next = std::min(b + kStep, end);
            if (next - a > kLongest) break;
            const SplinePlace last = curve.at(next), middle = curve.at(0.5f * (a + next));
            const float reach = 0.5f * std::abs(s.collisionSize.x) + std::abs(s.collisionCenter.x * s.scale + s.offset.x);
            if (distanceSq(middle.position, (start.position + last.position) * 0.5f) > kOff * kOff) break;
            if ((1.0f - dot(start.up, last.up)) * reach > kOff) break;  // (it twists)
            b = next;
        }
        const Frame f = frameAt(curve, 0.5f * (a + b));
        const Vec3 p = curve.at(a).position, q = curve.at(b).position;
        const Vec3 way = normalize(q - p);
        Vec3 right = cross(way, f.up);
        right = lengthSq(right) > 1e-8f ? normalize(right) : f.right;
        const Vec3 up = cross(right, way);
        const float m[3][3] = {{right.x, up.x, -way.x}, {right.y, up.y, -way.y}, {right.z, up.z, -way.z}};
        const Vec3 center = (p + q) * 0.5f + right * (s.collisionCenter.x * s.scale + s.offset.x) + up * (s.collisionCenter.y * s.scale + s.offset.y);
        // a little longer than the way: no gap on the outside of a bend
        StaticCapsule c = boxAt(center, quatFromMatrix(m), {s.collisionSize.x * s.scale, s.collisionSize.y * s.scale, std::sqrt(distanceSq(p, q)) + 0.04f});
        c.walkable = true;
        out.push_back(c);
        a = b;
    }
    return out;
}

// ================================================================================ followers

float followedDistance(const SplineCurve& curve, const SplineFollow& s) {
    const float length = curve.length(), time = finite(s.time, 0.0f);
    if (!(length > 0.0f)) return 0.0f;
    const auto wrapped = [&](float t) {  // to 0..1
        switch (static_cast<SplineFollowMode>(s.mode)) {
            case SplineFollowMode::Loop: return t - std::floor(t);
            case SplineFollowMode::PingPong: {
                const float r = t - 2.0f * std::floor(t * 0.5f);
                return r > 1.0f ? 2.0f - r : r;
            }
            default: return std::clamp(t, 0.0f, 1.0f);
        }
    };
    if (s.duration > 0.0f) {
        const float part = wrapped(time / s.duration);
        const Curve& progress = curveOf(s.progress);
        return length * (progress.empty() ? part : finite(progress.evaluate(part), part));
    }
    const float way = finite(s.speed, 0.0f) * time / length;
    // backwards from the end, when it goes only once
    if (static_cast<SplineFollowMode>(s.mode) == SplineFollowMode::Once && s.speed < 0.0f) return length * std::clamp(1.0f + way, 0.0f, 1.0f);
    return length * wrapped(way);
}

void followedPlace(const PlacedSpline& spline, const SplineFollow& s, WorldPosition& position, Quat& rotation) {
    const float distance = followedDistance(*spline.curve, s);
    const PlacedSplinePlace p = spline.at(distance);
    const Quat along = p.rotation();
    position = p.position + rotate(along, s.offset);
    // backwards: it still looks where it goes
    const bool back = s.duration <= 0.0f && s.speed < 0.0f;
    if (static_cast<SplineAlign>(s.align) == SplineAlign::Keep) return;
    rotation = turned({{}, p.tangent, p.up}, static_cast<SplineAlign>(s.align), rotation);
    if (back) rotation = rotation * quatFromYawPitchRoll(3.14159265f);
}

}  // namespace me

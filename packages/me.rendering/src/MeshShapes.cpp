#include "me/assets/Mesh.h"
#include "me/core/Math.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <meshoptimizer.h>

namespace me {
namespace {
Vec3 at(const float* v) { return {v[0], v[1], v[2]}; }

Vec3 unit(const Vec3& v, const Vec3& otherwise) {
    const float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return length > 1e-12f ? Vec3{v.x / length, v.y / length, v.z / length} : otherwise;
}

}  // namespace

void copyShapeDeltas(MeshData& mesh, const std::vector<uint32_t>& sources) {
    if (mesh.shapes.empty() || sources.empty()) return;
    const uint32_t first = static_cast<uint32_t>(mesh.vertices.size() - sources.size());
    for (BlendShape& shape : mesh.shapes) {
        const size_t before = shape.deltas.size();
        for (size_t i = 0; i < sources.size(); ++i) {
            const auto end = shape.deltas.begin() + static_cast<std::ptrdiff_t>(before);
            const auto it = std::lower_bound(shape.deltas.begin(), end, sources[i], [](const BlendShapeDelta& d, uint32_t v) { return d.vertex < v; });
            if (it == end || it->vertex != sources[i]) continue;
            BlendShapeDelta copy = *it;
            copy.vertex = first + static_cast<uint32_t>(i);
            shape.deltas.push_back(copy);
        }
    }
}

void remapShapeDeltas(MeshData& mesh, const std::vector<uint32_t>& sources) {
    for (BlendShape& shape : mesh.shapes) {
        std::vector<BlendShapeDelta> deltas;
        deltas.reserve(shape.deltas.size());
        for (size_t v = 0; v < sources.size(); ++v) {
            const auto it = std::lower_bound(shape.deltas.begin(), shape.deltas.end(), sources[v],
                                             [](const BlendShapeDelta& d, uint32_t vertex) { return d.vertex < vertex; });
            if (it == shape.deltas.end() || it->vertex != sources[v]) continue;
            deltas.push_back(*it);
            deltas.back().vertex = static_cast<uint32_t>(v);
        }
        shape.deltas = std::move(deltas);
    }
}

void weldVertices(MeshData& mesh) {
    const size_t count = mesh.vertices.size();
    const bool skinned = mesh.skinned();
    // all that a vertex is, as bytes
    std::vector<std::string> keys(count);
    for (size_t v = 0; v < count; ++v) {
        keys[v].append(reinterpret_cast<const char*>(&mesh.vertices[v]), sizeof(MeshVertex));
        if (skinned) keys[v].append(reinterpret_cast<const char*>(&mesh.skin[v]), sizeof(SkinVertex));
    }
    for (uint32_t s = 0; s < mesh.shapes.size(); ++s)
        for (const BlendShapeDelta& d : mesh.shapes[s].deltas) {
            keys[d.vertex].append(reinterpret_cast<const char*>(&s), sizeof(s));
            keys[d.vertex].append(reinterpret_cast<const char*>(d.position), sizeof(d.position));
            keys[d.vertex].append(reinterpret_cast<const char*>(d.normal), sizeof(d.normal));
        }
    std::unordered_map<std::string, uint32_t> seen;
    std::vector<uint32_t> to(count), sources;
    for (size_t v = 0; v < count; ++v) {
        const auto [it, added] = seen.emplace(std::move(keys[v]), static_cast<uint32_t>(sources.size()));
        if (added) sources.push_back(static_cast<uint32_t>(v));
        to[v] = it->second;
    }
    remapShapeDeltas(mesh, sources);
    for (size_t v = 0; v < sources.size(); ++v) {  // (never from a place already written: sources[v] >= v)
        mesh.vertices[v] = mesh.vertices[sources[v]];
        if (skinned) mesh.skin[v] = mesh.skin[sources[v]];
    }
    mesh.vertices.resize(sources.size());
    if (skinned) mesh.skin.resize(sources.size());
    for (uint32_t& i : mesh.indices) i = to[i];
    const auto order = [&](uint32_t first, uint32_t indices) {
        meshopt_optimizeVertexCache(mesh.indices.data() + first, mesh.indices.data() + first, indices, mesh.vertices.size());
    };
    if (mesh.submeshes.empty()) order(0, static_cast<uint32_t>(mesh.indices.size()));
    for (const SubMesh& part : mesh.submeshes) order(part.firstIndex, part.indexCount);
}

void buildShapeNormals(MeshData& mesh) {
    const size_t count = mesh.vertices.size();
    std::vector<Vec3> moved(count), before(count), after(count);
    std::vector<uint32_t> group(count);
    for (BlendShape& shape : mesh.shapes) {
        const bool has = std::any_of(shape.deltas.begin(), shape.deltas.end(), [](const BlendShapeDelta& d) { return d.normal[0] || d.normal[1] || d.normal[2]; });
        if (has || shape.deltas.empty()) continue;
        std::vector<const BlendShapeDelta*> deltaOf(count, nullptr);
        for (const BlendShapeDelta& d : shape.deltas)
            if (d.vertex < count) deltaOf[d.vertex] = &d;
        // Copies of a vertex (another UV) bend together. A hard edge has another normal there, lips that touch move apart: both stay two.
        std::map<std::array<float, 9>, uint32_t> groups;
        for (size_t v = 0; v < count; ++v) {
            const MeshVertex& in = mesh.vertices[v];
            const float none[3] = {};
            const float* d = deltaOf[v] ? deltaOf[v]->position : none;
            moved[v] = {in.position[0] + d[0], in.position[1] + d[1], in.position[2] + d[2]};
            const auto round = [](float n) { return std::round(n * 1000.0f) + 0.0f; };
            const std::array<float, 9> key{in.position[0] + 0.0f, in.position[1] + 0.0f, in.position[2] + 0.0f, round(in.normal[0]), round(in.normal[1]),
                                           round(in.normal[2]), d[0] + 0.0f, d[1] + 0.0f, d[2] + 0.0f};
            group[v] = groups.emplace(key, static_cast<uint32_t>(v)).first->second;
            before[v] = after[v] = Vec3{};
        }
        for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
            const uint32_t i[3] = {mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2]};
            if (i[0] >= count || i[1] >= count || i[2] >= count) continue;
            const Vec3 a = at(mesh.vertices[i[0]].position), b = at(mesh.vertices[i[1]].position), c = at(mesh.vertices[i[2]].position);
            const Vec3 was = cross(b - a, c - a), is = cross(moved[i[1]] - moved[i[0]], moved[i[2]] - moved[i[0]]);  // as large as the triangle: its share
            for (uint32_t v : i) {
                before[group[v]] = before[group[v]] + was;
                after[group[v]] = after[group[v]] + is;
            }
        }
        std::vector<BlendShapeDelta> deltas;
        for (size_t v = 0; v < count; ++v) {
            const Vec3 normal = at(mesh.vertices[v].normal);
            const Vec3 was = unit(before[group[v]], normal), is = unit(after[group[v]], normal);
            const Vec3 bent = unit(normal + (is - was), normal), change = bent - normal;
            BlendShapeDelta d = deltaOf[v] ? *deltaOf[v] : BlendShapeDelta{};
            d.vertex = static_cast<uint32_t>(v);
            // (neighbours that stay where they are bend too)
            const bool bends = std::fabs(change.x) + std::fabs(change.y) + std::fabs(change.z) > 1e-3f;
            if (bends) {
                d.normal[0] = packShapeDirection(change.x);
                d.normal[1] = packShapeDirection(change.y);
                d.normal[2] = packShapeDirection(change.z);
            }
            if (deltaOf[v] || bends) deltas.push_back(d);
        }
        shape.deltas = std::move(deltas);
    }
}

void applyShapes(MeshData& mesh, const std::vector<float>& weights) {
    std::vector<char> touched(mesh.vertices.size(), 0);
    bool any = false;
    for (size_t s = 0; s < mesh.shapes.size() && s < weights.size(); ++s) {
        const float weight = weights[s];
        if (weight == 0.0f) continue;
        for (const BlendShapeDelta& d : mesh.shapes[s].deltas) {
            if (d.vertex >= mesh.vertices.size()) continue;
            MeshVertex& v = mesh.vertices[d.vertex];
            for (int i = 0; i < 3; ++i) {
                v.position[i] += weight * d.position[i];
                v.normal[i] += weight * unpackShapeDirection(d.normal[i]);
            }
            touched[d.vertex] = 1;
            any = true;
        }
    }
    if (!any) return;
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        if (!touched[i]) continue;
        MeshVertex& v = mesh.vertices[i];
        const Vec3 n = unit(at(v.normal), {0, 1, 0});
        v.normal[0] = n.x;
        v.normal[1] = n.y;
        v.normal[2] = n.z;
        if (v.tangent == 0) continue;
        Vec3 along;
        bool mirrored = false;
        unpackTangent(v.tangent, along, mirrored);
        v.tangent = packTangent(unit(along - n * dot(along, n), along), mirrored);
    }
    computeBounds(mesh);
}
}  // namespace me

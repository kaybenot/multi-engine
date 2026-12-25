#include "me/assets/MeshLods.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include <meshoptimizer.h>

namespace me {
namespace {

struct PositionKey {
    uint32_t bits[3];
    bool operator==(const PositionKey&) const = default;
};
struct PositionHash {
    size_t operator()(const PositionKey& k) const {
        uint64_t h = 1469598103934665603ull;
        for (uint32_t b : k.bits) h = (h ^ b) * 1099511628211ull;
        return static_cast<size_t>(h ^ (h >> 32));
    }
};

// Vertices where two parts meet stay: each part is simplified on its own, and a seam that moved in one of them only would open.
std::vector<unsigned char> lockSeams(const MeshData& mesh, const std::vector<SubMesh>& parts) {
    std::vector<unsigned char> lock(mesh.vertices.size(), 0);
    if (parts.size() < 2) return lock;
    constexpr uint32_t kSeveral = UINT32_MAX;
    std::unordered_map<PositionKey, uint32_t, PositionHash> owner;
    owner.reserve(mesh.vertices.size());
    auto keyOf = [&](uint32_t v) {
        PositionKey k;
        for (int i = 0; i < 3; ++i) {
            const float p = mesh.vertices[v].position[i] + 0.0f;  // (-0 and 0 are one place)
            std::memcpy(&k.bits[i], &p, sizeof(p));
        }
        return k;
    };
    for (uint32_t p = 0; p < parts.size(); ++p)
        for (uint32_t i = 0; i < parts[p].indexCount; ++i) {
            const auto [it, added] = owner.try_emplace(keyOf(mesh.indices[parts[p].firstIndex + i]), p);
            if (!added && it->second != p) it->second = kSeveral;
        }
    for (uint32_t v = 0; v < mesh.vertices.size(); ++v) {
        const auto it = owner.find(keyOf(v));
        if (it != owner.end() && it->second == kSeveral) lock[v] = meshopt_SimplifyVertex_Lock;
    }
    return lock;
}

}  // namespace

void buildMeshLods(MeshData& mesh, const MeshLodSettings& settings) {
    mesh.lods.clear();
    const size_t vertexCount = mesh.vertices.size();
    if (!settings.enabled || !vertexCount || mesh.indices.size() / 3 <= settings.minTriangles) return;

    std::vector<SubMesh> parts = mesh.submeshes;
    if (parts.empty()) parts.push_back({0, static_cast<uint32_t>(mesh.indices.size()), 0});
    const std::vector<unsigned char> lock = lockSeams(mesh, parts);

    // what else should look the same: the shading normal, the texture's place, the color
    constexpr size_t kAttributes = 8;
    const float weights[kAttributes] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.1f, 0.1f, 0.1f};
    std::vector<float> attributes(vertexCount * kAttributes);
    for (size_t v = 0; v < vertexCount; ++v) {
        const MeshVertex& in = mesh.vertices[v];
        float* a = &attributes[v * kAttributes];
        for (int i = 0; i < 3; ++i) a[i] = in.normal[i];
        for (int i = 0; i < 2; ++i) a[3 + i] = in.uv[i];
        for (int i = 0; i < 3; ++i) a[5 + i] = static_cast<float>((in.color >> (i * 8)) & 255) / 255.0f;
    }
    const float* positions = mesh.vertices[0].position;
    const unsigned int options = meshopt_SimplifyPrune | meshopt_SimplifySparse | meshopt_SimplifyErrorAbsolute | (settings.keepEdges ? static_cast<unsigned int>(meshopt_SimplifyLockBorder) : 0u);
    const float size = meshopt_simplifyScale(positions, vertexCount, sizeof(MeshVertex));
    if (!(size > 0.0f) || !std::isfinite(size)) return;

    size_t triangles = mesh.indices.size() / 3;
    float error = 0.0f;
    std::vector<uint32_t> simplified;
    for (uint32_t level = 0; level < settings.count && triangles > settings.minTriangles; ++level) {
        const float share = std::pow(std::clamp(settings.reduction, 0.05f, 0.95f), static_cast<float>(level + 1));
        MeshLod lod;
        for (const SubMesh& part : parts) {  // from the full mesh every time: errors do not add up
            const size_t target = std::max<size_t>(static_cast<size_t>(static_cast<float>(part.indexCount / 3) * share), 1) * 3;
            simplified.resize(part.indexCount);
            float partError = 0.0f;
            // (Prune: leaves, blades and bolts that are too small to see go as a whole. Sparse: only this part's vertices.)
            const size_t count = part.indexCount == 0 ? 0
                                                      : meshopt_simplifyWithAttributes(simplified.data(), mesh.indices.data() + part.firstIndex, part.indexCount, positions,
                                                                                       vertexCount, sizeof(MeshVertex), attributes.data(), kAttributes * sizeof(float), weights,
                                                                                       kAttributes, lock.data(), target, settings.maxError * size,
                                                                                       options, &partError);
            meshopt_optimizeVertexCache(simplified.data(), simplified.data(), count, vertexCount);
            lod.parts.push_back({static_cast<uint32_t>(lod.indices.size()), static_cast<uint32_t>(count), part.material});
            lod.indices.insert(lod.indices.end(), simplified.begin(), simplified.begin() + static_cast<std::ptrdiff_t>(count));
            error = std::max(error, partError);
        }
        const size_t now = lod.indices.size() / 3;
        if (now == 0 || static_cast<float>(now) > static_cast<float>(triangles) * 0.85f) break;  // no gain left
        triangles = now;
        lod.error = error;
        mesh.lods.push_back(std::move(lod));
    }
}

}  // namespace me

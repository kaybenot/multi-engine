#include "me/assets/Mesh.h"
#include "me/assets/MeshLods.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/core/Math.h"
#include "me/core/VirtualFiles.h"
#include "me/physics/CollisionMesh.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace me {
namespace {
constexpr uint32_t kMaxMeshVertices = 1u << 26, kMaxMeshIndices = 1u << 28;  // of a file
constexpr uint32_t kMagic = 0x484D454D;  // "MEMH"
constexpr uint32_t kSimplifyWhenRead = UINT32_MAX;  // in place of the number of simplified copies: meshBytes()
constexpr uint32_t kVersion = kMeshFileVersion;  // 2: skin data (version 1 files, without it, are still read)

struct Header {
    uint32_t magic;
    uint32_t version;
    uint32_t vertexCount;
    uint32_t indexCount;
    float boundsMin[3];
    float boundsMax[3];
};
// Follows the header from version 2 on.
struct SkinHeader {
    uint32_t skinCount;  // 0 or vertexCount
    uint32_t boneCount;
};
// Each simplified copy, from version 4 on: its indices and its parts follow.
struct LodHeader {
    float error;
    uint32_t indexCount;
    uint32_t partCount;
};
// (From version 8 on the copies' own vertices follow the last one, their number first.)
// Each blend shape, from version 7 on (after the simplified copies; their number first): its name and its deltas follow.
struct ShapeHeader {
    float weight;
    uint32_t nameBytes;
    uint32_t deltaCount;
};
constexpr uint32_t kMaxShapeName = 4096, kMaxShapes = 1u << 20;  // of a file
}  // namespace

bool MeshData::hasLightUvs() const {
    return std::any_of(vertices.begin(), vertices.end(), [](const MeshVertex& v) { return v.lightUv[0] != 0 || v.lightUv[1] != 0; });
}

void computeBounds(MeshData& mesh) {
    constexpr float inf = std::numeric_limits<float>::infinity();
    Vec3 mn{inf, inf, inf}, mx{-inf, -inf, -inf};
    for (const MeshVertex& v : mesh.vertices) {
        mn = {std::min(mn.x, v.position[0]), std::min(mn.y, v.position[1]), std::min(mn.z, v.position[2])};
        mx = {std::max(mx.x, v.position[0]), std::max(mx.y, v.position[1]), std::max(mx.z, v.position[2])};
    }
    if (mesh.vertices.empty()) mn = mx = Vec3{};
    mesh.boundsMin = mn;
    mesh.boundsMax = mx;
}

std::string meshBytes(const MeshData& mesh, bool simplifyWhenRead) {
    std::string out;
    const auto put = [&](const void* data, size_t bytes) {
        if (bytes) out.append(static_cast<const char*>(data), bytes);
    };
    Header h{kMagic, kVersion, static_cast<uint32_t>(mesh.vertices.size()), static_cast<uint32_t>(mesh.indices.size()),
             {mesh.boundsMin.x, mesh.boundsMin.y, mesh.boundsMin.z},
             {mesh.boundsMax.x, mesh.boundsMax.y, mesh.boundsMax.z}};
    const bool skinned = mesh.skinned();
    const SkinHeader sh{skinned ? static_cast<uint32_t>(mesh.skin.size()) : 0u, skinned ? mesh.boneCount : 0u};
    out.reserve(sizeof(h) + sizeof(sh) + mesh.vertices.size() * sizeof(MeshVertex) + mesh.indices.size() * sizeof(uint32_t) + sh.skinCount * sizeof(SkinVertex) +
                mesh.submeshes.size() * sizeof(SubMesh) + 2 * sizeof(uint32_t));
    put(&h, sizeof(h));
    put(&sh, sizeof(sh));
    put(mesh.vertices.data(), mesh.vertices.size() * sizeof(MeshVertex));
    put(mesh.indices.data(), mesh.indices.size() * sizeof(uint32_t));
    if (skinned) put(mesh.skin.data(), mesh.skin.size() * sizeof(SkinVertex));
    const uint32_t parts = static_cast<uint32_t>(mesh.submeshes.size());
    put(&parts, sizeof(parts));
    put(mesh.submeshes.data(), parts * sizeof(SubMesh));
    const uint32_t lods = simplifyWhenRead ? kSimplifyWhenRead : static_cast<uint32_t>(mesh.lods.size());
    put(&lods, sizeof(lods));
    for (const MeshLod& lod : mesh.lods) {
        if (simplifyWhenRead) break;
        const LodHeader lh{lod.error, static_cast<uint32_t>(lod.indices.size()), static_cast<uint32_t>(lod.parts.size())};
        put(&lh, sizeof(lh));
        put(lod.indices.data(), lod.indices.size() * sizeof(uint32_t));
        put(lod.parts.data(), lod.parts.size() * sizeof(SubMesh));
    }
    const uint32_t lodVertices = simplifyWhenRead ? 0u : static_cast<uint32_t>(mesh.lodVertices.size());
    put(&lodVertices, sizeof(lodVertices));
    put(mesh.lodVertices.data(), lodVertices * sizeof(MeshVertex));
    const uint32_t shapes = static_cast<uint32_t>(mesh.shapes.size());
    put(&shapes, sizeof(shapes));
    for (const BlendShape& shape : mesh.shapes) {
        const ShapeHeader header{shape.weight, static_cast<uint32_t>(std::min<size_t>(shape.name.size(), kMaxShapeName)), static_cast<uint32_t>(shape.deltas.size())};
        put(&header, sizeof(header));
        put(shape.name.data(), header.nameBytes);
        put(shape.deltas.data(), shape.deltas.size() * sizeof(BlendShapeDelta));
    }
    return out;
}

bool writeMesh(const std::filesystem::path& path, const MeshData& mesh, std::string* error) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    const std::string bytes = meshBytes(mesh);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

uint32_t meshFileVersion(const std::filesystem::path& path) {
    vfs::IStream in(path);
    Header h{};
    if (!in || !in.read(reinterpret_cast<char*>(&h), sizeof(h)) || h.magic != kMagic) return 0;
    return h.version;
}

bool readMesh(const std::filesystem::path& path, MeshData& mesh, std::string* error) {
    vfs::IStream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    Header h{};
    in.read(reinterpret_cast<char*>(&h), sizeof(h));
    if (!in || h.magic != kMagic || h.version < 1 || h.version > kVersion || h.vertexCount > kMaxMeshVertices || h.indexCount > kMaxMeshIndices) {
        if (error) *error = "not a valid .mesh file: " + path.string();
        return false;
    }
    SkinHeader sh{0, 0};
    if (h.version >= 2) in.read(reinterpret_cast<char*>(&sh), sizeof(sh));
    if (!in || (sh.skinCount != 0 && sh.skinCount != h.vertexCount) || sh.boneCount > 65535) {
        if (error) *error = "not a valid .mesh file: " + path.string();
        return false;
    }
    mesh.vertices.resize(h.vertexCount);
    mesh.indices.resize(h.indexCount);
    if (h.version >= 6) {
        in.read(reinterpret_cast<char*>(mesh.vertices.data()), static_cast<std::streamsize>(h.vertexCount * sizeof(MeshVertex)));
    } else {  // the same vertex without what was added at its end: the place in a lightmap, before version 5 the tangent too
        const size_t kOldVertex = h.version >= 5 ? offsetof(MeshVertex, lightUv) : offsetof(MeshVertex, tangent);
        std::vector<char> old(h.vertexCount * kOldVertex);
        in.read(old.data(), static_cast<std::streamsize>(old.size()));
        for (size_t v = 0; v < mesh.vertices.size(); ++v) {
            mesh.vertices[v] = MeshVertex{};
            std::memcpy(&mesh.vertices[v], old.data() + v * kOldVertex, kOldVertex);
        }
    }
    in.read(reinterpret_cast<char*>(mesh.indices.data()), static_cast<std::streamsize>(h.indexCount * sizeof(uint32_t)));
    mesh.skin.resize(sh.skinCount);
    mesh.boneCount = sh.skinCount ? sh.boneCount : 0;
    if (sh.skinCount) in.read(reinterpret_cast<char*>(mesh.skin.data()), static_cast<std::streamsize>(sh.skinCount * sizeof(SkinVertex)));
    mesh.submeshes.clear();
    if (h.version >= 3) {
        uint32_t parts = 0;
        in.read(reinterpret_cast<char*>(&parts), sizeof(parts));
        if (!in || parts > 65535) {
            if (error) *error = "not a valid .mesh file: " + path.string();
            return false;
        }
        mesh.submeshes.resize(parts);
        in.read(reinterpret_cast<char*>(mesh.submeshes.data()), static_cast<std::streamsize>(parts * sizeof(SubMesh)));
        for (const SubMesh& s : mesh.submeshes)
            if (uint64_t{s.firstIndex} + s.indexCount > h.indexCount) {
                if (error) *error = "submesh out of range in " + path.string();
                return false;
            }
    }
    mesh.lods.clear();
    mesh.lodVertices.clear();
    bool simplify = false;
    if (h.version >= 4) {
        uint32_t lods = 0;
        in.read(reinterpret_cast<char*>(&lods), sizeof(lods));
        simplify = lods == kSimplifyWhenRead;
        for (uint32_t l = 0; in && !simplify && l < lods; ++l) {
            LodHeader lh{};
            in.read(reinterpret_cast<char*>(&lh), sizeof(lh));
            // (a copy never has more triangles than the mesh; the parts are the mesh's)
            bool ok = in && lh.indexCount <= h.indexCount && lh.partCount == std::max<size_t>(mesh.submeshes.size(), 1) && lh.error >= 0.0f;
            if (ok) {
                MeshLod& lod = mesh.lods.emplace_back();
                lod.error = lh.error;
                lod.indices.resize(lh.indexCount);
                lod.parts.resize(lh.partCount);
                in.read(reinterpret_cast<char*>(lod.indices.data()), static_cast<std::streamsize>(lh.indexCount * sizeof(uint32_t)));
                in.read(reinterpret_cast<char*>(lod.parts.data()), static_cast<std::streamsize>(lh.partCount * sizeof(SubMesh)));
                ok = static_cast<bool>(in);
                for (const SubMesh& s : lod.parts) ok = ok && uint64_t{s.firstIndex} + s.indexCount <= lh.indexCount;
            }
            if (!ok) {
                if (error) *error = "invalid simplified copy in " + path.string();
                return false;
            }
        }
        uint32_t own = 0;  // vertices only the copies use
        if (h.version >= 8) in.read(reinterpret_cast<char*>(&own), sizeof(own));
        bool ok = own <= kMaxMeshVertices - h.vertexCount && (own == 0 || (!mesh.lods.empty() && !sh.skinCount));
        if (in && ok) {
            mesh.lodVertices.resize(own);
            in.read(reinterpret_cast<char*>(mesh.lodVertices.data()), static_cast<std::streamsize>(own * sizeof(MeshVertex)));
        }
        for (const MeshLod& lod : mesh.lods)
            for (uint32_t i : lod.indices) ok = ok && i < h.vertexCount + own;
        if (in && !ok) {
            if (error) *error = "invalid simplified copy in " + path.string();
            return false;
        }
    }
    mesh.shapes.clear();
    if (h.version >= 7) {
        uint32_t shapes = 0;
        in.read(reinterpret_cast<char*>(&shapes), sizeof(shapes));
        for (uint32_t s = 0; in && s < shapes; ++s) {
            ShapeHeader header{};
            in.read(reinterpret_cast<char*>(&header), sizeof(header));
            bool ok = in && shapes <= kMaxShapes && header.nameBytes <= kMaxShapeName && header.deltaCount <= h.vertexCount && std::isfinite(header.weight);
            if (ok) {
                BlendShape& shape = mesh.shapes.emplace_back();
                shape.weight = header.weight;
                shape.name.resize(header.nameBytes);
                shape.deltas.resize(header.deltaCount);
                in.read(shape.name.data(), static_cast<std::streamsize>(header.nameBytes));
                in.read(reinterpret_cast<char*>(shape.deltas.data()), static_cast<std::streamsize>(header.deltaCount * sizeof(BlendShapeDelta)));
                ok = static_cast<bool>(in);
                for (size_t d = 0; ok && d < shape.deltas.size(); ++d)
                    ok = shape.deltas[d].vertex < h.vertexCount && (d == 0 || shape.deltas[d].vertex > shape.deltas[d - 1].vertex);
            }
            if (!ok) {
                if (error) *error = "invalid blend shape in " + path.string();
                return false;
            }
        }
    }
    if (!in) {
        if (error) *error = "truncated .mesh file: " + path.string();
        return false;
    }
    for (uint32_t i : mesh.indices)
        if (i >= h.vertexCount) {
            if (error) *error = "index out of range in " + path.string();
            return false;
        }
    for (const SkinVertex& sv : mesh.skin)
        for (uint16_t j : sv.joints)
            if (j >= mesh.boneCount) {
                if (error) *error = "bone index out of range in " + path.string();
                return false;
            }
    mesh.boundsMin = {h.boundsMin[0], h.boundsMin[1], h.boundsMin[2]};
    mesh.boundsMax = {h.boundsMax[0], h.boundsMax[1], h.boundsMax[2]};
    if (simplify) {
        MeshLodSettings settings;
        settings.keepEdges = true;  // (often one of many pieces)
        settings.checkPictures = false;  // (a surface is as simple as its error says, and the player waits for it)
        buildMeshLods(mesh, settings);
    }
    return true;
}

MeshData makeCubeMesh() {
    // 6 faces x 4 vertices (flat normals), base on y = 0.
    static const float n[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    static const int corners[6][4] = {{1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3}, {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 2, 3, 1}};
    MeshData mesh;
    for (int f = 0; f < 6; ++f) {
        uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        for (int k = 0; k < 4; ++k) {
            int c = corners[f][k];
            MeshVertex v{};
            v.position[0] = static_cast<float>(c & 1) - 0.5f;
            v.position[1] = static_cast<float>((c >> 1) & 1);
            v.position[2] = static_cast<float>((c >> 2) & 1) - 0.5f;
            std::memcpy(v.normal, n[f], sizeof(v.normal));
            v.color = 0xFFFFFFFF;
            v.uv[0] = (k == 1 || k == 2) ? 1.0f : 0.0f;
            v.uv[1] = (k >= 2) ? 1.0f : 0.0f;
            // the lightmap: the sides in 3 x 2 fields with a gap between them
            constexpr float kGap = 1.0f / 32.0f;
            const float width = (1.0f - 2.0f * kGap) / 3.0f, height = (1.0f - kGap) / 2.0f;
            v.lightUv[0] = packLightUv(static_cast<float>(f % 3) * (width + kGap) + v.uv[0] * width);
            v.lightUv[1] = packLightUv(static_cast<float>(f / 3) * (height + kGap) + v.uv[1] * height);
            mesh.vertices.push_back(v);
        }
        for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) mesh.indices.push_back(base + i);
    }
    computeBounds(mesh);
    return mesh;
}

MeshData makeSphereMesh(float radius, int segments, int rings) {
    MeshData mesh;
    constexpr float kPi = 3.14159265358979f;
    for (int r = 0; r <= rings; ++r) {
        const float v = static_cast<float>(r) / static_cast<float>(rings);
        const float phi = v * kPi;  // 0 at the top
        for (int s = 0; s <= segments; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(segments);
            const float theta = u * 2.0f * kPi;
            MeshVertex vert{};
            const float nx = std::sin(phi) * std::sin(theta), ny = std::cos(phi), nz = std::sin(phi) * std::cos(theta);
            vert.position[0] = nx * radius;
            vert.position[1] = ny * radius;
            vert.position[2] = nz * radius;
            vert.normal[0] = nx;
            vert.normal[1] = ny;
            vert.normal[2] = nz;
            vert.color = 0xFFFFFFFF;
            vert.uv[0] = u;
            vert.uv[1] = v;
            vert.lightUv[0] = packLightUv(u);
            vert.lightUv[1] = packLightUv(v);
            mesh.vertices.push_back(vert);
        }
    }
    const uint32_t row = static_cast<uint32_t>(segments + 1);
    for (uint32_t r = 0; r < static_cast<uint32_t>(rings); ++r)
        for (uint32_t s = 0; s < static_cast<uint32_t>(segments); ++s) {
            const uint32_t a = r * row + s, b = a + row;  // a: upper row, b: lower row
            // counter-clockwise seen from outside
            for (uint32_t i : {a, b, a + 1, a + 1, b, b + 1}) mesh.indices.push_back(i);
        }
    computeBounds(mesh);
    return mesh;
}

namespace {
// A surface of revolution around +Y: `profile` from the top down, each {radius, height, normal
// radius, normal y}; `segments` around (counter-clockwise seen from outside, like the sphere).
struct ProfilePoint {
    float r, y, nr, ny;
};
// Where a surface of revolution goes in the lightmap: unrolled into the field [x, x + w] x [y, y + h] (by the length along the
// profile), or a flat disc around the field's middle.
struct LightField {
    float x = 0, y = 0, w = 1, h = 1;
    bool disc = false;
};
void revolve(MeshData& mesh, const std::vector<ProfilePoint>& profile, int segments, const LightField& field = {}) {
    constexpr float kPi = 3.14159265358979f;
    const uint32_t first = static_cast<uint32_t>(mesh.vertices.size());
    const uint32_t row = static_cast<uint32_t>(segments + 1);
    std::vector<float> along(profile.size(), 0.0f);  // the length of the profile up to each point
    float widest = 1e-6f;
    for (size_t i = 0; i < profile.size(); ++i) {
        if (i > 0) along[i] = along[i - 1] + std::hypot(profile[i].r - profile[i - 1].r, profile[i].y - profile[i - 1].y);
        widest = std::max(widest, profile[i].r);
    }
    for (size_t i = 0; i < profile.size(); ++i) {
        const ProfilePoint& pp = profile[i];
        for (int s = 0; s <= segments; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(segments);
            const float sn = std::sin(u * 2.0f * kPi), cs = std::cos(u * 2.0f * kPi);
            MeshVertex v{};
            v.position[0] = pp.r * sn;
            v.position[1] = pp.y;
            v.position[2] = pp.r * cs;
            v.normal[0] = pp.nr * sn;
            v.normal[1] = pp.ny;
            v.normal[2] = pp.nr * cs;
            v.color = 0xFFFFFFFF;
            v.uv[0] = u;
            v.uv[1] = profile.size() > 1 ? static_cast<float>(i) / static_cast<float>(profile.size() - 1) : 0.0f;
            const float lu = field.disc ? 0.5f + 0.5f * sn * pp.r / widest : u;
            const float lv = field.disc ? 0.5f + 0.5f * cs * pp.r / widest : along[i] / std::max(along.back(), 1e-6f);
            v.lightUv[0] = packLightUv(field.x + field.w * lu);
            v.lightUv[1] = packLightUv(field.y + field.h * lv);
            mesh.vertices.push_back(v);
        }
    }
    for (uint32_t r = 0; r + 1 < profile.size(); ++r)
        for (uint32_t s = 0; s < static_cast<uint32_t>(segments); ++s) {
            const uint32_t a = first + r * row + s, b = a + row;
            for (uint32_t i : {a, b, a + 1, a + 1, b, b + 1}) mesh.indices.push_back(i);
        }
}

constexpr uint64_t kGridIds = 0x4D46ull << 48, kTubeIds = 0x4D47ull << 48, kGeneratedMask = 0xFFFFull << 48;
constexpr uint64_t kMaxGeneratedVertices = 1ull << 26;  // beyond this the id is not one of ours but broken data

bool generatedGrid(uint64_t id, MeshData& out) {
    const uint32_t columns = static_cast<uint32_t>(id >> 20) & 0xFFFFF, rows = static_cast<uint32_t>(id) & 0xFFFFF;
    const bool oneSided = ((id >> 40) & 1) != 0;
    const uint64_t count = (uint64_t{columns} + 1) * (uint64_t{rows} + 1);
    if (columns == 0 || rows == 0 || count > kMaxGeneratedVertices) return false;
    out = MeshData{};
    for (int side = 0; side < (oneSided ? 1 : 2); ++side) {
        const uint32_t first = static_cast<uint32_t>(out.vertices.size());
        for (uint32_t r = 0; r <= rows; ++r)
            for (uint32_t c = 0; c <= columns; ++c) {
                MeshVertex v{};
                v.uv[0] = static_cast<float>(c) / static_cast<float>(columns);
                v.uv[1] = static_cast<float>(r) / static_cast<float>(rows);
                v.position[0] = v.uv[0] - 0.5f;
                v.position[1] = 0.5f - v.uv[1];
                v.normal[2] = side == 0 ? 1.0f : -1.0f;
                v.color = 0xFFFFFFFF;
                out.vertices.push_back(v);
            }
        for (uint32_t r = 0; r < rows; ++r)
            for (uint32_t c = 0; c < columns; ++c) {
                const uint32_t a = first + r * (columns + 1) + c, b = a + columns + 1;
                if (side == 0) out.indices.insert(out.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
                else out.indices.insert(out.indices.end(), {a, a + 1, b, a + 1, b + 1, b});
            }
    }
    return true;
}

bool generatedTube(uint64_t id, MeshData& out) {
    const uint32_t sides = static_cast<uint32_t>(id >> 24) & 0xFFFF, segments = static_cast<uint32_t>(id) & 0xFFFFFF;
    if (sides < 3 || segments == 0 || (uint64_t{segments} + 3) * (uint64_t{sides} + 2) > kMaxGeneratedVertices) return false;
    out = MeshData{};
    std::vector<ProfilePoint> profile(segments + 1);
    for (uint32_t i = 0; i <= segments; ++i) profile[i] = {0.5f, -static_cast<float>(i) / static_cast<float>(segments), 1.0f, 0.0f};
    revolve(out, profile, static_cast<int>(sides));
    const uint32_t row = sides + 1, last = segments * row;
    for (int end = 0; end < 2; ++end) {
        const uint32_t center = static_cast<uint32_t>(out.vertices.size());
        MeshVertex v{};
        v.position[1] = end == 0 ? 0.0f : -1.0f;
        v.normal[1] = end == 0 ? 1.0f : -1.0f;
        v.color = 0xFFFFFFFF;
        v.uv[0] = v.uv[1] = 0.5f;
        out.vertices.push_back(v);
        for (uint32_t s = 0; s <= sides; ++s) {
            const MeshVertex& around = out.vertices[(end == 0 ? 0 : last) + s];
            v.position[0] = around.position[0];
            v.position[2] = around.position[2];
            v.uv[0] = 0.5f + around.position[0];
            v.uv[1] = 0.5f + around.position[2];
            out.vertices.push_back(v);
        }
        for (uint32_t s = 0; s < sides; ++s) {
            const uint32_t a = center + 1 + s;
            if (end == 0) out.indices.insert(out.indices.end(), {center, a, a + 1});
            else out.indices.insert(out.indices.end(), {center, a + 1, a});
        }
    }
    return true;
}
}  // namespace

uint64_t gridMeshId(uint32_t columns, uint32_t rows, bool oneSided) {
    return kGridIds | (oneSided ? 1ull << 40 : 0) | (static_cast<uint64_t>(columns & 0xFFFFF) << 20) | (rows & 0xFFFFF);
}
uint64_t tubeMeshId(uint32_t segments, uint32_t sides) {
    return kTubeIds | (static_cast<uint64_t>(sides & 0xFFFF) << 24) | (segments & 0xFFFFFF);
}

namespace {
constexpr uint64_t kRuntimeIds = 0x4D48ull << 48, kRuntimeMask = 0xFFFFull << 48;
std::mutex g_runtimeMutex;
std::unordered_map<uint64_t, std::shared_ptr<const MeshData>> g_runtimeMeshes;
uint32_t g_lastRuntimeMesh = 0;
}  // namespace

uint64_t addRuntimeMesh(std::shared_ptr<const MeshData> mesh) {
    if (!mesh) return 0;
    std::lock_guard lock(g_runtimeMutex);
    uint64_t id = 0;
    do id = kRuntimeIds | ++g_lastRuntimeMesh;
    while (g_runtimeMeshes.contains(id));
    g_runtimeMeshes[id] = std::move(mesh);
    return id;
}

void removeRuntimeMesh(uint64_t id) {
    {
        std::lock_guard lock(g_runtimeMutex);
        if (g_runtimeMeshes.erase(id) == 0) return;
    }
    RuntimeMeshes::instance().touch();  // renderers let go of their copies
}

bool hasRuntimeMesh(uint64_t id) {
    std::lock_guard lock(g_runtimeMutex);
    return g_runtimeMeshes.contains(id);
}

void computeNormals(MeshData& mesh) {
    std::vector<Vec3> sums(mesh.vertices.size());
    const auto at = [&](uint32_t i) { return Vec3{mesh.vertices[i].position[0], mesh.vertices[i].position[1], mesh.vertices[i].position[2]}; };
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        if (std::max({a, b, c}) >= sums.size()) continue;
        const Vec3 n = cross(at(b) - at(a), at(c) - at(a));  // (as long as twice the area: big triangles count more)
        for (uint32_t v : {a, b, c}) sums[v] = sums[v] + n;
    }
    for (size_t i = 0; i < sums.size(); ++i) {
        const float length = std::sqrt(dot(sums[i], sums[i]));
        const Vec3 n = length > 0.0f && std::isfinite(length) ? sums[i] * (1.0f / length) : Vec3{0.0f, 1.0f, 0.0f};
        mesh.vertices[i].normal[0] = n.x;
        mesh.vertices[i].normal[1] = n.y;
        mesh.vertices[i].normal[2] = n.z;
    }
}

uint64_t setRuntimeMesh(uint64_t owner, std::string_view name, const MeshData& mesh, bool draw, bool collide, std::string* error, bool simplify) {
    const auto fail = [&](std::string why) {
        if (error) *error = std::move(why);
        return uint64_t{0};
    };
    if (mesh.vertices.size() > kMaxMeshVertices || mesh.indices.size() > kMaxMeshIndices) return fail("the mesh is too big");
    if (mesh.indices.empty() || mesh.indices.size() % 3 != 0) return fail("a mesh needs triangles: three indices each");
    for (uint32_t i : mesh.indices)
        if (i >= mesh.vertices.size()) return fail("index " + std::to_string(i) + " is no vertex: there are " + std::to_string(mesh.vertices.size()));
    for (size_t i = 0; i < mesh.vertices.size(); ++i)
        for (float v : mesh.vertices[i].position)
            if (!std::isfinite(v)) return fail("the position of vertex " + std::to_string(i) + " is not a number");
    for (const SubMesh& part : mesh.submeshes)
        if (uint64_t{part.firstIndex} + part.indexCount > mesh.indices.size() || part.firstIndex % 3 != 0 || part.indexCount % 3 != 0)
            return fail("a part of the mesh is not made of its triangles");
    RuntimeMeshBytes drawn, collision;
    if (draw) drawn = std::make_shared<const std::string>(meshBytes(mesh, simplify && mesh.lods.empty()));
    if (collide) {
        CollisionMesh col;
        col.vertices.reserve(mesh.vertices.size());
        for (const MeshVertex& v : mesh.vertices) col.vertices.push_back({v.position[0], v.position[1], v.position[2]});
        col.indices = mesh.indices;
        collision = std::make_shared<const std::string>(collisionMeshBytes(col));
    }
    return RuntimeMeshes::instance().set(owner, name, std::move(drawn), std::move(collision), error);
}

bool builtinMesh(uint64_t assetId, MeshData& out) {
    if ((assetId & kRuntimeMask) == kRuntimeIds) {
        std::shared_ptr<const MeshData> mesh;
        {
            std::lock_guard lock(g_runtimeMutex);
            if (const auto it = g_runtimeMeshes.find(assetId); it != g_runtimeMeshes.end()) mesh = it->second;
        }
        if (mesh) out = *mesh;
        return mesh != nullptr;
    }
    constexpr float kPi = 3.14159265358979f;
    if (const uint64_t kind = assetId & kGeneratedMask; kind == kGridIds || kind == kTubeIds) {
        if (!(kind == kGridIds ? generatedGrid(assetId, out) : generatedTube(assetId, out))) return false;
        computeBounds(out);
        return true;
    }
    switch (static_cast<BuiltinMesh>(assetId)) {
        case BuiltinMesh::Sphere: {
            out = makeSphereMesh(0.5f, 48, 24);
            for (MeshVertex& v : out.vertices) v.position[1] += 0.5f;  // on the ground
            break;
        }
        case BuiltinMesh::Plane: out = makePlaneMesh(1.0f); break;
        case BuiltinMesh::Cube: out = makeCubeMesh(); break;
        case BuiltinMesh::Cylinder:
            out = MeshData{};
            revolve(out, {{0.0f, 1.0f, 0.0f, 1.0f}, {0.5f, 1.0f, 0.0f, 1.0f}}, 48, {0.0f, 0.65f, 0.35f, 0.35f, true});    // top
            revolve(out, {{0.5f, 1.0f, 1.0f, 0.0f}, {0.5f, 0.0f, 1.0f, 0.0f}}, 48, {0.0f, 0.0f, 1.0f, 0.6f});    // side
            revolve(out, {{0.5f, 0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 0.0f, -1.0f}}, 48, {0.5f, 0.65f, 0.35f, 0.35f, true});  // bottom
            break;
        case BuiltinMesh::Capsule: {
            out = MeshData{};
            std::vector<ProfilePoint> profile;
            const int half = 12;  // rings per hemisphere
            const float r = 0.5f;
            for (int i = 0; i <= half; ++i) {  // the top half: center at 2 - r
                const float phi = static_cast<float>(i) / half * kPi * 0.5f;
                profile.push_back({r * std::sin(phi), 2.0f - r + r * std::cos(phi), std::sin(phi), std::cos(phi)});
            }
            for (int i = 0; i <= half; ++i) {  // the bottom half: center at r (its first ring closes the side)
                const float phi = kPi * 0.5f + static_cast<float>(i) / half * kPi * 0.5f;
                profile.push_back({r * std::sin(phi), r + r * std::cos(phi), std::sin(phi), std::cos(phi)});
            }
            revolve(out, profile, 48);
            break;
        }
        default: return false;
    }
    computeBounds(out);
    return true;
}

const char* builtinMeshName(uint64_t assetId) {
    switch (static_cast<BuiltinMesh>(assetId)) {
        case BuiltinMesh::Sphere: return "Sphere";
        case BuiltinMesh::Plane: return "Plane";
        case BuiltinMesh::Cylinder: return "Cylinder";
        case BuiltinMesh::Capsule: return "Capsule";
        case BuiltinMesh::Cube: return "Cube";
        default: return nullptr;
    }
}

MeshData makePlaneMesh(float size) {
    MeshData mesh;
    const float h = size * 0.5f;
    const float corners[4][2] = {{-h, h}, {h, h}, {h, -h}, {-h, -h}};  // x, z
    const float uvs[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    for (int i = 0; i < 4; ++i) {
        MeshVertex v{};
        v.position[0] = corners[i][0];
        v.position[2] = corners[i][1];
        v.normal[1] = 1.0f;
        v.color = 0xFFFFFFFF;
        v.uv[0] = uvs[i][0];
        v.uv[1] = uvs[i][1];
        v.lightUv[0] = packLightUv(v.uv[0]);
        v.lightUv[1] = packLightUv(v.uv[1]);
        mesh.vertices.push_back(v);
    }
    for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) mesh.indices.push_back(i);
    computeBounds(mesh);
    return mesh;
}

}  // namespace me

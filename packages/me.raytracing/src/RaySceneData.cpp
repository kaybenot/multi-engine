#include "me/raytracing/RaySceneData.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <map>

#include "me/core/JobSystem.h"

namespace me::raytracing {
namespace {

bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

uint32_t packNormal(Vec3 n) {
    const float sum = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
    if (!(sum > 0.0f)) return packNormal({0, 1, 0});
    float x = n.x / sum, y = n.y / sum;
    if (n.z < 0.0f) {
        const float ox = x;
        x = (1.0f - std::fabs(y)) * (ox >= 0 ? 1.0f : -1.0f);
        y = (1.0f - std::fabs(ox)) * (y >= 0 ? 1.0f : -1.0f);
    }
    const auto snorm = [](float v) { return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)))); };
    return snorm(x) | (snorm(y) << 16);
}

struct BuiltMesh {
    std::shared_ptr<const PreparedMesh> mesh;
    std::string error;
};

void buildMesh(const RayMesh& mesh, bool trees, PreparedMesh& out, std::string& error) {
    const size_t vertexCount = mesh.positions.size(), triangleCount = mesh.indices.size() / 3;
    if (mesh.indices.size() % 3 != 0) error = "the number of indices is not a multiple of three";
    else if (!mesh.normals.empty() && mesh.normals.size() != vertexCount) error = "it needs a normal for every vertex or none";
    else if (!mesh.uvs.empty() && mesh.uvs.size() != vertexCount * 2) error = "it needs two uv numbers for every vertex or none";
    else if (!mesh.materialSlots.empty() && mesh.materialSlots.size() != triangleCount) error = "it needs a material slot for every triangle or none";
    for (size_t i = 0; i < vertexCount && error.empty(); ++i)
        if (!finite(mesh.positions[i])) error = std::format("the position of vertex {} is not a number", i);
    for (size_t i = 0; i < mesh.indices.size() && error.empty(); ++i)
        if (mesh.indices[i] >= vertexCount) error = std::format("index {} names vertex {} of {}", i, mesh.indices[i], vertexCount);
    for (size_t i = 0; i < mesh.materialSlots.size() && error.empty(); ++i)  // (a slot is a place in a list as long as the highest one)
        if (mesh.materialSlots[i] >= triangleCount) error = std::format("triangle {} has material slot {}, more than it has triangles", i, mesh.materialSlots[i]);
    if (!error.empty() || triangleCount == 0) return;

    const auto corner = [&](size_t t, int c) { return mesh.positions[mesh.indices[t * 3 + c]]; };
    const bool flat = mesh.normals.empty();  // every triangle gets corners of its own, with its normal
    out.vertices.resize(flat ? triangleCount * 3 : vertexCount);
    for (size_t i = 0; i < out.vertices.size(); ++i) {
        const size_t source = flat ? mesh.indices[i] : i;
        GpuVertex& v = out.vertices[i];
        const Vec3 p = mesh.positions[source];
        const Vec3 n = flat ? cross(corner(i / 3, 1) - corner(i / 3, 0), corner(i / 3, 2) - corner(i / 3, 0)) : mesh.normals[source];
        v.position[0] = p.x;
        v.position[1] = p.y;
        v.position[2] = p.z;
        v.normal = packNormal(finite(n) ? normalize(n) : Vec3{0, 1, 0});
        v.uv[0] = mesh.uvs.empty() ? 0.0f : mesh.uvs[source * 2];
        v.uv[1] = mesh.uvs.empty() ? 0.0f : mesh.uvs[source * 2 + 1];
    }
    std::vector<Bounds> boxes(triangleCount);
    for (size_t t = 0; t < triangleCount; ++t) {
        for (int c = 0; c < 3; ++c) boxes[t].add(corner(t, c));
        out.bounds.add(boxes[t]);
    }
    out.trees = trees;
    if (trees) out.tree = buildWideBvh(boxes, 3);
    out.triangles.resize(triangleCount);
    for (size_t i = 0; i < triangleCount; ++i) {
        const size_t t = trees ? out.tree.order[i] : i;
        GpuTriangle& g = out.triangles[i];
        for (uint32_t c = 0; c < 3; ++c) g.vertices[c] = flat ? static_cast<uint32_t>(t * 3 + c) : mesh.indices[t * 3 + c];
        g.slot = mesh.materialSlots.empty() ? 0 : mesh.materialSlots[t];
    }
}

// The image at `size` x `size`: the average of the pixels under each new one, of their light (not of their sRGB numbers).
void resample(const RayTexture& in, uint32_t size, uint8_t* out) {
    if (in.width == size && in.height == size) {
        std::memcpy(out, in.rgba.data(), in.rgba.size());
        return;
    }
    float linear[256];
    for (int i = 0; i < 256; ++i) linear[i] = srgbToLinear(static_cast<float>(i) / 255.0f);
    for (uint32_t y = 0; y < size; ++y)
        for (uint32_t x = 0; x < size; ++x) {
            const auto x0 = static_cast<uint32_t>(uint64_t{x} * in.width / size), y0 = static_cast<uint32_t>(uint64_t{y} * in.height / size);
            const uint32_t x1 = std::max(static_cast<uint32_t>(uint64_t{x + 1} * in.width / size), x0 + 1);
            const uint32_t y1 = std::max(static_cast<uint32_t>(uint64_t{y + 1} * in.height / size), y0 + 1);
            double sum[4] = {};
            for (uint32_t v = y0; v < y1; ++v)
                for (uint32_t u = x0; u < x1; ++u) {
                    const uint8_t* p = &in.rgba[(size_t{v} * in.width + u) * 4];
                    for (int c = 0; c < 3; ++c) sum[c] += linear[p[c]];
                    sum[3] += p[3];
                }
            const double n = double(x1 - x0) * double(y1 - y0);
            uint8_t* p = out + (size_t{y} * size + x) * 4;
            for (int c = 0; c < 3; ++c) p[c] = static_cast<uint8_t>(std::lround(linearToSrgb(static_cast<float>(sum[c] / n)) * 255.0f));
            p[3] = static_cast<uint8_t>(std::lround(sum[3] / n));
        }
}

// The inverse of the upper 3 x 4 part; false when it is squashed flat.
bool invert(const Mat4& m, float out[12]) {
    const Vec3 x{m.m[0][0], m.m[0][1], m.m[0][2]}, y{m.m[1][0], m.m[1][1], m.m[1][2]}, z{m.m[2][0], m.m[2][1], m.m[2][2]}, t{m.m[3][0], m.m[3][1], m.m[3][2]};
    const Vec3 rows[3] = {cross(y, z), cross(z, x), cross(x, y)};
    const float det = dot(x, rows[0]);
    if (!std::isfinite(det) || det == 0.0f || !std::isfinite(1.0f / det)) return false;
    for (int r = 0; r < 3; ++r) {
        const Vec3 row = rows[r] * (1.0f / det);
        out[r * 4 + 0] = row.x;
        out[r * 4 + 1] = row.y;
        out[r * 4 + 2] = row.z;
        out[r * 4 + 3] = -dot(row, t);
        if (!finite(row) || !std::isfinite(out[r * 4 + 3])) return false;
    }
    return true;
}

void put(float out[4], Vec3 v, float w) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
    out[3] = w;
}

}  // namespace

GpuLight packLight(const RayLight& l) {
    GpuLight g{};
    const Vec3 direction = normalize(l.direction);
    Vec3 right = normalize(l.right - direction * dot(l.right, direction));
    if (!(lengthSq(right) > 0.5f)) right = normalize(std::fabs(direction.y) < 0.9f ? cross(direction, {0, 1, 0}) : cross(direction, {1, 0, 0}));
    put(g.positionRange, l.position, l.range);
    put(g.colorType, l.color, static_cast<float>(l.type));
    put(g.directionCos, direction, std::cos(l.outerAngle));
    const bool area = l.type == RayLight::Type::Rect || l.type == RayLight::Type::Disc;
    g.params[0] = area ? l.halfWidth : std::cos(l.innerAngle);
    g.params[1] = l.halfHeight;
    g.params[2] = l.type == RayLight::Type::Directional ? std::tan(std::clamp(l.size, 0.0f, 1.5f)) : l.size;
    g.params[3] = static_cast<float>((l.twoSided ? 1u : 0u) | (l.direct ? 2u : 0u) | (l.channel < 4 ? (l.channel + 1) * 4 : 0u));
    put(g.right, right, 0);
    put(g.up, cross(right, direction), 0);
    return g;
}

namespace {

// Which triangles glow, how often each is picked, and how densely that covers the material's surface. The average of the
// material's emission counts, so that the density is the same all over it and a ray that meets it can tell.
void findEmitters(RaySceneData& out) {
    std::vector<Vec3> average(out.textureLayers, Vec3{});
    const size_t texels = size_t{out.textureSize} * out.textureSize;
    std::vector<uint8_t> known(out.textureLayers, 0);
    float linear[256];
    for (int i = 0; i < 256; ++i) linear[i] = srgbToLinear(static_cast<float>(i) / 255.0f);
    bool any = false;
    for (GpuMaterial& m : out.materials) {
        Vec3 e{std::max(m.emission[0], 0.0f), std::max(m.emission[1], 0.0f), std::max(m.emission[2], 0.0f)};
        if (e.x + e.y + e.z > 0.0f && m.emissionLayer != UINT32_MAX) {
            Vec3& a = average[m.emissionLayer];
            if (!known[m.emissionLayer]) {
                known[m.emissionLayer] = 1;
                double sum[3] = {};
                const uint8_t* p = out.texels.data() + size_t{m.emissionLayer} * texels * 4;
                for (size_t i = 0; i < texels; ++i, p += 4)
                    for (int c = 0; c < 3; ++c) sum[c] += linear[p[c]];
                const double n = static_cast<double>(texels);
                a = {static_cast<float>(sum[0] / n), static_cast<float>(sum[1] / n), static_cast<float>(sum[2] / n)};
            }
            e = {e.x * a.x, e.y * a.y, e.z * a.z};
        }
        m.glowDensity = 0.2126f * e.x + 0.7152f * e.y + 0.0722f * e.z;  // its brightness, until the sum is known
        if (!std::isfinite(m.glowDensity)) m.glowDensity = 0.0f;
        any = any || m.glowDensity > 0.0f;
    }
    if (!any) return;

    std::vector<double> power;
    double total = 0.0;
    for (uint32_t i = 0; i < out.instances.size(); ++i) {
        const GpuInstance& in = out.instances[i];
        const RaySceneData::Mesh& mesh = out.meshes[out.instanceMesh[i]];
        for (uint32_t t = mesh.firstTriangle; t < mesh.firstTriangle + mesh.triangleCount; ++t) {
            const GpuTriangle& tri = out.triangles[t];
            const float brightness = out.materials[in.firstMaterial + tri.slot].glowDensity;
            if (!(brightness > 0.0f)) continue;
            const float* a = out.vertices[tri.vertices[0]].position;
            const auto edge = [&](int corner) {
                const float* b = out.vertices[tri.vertices[corner]].position;
                const Vec3 d{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
                const float* m = in.objectToWorld;
                return Vec3{m[0] * d.x + m[1] * d.y + m[2] * d.z, m[4] * d.x + m[5] * d.y + m[6] * d.z, m[8] * d.x + m[9] * d.y + m[10] * d.z};
            };
            const double p = 0.5 * std::sqrt(static_cast<double>(lengthSq(cross(edge(1), edge(2))))) * brightness;
            if (!(p > 0.0) || !std::isfinite(p)) continue;
            out.emitters.push_back({i, t, 1.0f, 0});
            power.push_back(p);
            total += p;
        }
    }
    for (GpuMaterial& m : out.materials) m.glowDensity = total > 0.0 ? static_cast<float>(m.glowDensity / total) : 0.0f;

    std::vector<uint32_t> less, more;
    const double scale = static_cast<double>(power.size()) / total;
    for (uint32_t i = 0; i < power.size(); ++i) {
        out.emitters[i].other = i;
        power[i] *= scale;
        (power[i] < 1.0 ? less : more).push_back(i);
    }
    while (!less.empty() && !more.empty()) {
        const uint32_t l = less.back(), m = more.back();
        less.pop_back();
        out.emitters[l].keep = static_cast<float>(power[l]);
        out.emitters[l].other = m;
        power[m] -= 1.0 - power[l];
        if (power[m] < 1.0) {
            more.pop_back();
            less.push_back(m);
        }
    }
}

}  // namespace

uint64_t RaySceneData::bytes() const {
    return vertices.size() * sizeof(GpuVertex) + triangles.size() * sizeof(GpuTriangle) + instances.size() * sizeof(GpuInstance) +
           materials.size() * sizeof(GpuMaterial) + lights.size() * sizeof(GpuLight) + emitters.size() * sizeof(GpuEmitter) + nodes.size() * sizeof(WideNode) + texels.size();
}

std::shared_ptr<const PreparedMesh> prepareMesh(const RayMesh& mesh, bool trees, std::string* error) {
    auto out = std::make_shared<PreparedMesh>();
    std::string why;
    buildMesh(mesh, trees, *out, why);
    if (why.empty()) return out;
    if (error) *error = std::move(why);
    return nullptr;
}

bool buildRayScene(const RaySceneDesc& desc, const RayBuildSettings& settings, RaySceneData& out, std::string* error) {
    out = {};
    const auto fail = [&](std::string why) {
        if (error) *error = std::move(why);
        out = {};
        return false;
    };
    for (size_t i = 0; i < desc.textures.size(); ++i) {
        const RayTexture& t = desc.textures[i];
        if (t.width == 0 || t.height == 0 || t.rgba.size() != size_t{t.width} * t.height * 4) return fail(std::format("texture {}: its size does not fit its pixels", i));
    }
    for (size_t i = 0; i < desc.materials.size(); ++i)
        for (const uint32_t t : {desc.materials[i].baseTexture, desc.materials[i].emissionTexture})
            if (t != kNoTexture && t >= desc.textures.size()) return fail(std::format("material {}: there is no texture {}", i, t));
    for (size_t i = 0; i < desc.instances.size(); ++i) {
        if (desc.instances[i].mesh >= desc.meshes.size()) return fail(std::format("instance {}: there is no mesh {}", i, desc.instances[i].mesh));
        for (const uint32_t m : desc.instances[i].materials)
            if (m >= desc.materials.size()) return fail(std::format("instance {}: there is no material {}", i, m));
    }

    // ---- meshes, side by side
    std::vector<BuiltMesh> built(desc.meshes.size());
    JobSystem::instance().parallelFor(built.size(), 1, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) {
            const RayMesh& m = desc.meshes[i];
            const bool ready = m.prepared && (m.prepared->trees || !settings.trees || m.prepared->triangles.empty());
            if (m.prepared && !ready) built[i].error = "it was prepared without the tree this scene needs";
            else built[i].mesh = ready ? m.prepared : prepareMesh(m, settings.trees, &built[i].error);
        }
    });
    uint64_t vertexCount = 0, triangleCount = 0, nodeCount = 0;
    for (size_t i = 0; i < built.size(); ++i) {
        if (!built[i].error.empty()) return fail(std::format("mesh {}: {}", i, built[i].error));
        vertexCount += built[i].mesh->vertices.size();
        triangleCount += built[i].mesh->triangles.size();
        nodeCount += built[i].mesh->tree.nodes.size();
    }
    if (vertexCount > UINT32_MAX || triangleCount > UINT32_MAX || nodeCount > UINT32_MAX / 5) return fail("more vertices or triangles than 32-bit numbers can count");

    // ---- instances: the ones that are something, in the order of the scene's tree
    std::vector<uint32_t> used;
    std::vector<Bounds> boxes;
    std::vector<GpuInstance> packed;
    for (uint32_t i = 0; i < desc.instances.size(); ++i) {
        const RayInstance& in = desc.instances[i];
        const PreparedMesh& mesh = *built[in.mesh].mesh;
        GpuInstance g{};
        if (mesh.triangles.empty() || !invert(in.objectToWorld, g.worldToObject)) continue;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) g.objectToWorld[r * 4 + c] = in.objectToWorld.m[c][r];
        Bounds box;
        for (int c = 0; c < 8; ++c) {
            const Vec3 p{(c & 1) ? mesh.bounds.max.x : mesh.bounds.min.x, (c & 2) ? mesh.bounds.max.y : mesh.bounds.min.y, (c & 4) ? mesh.bounds.max.z : mesh.bounds.min.z};
            const float* m = g.objectToWorld;
            box.add(Vec3{m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7], m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]});
        }
        if (!finite(box.min) || !finite(box.max)) return fail(std::format("instance {}: its place is not a number", i));
        // the corners were rounded: a little more room, so that nothing sticks out
        const Vec3 most{std::max(std::fabs(box.min.x), std::fabs(box.max.x)), std::max(std::fabs(box.min.y), std::fabs(box.max.y)), std::max(std::fabs(box.min.z), std::fabs(box.max.z))};
        box.min = box.min - most * 1e-6f;
        box.max = box.max + most * 1e-6f;
        used.push_back(i);
        boxes.push_back(box);
        packed.push_back(g);
    }
    WideBvh top;
    if (settings.trees) top = buildWideBvh(boxes, 1);
    uint32_t deepest = 0;
    for (const BuiltMesh& m : built) deepest = std::max(deepest, m.mesh->tree.depth);
    if (top.depth + deepest > kMaxDepth) return fail("the scene's tree is too deep");

    // ---- everything one after the other, with places counted from the start of the scene
    out.trees = settings.trees;
    out.vertices.reserve(vertexCount);
    out.triangles.reserve(triangleCount);
    out.nodes = std::move(top.nodes);
    out.nodes.reserve(out.nodes.size() + nodeCount);
    for (BuiltMesh& of : built) {
        const PreparedMesh& m = *of.mesh;
        RaySceneData::Mesh at;
        at.firstVertex = static_cast<uint32_t>(out.vertices.size());
        at.vertexCount = static_cast<uint32_t>(m.vertices.size());
        at.firstTriangle = static_cast<uint32_t>(out.triangles.size());
        at.triangleCount = static_cast<uint32_t>(m.triangles.size());
        at.rootNode = static_cast<uint32_t>(out.nodes.size());
        at.depth = m.tree.depth;
        out.vertices.insert(out.vertices.end(), m.vertices.begin(), m.vertices.end());
        for (GpuTriangle t : m.triangles) {
            for (uint32_t& v : t.vertices) v += at.firstVertex;
            out.triangles.push_back(t);
        }
        if (settings.trees) for (WideNode n : m.tree.nodes) {
            n.words[4] += at.rootNode;
            n.words[5] += at.firstTriangle;
            out.nodes.push_back(n);
        }
        out.meshes.push_back(at);
        of = {};
    }

    // ---- textures: only what a material uses
    std::vector<uint32_t> layerOf(desc.textures.size(), UINT32_MAX);
    std::vector<uint32_t> layers;
    const auto layer = [&](uint32_t texture) {
        if (texture == kNoTexture) return UINT32_MAX;
        if (layerOf[texture] == UINT32_MAX) {
            layerOf[texture] = static_cast<uint32_t>(layers.size());
            layers.push_back(texture);
        }
        return layerOf[texture];
    };
    std::vector<GpuMaterial> materials;
    for (const RayMaterial& m : desc.materials) {
        GpuMaterial g{};
        g.baseColor[0] = m.baseColor.x;
        g.baseColor[1] = m.baseColor.y;
        g.baseColor[2] = m.baseColor.z;
        g.emission[0] = m.emission.x;
        g.emission[1] = m.emission.y;
        g.emission[2] = m.emission.z;
        g.cutoff = m.alphaCutoff;
        g.opacity = m.opacity;
        g.flags = (m.twoSided ? 1u : 0u) | (m.alpha == RayMaterial::Alpha::Clip ? 2u : 0u) | (m.alpha == RayMaterial::Alpha::Coverage ? 4u : 0u);
        g.baseLayer = layer(m.baseTexture);
        g.emissionLayer = layer(m.emissionTexture);
        materials.push_back(g);
    }
    out.textureSize = std::max(settings.textureSize, 1u);
    out.textureLayers = static_cast<uint32_t>(layers.size());
    const size_t layerBytes = size_t{out.textureSize} * out.textureSize * 4;
    out.texels.resize(layers.size() * layerBytes);
    JobSystem::instance().parallelFor(layers.size(), 1, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) resample(desc.textures[layers[i]], out.textureSize, out.texels.data() + i * layerBytes);
    });

    // ---- the instances, each with its materials in a row (the same list is kept once)
    std::vector<uint32_t> slotsOf(desc.meshes.size(), 1);
    for (size_t i = 0; i < desc.meshes.size(); ++i)
        for (const uint32_t s : desc.meshes[i].materialSlots) slotsOf[i] = std::max(slotsOf[i], s + 1);
    std::map<std::vector<uint32_t>, uint32_t> known;
    for (size_t k = 0; k < used.size(); ++k) {
        const uint32_t at = settings.trees ? top.order[k] : static_cast<uint32_t>(k);
        const RayInstance& in = desc.instances[used[at]];
        GpuInstance g = packed[at];
        const RaySceneData::Mesh& mesh = out.meshes[in.mesh];
        g.firstTriangle = mesh.firstTriangle;
        g.rootNode = mesh.rootNode;
        std::vector<uint32_t> list(slotsOf[in.mesh], UINT32_MAX);
        for (size_t s = 0; s < list.size(); ++s)
            if (!in.materials.empty()) list[s] = in.materials[std::min(s, in.materials.size() - 1)];
        if (const auto same = known.find(list); same != known.end()) g.firstMaterial = same->second;
        else {
            g.firstMaterial = static_cast<uint32_t>(out.materials.size());
            for (const uint32_t m : list) {
                GpuMaterial white{{1, 1, 1}, 0.5f, {0, 0, 0}, 0, UINT32_MAX, UINT32_MAX, 1.0f, 0};
                out.materials.push_back(m == UINT32_MAX ? white : materials[m]);
            }
            known.emplace(list, g.firstMaterial);
        }
        for (size_t s = 0; s < list.size(); ++s)
            if (out.materials[g.firstMaterial + s].flags & 6u) g.flags |= 1u;
        if (!in.castsShadows) g.flags |= 2u;
        out.instances.push_back(g);
        out.instanceMesh.push_back(in.mesh);
        out.instanceSource.push_back(used[at]);
    }
    for (const RayLight& l : desc.lights) out.lights.push_back(packLight(l));
    out.sky = desc.sky;
    findEmitters(out);
    if (out.triangles.size() + out.emitters.size() > UINT32_MAX) return fail("more glowing triangles than 32-bit numbers can count");
    return true;
}

// ================================================================================ the walk, as in shaders/lib/me_rays.slang

namespace {

struct Ray {
    float o[3], d[3];
};

struct Space {  // a ray made ready for the boxes and triangles of one coordinate system
    float o[3], inv[3];
    int kx, ky, kz;
    float sx, sy, sz;
    uint32_t order;  // bit per axis: the ray goes to the positive side

    explicit Space(const Ray& r) {
        order = 0;
        kz = 0;
        for (int a = 0; a < 3; ++a) {
            o[a] = r.o[a];
            const float d = std::fabs(r.d[a]) > 1e-20f ? r.d[a] : std::copysign(1e-20f, r.d[a]);
            inv[a] = 1.0f / d;
            if (d > 0) order |= 1u << a;
            if (std::fabs(r.d[a]) > std::fabs(r.d[kz])) kz = a;
        }
        kx = (kz + 1) % 3;
        ky = (kx + 1) % 3;
        if (r.d[kz] < 0) std::swap(kx, ky);
        sx = r.d[kx] / r.d[kz];
        sy = r.d[ky] / r.d[kz];
        sz = 1.0f / r.d[kz];
    }
};

// Bits 31-24: child nodes hit, in the order to visit them; bits 23-0: items of the leaves hit.
uint32_t hitChildren(const WideNode& n, const Space& s, float tMin, float tMax) {
    const auto& w = n.words;
    float origin[3], step[3];
    for (int a = 0; a < 3; ++a) {
        std::memcpy(&origin[a], &w[a], 4);
        step[a] = std::ldexp(1.0f, static_cast<int8_t>(w[3] >> (8 * a)));
    }
    uint32_t hits = 0;
    for (uint32_t c = 0; c < 8; ++c) {
        const uint32_t meta = (w[6 + c / 4] >> (8 * (c % 4))) & 0xFF;
        if (!meta) continue;
        float near = tMin, far = tMax;
        for (int a = 0; a < 3; ++a) {
            const auto q = [&](int side) { return static_cast<float>((w[8 + 6 * side + 2 * a + c / 4] >> (8 * (c % 4))) & 0xFF); };
            const bool positive = (s.order >> a) & 1;
            const float base = (origin[a] - s.o[a]) * s.inv[a], scale = step[a] * s.inv[a];
            near = std::max(near, base + q(positive ? 0 : 1) * scale);
            far = std::min(far, base + q(positive ? 1 : 0) * scale);
        }
        if (near > far * 1.0000005f) continue;
        const bool node = (w[3] >> (24 + c)) & 1;
        hits |= (meta >> 5) << (node ? 24 + (c ^ s.order) : (meta & 31));
    }
    return hits;
}

bool hitTriangle(const RaySceneData& scene, uint32_t triangle, const Space& s, float tMin, float& t, float& u, float& v) {
    float p[3][3];
    for (int c = 0; c < 3; ++c) {
        const GpuVertex& x = scene.vertices[scene.triangles[triangle].vertices[c]];
        const float r[3] = {x.position[0] - s.o[0], x.position[1] - s.o[1], x.position[2] - s.o[2]};
        p[c][0] = r[s.kx] - s.sx * r[s.kz];
        p[c][1] = r[s.ky] - s.sy * r[s.kz];
        p[c][2] = s.sz * r[s.kz];
    }
    const auto edge = [](const float* a, const float* b) { return static_cast<double>(a[0]) * b[1] - static_cast<double>(a[1]) * b[0]; };
    const double e0 = edge(p[2], p[1]), e1 = edge(p[0], p[2]), e2 = edge(p[1], p[0]);
    if ((e0 < 0 || e1 < 0 || e2 < 0) && (e0 > 0 || e1 > 0 || e2 > 0)) return false;
    const double det = e0 + e1 + e2;
    if (det == 0) return false;
    const auto at = static_cast<float>((e0 * p[0][2] + e1 * p[1][2] + e2 * p[2][2]) / det);
    if (!(at >= tMin && at < t)) return false;
    t = at;
    u = static_cast<float>(e1 / det);
    v = static_cast<float>(e2 / det);
    return true;
}

}  // namespace

RayHit traceNearest(const RaySceneData& scene, Vec3 origin, Vec3 direction, float tMin, float tMax) {
    RayHit best;
    if (scene.nodes.empty()) return best;
    struct Group {
        uint32_t base, bits;
    };
    const Ray world{{origin.x, origin.y, origin.z}, {direction.x, direction.y, direction.z}};
    const Space worldSpace(world);
    Space space = worldSpace;
    Group stack[kMaxDepth + 2];
    uint32_t top = 0, enteredAt = 0;
    uint32_t inside = UINT32_MAX;  // the instance whose mesh is walked
    float t = tMax;
    Group nodes{0, 0x80000000u}, leaves{0, 0};
    while (true) {
        if (nodes.bits & 0xFF000000u) {
            const uint32_t bit = 31 - std::countl_zero(nodes.bits);
            nodes.bits &= ~(1u << bit);
            const uint32_t slot = (bit - 24) ^ space.order;
            const uint32_t child = nodes.base + std::popcount(nodes.bits & ((1u << slot) - 1) & 0xFFu);
            if (nodes.bits & 0xFF000000u) stack[top++] = nodes;
            const WideNode& n = scene.nodes[child];
            const uint32_t hits = hitChildren(n, space, tMin, t);
            nodes = {n.words[4], (hits & 0xFF000000u) | (n.words[3] >> 24)};
            leaves = {n.words[5], hits & 0xFFFFFFu};
        }
        while (leaves.bits) {
            const uint32_t bit = 31 - std::countl_zero(leaves.bits);
            leaves.bits &= ~(1u << bit);
            const uint32_t item = leaves.base + bit;
            if (inside == UINT32_MAX) {  // an instance: go on in its mesh, the rest later
                if (nodes.bits & 0xFF000000u) stack[top++] = nodes;
                if (leaves.bits) stack[top++] = leaves;
                enteredAt = top;
                inside = item;
                const GpuInstance& in = scene.instances[item];
                Ray r{};
                for (int a = 0; a < 3; ++a) {
                    const float* m = in.worldToObject + a * 4;
                    r.o[a] = m[0] * world.o[0] + m[1] * world.o[1] + m[2] * world.o[2] + m[3];
                    r.d[a] = m[0] * world.d[0] + m[1] * world.d[1] + m[2] * world.d[2];
                }
                space = Space(r);
                nodes = {in.rootNode, 0x80000000u};
                leaves = {0, 0};
            } else if (hitTriangle(scene, item, space, tMin, t, best.u, best.v)) {
                best.t = t;
                best.instance = inside;
                best.triangle = item;
            }
        }
        if (nodes.bits & 0xFF000000u) continue;
        if (inside != UINT32_MAX && top == enteredAt) {
            inside = UINT32_MAX;
            space = worldSpace;
        }
        if (top == 0) return best;
        const Group g = stack[--top];
        if (g.bits & 0xFF000000u) nodes = g;
        else {
            leaves = g;
            nodes = {0, 0};
        }
    }
}

}  // namespace me::raytracing

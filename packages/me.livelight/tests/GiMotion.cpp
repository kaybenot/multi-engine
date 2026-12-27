// Global illumination while the camera moves (docs/design/gi-in-motion.md): does the light on a wall stay what it is when the
// camera turns, walks past columns or stops? Still pictures and means over the picture do not show that. Here places in the world
// are followed: every frame says how much light each of them has, and the path tracer of me.raytracing says how much it should be.
//   gi_motion --gi screen|cache|rays|none [--quality 1|2|3|4] [--path <part of a name>] [--size <width>x<height>]
//             [--forward] [--aa none|taa|msaa2|msaa4] [--ao <intensity>] [--shaders <dir>] [--out <prefix>] [--every <n>]
//             [--truth <dir>] [--samples <paths per place>] [--ev <exposure; without it: one that shows the shade>] [--eyes] [--check]
//   gi_motion --scene <file> --path <file> --sun <x>,<y>,<z>,<light> --sky <light> ...   another scene (the format: loadScene, readPath)
//   --out: pictures (<prefix>_<path>_*.ppm): every n-th frame, the places in the last one, and the strip (see saveStrip);
//   --truth: a folder that keeps the path tracer's answers between runs;  --eyes: also what automatic exposure makes of it
//   --check: ends with 1 when a fault is found (limits: kLimits)
// Not a test of its own (minutes on a CPU driver). Light is counted in stops (1 = twice as much) or % of what a place has.
//   level     the light on the places in the picture over what it should be: at the start, lowest, highest, at the end
//   swing     how far the light on one place goes up and down during the run (over 5 frames; it should not at all)
//   flicker   the change from frame to frame, without what moves steadily, once a place was seen for 8 frames;
//             `plain`: the same picture without any GI
//   grain     how uneven the 5 x 5 pixels around a place are on a flat wall: dots, stripes, squares
//   color     how far a place's color is from what it should be, and how far it wanders (red, green or blue over the brightness)
//   edge      the light on a place in the outer tenth of the picture over that on the same place farther in
//   fresh     the light on a place in the first 3 frames it is seen, over the same place 20 frames later
//   rest      how far the light on one place goes up and down while the camera stands, from 20 frames after it stopped
//   settling  how far the light still is from where it ends: when the camera stops, 10 and 30 frames later
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

#include "DeferredLighting.h"
#include "me/assets/MeshLods.h"
#include "me/assets/Texture.h"
#include "LiveLightRendering.h"
#include "me/core/Log.h"
#include "me/raytracing/RaySceneData.h"
#include "me/raytracing/RayTracer.h"
#include "me/render/AppWindow.h"
#include "me/render/Hdr.h"
#include "me/render/SceneRenderer.h"

using namespace me;
using namespace me::raytracing;
using namespace me::render;

namespace {

constexpr float kPi = 3.14159265f;
uint32_t W = 640, H = 360;

void sink(LogLevel level, std::string_view text) {
    if (level >= LogLevel::Warn) std::printf("  log: %.*s\n", static_cast<int>(text.size()), text.data());
}
float luminance(Vec3 c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; }
template <class F>
void parallel(size_t count, const F& work) {
    std::atomic<size_t> next{0};
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < std::clamp(std::thread::hardware_concurrency(), 1u, 16u); ++t)
        threads.emplace_back([&] {
            for (size_t i; (i = next.fetch_add(4)) < count;)
                for (size_t k = i; k < std::min(i + 4, count); ++k) work(k);
        });
    for (std::thread& t : threads) t.join();
}

// ------------------------------------------------------------------------------ the scene
enum Kind : uint32_t { Wall, Cloth, Leaf, kKinds };
constexpr const char* kKindNames[kKinds] = {"walls", "cloth", "leaves"};
struct Part {
    MeshData mesh;  // in the world
    Vec3 color{0.7f, 0.7f, 0.7f};
    Kind kind = Wall;
};
struct Scene {
    std::string name;
    std::vector<Part> parts;
    Vec3 sun = normalize(Vec3{0.35f, -0.85f, -0.39f});  // where it shines
    float sunLight = 4.0f, sky = 0.7f;
};

struct Random {  // the same numbers with every standard library
    uint32_t state = 1;
    float operator()() {
        state = state * 1664525u + 1013904223u;
        const uint32_t x = (state ^ (state >> 15)) * 0x2C1B3C6Du;
        return static_cast<float>((x ^ (x >> 13)) & 0xFFFFFFu) / 16777216.0f;
    }
};
uint32_t vertex(MeshData& m, Vec3 p, Vec3 n) {
    MeshVertex v{};
    v.position[0] = p.x, v.position[1] = p.y, v.position[2] = p.z;
    v.normal[0] = n.x, v.normal[1] = n.y, v.normal[2] = n.z;
    v.color = 0xFFFFFFFFu;
    m.vertices.push_back(v);
    return static_cast<uint32_t>(m.vertices.size() - 1);
}
void quad(MeshData& m, Vec3 corner, Vec3 u, Vec3 v) {
    const Vec3 n = normalize(cross(u, v));
    const uint32_t a = vertex(m, corner, n), b = vertex(m, corner + u, n), c = vertex(m, corner + u + v, n), d = vertex(m, corner + v, n);
    for (const uint32_t i : {a, b, c, a, c, d}) m.indices.push_back(i);
}
void box(Scene& s, Vec3 lo, Vec3 hi, Vec3 color, Kind kind = Wall) {
    Part p;
    p.color = color, p.kind = kind;
    const Vec3 d = hi - lo, x{d.x, 0, 0}, y{0, d.y, 0}, z{0, 0, d.z};
    quad(p.mesh, lo, z, y), quad(p.mesh, lo + x, y, z), quad(p.mesh, lo, x, z), quad(p.mesh, lo + y, z, x), quad(p.mesh, lo, y, x), quad(p.mesh, lo + z, x, y);
    s.parts.push_back(std::move(p));
}
// A hanging cloth, 1 cm thick, in folds along `along` (its whole width) and as high as `height`, from its upper corner.
void cloth(Scene& s, Vec3 top, Vec3 along, float height, Vec3 color, float fold, float waves) {
    Part p;
    p.color = color, p.kind = Cloth;
    constexpr uint32_t kAcross = 48, kDown = 24;
    const Vec3 out = normalize(cross(along, {0, 1, 0}));
    for (const float side : {1.0f, -1.0f}) {
        const auto first = static_cast<uint32_t>(p.mesh.vertices.size());
        for (uint32_t j = 0; j <= kDown; ++j)
            for (uint32_t i = 0; i <= kAcross; ++i) {
                const float u = static_cast<float>(i) / kAcross, v = static_cast<float>(j) / kDown, a = u * waves * 2.0f * kPi, deep = fold * (0.4f + 0.6f * v);
                const Vec3 at = top + along * u + Vec3{0, -height * v, 0} + out * (std::sin(a) * deep);
                const Vec3 n = normalize(out - along * (std::cos(a) * deep * waves * 2.0f * kPi / dot(along, along)));
                vertex(p.mesh, at + n * (0.005f * side), n * side);
            }
        for (uint32_t j = 0; j < kDown; ++j)
            for (uint32_t i = 0; i < kAcross; ++i) {
                const uint32_t a = first + j * (kAcross + 1) + i, b = a + 1, c = a + kAcross + 1, d = c + 1;
                if (side > 0.0f) for (const uint32_t k : {a, b, c, b, d, c}) p.mesh.indices.push_back(k);
                else for (const uint32_t k : {a, c, b, b, c, d}) p.mesh.indices.push_back(k);
            }
    }
    // counter-clockwise from the front, whichever way `out` points
    const MeshVertex* t[3] = {&p.mesh.vertices[p.mesh.indices[0]], &p.mesh.vertices[p.mesh.indices[1]], &p.mesh.vertices[p.mesh.indices[2]]};
    const auto at = [&](int k) { return Vec3{t[k]->position[0], t[k]->position[1], t[k]->position[2]}; };
    if (dot(cross(at(1) - at(0), at(2) - at(0)), Vec3{t[0]->normal[0], t[0]->normal[1], t[0]->normal[2]}) < 0.0f)
        for (size_t i = 0; i < p.mesh.indices.size(); i += 3) std::swap(p.mesh.indices[i + 1], p.mesh.indices[i + 2]);
    s.parts.push_back(std::move(p));
}
void leaf(MeshData& m, Vec3 at, Random& random, float length) {
    const Vec3 u = normalize(Vec3{random() - 0.5f, random() - 0.7f, random() - 0.5f}), v = normalize(cross(u, Vec3{random() - 0.5f, random() - 0.5f, random() - 0.45f}));
    const Vec3 tip = u * length, half = v * (length * 0.28f);
    for (const float side : {1.0f, -1.0f}) {
        const Vec3 n = normalize(cross(tip, half)) * side, lift = n * 0.0005f;
        const uint32_t a = vertex(m, at + lift, n), b = vertex(m, at + tip * 0.5f + half + lift, n), c = vertex(m, at + tip + lift, n), d = vertex(m, at + tip * 0.5f - half + lift, n);
        if (side > 0.0f) for (const uint32_t i : {a, c, b, a, d, c}) m.indices.push_back(i);
        else for (const uint32_t i : {a, b, c, a, c, d}) m.indices.push_back(i);
    }
    // the winding follows the normal
    const size_t first = m.indices.size() - 12;
    for (size_t i = first; i < m.indices.size(); i += 3) {
        const auto p = [&](size_t k) { const float* q = m.vertices[m.indices[i + k]].position; return Vec3{q[0], q[1], q[2]}; };
        const float* n = m.vertices[m.indices[i]].normal;
        if (dot(cross(p(1) - p(0), p(2) - p(0)), Vec3{n[0], n[1], n[2]}) < 0.0f) std::swap(m.indices[i + 1], m.indices[i + 2]);
    }
}

// A sunlit courtyard between two arcades: the arcades get all their light from it, past columns, colored cloths and leaves.
// `closed`: the curtains of one are drawn but for a gap of 30 cm. Little light is left there, and what a wall gets comes from small,
// bright, colored spots: rays find them by chance.
Scene arcade(bool closed) {
    Scene s;
    s.name = closed ? "closed" : "arcade";
    const Vec3 stone{0.62f, 0.56f, 0.48f}, plaster{0.72f, 0.66f, 0.55f}, floor{0.45f, 0.42f, 0.38f}, wood{0.16f, 0.1f, 0.07f};
    const Vec3 red{0.62f, 0.05f, 0.04f}, green{0.06f, 0.4f, 0.1f}, blue{0.06f, 0.2f, 0.5f}, leaves{0.16f, 0.3f, 0.06f};
    box(s, {-15, -0.4f, -9.4f}, {15, 0, 9.4f}, floor);
    for (const float x : {-15.0f, 14.0f}) box(s, {x, 0, -9.4f}, {x + 1.0f, 11, 9.4f}, stone);
    for (const float z : {-1.0f, 1.0f}) {
        const auto slab = [&](float x0, float x1, float y0, float y1, float z0, float z1, Vec3 color) { box(s, {x0, y0, std::min(z * z0, z * z1)}, {x1, y1, std::max(z * z0, z * z1)}, color); };
        slab(-14, 14, 0, 11, 8.5f, 9.4f, stone);             // the arcade's wall
        slab(-14, 14, 4.0f, 4.4f, 4.7f, 8.5f, plaster);      // its ceiling
        slab(-14, 14, 4.4f, 11, 4.7f, 5.3f, stone);          // the front above it
        slab(-14, 14, 3.4f, 4.0f, 4.75f, 5.25f, stone);
        slab(-14, 14, 0, 0.12f, 8.44f, 8.5f, stone);         // skirting
        slab(-14, 14, 2.9f, 3.0f, 8.4f, 8.5f, stone);        // a cornice
        for (int i = 0; i < 8; ++i) {
            const float x = -12.25f + 3.5f * static_cast<float>(i);
            slab(x - 0.35f, x + 0.35f, 0, 3.4f, 4.65f, 5.35f, stone);
            slab(x - 0.45f, x + 0.45f, 3.1f, 3.4f, 4.55f, 5.45f, plaster);
            slab(x - 0.45f, x + 0.45f, 0, 0.25f, 4.55f, 5.45f, plaster);
            slab(x - 0.25f, x + 0.25f, 3.75f, 4.0f, 5.25f, 8.5f, plaster);  // a beam
        }
        for (int i = 0; i < 4; ++i) {  // doors and barred windows
            const float x = -10.5f + 7.0f * static_cast<float>(i);
            slab(x - 0.6f, x + 0.6f, 0, 2.2f, 8.42f, 8.5f, wood);
            for (const float d : {-0.75f, 0.6f}) slab(x + d, x + d + 0.15f, 0, 2.35f, 8.36f, 8.5f, plaster);
            slab(x - 0.75f, x + 0.75f, 2.2f, 2.35f, 8.36f, 8.5f, plaster);
            for (int b = 0; b < 6; ++b) slab(x + 2.9f + 0.2f * static_cast<float>(b), x + 2.93f + 0.2f * static_cast<float>(b), 1.2f, 2.4f, 8.38f, 8.41f, wood);
            for (int b = 0; b < 5; ++b) slab(x + 2.8f, x + 4.0f, 1.3f + 0.24f * static_cast<float>(b), 1.33f + 0.24f * static_cast<float>(b), 8.38f, 8.41f, wood);
        }
    }
    for (int i = 0; i < 7; ++i) {  // drawn curtains in the openings of the arcade the paths walk through
        const float x = -11.8f + 3.5f * static_cast<float>(i);
        const Vec3 color = i % 3 == 0 ? red : i % 3 == 1 ? blue : green;
        const float wide = closed ? 1.15f : 0.85f;
        cloth(s, {x, 3.4f, 5.0f}, {wide, 0, 0}, closed ? 3.3f : 3.1f, color, 0.07f, 4.0f);
        cloth(s, {x + 2.6f - wide, 3.4f, 5.0f}, {wide, 0, 0}, closed ? 3.35f : 3.1f, color, 0.07f, 4.0f);
    }
    for (int i = 0; i < 6; ++i)  // banners over the courtyard, in its shade
        cloth(s, {-9.0f + 3.5f * static_cast<float>(i), 6.8f, 4.3f}, {0.7f, 0, 0.15f}, 2.0f, i % 3 == 0 ? green : i % 3 == 1 ? red : blue, 0.05f, 2.0f);
    for (const Vec3 at : {Vec3{-6.2f, 0, 7.4f}, Vec3{-5.4f, 0, 7.7f}, Vec3{3.0f, 0, 5.9f}}) box(s, at, at + Vec3{0.6f, 0.9f, 0.6f}, {0.4f, 0.24f, 0.12f});
    Random random;
    Part tree;
    tree.color = leaves, tree.kind = Leaf;
    for (int i = 0; i < 9000; ++i) {
        const float up = random(), a = random() * 2.0f * kPi, r = std::sqrt(random()) * (0.35f + 1.1f * std::sin(kPi * std::min(up * 0.85f + 0.12f, 1.0f)));
        leaf(tree.mesh, {0.5f + r * std::cos(a), 1.0f + up * 5.5f, 2.4f + r * std::sin(a)}, random, 0.09f + 0.07f * random());
    }
    s.parts.push_back(std::move(tree));
    box(s, {0.42f, 0, 2.32f}, {0.58f, 5.5f, 2.48f}, {0.2f, 0.13f, 0.08f});
    Part ivy;
    ivy.color = leaves, ivy.kind = Leaf;
    for (const float x : {-5.25f, -1.75f, 5.25f})
        for (int i = 0; i < 1600; ++i) {
            const float side = random() * 4.0f, t = (random() - 0.5f) * 0.8f, y = 3.8f * random();
            const Vec3 at = side < 1 ? Vec3{x + t, y, 4.6f} : side < 2 ? Vec3{x + t, y, 5.4f} : side < 3 ? Vec3{x - 0.4f, y, 5.0f + t} : Vec3{x + 0.4f, y, 5.0f + t};
            leaf(ivy.mesh, at, random, 0.08f + 0.05f * random());
        }
    s.parts.push_back(std::move(ivy));
    return s;
}

// A scene file: two uint32 (meshes, objects); per mesh two uint32 (vertices, indices), six floats per vertex (position, normal) and the
// indices; per object a uint32 (its mesh) and 13 floats: position, rotation (x y z w), scale, color (linear). Little-endian.
// <file>.kinds, if there is one: a number per object, 0 wall, 1 leaves, 2 cloth.
bool loadScene(const std::string& file, Scene& s) {
    std::ifstream f(file, std::ios::binary);
    uint32_t n[2] = {};
    if (!f.read(reinterpret_cast<char*>(n), 8)) return false;
    std::vector<MeshData> meshes(n[0]);
    for (MeshData& m : meshes) {
        uint32_t c[2] = {};
        f.read(reinterpret_cast<char*>(c), 8);
        std::vector<float> v(size_t{c[0]} * 6);
        f.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(v.size() * 4));
        m.indices.resize(c[1]);
        f.read(reinterpret_cast<char*>(m.indices.data()), static_cast<std::streamsize>(m.indices.size() * 4));
        for (size_t i = 0; i < c[0]; ++i) vertex(m, {v[i * 6], v[i * 6 + 1], v[i * 6 + 2]}, {v[i * 6 + 3], v[i * 6 + 4], v[i * 6 + 5]});
    }
    parallel(meshes.size(), [&](size_t i) {  // such scenes have millions of triangles: what is smaller than a centimeter goes
        MeshData& m = meshes[i];
        for (const MeshVertex& v : m.vertices) {
            m.boundsMin = {std::min(m.boundsMin.x, v.position[0]), std::min(m.boundsMin.y, v.position[1]), std::min(m.boundsMin.z, v.position[2])};
            m.boundsMax = {std::max(m.boundsMax.x, v.position[0]), std::max(m.boundsMax.y, v.position[1]), std::max(m.boundsMax.z, v.position[2])};
        }
        buildMeshLods(m, {.thinLeaves = false, .checkPictures = false});
        for (const MeshLod& l : m.lods)
            if (l.error < 0.01f) m.indices = l.indices;
        m.lods.clear();
    });
    std::ifstream kinds(file + ".kinds");
    for (uint32_t k = 0; k < n[1]; ++k) {
        uint32_t id = 0;
        float t[13] = {};
        f.read(reinterpret_cast<char*>(&id), 4);
        f.read(reinterpret_cast<char*>(t), 52);
        if (!f || id >= meshes.size()) return false;
        Part p;
        p.mesh = meshes[id];
        const Vec3 q{t[3], t[4], t[5]};
        const auto turn = [&](Vec3 v) {
            const Vec3 u = cross(q, v) * 2.0f;
            return v + u * t[6] + cross(q, u);
        };
        for (MeshVertex& v : p.mesh.vertices) {
            const Vec3 at = turn({v.position[0] * t[7], v.position[1] * t[8], v.position[2] * t[9]}) + Vec3{t[0], t[1], t[2]};
            const Vec3 to = normalize(turn({v.normal[0] / t[7], v.normal[1] / t[8], v.normal[2] / t[9]}));
            v.position[0] = at.x, v.position[1] = at.y, v.position[2] = at.z, v.normal[0] = to.x, v.normal[1] = to.y, v.normal[2] = to.z;
        }
        p.color = {t[10], t[11], t[12]};
        int kind = 0;
        kinds >> kind;
        p.kind = kind == 1 ? Leaf : kind == 2 ? Cloth : Wall;
        s.parts.push_back(std::move(p));
    }
    s.name = std::filesystem::path(file).stem().string();
    return true;
}

// ------------------------------------------------------------------------------ the camera
struct Key {
    float frame;
    Vec3 eye;
    float yaw, pitch, fov;  // degrees; yaw 0 looks along +z, 90 along +x
};
struct Path {
    std::string name;
    std::vector<Key> keys;  // linear between them; the camera stands still from the last but one key on
    int frames() const { return static_cast<int>(keys.back().frame) + 1; }
    int stop() const {  // the first frame in which it does not move any more
        for (size_t k = keys.size() - 1; k > 0; --k)
            if (lengthSq(keys[k].eye - keys[k - 1].eye) > 1e-8f || keys[k].yaw != keys[k - 1].yaw || keys[k].pitch != keys[k - 1].pitch) return static_cast<int>(keys[k].frame) + 1;
        return 0;
    }
    Key at(float f) const {
        size_t k = 0;
        while (k + 2 < keys.size() && f >= keys[k + 1].frame) ++k;
        const Key &a = keys[k], &b = keys[std::min(k + 1, keys.size() - 1)];
        const float t = b.frame > a.frame ? std::clamp((f - a.frame) / (b.frame - a.frame), 0.0f, 1.0f) : 0.0f;
        const auto mix = [&](float x, float y) { return x + (y - x) * t; };
        return {f, a.eye + (b.eye - a.eye) * t, mix(a.yaw, b.yaw), mix(a.pitch, b.pitch), mix(a.fov, b.fov)};
    }
};
std::vector<Path> arcadePaths() {
    return {
        // from the bright courtyard to the wall behind, as fast as a player turns
        {"turn", {{0, {0.0f, 1.7f, 6.4f}, 200, 0, 60}, {4, {0.0f, 1.7f, 6.4f}, 200, 0, 60}, {34, {0.0f, 1.7f, 6.4f}, 20, 0, 60}, {110, {0.0f, 1.7f, 6.4f}, 20, 0, 60}}},
        // along the arcade, looking at its wall: the courtyard shows through one gap after another at the picture's edge
        {"columns", {{0, {-9.0f, 1.7f, 6.3f}, 62, 0, 60}, {110, {-1.6f, 1.7f, 6.3f}, 62, 0, 60}, {180, {-1.6f, 1.7f, 6.3f}, 62, 0, 60}}},
        // past the tree and the banners, which go through the picture's edges
        {"leaves", {{0, {-3.6f, 1.7f, 0.2f}, 40, 14, 60}, {60, {-2.2f, 1.7f, 0.2f}, 74, 14, 60}, {110, {-1.4f, 1.7f, 0.0f}, 30, 14, 60}, {180, {-1.4f, 1.7f, 0.0f}, 30, 14, 60}}},
    };
}
std::vector<Path> closedPaths() {
    return {
        // slowly along the dim arcade, looking down it: its wall, floor and curtains stay in the picture
        {"stroll", {{0, {9.0f, 1.7f, 7.3f}, 283, -8, 60}, {90, {6.7f, 1.7f, 7.3f}, 277, -8, 60}, {180, {6.7f, 1.7f, 7.3f}, 277, -8, 60}}},
        // the same place, turning the head
        {"glance", {{0, {4.0f, 1.7f, 6.6f}, 250, -5, 60}, {30, {4.0f, 1.7f, 6.6f}, 310, -5, 60}, {60, {4.0f, 1.7f, 6.6f}, 280, -5, 60}, {130, {4.0f, 1.7f, 6.6f}, 280, -5, 60}}},
    };
}
// A path file: a line per key with its frame, x y z, yaw, pitch and field of view (degrees).
bool readPath(const std::string& file, Path& p) {
    std::ifstream f(file);
    Key k{};
    while (f >> k.frame >> k.eye.x >> k.eye.y >> k.eye.z >> k.yaw >> k.pitch >> k.fov) p.keys.push_back(k);
    p.name = std::filesystem::path(file).stem().string();
    return p.keys.size() >= 2;
}

struct Camera {
    Vec3 eye, right, up, back;
    float tx = 1, ty = 1;
    Vec3 ray(float px, float py) const { return right * ((px / static_cast<float>(W) * 2 - 1) * tx) + up * ((1 - py / static_cast<float>(H) * 2) * ty) - back; }
    bool project(Vec3 p, float& px, float& py) const {
        const Vec3 d = p - eye;
        const float z = -dot(d, back);
        if (z < 0.05f) return false;
        px = (dot(d, right) / z / tx * 0.5f + 0.5f) * static_cast<float>(W), py = (0.5f - dot(d, up) / z / ty * 0.5f) * static_cast<float>(H);
        return px >= 3.0f && py >= 3.0f && px < static_cast<float>(W) - 3.0f && py < static_cast<float>(H) - 3.0f;
    }
};

const Vec3 kSkyColors[3] = {{0.8f, 1.0f, 1.3f}, {0.9f, 0.9f, 0.9f}, {0.3f, 0.3f, 0.3f}};
const Vec3 kSunColor{1.0f, 0.95f, 0.85f};
using Picture = std::vector<Vec3>;  // linear, in the path tracer's units

enum class Gi { None, Screen, Cache, Rays };
constexpr const char* kGiNames[] = {"none", "screen", "cache", "rays"};

struct Stage {
    AppWindow& app;
    SceneRenderer& renderer;
    PathTracer& tracer;
    std::string out, truthDir;
    uint32_t samples = 256, every = 10;
    float one = 1.0f, ev = 13.0f, ao = 0.0f;
    int frame = 0;

    SceneView look(const Key& k, const Scene& s, Gi gi) const {
        SceneView v;
        const float yaw = k.yaw * kPi / 180.0f, pitch = k.pitch * kPi / 180.0f;
        v.cameraPosition = k.eye;
        v.view = lookAt(k.eye, k.eye + Vec3{std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)}, {0, 1, 0});
        v.fovY = k.fov * kPi / 180.0f;
        v.farPlane = 300.0f;
        v.projection = perspective(v.fovY, static_cast<float>(W) / static_cast<float>(H), v.nearPlane, v.farPlane);
        v.drawGrid = false;
        v.environment.exposure.mode = 0;
        v.environment.exposure.fixedEV = ev;
        v.environment.tonemapping.mode = 0;
        v.environment.bloom.intensity = 0.0f;
        v.environment.ssgi.enabled = gi == Gi::Screen ? 1 : 0;
        v.environment.surfaceCache.enabled = gi == Gi::Cache ? 1 : 0;
        v.environment.liveLight.enabled = gi == Gi::Rays ? 1 : 0;
        v.environment.ambientOcclusion.intensity = gi == Gi::None ? 0.0f : ao;
        SceneLighting& l = v.lighting;
        l.sunDirection = s.sun * -1.0f;
        l.sunColor[0] = kSunColor.x, l.sunColor[1] = kSunColor.y, l.sunColor[2] = kSunColor.z;
        l.sunCastShadows = true;
        l.sunIntensity = 10000.0f * s.sunLight;
        l.ambientIntensity = 10000.0f * s.sky;
        float* const colors[3] = {l.ambientSky, l.ambientEquator, l.ambientGround};
        for (int c = 0; c < 3; ++c) colors[c][0] = kSkyColors[c].x, colors[c][1] = kSkyColors[c].y, colors[c][2] = kSkyColors[c].z;
        return v;
    }
    static Camera cameraOf(const SceneView& v) {
        const Mat4& m = v.view;
        Camera c;
        c.eye = v.cameraPosition;
        c.right = {m.m[0][0], m.m[1][0], m.m[2][0]}, c.up = {m.m[0][1], m.m[1][1], m.m[2][1]}, c.back = {m.m[0][2], m.m[1][2], m.m[2][2]};
        c.ty = std::tan(v.fovY * 0.5f), c.tx = c.ty * static_cast<float>(W) / static_cast<float>(H);
        return c;
    }
    void render(SceneView& view, const std::vector<DrawItem>& items, bool cut = false) {
        view.cut = cut;
        view.time = static_cast<float>(frame++) / 60.0f;
        view.deltaTime = 1.0f / 60.0f;
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { renderer.render(cmd, index, view, items); });
    }
    float gain() const { return one * std::exp2(13.5f - ev); }  // what the light 1 on white shows
    // Half floats, as an HDR display gets them: a wall in the dark is only a few of an ordinary picture's 255 steps.
    Picture read() const {
        rhi::Device& device = app.device();
        const size_t bytes = size_t{W} * H * 4 * sizeof(uint16_t);
        const rhi::Buffer buffer = device.createBuffer({bytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "GI in motion"});
        device.waitIdle();
        device.immediate([&](rhi::CommandList& cmd) {
            const rhi::Texture image = renderer.colorImage();
            rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferSrc, rhi::stage::AllCommands, rhi::access::MemoryWrite, rhi::stage::Copy, rhi::access::TransferRead);
            rhi::BufferTextureCopy copy;
            copy.texture.width = W, copy.texture.height = H;
            cmd.copyTextureToBuffer(image, rhi::Layout::TransferSrc, buffer, std::span<const rhi::BufferTextureCopy>(&copy, 1));
            rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::TransferSrc, rhi::Layout::ShaderReadOnly, rhi::stage::Copy, 0, rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
        });
        device.invalidate(buffer, 0, bytes);
        std::vector<uint16_t> halves(bytes / sizeof(uint16_t));
        std::memcpy(halves.data(), device.mapped(buffer), bytes);
        device.destroyBuffer(buffer);
        Picture p(size_t{W} * H);
        const auto linear = [&](size_t i) { return srgbToLinear(halfToFloat(halves[i])) / gain(); };
        for (size_t i = 0; i < p.size(); ++i) p[i] = {linear(i * 4), linear(i * 4 + 1), linear(i * 4 + 2)};
        return p;
    }
    void save(const std::string& name, const Picture& p, uint32_t w, uint32_t h, float shown) const {
        if (out.empty()) return;
        std::ofstream f(out + "_" + name + ".ppm", std::ios::binary);
        f << "P6\n" << w << " " << h << "\n255\n";
        std::string bytes;
        for (const Vec3& c : p)
            for (const float v : {c.x, c.y, c.z}) bytes.push_back(static_cast<char>(static_cast<uint8_t>(std::clamp(linearToSrgb(std::min(v * shown, 1.0f)), 0.0f, 1.0f) * 255.0f + 0.5f)));
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
};

// What a white surface shows in the light 1.
bool calibrate(Stage& s) {
    Scene open;
    open.sunLight = 0.0f, open.sky = 1.0f;
    box(open, {-30, -1, -30}, {30, 0, 30}, {1, 1, 1});
    DrawItem ground;
    ground.instance.position[1] = -1.0f;
    ground.instance.scale[0] = ground.instance.scale[2] = 60.0f;
    ground.instance.tint = packTint(1, 1, 1);
    s.ev = 13.5f;
    SceneView v = s.look({0, {0, 3, 0}, 0, -45, 60}, open, Gi::None);
    for (int k = 0; k < 3; ++k) v.lighting.ambientSky[k] = v.lighting.ambientEquator[k] = v.lighting.ambientGround[k] = 1.0f;
    for (int round = 0; round < 2; ++round) {
        for (int f = 0; f < 6; ++f) s.render(v, {ground}, f == 0);
        s.app.device().waitPipelines();
    }
    const auto middle = [&] { return luminance(s.read()[size_t{H / 2} * W + W / 2]); };
    s.one = 1.0f;
    s.one = middle();
    if (s.one < 0.01f) return false;
    // the same light has to be read in a picture 4 and 8 stops darker, or dark places cannot be judged
    for (const float darker : {4.0f, 8.0f}) {
        s.ev = 13.5f + darker;
        v.environment.exposure.fixedEV = s.ev;
        for (int f = 0; f < 3; ++f) s.render(v, {ground}, f == 0);
        const float light = middle();
        std::printf("the light 1 read %.0f stops darker: %.3f\n", darker, light);
        if (std::abs(light - 1.0f) > 0.05f) return false;
    }
    return true;
}

// ------------------------------------------------------------------------------ the places
struct Place {
    Vec3 at, normal;
    uint32_t kind = 0;
    uint32_t wide = 0;  // the same flat surface 30 cm around
    Vec3 color, light;  // of the surface; what it should give back, over its color
};
struct Followed {
    std::vector<Place> places;
    std::vector<float> seen;  // places x frames x 2: where it is in the picture; -1: not in it, covered, or too near an outline
};

RaySceneDesc describe(const Scene& s) {
    RaySceneDesc d;
    d.sky = {kSkyColors[0] * s.sky, kSkyColors[1] * s.sky, kSkyColors[2] * s.sky};
    if (s.sunLight > 0.0f) d.lights.push_back({.type = RayLight::Type::Directional, .direction = s.sun, .color = kSunColor * s.sunLight, .size = 0.005f});
    for (const Part& p : s.parts) {
        RayMesh m;
        for (const MeshVertex& v : p.mesh.vertices) m.positions.push_back({v.position[0], v.position[1], v.position[2]}), m.normals.push_back({v.normal[0], v.normal[1], v.normal[2]});
        m.indices = p.mesh.indices;
        const auto i = static_cast<uint32_t>(d.meshes.size());
        d.meshes.push_back(std::move(m));
        d.instances.push_back({i, Mat4::identity(), {i}});
        d.materials.push_back({.baseColor = p.color, .twoSided = true});
    }
    return d;
}

// Places all over what the path shows, out of the sun; when each can be seen; and what the path tracer says about them.
Followed follow(const Stage& s, const Scene& scene, const Path& path) {
    Followed out;
    const int frames = path.frames();
    char key[160];
    uint64_t hash = 1469598103934665603ull;
    const auto add = [&](const void* data, size_t bytes) { for (size_t i = 0; i < bytes; ++i) hash = (hash ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ull; };
    for (const Key& k : path.keys) add(&k, sizeof(k));
    for (const Part& p : scene.parts) add(p.mesh.vertices.data(), std::min<size_t>(p.mesh.vertices.size(), 64) * sizeof(MeshVertex)), add(&p.color, sizeof(p.color));
    add(&scene.sun, sizeof(scene.sun)), add(&scene.sunLight, 4), add(&scene.sky, 4);
    std::snprintf(key, sizeof(key), "%s_%s_%ux%u_%u_%016llx.v3", scene.name.c_str(), path.name.c_str(), W, H, s.samples, static_cast<unsigned long long>(hash));
    const std::string file = s.truthDir.empty() ? std::string() : s.truthDir + "/" + key;
    if (std::ifstream in(file, std::ios::binary); !file.empty() && in) {
        uint32_t n = 0;
        in.read(reinterpret_cast<char*>(&n), 4);
        out.places.resize(n), out.seen.resize(size_t{n} * static_cast<size_t>(frames) * 2);
        in.read(reinterpret_cast<char*>(out.places.data()), static_cast<std::streamsize>(n * sizeof(Place)));
        if (in.read(reinterpret_cast<char*>(out.seen.data()), static_cast<std::streamsize>(out.seen.size() * 4))) return out;
        out = {};
    }
    const auto start = std::chrono::steady_clock::now();
    const RaySceneDesc desc = describe(scene);
    std::string error;
    RaySceneData cast, data;
    if (!buildRayScene(desc, {}, cast, &error) || !buildRayScene(desc, {.trees = s.tracer.needsTrees()}, data, &error)) {
        std::printf("  %s\n", error.c_str());
        return out;
    }
    const auto hitAt = [&](const Camera& c, float px, float py, Vec3& p, Vec3& n, uint32_t& part) {
        const Vec3 d = normalize(c.ray(px, py));
        const RayHit hit = traceNearest(cast, c.eye, d);
        if (hit.t < 0.0f) return false;
        part = cast.instanceSource[hit.instance];
        p = c.eye + d * hit.t;
        const auto corner = [&](int k) { const float* q = cast.vertices[cast.triangles[hit.triangle].vertices[k]].position; return Vec3{q[0], q[1], q[2]}; };
        n = normalize(cross(corner(1) - corner(0), corner(2) - corner(0)));
        if (dot(n, d) > 0.0f) n = n * -1.0f;
        return true;
    };
    const auto sunny = [&](Vec3 p, Vec3 n) {
        if (scene.sunLight <= 0.0f || dot(n, scene.sun) >= 0.0f) return false;
        const Vec3 u = normalize(cross(std::abs(n.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0}, n)), v = cross(n, u);
        for (const Vec3 o : {Vec3{}, u * 0.12f, u * -0.12f, v * 0.12f, v * -0.12f})
            if (traceNearest(cast, p + n * 0.003f + o, scene.sun * -1.0f).t < 0.0f) return true;
        return false;
    };
    // a grid over every 6th picture; places next to one that is there already are left out
    std::unordered_set<uint64_t> taken;
    size_t count[kKinds] = {};
    constexpr size_t kMost = 2500;
    constexpr uint32_t kGrid = 10;
    for (int f = 0; f < frames; f += 6) {
        const Camera c = Stage::cameraOf(s.look(path.at(static_cast<float>(f)), scene, Gi::None));
        std::vector<Place> found(size_t{W / kGrid} * (H / kGrid));
        std::vector<uint8_t> good(found.size(), 0);
        parallel(found.size(), [&](size_t i) {
            Place& p = found[i];
            uint32_t part = 0;
            const uint32_t gx = static_cast<uint32_t>(i) % (W / kGrid), gy = static_cast<uint32_t>(i) / (W / kGrid);
            if (!hitAt(c, static_cast<float>(gx * kGrid) + 5.0f + static_cast<float>(f % 5), static_cast<float>(gy * kGrid) + 5.0f, p.at, p.normal, part)) return;
            p.kind = scene.parts[part].kind, p.color = scene.parts[part].color;
            p.at = p.at + p.normal * 0.0005f;
            good[i] = luminance(p.color) > 0.01f && !sunny(p.at, p.normal) ? 1 : 0;
            if (!good[i] || p.kind != Wall) return;
            const Vec3 u = normalize(cross(std::abs(p.normal.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0}, p.normal)), v = cross(p.normal, u);
            p.wide = 1;
            for (const Vec3 o : {u, u * -1.0f, v, v * -1.0f, u + v, u - v, v - u, (u + v) * -1.0f}) {
                const RayHit back = traceNearest(cast, p.at + o * 0.15f + p.normal * 0.15f, p.normal * -1.0f);
                if (std::abs(back.t - 0.15f) > 0.004f) p.wide = 0;
            }
        });
        for (size_t i = 0; i < found.size(); ++i) {
            if (!good[i] || count[found[i].kind] >= kMost) continue;
            const float cell = found[i].kind == Wall ? 0.12f : 0.04f;
            const auto q = [&](float x) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(x / cell)) & 0xFFFFF); };
            if (!taken.insert(q(found[i].at.x) << 40 | q(found[i].at.y) << 20 | q(found[i].at.z)).second) continue;
            ++count[found[i].kind];
            out.places.push_back(found[i]);
        }
    }
    const size_t n = out.places.size();
    out.seen.assign(n * static_cast<size_t>(frames) * 2, -1.0f);
    std::vector<Camera> cameras;
    for (int f = 0; f < frames; ++f) cameras.push_back(Stage::cameraOf(s.look(path.at(static_cast<float>(f)), scene, Gi::None)));
    parallel(n, [&](size_t i) {
        const Place& p = out.places[i];
        for (int f = 0; f < frames; ++f) {
            const Camera& c = cameras[static_cast<size_t>(f)];
            float px = 0, py = 0;
            if (dot(c.eye - p.at, p.normal) <= 0.0f || !c.project(p.at, px, py)) continue;
            // the pixels read later show this surface alone: 3 x 3, on leaves the four around the place
            const float r = p.kind == Leaf ? 0.75f : 1.6f, far = std::sqrt(lengthSq(p.at - c.eye));
            bool clear = true;
            for (const auto& [dx, dy] : {std::pair{0.0f, 0.0f}, std::pair{-r, -r}, std::pair{r, -r}, std::pair{-r, r}, std::pair{r, r}}) {
                const Vec3 d = c.ray(px + dx, py + dy), e = p.at - c.eye;
                const float length = std::sqrt(lengthSq(d)), facing = dot(d, p.normal);
                if (facing >= 0.0f) { clear = false; break; }
                const float plane = dot(e, p.normal) / facing * length;  // where the ray meets the surface, were it flat
                const RayHit hit = traceNearest(cast, c.eye, d * (1.0f / length));
                clear = hit.t >= 0.0f && std::abs(hit.t - plane) < 0.004f + 0.004f * far + (p.kind == Wall ? 0.0f : 0.02f);
                if (!clear) break;
            }
            if (clear) out.seen[(i * static_cast<size_t>(frames) + static_cast<size_t>(f)) * 2] = px, out.seen[(i * static_cast<size_t>(frames) + static_cast<size_t>(f)) * 2 + 1] = py;
        }
    });
    std::vector<Receiver> receivers;
    for (size_t i = 0; i < n; ++i) receivers.push_back({out.places[i].at + out.places[i].normal * 0.002f, Receiver::Kind::Surface, out.places[i].normal, static_cast<uint32_t>(i)});
    const auto traced = s.tracer.createScene(std::move(data), &error);
    auto job = traced && n > 0 ? s.tracer.createJob(traced, receivers, {.samples = s.samples, .bounces = 12, .portionMs = 100}, &error) : nullptr;
    if (!job) {
        std::printf("  %s\n", error.c_str());
        return {};
    }
    job->finish();
    const auto results = job->results();
    // where little light comes from small bright spots a place alone stays noisy for a long time: the mean over its surface around it
    parallel(n, [&](size_t i) {
        const Place& p = out.places[i];
        const float wide = p.kind == Wall ? 0.3f : p.kind == Cloth ? 0.15f : 0.02f;
        Vec3 sum{};
        float weights = 0.0f;
        for (size_t k = 0; k < n; ++k) {
            const Vec3 d = out.places[k].at - p.at;
            const float far = lengthSq(d) / (wide * wide);
            if (far >= 1.0f || dot(out.places[k].normal, p.normal) < 0.95f || std::abs(dot(d, p.normal)) > 0.02f) continue;
            sum = sum + results[k].light * (1.0f - far), weights += 1.0f - far;
        }
        out.places[i].light = sum * (1.0f / weights);
    });
    std::printf("  %zu walls, %zu cloths, %zu leaves followed; path traced in %.0f s\n", count[Wall], count[Cloth], count[Leaf], std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    if (!file.empty()) {
        std::ofstream o(file, std::ios::binary);
        const auto m = static_cast<uint32_t>(n);
        o.write(reinterpret_cast<const char*>(&m), 4);
        o.write(reinterpret_cast<const char*>(out.places.data()), static_cast<std::streamsize>(n * sizeof(Place)));
        o.write(reinterpret_cast<const char*>(out.seen.data()), static_cast<std::streamsize>(out.seen.size() * 4));
    }
    return out;
}

// ------------------------------------------------------------------------------ a run
struct Run {
    std::vector<Vec3> light;   // places x frames: over the surface's color; x < 0: not seen
    std::vector<float> grain;  // places x frames: % of the light; < 0: not measured
    Picture last;
    std::vector<float> eyes;  // with automatic exposure: stops it opens over the fixed one
};
// Which places the run can measure: those that get light at all, and not so much that the picture would show plain white.
bool measured(const Stage& s, const Place& p) {
    const Vec3 shown = Vec3{p.light.x * p.color.x, p.light.y * p.color.y, p.light.z * p.color.z} * s.gain();
    return luminance(shown) > 0.002f && std::max({shown.x, shown.y, shown.z}) < 0.6f;
}
Run play(Stage& s, const Scene& scene, const std::vector<DrawItem>& items, const Path& path, const Followed& what, Gi gi, bool eyes, const std::string& name) {
    const int frames = path.frames();
    const size_t n = what.places.size(), all = static_cast<size_t>(frames);
    Run run;
    run.light.assign(n * all, {-1, -1, -1});
    run.grain.assign(n * all, -1.0f);
    std::vector<Picture> fixed;
    for (const bool automatic : {false, true}) {
        if (automatic && !eyes) break;
        const auto view = [&](int f) {
            SceneView v = s.look(path.at(static_cast<float>(f)), scene, gi);
            if (automatic) v.environment.exposure.mode = 1;
            return v;
        };
        for (int f = 0; f < 4; ++f) {
            SceneView v = view(0);
            s.render(v, items, f == 0);
        }
        s.app.device().waitPipelines();
        for (int f = 0; f < (gi == Gi::None ? 4 : 120); ++f) {
            SceneView v = view(0);
            s.render(v, items, f == 0);
        }
        for (int f = 0; f < frames; ++f) {
            SceneView v = view(f);
            s.render(v, items);
            Picture p = s.read();
            if (automatic) {  // how much brighter than at the fixed exposure
                std::vector<float> ratio;
                const float low = 0.02f / s.gain(), high = 0.8f / s.gain();
                for (size_t i = 0; i < p.size(); i += 7) {
                    const float a = luminance(p[i]), b = luminance(fixed[static_cast<size_t>(f)][i]);
                    if (a > low && a < high && b > low && b < high) ratio.push_back(std::log2(a / b));
                }
                std::sort(ratio.begin(), ratio.end());
                run.eyes.push_back(ratio.empty() ? run.eyes.empty() ? 0.0f : run.eyes.back() : ratio[ratio.size() / 2]);
                if (f % static_cast<int>(s.every) == 0) s.save(name + "_eyes" + std::to_string(1000 + f).substr(1), p, W, H, s.gain());
                continue;
            }
            for (size_t i = 0; i < n; ++i) {
                const float px = what.seen[(i * all + static_cast<size_t>(f)) * 2], py = what.seen[(i * all + static_cast<size_t>(f)) * 2 + 1];
                if (px < 0.0f || !measured(s, what.places[i])) continue;
                Vec3 sum{};
                if (what.places[i].kind == Leaf) {
                    const auto ix = static_cast<uint32_t>(px - 0.5f), iy = static_cast<uint32_t>(py - 0.5f);
                    const float ax = px - 0.5f - static_cast<float>(ix), ay = py - 0.5f - static_cast<float>(iy);
                    sum = (p[size_t{iy} * W + ix] * (1 - ax) + p[size_t{iy} * W + ix + 1] * ax) * (1 - ay) + (p[size_t{iy + 1} * W + ix] * (1 - ax) + p[size_t{iy + 1} * W + ix + 1] * ax) * ay;
                }
                else
                    for (int k = 0; k < 9; ++k) sum = sum + p[(static_cast<size_t>(py) + static_cast<size_t>(k / 3) - 1) * W + static_cast<size_t>(px) + static_cast<size_t>(k % 3) - 1] * (1.0f / 9.0f);
                if (what.places[i].kind == Wall && what.places[i].wide) {  // what is left of 5 x 5 pixels without their mean and slopes
                    float v[25], mean = 0.0f, dx = 0.0f, dy = 0.0f, rest = 0.0f;
                    for (int k = 0; k < 25; ++k) {
                        v[k] = luminance(p[(static_cast<size_t>(py) + static_cast<size_t>(k / 5) - 2) * W + static_cast<size_t>(px) + static_cast<size_t>(k % 5) - 2]);
                        mean += v[k] / 25.0f, dx += v[k] * static_cast<float>(k % 5 - 2) / 50.0f, dy += v[k] * static_cast<float>(k / 5 - 2) / 50.0f;
                    }
                    for (int k = 0; k < 25; ++k) {
                        const float d = v[k] - mean - dx * static_cast<float>(k % 5 - 2) - dy * static_cast<float>(k / 5 - 2);
                        rest += d * d / 25.0f;
                    }
                    run.grain[i * all + static_cast<size_t>(f)] = 100.0f * std::sqrt(rest) / std::max(mean, 1e-6f);
                }
                const Vec3 c = what.places[i].color;
                constexpr float kShine = 0.04f;  // what every surface mirrors besides its color, about as much light as it gets
                run.light[i * all + static_cast<size_t>(f)] = {sum.x / (c.x + kShine), sum.y / (c.y + kShine), sum.z / (c.z + kShine)};
            }
            if (f % static_cast<int>(s.every) == 0 || f + 1 == frames) s.save(name + "_" + std::to_string(1000 + f).substr(1), p, W, H, s.gain());
            run.last = p;
            if (eyes) fixed.push_back(std::move(p));
        }
    }
    return run;
}

float quantile(std::vector<float> v, float q) {
    if (v.empty()) return 0.0f;
    const auto k = static_cast<size_t>(q * static_cast<float>(v.size() - 1) + 0.5f);
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
    return v[k];
}
struct Spread {
    std::vector<float> v;
    float middle() const { return quantile(v, 0.5f); }
    float tenth() const { return quantile(v, 0.9f); }
};

// A row for every place, a column for every frame. Middle gray: the light is right. Darker, brighter (an eighth of the range is a stop)
// or tinted: it is not. Black: not seen.
// Walls first, then cloths, then leaves (a blue line between), each from the darkest to the brightest place. A steady picture has
// rows of one color; flicker is grain along a row, a dimming picture a dark column.
void saveStrip(const Stage& s, const std::string& name, const Followed& what, const Run& run, size_t frames) {
    Picture out;
    const uint32_t wide = 6;
    for (uint32_t kind = 0; kind < kKinds; ++kind) {
        std::vector<std::pair<float, size_t>> order;
        for (size_t i = 0; i < what.places.size(); ++i) {
            size_t seen = 0;
            for (size_t f = 0; f < frames; ++f) seen += run.light[i * frames + f].x >= 0.0f ? 1 : 0;
            if (what.places[i].kind == kind && seen * 4 >= frames) order.push_back({luminance(what.places[i].light), i});
        }
        std::sort(order.begin(), order.end());
        const size_t rows = std::min<size_t>(order.size(), 300);
        for (size_t r = 0; r < rows; ++r) {
            const size_t i = order[r * order.size() / rows].second;
            for (size_t f = 0; f < frames * wide; ++f) {
                const Vec3 l = run.light[i * frames + f / wide], t = what.places[i].light;
                const float floor = 0.02f * luminance(t);
                const auto shade = [&](float is, float should) { return srgbToLinear(std::clamp(0.5f + 0.125f * std::log2(std::max(is, 1e-6f) / std::max(should, floor)), 0.05f, 1.0f)); };
                out.push_back(l.x < 0.0f ? Vec3{} : Vec3{shade(l.x, t.x), shade(l.y, t.y), shade(l.z, t.z)});
            }
        }
        for (size_t f = 0; f < frames * wide * 3; ++f) out.push_back({0, 0, 1});
    }
    const auto w = static_cast<uint32_t>(frames * wide);
    s.save(name + "_strip", out, w, static_cast<uint32_t>(out.size() / w), 1.0f);
}

struct Limits {
    float low = 1.0f, high = 1.0f;  // stops the picture's level may be under / over what it should be
    float swing = 0.5f;             // stops, a typical place
    float flicker = 2.0f;           // % a frame, a tenth of the places more than that; without what `plain` has
    float grain = 2.0f;             // %, a tenth of the places more than that; without what `plain` has
    float color = 6.0f;             // %, how far a tenth of the places wander
    float edge = 0.25f;             // stops
    float rest = 0.15f;             // stops, a tenth of the places
    float colorOff = 25.0f;         // %, a tenth of the walls
    float settled = 0.25f;          // stops, half a second after the camera stopped, a tenth of the places
};
constexpr Limits kLimits;

int judge(const Stage& s, const Path& path, const Followed& what, const Run& plain, const Run& run, const std::string& name) {
    const auto frames = static_cast<size_t>(path.frames());
    const size_t stop = std::min(static_cast<size_t>(path.stop()), frames - 1);
    int faults = 0;
    const auto fault = [&](const char* kind, const char* text, float is, float limit, const char* unit) {
        ++faults;
        std::printf("  FAULT  %s: %s %.2f %s, at most %.2f\n", kind, text, static_cast<double>(is), unit, static_cast<double>(limit));
    };
    std::vector<float> level;
    for (uint32_t kind = 0; kind < kKinds; ++kind) {
        std::vector<Spread> perFrame(frames);
        Spread swing, flicker, flickerPlain, grain, grainPlain, off, wander, edge, fresh, rest, after[3];
        size_t used = 0;
        for (size_t i = 0; i < what.places.size(); ++i) {
            const Place& p = what.places[i];
            if (p.kind != kind) continue;
            const float should = std::max(luminance(p.light), 1e-4f);
            const auto at = [&](const Run& r, size_t f) { return r.light[i * frames + f]; };
            const auto seen = [&](size_t f) { return f < frames && run.light[i * frames + f].x >= 0.0f; };
            const auto stops = [&](size_t f) { return std::log2(std::max(luminance(at(run, f)) / should, 1.0f / 64.0f)); };
            size_t count = 0;
            for (size_t f = 0; f < frames; ++f)
                if (seen(f)) perFrame[f].v.push_back(stops(f)), ++count;
            if (count < 12) continue;
            ++used;
            // up and down, over 5 frames in a row
            float lo = 1e9f, hi = -1e9f, restLo = 1e9f, restHi = -1e9f;
            Vec3 chromaSum{};
            std::vector<Vec3> chroma;
            for (size_t f = 0; f + 4 < frames; ++f) {
                Vec3 sum{};
                bool whole = true;
                for (size_t k = 0; k < 5 && whole; ++k) {
                    whole = seen(f + k);
                    if (whole) sum = sum + at(run, f + k) * 0.2f;
                }
                if (!whole) continue;
                const float x = std::log2(std::max(luminance(sum) / should, 1.0f / 64.0f));
                lo = std::min(lo, x), hi = std::max(hi, x);
                if (f >= stop + 20) restLo = std::min(restLo, x), restHi = std::max(restHi, x);
                chroma.push_back(sum * (1.0f / std::max(luminance(sum), 1e-5f)));
                chromaSum = chromaSum + chroma.back();
            }
            if (hi >= lo) swing.v.push_back(hi - lo);
            if (restHi >= restLo) rest.v.push_back(restHi - restLo);
            // color: red, green and blue over the brightness
            if (!chroma.empty() && p.light.x + p.light.y + p.light.z > 0.0f) {
                const Vec3 mean = chromaSum * (1.0f / static_cast<float>(chroma.size())), right = p.light * (1.0f / should);
                const auto distance = [](Vec3 a, Vec3 b) { return std::max({std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z)}) * 100.0f; };
                off.v.push_back(distance(mean, right));
                float sum = 0.0f;
                for (const Vec3& c : chroma) sum += distance(c, mean);
                wander.v.push_back(sum / static_cast<float>(chroma.size()));
            }
            // from frame to frame
            for (const Run* r : {&run, &plain}) {
                float sum = 0.0f, mean = 0.0f, n = 0.0f, uneven = 0.0f, unevenN = 0.0f;
                size_t age = 0;
                for (size_t f = 1; f + 1 < frames; ++f) {
                    age = seen(f - 1) ? age + 1 : 0;
                    if (age < 8 || !seen(f) || !seen(f + 1)) continue;
                    if (const float g = r->grain[i * frames + f]; g >= 0.0f) uneven += g, unevenN += 1.0f;
                    const float a = luminance(at(*r, f - 1)), b = luminance(at(*r, f)), c = luminance(at(*r, f + 1));
                    sum += std::abs(b - 0.5f * (a + c)), mean += b, n += 1.0f;
                }
                if (n >= 8.0f) (r == &run ? flicker : flickerPlain).v.push_back(100.0f * sum / std::max(mean, 1e-6f));
                if (unevenN >= 8.0f) (r == &run ? grain : grainPlain).v.push_back(uneven / unevenN);
            }
            // near the edge against farther in, and just come into view against later
            float in = 0, out = 0, inN = 0, outN = 0;
            for (size_t f = 0; f < stop; ++f) {
                if (!seen(f)) continue;
                const float x = what.seen[(i * frames + f) * 2] / static_cast<float>(W), y = what.seen[(i * frames + f) * 2 + 1] / static_cast<float>(H);
                const float d = std::min({x, y, 1 - x, 1 - y});
                if (d < 0.1f) out += stops(f), outN += 1;
                else if (d > 0.2f) in += stops(f), inN += 1;
            }
            if (inN >= 3 && outN >= 3) edge.v.push_back(out / outN - in / inN);
            for (size_t f = 1; f + 22 < frames; ++f)
                if (!seen(f - 1) && seen(f) && seen(f + 1) && seen(f + 2) && seen(f + 20) && seen(f + 21) && seen(f + 22)) {
                    fresh.v.push_back((stops(f) + stops(f + 1) + stops(f + 2) - stops(f + 20) - stops(f + 21) - stops(f + 22)) / 3.0f);
                    break;
                }
            // once the camera stands
            const auto end = [&]() { return (stops(frames - 1) + stops(frames - 2) + stops(frames - 3)) / 3.0f; };
            constexpr size_t kLater[3] = {0, 10, 30};
            if (seen(frames - 1) && seen(frames - 2) && seen(frames - 3))
                for (size_t k = 0; k < 3; ++k)
                    if (stop + kLater[k] + 3 < frames && seen(stop + kLater[k])) after[k].v.push_back(std::abs(stops(stop + kLater[k]) - end()));
        }
        if (used < 20) continue;
        // the picture's level, from frames with enough places in them
        size_t first = frames, last = 0, low = 0, high = 0;
        std::vector<float> l(frames, 0.0f);
        for (size_t f = 0; f < frames; ++f) {
            if (perFrame[f].v.size() < 20) continue;
            l[f] = perFrame[f].middle();
            if (first == frames) first = low = high = f;
            last = f;
            if (l[f] < l[low]) low = f;
            if (l[f] > l[high]) high = f;
        }
        const char* const k = kKindNames[kind];
        const auto d = [](float x) { return static_cast<double>(x); };
        std::printf("  %-6s %5zu places  level %+.2f, lowest %+.2f (frame %zu), highest %+.2f (frame %zu), end %+.2f stops\n", k, used, d(l[first]), d(l[low]), low, d(l[high]), high, d(l[last]));
        std::printf("         swing %.2f, a tenth over %.2f stops;  rest %.2f, a tenth over %.2f stops;  flicker %.2f, a tenth over %.2f %% (plain %.2f, %.2f)\n", d(swing.middle()), d(swing.tenth()), d(rest.middle()), d(rest.tenth()), d(flicker.middle()), d(flicker.tenth()),
                    d(flickerPlain.middle()), d(flickerPlain.tenth()));
        if (kind == Wall) std::printf("         grain %.2f, a tenth over %.2f %% (plain %.2f, %.2f; %zu places)\n", d(grain.middle()), d(grain.tenth()), d(grainPlain.middle()), d(grainPlain.tenth()), grain.v.size());
        std::printf("         color off by %.1f, a tenth over %.1f %%;  wanders %.1f, a tenth over %.1f %%\n", d(off.middle()), d(off.tenth()), d(wander.middle()), d(wander.tenth()));
        std::printf("         edge %+.2f stops (%zu places);  fresh %+.2f stops (%zu);  settling %.2f, %.2f, %.2f, a tenth over %.2f, %.2f, %.2f stops\n", d(edge.middle()), edge.v.size(), d(fresh.middle()), fresh.v.size(),
                    d(after[0].middle()), d(after[1].middle()), d(after[2].middle()), d(after[0].tenth()), d(after[1].tenth()), d(after[2].tenth()));
        if (kind == Wall) level = l;
        if (-l[low] > kLimits.low) fault(k, "too dark by", -l[low], kLimits.low, "stops");
        if (l[high] > kLimits.high) fault(k, "too bright by", l[high], kLimits.high, "stops");
        if (swing.middle() > kLimits.swing) fault(k, "the light on a place goes up and down by", swing.middle(), kLimits.swing, "stops");
        if (flicker.tenth() - flickerPlain.tenth() > kLimits.flicker) fault(k, "flickers by", flicker.tenth() - flickerPlain.tenth(), kLimits.flicker, "%");
        if (grain.v.size() >= 20 && grain.tenth() - grainPlain.tenth() > kLimits.grain) fault(k, "dots or stripes of", grain.tenth() - grainPlain.tenth(), kLimits.grain, "%");
        if (wander.tenth() > kLimits.color) fault(k, "colors wander by", wander.tenth(), kLimits.color, "%");
        if (rest.v.size() >= 20 && rest.tenth() > kLimits.rest) fault(k, "with a still camera the light goes up and down by", rest.tenth(), kLimits.rest, "stops");
        if (kind == Wall && off.tenth() > kLimits.colorOff) fault(k, "wrong colors by", off.tenth(), kLimits.colorOff, "%");
        if (edge.v.size() >= 20 && std::abs(edge.middle()) > kLimits.edge) fault(k, "the picture's edge is off by", std::abs(edge.middle()), kLimits.edge, "stops");
        if (after[2].v.size() >= 20 && after[2].tenth() > kLimits.settled) fault(k, "half a second after the stop off by", after[2].tenth(), kLimits.settled, "stops");
    }
    if (!level.empty()) {
        std::printf("  walls, every 6th frame (stops):");
        for (size_t f = 0; f < frames; f += 6) std::printf(" %+.1f", static_cast<double>(level[f]));
        std::printf("\n");
    }
    if (!run.eyes.empty()) {
        std::printf("  automatic exposure, every 6th frame (stops over the fixed one):");
        for (size_t f = 0; f < run.eyes.size(); f += 6) std::printf(" %+.1f", static_cast<double>(run.eyes[f]));
        std::printf("\n");
    }
    if (faults == 0) std::printf("  no fault\n");
    saveStrip(s, name, what, run, frames);
    return faults;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
    setLogSink(sink);
    AppWindowSettings ws;
    ws.title = "gi_motion";
    ws.width = 640;
    ws.height = 360;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    ws.errorDialogs = false;
    std::string out, truth, only, sceneFile;
    Gi gi = Gi::Screen;
    uint32_t quality = 3, samples = 4096, every = 10;
    bool deferredPath = true, eyes = false, check = false;
    AntiAliasing aa = AntiAliasing::MSAA2;
    float ao = 0.0f, fixedEv = 0.0f;
    float sun[4] = {}, sky = 0.0f;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const char* next = i + 1 < argc ? argv[i + 1] : nullptr;
        bool known = true;
        if (arg == "--forward") deferredPath = false;
        else if (arg == "--eyes") eyes = true;
        else if (arg == "--check") check = true;
        else if (std::string error; parseGraphicsFlag(argv[i], ws.context, &error) && error.empty()) continue;
        else if (!next) known = false;
        else {
            ++i;
            const std::string value = next;
            if (arg == "--gi") {
                known = false;
                for (int g = 0; g < 4; ++g)
                    if (value == kGiNames[g]) gi = static_cast<Gi>(g), known = true;
            }
            else if (arg == "--aa") {
                known = value == "none" || value == "taa" || value == "msaa2" || value == "msaa4";
                aa = value == "taa" ? AntiAliasing::TAA : value == "msaa2" ? AntiAliasing::MSAA2 : value == "msaa4" ? AntiAliasing::MSAA4 : AntiAliasing::None;
            }
            else if (arg == "--quality") quality = static_cast<uint32_t>(std::clamp(std::atoi(next), 1, 4));
            else if (arg == "--path") only = value;
            else if (arg == "--scene") sceneFile = value;
            else if (arg == "--sun") known = std::sscanf(next, "%f,%f,%f,%f", &sun[0], &sun[1], &sun[2], &sun[3]) == 4;
            else if (arg == "--sky") sky = static_cast<float>(std::atof(next));
            else if (arg == "--ev") fixedEv = static_cast<float>(std::atof(next));
            else if (arg == "--ao") ao = static_cast<float>(std::atof(next));
            else if (arg == "--shaders") ws.shaderDirectory = value;
            else if (arg == "--out") out = value;
            else if (arg == "--every") every = static_cast<uint32_t>(std::max(std::atoi(next), 1));
            else if (arg == "--truth") truth = value;
            else if (arg == "--samples") samples = static_cast<uint32_t>(std::max(std::atoi(next), 1));
            else if (arg == "--size") known = std::sscanf(next, "%ux%u", &W, &H) == 2 && W >= 160 && H >= 90;
            else known = false;
        }
        if (!known) {
            std::printf("%s: unknown, or its value is (what it takes: the comment at the top of GiMotion.cpp)\n", arg.c_str());
            return 2;
        }
    }
    std::vector<std::pair<Scene, std::vector<Path>>> runs;
    if (sceneFile.empty()) runs = {{arcade(false), arcadePaths()}, {arcade(true), closedPaths()}};
    else {
        Scene scene;
        Path path;
        if (!loadScene(sceneFile, scene) || !readPath(only, path)) {
            std::printf("cannot read %s or %s\n", sceneFile.c_str(), only.c_str());
            return 2;
        }
        only.clear();
        runs.push_back({std::move(scene), {path}});
    }
    for (auto& [scene, paths] : runs) {
        std::erase_if(paths, [&](const Path& p) { return p.name.find(only) == std::string::npos; });
        if (sun[3] > 0.0f) scene.sun = normalize(Vec3{sun[0], sun[1], sun[2]}), scene.sunLight = sun[3];
        if (sky > 0.0f) scene.sky = sky;
    }
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("%s\n", error.c_str());
        return 2;
    }
    deferred::registerDeferredLighting();
    registerLiveLight();
    int result = 2;
    {
        auto tracer = PathTracer::create(app.device(), ws.shaderDirectory, PathTracer::Choice::Auto, &error);
        SceneRenderer renderer;
        if (!tracer || !renderer.init(app.device(), ws.shaderDirectory, &error)) std::printf("%s\n", error.c_str());
        else if (app.setOffscreen(true, 64, 64)) {
            Stage s{app, renderer, *tracer, out, truth};
            s.samples = samples, s.every = every, s.ao = ao;
            if (!truth.empty()) std::filesystem::create_directories(truth);
            const auto target = renderer.createTarget();
            renderer.setTarget(target);
            HdrState floats;  // (Stage::read)
            floats.active = true, floats.output = HdrOutput::Hdr10, floats.format = rhi::Format::RGB10A2Unorm;
            floats.paperWhite = floats.uiWhite = 100.0f, floats.peak = 10000.0f;
            renderer.setHdr(floats);
            renderer.ensureTarget(W, H);
            renderer.setRenderPath(deferredPath ? RenderPath::Deferred : RenderPath::ClusteredForward);
            renderer.setShadowSettings(ShadowSettings{});
            QualityLevel level;
            level.antiAliasing = aa;
            level.ssgiQuality = quality;
            level.surfaceCacheQuality = quality;
            level.liveLightQuality = std::min(quality, 3u);
            renderer.setQuality(level);
            if (!calibrate(s)) std::printf("the picture cannot be read as light\n");
            else {
                int faults = 0;
                for (auto& [scene, paths] : runs) {
                    if (paths.empty() || faults < 0) continue;
                    std::vector<DrawItem> items;
                    for (Part& p : scene.parts) {
                        p.mesh.boundsMin = {1e9f, 1e9f, 1e9f}, p.mesh.boundsMax = {-1e9f, -1e9f, -1e9f};
                        for (const MeshVertex& v : p.mesh.vertices) {
                            p.mesh.boundsMin = {std::min(p.mesh.boundsMin.x, v.position[0]), std::min(p.mesh.boundsMin.y, v.position[1]), std::min(p.mesh.boundsMin.z, v.position[2])};
                            p.mesh.boundsMax = {std::max(p.mesh.boundsMax.x, v.position[0]), std::max(p.mesh.boundsMax.y, v.position[1]), std::max(p.mesh.boundsMax.z, v.position[2])};
                        }
                        DrawItem item;
                        item.mesh = renderer.addMesh(p.mesh);
                        item.entity = static_cast<uint32_t>(items.size() + 1);
                        item.instance.scale[0] = item.instance.scale[1] = item.instance.scale[2] = 1.0f;
                        item.instance.tint = packTint(linearToSrgb(p.color.x), linearToSrgb(p.color.y), linearToSrgb(p.color.z));
                        items.push_back(item);
                    }
                    for (const Path& path : paths) {
                        std::printf("%s, %s: %s %u, %s, %d frames, the camera stops at %d\n", scene.name.c_str(), path.name.c_str(), kGiNames[static_cast<int>(gi)], quality, deferredPath ? "deferred" : "forward",
                                    path.frames(), path.stop());
                        const Followed what = follow(s, scene, path);
                        if (what.places.empty()) {
                            faults = -1;
                            break;
                        }
                        // the shade in the middle of the display's range; what the sun shines on is cut off, and not measured
                        std::vector<float> shown;
                        for (const Place& p : what.places) shown.push_back(luminance({p.light.x * p.color.x, p.light.y * p.color.y, p.light.z * p.color.z}));
                        // Not more than 7 stops below what shows a white wall in the sun as white: no game opens further by day, and
                        // the engine caps rays after exposure, so its light would be too dark (Sponza's arcade: 4 stops at EV 3).
                        const float shade = 13.5f + std::log2(s.one * std::max(quantile(shown, 0.6f), 1e-4f) / 0.18f);
                        s.ev = fixedEv != 0.0f ? fixedEv : std::max(shade, 13.5f + std::log2(std::max(scene.sunLight, scene.sky)) - 7.0f);
                        std::printf("  exposure EV %.1f; a tenth, half and nine tenths of the places give back less light than %.5f, %.5f, %.5f\n", s.ev, quantile(shown, 0.1f), quantile(shown, 0.5f), quantile(shown, 0.9f));
                        const std::string name = path.name + "_" + kGiNames[static_cast<int>(gi)] + std::to_string(quality);
                        const auto start = std::chrono::steady_clock::now();
                        const std::string keep = std::exchange(s.out, {});
                        const Run plain = play(s, scene, items, path, what, Gi::None, false, name);
                        s.out = keep;
                        const Run run = play(s, scene, items, path, what, gi, eyes, name);
                        faults += judge(s, path, what, plain, run, name);
                        std::printf("  (drawn in %.0f s)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                    }
                }
                result = faults < 0 ? 2 : check && faults > 0 ? 1 : 0;
            }
            app.device().waitIdle();
            renderer.setTarget(0);
            renderer.destroyTarget(target);
            app.setOffscreen(false);
        }
        app.device().waitIdle();
        renderer.shutdown();
    }
    unregisterLiveLight();
    app.shutdown();
    return result;
}

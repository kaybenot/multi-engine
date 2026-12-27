// How good screen-space global illumination is (docs/design/ssgi.md, section 20): small scenes that are hard for it, each
// measured against the path tracer of me.raytracing. Not a test (it takes minutes on a CPU driver): run it by hand.
//   ssgi_quality [--scene <part of a name>] [--quality 1|2|3|4|all] [--deferred] [--size <width>x<height>] [--no-taa]
//                [--shaders <dir>] [--out <prefix>] [--truth <dir>] [--samples <paths per point>] [--motion off] [--live] [--surface-cache]
//                [--ao <intensity>] [--ao-radius <m>] [--small-detail <0..1>]
//   --out: pictures (<prefix>_<scene>_*.ppm);  --truth: a folder that keeps the path tracer's answers between runs
// What it prints, all in % of the light that should be there (points the sun shines on and lamps are left out):
//   bias      the mean of the settled picture against the truth
//   error     the mean distance from the truth
//   pattern   unevenness that stays: the settled picture over the truth, structures between 9 and about 60 pixels
//   blotch    unevenness that comes and goes with a still camera: frames against their mean, blurred over 9 x 9 pixels
//   grain     what that blur takes away
//   crawl     blotches while the camera walks and turns: a frame of the walk against the settled picture from the same place
//   crawl9    the same, structures between 9 and about 60 pixels only (without what is evenly darker or brighter)
//   after a cut   the mean after 1, 4, 10, 20, 40 and 80 frames over the settled one
//   trail     the same after something passed through the picture: three frames later
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "DeferredLighting.h"
#ifdef ME_LIVE_LIGHT
#include "LiveLightRendering.h"
#endif
#include "me/core/Log.h"
#include "me/raytracing/RaySceneData.h"
#include "me/raytracing/RayTracer.h"
#include "me/render/AppWindow.h"
#include "me/render/SceneRenderer.h"

using namespace me;
using namespace me::raytracing;
using namespace me::render;

namespace {

uint32_t W = 960, H = 540;
constexpr uint32_t kStep = 4;  // the truth is known at every 4th pixel

void sink(LogLevel level, std::string_view text) {
    if (level >= LogLevel::Warn) std::printf("  log: %.*s\n", static_cast<int>(text.size()), text.data());
}
float luminance(Vec3 c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; }

struct Box {
    Vec3 lo, hi;
    Vec3 color{0.7f, 0.7f, 0.7f};
    float glow = 0.0f;  // 0..1: gives off light, eight times this
};
struct Shot {
    Vec3 eye, to;
};
struct Scene {
    std::string name;
    std::vector<Box> boxes;
    Vec3 sun{};  // where it shines
    float sunLight = 0.0f, sky = 1.0f;
    float ev = 13.0f;
    Shot from, until;       // the camera's walk; measured with the camera still at its end
    Box passer{{-0.3f, 0, -0.3f}, {0.3f, 1.8f, 0.3f}, {0.5f, 0.2f, 0.15f}};  // what passes through (on its way from a to b)
    Vec3 a{}, b{};
    std::vector<Box> shutter;  // what shuts the light out
};

void room(std::vector<Box>& out, Vec3 size, float left, float right) {
    const float t = 0.3f;
    out.push_back({{-60, -1.2f, -60}, {60, -0.3f, 60}, {0.35f, 0.4f, 0.25f}});
    out.push_back({{-t, -t, -t}, {size.x + t, 0, size.z + t}, {0.6f, 0.5f, 0.4f}});
    out.push_back({{-t, size.y, -t}, {size.x + t, size.y + t, size.z + t}, {0.8f, 0.8f, 0.8f}});
    out.push_back({{-t, 0, -t}, {size.x + t, size.y, 0}, {0.8f, 0.8f, 0.8f}});
    out.push_back({{size.x, 0, 0}, {size.x + t, size.y, size.z}, {0.7f, 0.12f, 0.08f}});
    out.push_back({{-t, 0, 0}, {0, size.y, size.z}, {0.8f, 0.8f, 0.8f}});
    // the wall at z = size.z, with an opening from left to right, 1 to 2.4 m high (none: left = right)
    const Vec3 white{0.8f, 0.8f, 0.8f};
    if (right <= left) {
        out.push_back({{-t, 0, size.z}, {size.x + t, size.y, size.z + t}, white});
        return;
    }
    out.push_back({{-t, 0, size.z}, {left, size.y, size.z + t}, white});
    out.push_back({{right, 0, size.z}, {size.x + t, size.y, size.z + t}, white});
    out.push_back({{left, 0, size.z}, {right, 1.0f, size.z + t}, white});
    out.push_back({{left, 2.4f, size.z}, {right, size.y, size.z + t}, white});
}
void table(std::vector<Box>& out, Vec3 at) {
    const Vec3 wood{0.45f, 0.28f, 0.15f};
    out.push_back({at + Vec3{0, 0.72f, 0}, at + Vec3{1.6f, 0.77f, 0.9f}, wood});
    for (const float x : {0.03f, 1.52f})
        for (const float z : {0.03f, 0.82f}) out.push_back({at + Vec3{x, 0, z}, at + Vec3{x + 0.05f, 0.72f, z + 0.05f}, wood});
}
void chair(std::vector<Box>& out, Vec3 at) {
    const Vec3 paint{0.2f, 0.35f, 0.5f};
    out.push_back({at + Vec3{0, 0.44f, 0}, at + Vec3{0.45f, 0.48f, 0.45f}, paint});
    for (const float x : {0.0f, 0.41f})
        for (const float z : {0.0f, 0.41f}) out.push_back({at + Vec3{x, 0, z}, at + Vec3{x + 0.04f, z > 0.2f ? 0.95f : 0.44f, z + 0.04f}, paint});
    for (const float y : {0.6f, 0.75f, 0.9f}) out.push_back({at + Vec3{0.04f, y, 0.415f}, at + Vec3{0.41f, y + 0.05f, 0.445f}, paint});
}

std::vector<Scene> scenes() {
    std::vector<Scene> out;
    {
        Scene s;  // a room the sun shines into through a window: a small bright patch gives most of the light
        s.name = "window";
        room(s.boxes, {8, 3, 7}, 3.0f, 5.0f);
        table(s.boxes, {1.2f, 0, 1.5f});
        chair(s.boxes, {1.7f, 0, 2.7f});
        s.boxes.push_back({{6.4f, 0, 0.2f}, {7.6f, 1.9f, 0.7f}, {0.6f, 0.6f, 0.65f}});  // a cupboard
        s.sun = normalize(Vec3{0.25f, -0.6f, -0.8f});
        s.sunLight = 5.0f;
        s.ev = 11.5f;
        s.from = {{6.2f, 1.6f, 6.2f}, {5.5f, 1.0f, 0.5f}};
        s.until = {{6.8f, 1.6f, 6.4f}, {2.2f, 0.7f, 1.0f}};
        s.a = {1.0f, 0, 4.2f}, s.b = {7.0f, 0, 3.6f};
        s.shutter = {{{2.9f, 0.9f, 7.05f}, {5.1f, 2.5f, 7.25f}, {0.8f, 0.8f, 0.8f}}};
        out.push_back(s);
    }
    {
        Scene s;  // the room behind it: light only through a doorway, bounced at least once
        s.name = "dark";
        room(s.boxes, {8, 3, 7}, 1.0f, 2.6f);
        s.boxes.push_back({{4.0f, 0, 0}, {4.15f, 3, 4.6f}, {0.8f, 0.8f, 0.8f}});
        s.boxes.push_back({{4.0f, 2.1f, 4.6f}, {4.15f, 3, 5.8f}, {0.8f, 0.8f, 0.8f}});
        s.boxes.push_back({{4.0f, 0, 5.8f}, {4.15f, 3, 7}, {0.8f, 0.8f, 0.8f}});
        table(s.boxes, {5.2f, 0, 1.2f});
        chair(s.boxes, {5.6f, 0, 2.4f});
        s.sun = normalize(Vec3{0.1f, -0.7f, -0.7f});
        s.sunLight = 5.0f;
        s.ev = 8.5f;
        s.from = {{7.5f, 1.6f, 2.5f}, {4.2f, 1.0f, 5.5f}};
        s.until = {{7.6f, 1.6f, 0.6f}, {4.2f, 0.8f, 4.4f}};
        s.a = {4.6f, 0, 5.0f}, s.b = {7.4f, 0, 4.4f};
        out.push_back(s);
    }
    {
        Scene s;  // a small lamp shade in a closed room and nothing else
        s.name = "lamp";
        room(s.boxes, {6, 3, 5}, 0, 0);
        table(s.boxes, {2.0f, 0, 1.0f});
        chair(s.boxes, {2.4f, 0, 2.2f});
        s.boxes.push_back({{2.7f, 0.95f, 1.35f}, {2.9f, 1.15f, 1.55f}, {1.0f, 0.75f, 0.45f}, 1.0f});
        s.boxes.push_back({{2.78f, 0.77f, 1.43f}, {2.82f, 0.95f, 1.47f}, {0.1f, 0.1f, 0.1f}});
        s.sky = 0.0f;
        s.ev = 13.5f;
        s.from = {{5.4f, 1.6f, 4.0f}, {2.2f, 1.0f, 0.8f}};
        s.until = {{4.6f, 1.6f, 4.6f}, {2.4f, 0.8f, 0.8f}};
        s.a = {0.6f, 0, 3.0f}, s.b = {5.4f, 0, 2.8f};
        out.push_back(s);
    }
    {
        Scene s;  // thin things in the open: railings, trunks, a bench, in front of a sunlit wall
        s.name = "thin";
        s.boxes.push_back({{-60, -1, -60}, {60, 0, 60}, {0.35f, 0.4f, 0.25f}});
        s.boxes.push_back({{-6, 0, -4.3f}, {6, 3.5f, -4}, {0.75f, 0.68f, 0.55f}});
        s.boxes.push_back({{-6, 2.6f, -4}, {6, 2.8f, -1.6f}, {0.6f, 0.6f, 0.6f}});  // a roof along it
        for (int i = 0; i < 4; ++i) s.boxes.push_back({{-5.9f + 3.9f * static_cast<float>(i), 0, -1.8f}, {-5.75f + 3.9f * static_cast<float>(i), 2.6f, -1.65f}, {0.6f, 0.6f, 0.6f}});
        for (int i = 0; i < 24; ++i) s.boxes.push_back({{-5.6f + 0.24f * static_cast<float>(i), 0, -1.75f}, {-5.575f + 0.24f * static_cast<float>(i), 0.95f, -1.725f}, {0.15f, 0.15f, 0.17f}});
        s.boxes.push_back({{-5.75f, 0.95f, -1.77f}, {0.0f, 1.0f, -1.7f}, {0.15f, 0.15f, 0.17f}});
        table(s.boxes, {1.0f, 0, -3.4f});
        chair(s.boxes, {3.0f, 0, -3.2f});
        s.sun = normalize(Vec3{0.5f, -0.75f, -0.35f});
        s.sunLight = 5.0f;
        s.ev = 13.0f;
        s.from = {{4.5f, 1.7f, 2.5f}, {0.0f, 1.0f, -4.0f}};
        s.until = {{3.2f, 1.7f, 0.8f}, {-1.0f, 0.9f, -4.0f}};
        s.a = {-3.0f, 0, -2.8f}, s.b = {3.0f, 0, -1.0f};
        out.push_back(s);
    }
    {
        Scene s;  // a narrow street under an even sky, no sun
        s.name = "street";
        s.boxes.push_back({{-60, -1, -60}, {60, 0, 60}, {0.3f, 0.3f, 0.3f}});
        s.boxes.push_back({{-7, 0, -20}, {-2, 6, 4}, {0.7f, 0.6f, 0.45f}});
        s.boxes.push_back({{2, 0, -20}, {7, 5, 4}, {0.55f, 0.25f, 0.2f}});
        s.boxes.push_back({{-2, 0, -20}, {2, 4, -14}, {0.7f, 0.7f, 0.7f}});
        s.boxes.push_back({{-2, 0, -6.5f}, {-1.2f, 0.9f, -5.5f}, {0.3f, 0.45f, 0.3f}});
        s.boxes.push_back({{1.4f, 0, -9.0f}, {1.5f, 3.2f, -8.9f}, {0.2f, 0.2f, 0.2f}});
        s.boxes.push_back({{0.8f, 0, -4.0f}, {1.9f, 1.4f, -2.2f}, {0.6f, 0.6f, 0.65f}});
        s.ev = 12.5f;
        s.from = {{0.9f, 1.7f, 3.0f}, {-0.8f, 1.2f, -10.0f}};
        s.until = {{0.0f, 1.7f, 1.0f}, {0.3f, 1.1f, -10.0f}};
        s.a = {-1.6f, 0, -4.0f}, s.b = {1.6f, 0, -6.0f};
        out.push_back(s);
    }
    {
        Scene s;  // things smaller than a patch of the surface cache where they touch: books, skirting, a shelf, boxes in a corner
        s.name = "contact";
        room(s.boxes, {5, 3, 5}, 1.0f, 4.0f);
        const Vec3 white{0.8f, 0.8f, 0.8f}, wood{0.45f, 0.28f, 0.15f};
        s.boxes.push_back({{0, 0, 0}, {5, 0.09f, 0.02f}, white});
        s.boxes.push_back({{0, 0, 0.02f}, {0.02f, 0.09f, 5}, white});
        for (const float y : {0.9f, 1.25f}) s.boxes.push_back({{1.2f, y, 0}, {2.8f, y + 0.03f, 0.24f}, wood});
        for (int i = 0; i < 14; ++i) {
            const float x = 1.25f + 0.08f * static_cast<float>(i), h = 0.18f + 0.04f * static_cast<float>(i * 5 % 3);
            s.boxes.push_back({{x, 0.93f, 0.02f}, {x + 0.045f, 0.93f + h, 0.2f}, {0.3f + 0.05f * static_cast<float>(i % 5), 0.35f, 0.55f - 0.06f * static_cast<float>(i % 4)}});
        }
        s.boxes.push_back({{0.05f, 0, 0.05f}, {0.45f, 0.35f, 0.45f}, {0.6f, 0.5f, 0.35f}});
        s.boxes.push_back({{0.55f, 0, 0.1f}, {0.8f, 0.2f, 0.4f}, {0.6f, 0.5f, 0.35f}});
        s.boxes.push_back({{0.1f, 0.35f, 0.1f}, {0.35f, 0.55f, 0.38f}, {0.55f, 0.55f, 0.6f}});
        for (int i = 0; i < 5; ++i) s.boxes.push_back({{1.3f + 0.3f * static_cast<float>(i), 0, 0.5f}, {1.42f + 0.3f * static_cast<float>(i), 0.12f, 0.62f}, {0.7f, 0.7f, 0.7f}});
        s.ev = 11.0f;
        s.from = {{2.9f, 1.4f, 3.0f}, {1.4f, 0.5f, 0.0f}};
        s.until = {{2.4f, 1.3f, 2.4f}, {1.2f, 0.6f, 0.0f}};
        s.a = {0.4f, 0, 1.6f}, s.b = {3.0f, 0, 1.2f};
        out.push_back(s);
    }
    return out;
}

void addBox(RaySceneDesc& desc, const Box& b, float glowUnit) {
    RayMesh m;
    const Vec3 d = b.hi - b.lo, x{d.x, 0, 0}, y{0, d.y, 0}, z{0, 0, d.z};
    const auto side = [&](Vec3 corner, Vec3 u, Vec3 v) {
        const auto first = static_cast<uint32_t>(m.positions.size());
        for (const Vec3 p : {corner, corner + u, corner + u + v, corner + v}) m.positions.push_back(p);
        for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(first + i);
    };
    side(b.lo, z, y);
    side(b.lo + x, y, z);
    side(b.lo, x, z);
    side(b.lo + y, z, x);
    side(b.lo, y, x);
    side(b.lo + z, x, y);
    desc.instances.push_back({static_cast<uint32_t>(desc.meshes.size()), Mat4::identity(), {static_cast<uint32_t>(desc.materials.size())}});
    desc.materials.push_back({.baseColor = b.glow > 0.0f ? Vec3{} : b.color, .emission = b.color * (b.glow * glowUnit)});
    desc.meshes.push_back(std::move(m));
}
DrawItem itemOf(const Box& b, MaterialHandle glow) {
    DrawItem item;  // (the built-in cube stands on its position)
    const Vec3 size = b.hi - b.lo;
    const float position[3] = {(b.lo.x + b.hi.x) * 0.5f, b.lo.y, (b.lo.z + b.hi.z) * 0.5f}, scale[3] = {size.x, size.y, size.z};
    std::copy(position, position + 3, item.instance.position);
    std::copy(scale, scale + 3, item.instance.scale);
    item.instance.tint = packTint(linearToSrgb(b.color.x), linearToSrgb(b.color.y), linearToSrgb(b.color.z));
    if (b.glow > 0.0f) {
        item.material = glow;
        item.instance.tint = (item.instance.tint & 0x00FFFFFFu) | (static_cast<uint32_t>(b.glow * 255.0f + 0.5f) << 24);
    }
    return item;
}

const Vec3 kSkyColors[3] = {{0.8f, 1.0f, 1.3f}, {0.9f, 0.9f, 0.9f}, {0.3f, 0.3f, 0.3f}};

using Picture = std::vector<Vec3>;  // linear, in the path tracer's units
using Plane = std::vector<float>;

// The mean over (2 r + 1)^2 pixels, of those with weight only.
Plane blur(const Plane& v, const std::vector<uint8_t>& mask, uint32_t w, uint32_t h, uint32_t r) {
    std::vector<double> sum((size_t{w} + 1) * (h + 1), 0.0), count(sum.size(), 0.0);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const size_t i = size_t{y} * w + x, a = (size_t{y} + 1) * (w + 1) + x + 1;
            sum[a] = (mask[i] ? static_cast<double>(v[i]) : 0.0) + sum[a - 1] + sum[a - w - 1] - sum[a - w - 2];
            count[a] = (mask[i] ? 1.0 : 0.0) + count[a - 1] + count[a - w - 1] - count[a - w - 2];
        }
    Plane out(v.size(), 0.0f);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const size_t x0 = x > r ? x - r : 0, y0 = y > r ? y - r : 0, x1 = std::min(w, x + r + 1), y1 = std::min(h, y + r + 1);
            const auto box = [&](const std::vector<double>& t) { return t[y1 * (w + 1) + x1] - t[y0 * (w + 1) + x1] - t[y1 * (w + 1) + x0] + t[y0 * (w + 1) + x0]; };
            const double n = box(count);
            if (n > 0.5) out[size_t{y} * w + x] = static_cast<float>(box(sum) / n);
        }
    return out;
}
float rms(const Plane& v, const std::vector<uint8_t>& mask) {
    double sum = 0.0, n = 0.0;
    for (size_t i = 0; i < v.size(); ++i)
        if (mask[i]) sum += static_cast<double>(v[i]) * v[i], n += 1.0;
    return n > 0.0 ? static_cast<float>(std::sqrt(sum / n)) : 0.0f;
}

struct Truth {
    std::vector<Vec3> light;    // every kStep-th pixel
    std::vector<uint8_t> mask;  // counts: a surface out of the sun that does not glow
    uint32_t w = 0, h = 0;
};

struct Stage {
    AppWindow& app;
    SceneRenderer& renderer;
    PathTracer& tracer;
    MaterialHandle glow = 0;
    std::string out, truthDir;
    uint32_t samples = 256;
    float one = 1.0f, glowUnit = 8.0f;
    bool live = false, surfaceCache = false;
    float ao = 0.0f, aoRadius = 1.0f, smallDetail = 1.0f;
    int frame = 0;

    SceneView look(const Shot& shot, const Scene& s) const {
        SceneView v;
        v.cameraPosition = shot.eye;
        v.view = lookAt(shot.eye, shot.to, {0, 1, 0});
        v.fovY = 1.1f;
        v.farPlane = 300.0f;
        v.projection = perspective(v.fovY, static_cast<float>(W) / static_cast<float>(H), v.nearPlane, v.farPlane);
        v.drawGrid = false;
        v.environment.exposure.mode = 0;
        v.environment.exposure.fixedEV = s.ev;
        v.environment.bloom.intensity = 0.0f;
        v.environment.ssgi.enabled = 1;
        v.environment.liveLight.enabled = live ? 1 : 0;
        v.environment.surfaceCache.enabled = surfaceCache ? 1 : 0;
        v.environment.surfaceCache.smallDetail = smallDetail;
        v.environment.ambientOcclusion.intensity = ao, v.environment.ambientOcclusion.radius = aoRadius;
        SceneLighting& l = v.lighting;
        l.sunDirection = s.sunLight > 0.0f ? s.sun * -1.0f : Vec3{0, 1, 0};
        l.sunColor[0] = 1.0f, l.sunColor[1] = 0.95f, l.sunColor[2] = 0.85f;
        l.sunCastShadows = true;
        l.sunIntensity = 10000.0f * s.sunLight;
        l.ambientIntensity = 10000.0f * s.sky;
        for (int k = 0; k < 3; ++k) {
            const auto c = [&](int i) { return i == 0 ? kSkyColors[k].x : i == 1 ? kSkyColors[k].y : kSkyColors[k].z; };
            for (int i = 0; i < 3; ++i) (k == 0 ? l.ambientSky : k == 1 ? l.ambientEquator : l.ambientGround)[i] = c(i);
        }
        return v;
    }
    void render(SceneView& view, const std::vector<DrawItem>& items, bool cut = false) {
        view.cut = cut;
        view.time = static_cast<float>(frame++) / 60.0f;
        view.deltaTime = 1.0f / 60.0f;
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { renderer.render(cmd, index, view, items); });
    }
    float gain(const Scene& s) const { return one * std::exp2(13.5f - s.ev); }  // what the light 1 on white shows
    Picture read(const Scene& s) const {
        const auto rgba = rhi::readTexture(app.device(), renderer.colorImage(), W, H);
        float table[256];
        for (int i = 0; i < 256; ++i) table[i] = srgbToLinear(static_cast<float>(i) / 255.0f) / gain(s);
        Picture p(size_t{W} * H);
        for (size_t i = 0; i < p.size(); ++i) p[i] = {table[rgba[i * 4]], table[rgba[i * 4 + 1]], table[rgba[i * 4 + 2]]};
        return p;
    }
    void save(const std::string& name, const Picture& p, uint32_t w, uint32_t h, const Scene& s) const {
        if (out.empty()) return;
        std::ofstream f(out + "_" + s.name + "_" + name + ".ppm", std::ios::binary);
        f << "P6\n" << w << " " << h << "\n255\n";
        std::string bytes;
        for (const Vec3& c : p)
            for (const float v : {c.x, c.y, c.z}) bytes.push_back(static_cast<char>(static_cast<uint8_t>(std::clamp(linearToSrgb(std::min(v * gain(s), 1.0f)), 0.0f, 1.0f) * 255.0f + 0.5f)));
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
};

// What a white surface shows in the light 1, and what a glowing one gives off.
bool calibrate(Stage& s) {
    Scene open;
    open.name = "calibration";
    open.ev = 13.5f;
    open.boxes = {{{-30, -1, -30}, {30, 0, 30}, {1, 1, 1}}};
    SceneView v = s.look({{0, 3, 0}, {0, 0, -2}}, open);
    v.environment.ssgi.enabled = v.environment.liveLight.enabled = v.environment.surfaceCache.enabled = 0;
    v.environment.ambientOcclusion.intensity = 0.0f;
    for (int k = 0; k < 3; ++k) v.lighting.ambientSky[k] = v.lighting.ambientEquator[k] = v.lighting.ambientGround[k] = 1.0f;
    const size_t middle = size_t{H / 2} * W + W / 2;
    const auto show = [&]() {
        for (int f = 0; f < 8; ++f) s.render(v, {itemOf(open.boxes[0], s.glow)}, f == 0);
        s.app.device().waitPipelines();
        for (int f = 0; f < 4; ++f) s.render(v, {itemOf(open.boxes[0], s.glow)}, f == 0);
        return s.read(open)[middle].y;
    };
    s.one = show();
    open.boxes[0].glow = 8.0f / 255.0f;
    const float shown = show();
    s.glowUnit = shown / open.boxes[0].glow;
    std::printf("a white surface in the light 1 shows %.3f, glow 1 is the light %.1f there\n", static_cast<double>(s.one), static_cast<double>(s.glowUnit));
    return s.one > 0.01f && s.one < 0.9f && shown > 0.0f;
}

Truth truthOf(const Stage& s, const Scene& scene, const SceneView& view) {
    RaySceneDesc desc;
    desc.sky = {kSkyColors[0] * scene.sky, kSkyColors[1] * scene.sky, kSkyColors[2] * scene.sky};
    if (scene.sunLight > 0.0f) desc.lights.push_back({.type = RayLight::Type::Directional, .direction = scene.sun, .color = Vec3{1.0f, 0.95f, 0.85f} * scene.sunLight, .size = 0.005f});
    for (const Box& b : scene.boxes) addBox(desc, b, s.glowUnit * std::exp2(scene.ev - 13.5f));
    Truth t;
    t.w = W / kStep, t.h = H / kStep;
    t.light.assign(size_t{t.w} * t.h, {});
    t.mask.assign(t.light.size(), 0);
    std::string error;
    RaySceneData seen, data;
    if (!buildRayScene(desc, {}, seen, &error) || !buildRayScene(desc, {.trees = s.tracer.needsTrees()}, data, &error)) {
        std::printf("  %s\n", error.c_str());
        return t;
    }
    std::vector<Receiver> at;
    std::vector<std::pair<size_t, Vec3>> where;
    const float ty = std::tan(view.fovY * 0.5f), tx = ty * static_cast<float>(W) / static_cast<float>(H);
    const Mat4& m = view.view;
    const Vec3 right{m.m[0][0], m.m[1][0], m.m[2][0]}, up{m.m[0][1], m.m[1][1], m.m[2][1]}, back{m.m[0][2], m.m[1][2], m.m[2][2]};
    for (uint32_t y = 0; y < t.h; ++y)
        for (uint32_t x = 0; x < t.w; ++x) {
            const auto hitAt = [&](float px, float py, Vec3& p, Vec3& n) {
                const float u = (px / static_cast<float>(W) * 2 - 1) * tx, v = (1 - py / static_cast<float>(H) * 2) * ty;
                const Vec3 d = normalize(right * u + up * v - back);
                const RayHit hit = traceNearest(seen, view.cameraPosition, d);
                if (hit.t < 0.0f) return UINT32_MAX;
                p = view.cameraPosition + d * hit.t;
                const uint32_t box = seen.instanceMesh[hit.instance];
                const Box& b = scene.boxes[box];
                float best = 1e30f;
                const auto side = [&](float distance, Vec3 normal) {
                    if (dot(normal, d) < 0.0f && std::abs(distance) < best) best = std::abs(distance), n = normal;
                };
                side(p.x - b.lo.x, {-1, 0, 0}), side(p.x - b.hi.x, {1, 0, 0}), side(p.y - b.lo.y, {0, -1, 0});
                side(p.y - b.hi.y, {0, 1, 0}), side(p.z - b.lo.z, {0, 0, -1}), side(p.z - b.hi.z, {0, 0, 1});
                p = p + n * 0.001f;
                return box;
            };
            const float px = static_cast<float>(x * kStep + kStep / 2), py = static_cast<float>(y * kStep + kStep / 2);
            Vec3 p, n;
            const uint32_t box = hitAt(px, py, p, n);
            if (box == UINT32_MAX) continue;
            const size_t i = size_t{y} * t.w + x;
            if (scene.boxes[box].glow > 0.0f) continue;
            // one surface over the whole block, all of it out of the sun
            bool counts = true;
            for (const float dx : {-3.0f, 0.0f, 3.0f})
                for (const float dy : {-3.0f, 0.0f, 3.0f}) {
                    Vec3 q, qn;
                    counts = counts && hitAt(px + dx, py + dy, q, qn) == box && dot(n, qn) > 0.9f;
                    if (counts && scene.sunLight > 0.0f && dot(qn, scene.sun) < 0.0f && traceNearest(seen, q, scene.sun * -1.0f).t < 0.0f) counts = false;
                }
            t.mask[i] = counts ? 1 : 0;
            at.push_back({p, Receiver::Kind::Surface, n, static_cast<uint32_t>(i)});
            where.push_back({i, scene.boxes[box].color});
        }
    char key[256];
    std::snprintf(key, sizeof(key), "%s_%ux%u_%u_%.2f_%.2f_%.2f.bin", scene.name.c_str(), W, H, s.samples, static_cast<double>(view.cameraPosition.x), static_cast<double>(view.cameraPosition.y),
                  static_cast<double>(view.cameraPosition.z));
    const std::string file = s.truthDir.empty() ? std::string() : s.truthDir + "/" + key;
    if (!file.empty()) {
        std::ifstream in(file, std::ios::binary);
        if (in.read(reinterpret_cast<char*>(t.light.data()), static_cast<std::streamsize>(t.light.size() * sizeof(Vec3)))) return t;
    }
    const auto start = std::chrono::steady_clock::now();
    auto traced = s.tracer.createScene(std::move(data), &error);
    auto job = traced ? s.tracer.createJob(traced, at, {.samples = s.samples, .bounces = 12, .portionMs = 100}, &error) : nullptr;
    if (!job) {
        std::printf("  %s\n", error.c_str());
        return t;
    }
    job->finish();
    const auto results = job->results();
    for (size_t i = 0; i < where.size(); ++i) {
        const Vec3 l = results[i].light, c = where[i].second;
        t.light[where[i].first] = {l.x * c.x, l.y * c.y, l.z * c.z};
    }
    std::printf("  (path traced in %.0f s)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    if (!file.empty()) std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(t.light.data()), static_cast<std::streamsize>(t.light.size() * sizeof(Vec3)));
    return t;
}

void measure(Stage& s, const Scene& scene, uint32_t quality, bool motion) {
    std::vector<DrawItem> items;
    for (const Box& b : scene.boxes) {
        items.push_back(itemOf(b, s.glow));
        items.back().entity = static_cast<uint32_t>(items.size());
    }
    SceneView view = s.look(scene.until, scene);
    const Truth truth = truthOf(s, scene, view);
    const size_t n = size_t{W} * H;
    std::vector<uint8_t> mask(n, 0);
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) mask[size_t{y} * W + x] = truth.mask[size_t{std::min(y / kStep, truth.h - 1)} * truth.w + std::min(x / kStep, truth.w - 1)];
    double level = 0.0, count = 0.0;
    for (size_t i = 0; i < truth.light.size(); ++i)
        if (truth.mask[i]) level += static_cast<double>(luminance(truth.light[i])), count += 1.0;
    level /= std::max(count, 1.0);

    const auto start = std::chrono::steady_clock::now();
    // after a cut: how the mean goes to where it settles; then 16 pictures, 6 frames apart
    const auto meanOf = [&](const Picture& p) {
        double sum = 0.0, pixels = 0.0;
        for (size_t i = 0; i < n; ++i)
            if (mask[i]) sum += static_cast<double>(luminance(p[i])), pixels += 1.0;
        return sum / std::max(pixels, 1.0);
    };
    constexpr int kEarly[] = {1, 4, 10, 20, 40, 80};
    double early[std::size(kEarly)] = {};
    for (int f = 1; f <= 150; ++f) {
        s.render(view, items, f == 1);
        for (size_t k = 0; k < std::size(kEarly); ++k)
            if (f == kEarly[k]) early[k] = meanOf(s.read(scene));
    }
    constexpr int kPictures = 16;
    std::vector<Picture> shots;
    Picture mean(n);
    for (int k = 0; k < kPictures; ++k) {
        for (int f = 0; f < 6; ++f) s.render(view, items);
        shots.push_back(s.read(scene));
        for (size_t i = 0; i < n; ++i) mean[i] = mean[i] + shots.back()[i] * (1.0f / kPictures);
    }
    const float floorLight = static_cast<float>(0.05 * level);
    const auto against = [&](const Picture& p, const Picture& q) {  // p over q - 1
        Plane d(n);
        for (size_t i = 0; i < n; ++i) d[i] = (luminance(p[i]) - luminance(q[i])) / std::max(luminance(q[i]), floorLight);
        return d;
    };
    double blotch = 0.0, grain = 0.0;
    for (const Picture& p : shots) {
        Plane d = against(p, mean);
        const Plane wide = blur(d, mask, W, H, 4);
        for (size_t i = 0; i < n; ++i) d[i] -= wide[i];
        blotch += static_cast<double>(rms(wide, mask)) / kPictures, grain += static_cast<double>(rms(d, mask)) / kPictures;
    }
    // against the truth, a block of kStep x kStep pixels at a time
    Plane ratio(truth.light.size(), 0.0f);
    double is = 0.0, error = 0.0;
    for (uint32_t y = 0; y < truth.h; ++y)
        for (uint32_t x = 0; x < truth.w; ++x) {
            const size_t i = size_t{y} * truth.w + x;
            if (!truth.mask[i]) continue;
            float sum = 0.0f;
            for (uint32_t j = 0; j < kStep * kStep; ++j) sum += luminance(mean[size_t{y * kStep + j / kStep} * W + x * kStep + j % kStep]);
            sum /= kStep * kStep;
            const float should = luminance(truth.light[i]);
            is += static_cast<double>(sum), error += static_cast<double>(std::abs(sum - should));
            ratio[i] = sum / std::max(should, floorLight) - 1.0f;
        }
    Plane pattern = blur(ratio, truth.mask, truth.w, truth.h, 1);
    const Plane around = blur(ratio, truth.mask, truth.w, truth.h, 7);
    for (size_t i = 0; i < pattern.size(); ++i) pattern[i] -= around[i];
    std::printf("%-7s Q%u  light %.4f  bias %+6.1f  error %5.1f  pattern %5.1f  blotch %5.2f  grain %5.2f", scene.name.c_str(), quality, level, (is / count / level - 1.0) * 100.0, error / count / level * 100.0,
                static_cast<double>(rms(pattern, truth.mask)) * 100.0, blotch * 100.0, grain * 100.0);
    const std::string q = "q" + std::to_string(quality);
    s.save(q + "_still", shots.back(), W, H, scene);
    s.save(q + "_mean", mean, W, H, scene);
    s.save("truth", truth.light, truth.w, truth.h, scene);

    if (motion) {
        const auto far = [&](const Picture& p, float& all, float& middle) {
            const Plane d = blur(against(p, mean), mask, W, H, 4);
            all = rms(d, mask);
            Plane band = blur(d, mask, W, H, 30);
            for (size_t i = 0; i < n; ++i) band[i] = d[i] - band[i];
            middle = rms(band, mask);
        };
        // something passes
        DrawItem passer = itemOf(scene.passer, 0);
        passer.entity = 100000;
        const float base[3] = {passer.instance.position[0], passer.instance.position[1], passer.instance.position[2]};
        const auto with = [&](float t) {
            const Vec3 at = scene.a + (scene.b - scene.a) * t;
            passer.instance.position[0] = base[0] + at.x, passer.instance.position[1] = base[1] + at.y, passer.instance.position[2] = base[2] + at.z;
            auto all = items;
            all.push_back(passer);
            return all;
        };
        for (int f = 0; f <= 60; ++f) {
            s.render(view, with(static_cast<float>(f) / 60.0f));
            if (f == 40 && !s.out.empty()) s.save(q + "_passing", s.read(scene), W, H, scene);
        }
        for (int f = 0; f < 3; ++f) s.render(view, items);
        const Picture left = s.read(scene);
        s.save(q + "_trail", left, W, H, scene);
        // the camera walks and turns to where it stood
        constexpr int kWalk = 45;
        for (int f = 0; f <= kWalk + 40; ++f) {
            const float t = std::clamp(static_cast<float>(f - 40) / kWalk, 0.0f, 1.0f);
            SceneView walk = s.look({scene.from.eye + (scene.until.eye - scene.from.eye) * t, scene.from.to + (scene.until.to - scene.from.to) * t}, scene);
            s.render(walk, items, f == 0);
        }
        const Picture moving = s.read(scene);
        for (int f = 0; f < 30; ++f) s.render(view, items);
        const Picture stopped = s.read(scene);
        s.save(q + "_walk", moving, W, H, scene);
        float all = 0, middle = 0, all2 = 0, middle2 = 0;
        far(moving, all, middle);
        far(left, all2, middle2);
        const double whole = meanOf(mean);
        const auto off = [&](const Picture& p) { return (meanOf(p) / whole - 1.0) * 100.0; };
        std::printf("  crawl %5.2f  lag %+5.1f %+5.1f  trail %5.2f %+5.1f", static_cast<double>(middle) * 100.0, off(moving), off(stopped), static_cast<double>(middle2) * 100.0, off(left));
    }
    if (!scene.shutter.empty()) {
        for (int f = 0; f < 60; ++f) s.render(view, items);
        auto shut = items;
        for (const Box& b : scene.shutter) shut.push_back(itemOf(b, s.glow));
        std::printf("  shut");
        for (int f = 1; f <= 120; ++f) {
            s.render(view, shut);
            if (f == 5 || f == 15 || f == 30 || f == 60 || f == 120) std::printf(" %.3f", meanOf(s.read(scene)) / (is / count));
        }
    }
    std::printf("  after a cut");
    for (const double e : early) std::printf(" %.2f", e / std::max(is / count, 1e-9));
    std::printf("   (%.0f s)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
    setLogSink(sink);
    AppWindowSettings ws;
    ws.title = "ssgi_quality";
    ws.width = 320;
    ws.height = 180;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    ws.errorDialogs = false;
    std::string only, out, truth, quality = "3";
    uint32_t samples = 256;
    bool deferredPath = false, taa = true, motion = true, live = false, surfaceCache = false;
    float ao = 0.0f, aoRadius = 1.0f, smallDetail = 1.0f;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool more = i + 1 < argc;
        if (arg == "--scene" && more) only = argv[++i];
        else if (arg == "--quality" && more) quality = argv[++i];
        else if (arg == "--deferred") deferredPath = true;
        else if (arg == "--no-taa") taa = false;
        else if (arg == "--live") live = true;
        else if (arg == "--surface-cache") surfaceCache = true;
        else if (arg == "--ao" && more) ao = static_cast<float>(std::atof(argv[++i]));
        else if (arg == "--ao-radius" && more) aoRadius = static_cast<float>(std::atof(argv[++i]));
        else if (arg == "--small-detail" && more) smallDetail = static_cast<float>(std::atof(argv[++i]));
        else if (arg == "--motion" && more) motion = std::strcmp(argv[++i], "off") != 0;
        else if (arg == "--shaders" && more) ws.shaderDirectory = argv[++i];
        else if (arg == "--out" && more) out = argv[++i];
        else if (arg == "--truth" && more) truth = argv[++i];
        else if (arg == "--samples" && more) samples = static_cast<uint32_t>(std::max(std::atoi(argv[++i]), 1));
        else if (arg == "--size" && more) {
            unsigned w = 0, h = 0;
            if (std::sscanf(argv[++i], "%ux%u", &w, &h) == 2 && w >= 64 && h >= 64) W = w, H = h;
        }
        else if (std::string error; !parseGraphicsFlag(argv[i], ws.context, &error) || !error.empty()) {
            std::printf("%s: %s (what it takes: the comment at the top of SsgiQuality.cpp)\n", argv[i], error.empty() ? "unknown" : error.c_str());
            return 2;
        }
    }
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("%s\n", error.c_str());
        return 1;
    }
    deferred::registerDeferredLighting();
#ifdef ME_LIVE_LIGHT
    if (live || surfaceCache) registerLiveLight();
#endif
    int result = 1;
    {
        auto tracer = PathTracer::create(app.device(), ws.shaderDirectory, PathTracer::Choice::Auto, &error);
        SceneRenderer renderer;
        if (!tracer || !renderer.init(app.device(), ws.shaderDirectory, &error)) std::printf("%s\n", error.c_str());
        else if (app.setOffscreen(true, 64, 64)) {
            Stage s{app, renderer, *tracer};
            s.out = out, s.truthDir = truth, s.samples = samples, s.live = live, s.surfaceCache = surfaceCache, s.ao = ao, s.aoRadius = aoRadius, s.smallDetail = smallDetail;
            if (!truth.empty()) std::filesystem::create_directories(truth);
            const auto target = renderer.createTarget();
            renderer.setTarget(target);
            renderer.ensureTarget(W, H);
            renderer.setRenderPath(deferredPath ? RenderPath::Deferred : RenderPath::ClusteredForward);
            renderer.setShadowSettings(ShadowSettings{});
            QualityLevel level;
            level.antiAliasing = taa ? AntiAliasing::TAA : AntiAliasing::None;
            renderer.setQuality(level);
            const auto words = [&](const char* entry) {
                std::ifstream f(ws.shaderDirectory + "/defaultemissive." + entry + rhi::shaderFileSuffix(app.device().caps()), std::ios::binary);
                const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                std::vector<uint32_t> w((bytes.size() + 3) / 4, 0u);
                if (!bytes.empty()) std::memcpy(w.data(), bytes.data(), bytes.size());
                return w;
            };
            CompiledShader glow;
            glow.name = "Default (emissive)";
            glow.vertexSpirv = words("vsMain");
            glow.fragmentSpirv = words("psMain");
            if (const ShaderHandle h = renderer.createShader(glow)) s.glow = renderer.createMaterial(h, MaterialFile{});
            if (s.glow && calibrate(s)) {
                result = 0;
                for (const uint32_t q : {1u, 2u, 3u, 4u}) {
                    if (quality != "all" && quality != std::to_string(q)) continue;
                    level.ssgiQuality = q;
                    level.surfaceCacheQuality = q;
                    level.liveLightQuality = std::min(q, 3u);
                    renderer.setQuality(level);
                    for (const Scene& scene : scenes())
                        if (only.empty() || scene.name.find(only) != std::string::npos) measure(s, scene, q, motion);
                }
            }
            app.device().waitIdle();
            renderer.setTarget(0);
            renderer.destroyTarget(target);
            app.setOffscreen(false);
        }
        app.device().waitIdle();
        renderer.shutdown();
    }
#ifdef ME_LIVE_LIGHT
    if (live || surfaceCache) unregisterLiveLight();
#endif
    app.shutdown();
    return result;
}

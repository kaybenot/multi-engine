// Tests of me.livelight, in the picture.
//   livelight_tests                   when there is a graphics card that traces rays (ME_TEST_SKIP_GPU=1: not)
//   livelight_tests --gpu [picture]   without one it is a failure; the rooms are saved as <picture>_*.ppm, live and path traced
//   --only <part of a name>           some of the tests;  --validation: with the API's validation;  --shaders <dir>: others;
//   --frames <n>: a view is given to settle;  --quality <1..4>: of the surface cache (3: what the limits are made for)
//   --taa: with temporal anti-aliasing;  --surface-cache, --tree, --screen-space, --no-gi: other ways to light than with rays
// The rooms are those of the light probes' tests (thin walls, two floors, the sun through a window, a lamp, two dark rooms), here
// seen from inside and lit by nothing but live light; the path tracer of me.raytracing says what they should look like.
#include <algorithm>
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
#include <vector>

#include <nlohmann/json.hpp>

#include "CodeGen.h"
#include "Graph.h"
#include "LiveCarriers.h"
#include "LiveLightRendering.h"
#include "LiveScene.h"
#include "StandardLitGraph.h"
#include "SurfaceGraphs.h"
#include "me/core/Log.h"
#include "me/raytracing/RaySceneData.h"
#include "me/raytracing/RayTracer.h"
#include "me/render/AppWindow.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/BakeGeometry.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;
using namespace me::raytracing;
using namespace me::render;

namespace {

#include ME_TEST_GRAPH_COMPILER

int g_apiErrors = 0;
std::string g_shaders = ME_SHADER_DIR;
uint32_t g_cacheQuality = 4;  // --quality: the surface cache's, 1..5
int g_frames = 80;  // a view is given to settle
bool g_taa = false;  // --taa
std::string g_series;
enum class Way { LiveLight, SurfaceCache, OwnTree, Screen, None };  // OwnTree: the surface cache as on graphics cards without ray tracing units
Way g_way = Way::LiveLight;
float g_smallDetail = 1.0f;
void sink(LogLevel level, std::string_view text) {
    if (level >= LogLevel::Warn) std::printf("  log: %.*s\n", static_cast<int>(text.size()), text.data());
    if (level >= LogLevel::Error) ++g_apiErrors;
}

float luminance(Vec3 c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; }

constexpr float kPi = 3.14159265f;
constexpr float kUnit = 10000.0f / kPi;  // nits a white surface shows in the light 1 of the path tracer
constexpr float kWhite = 0.7f;           // what the rooms are painted with
constexpr float kWall = 0.1f, kInner = 0.05f;
constexpr uint32_t W = 320, H = 180;

struct Box {
    Vec3 lo, hi;
    Vec3 color{kWhite, kWhite, kWhite};
};
// 8 x 6 m, two floors, outer walls and floors 10 cm thick, the wall between the rooms 5 cm.
std::vector<Box> houseBoxes() {
    return {
        {{-30, -1, -30}, {38, 0, 36}, {0.35f, 0.4f, 0.25f}},  // the ground
        {{0, -0.5f, 0}, {8, 0.05f, 6}},
        {{0, 2.6f, 0}, {8, 2.7f, 6}},
        {{0, 5.2f, 0}, {8, 5.3f, 6}},
        {{0, 0, 0}, {8, 5.3f, kWall}},
        {{0, 0, 6 - kWall}, {8, 5.3f, 6}},
        {{8 - kWall, 0, 0}, {8, 5.3f, 6}},
        {{4, 0, 0}, {4 + kInner, 5.3f, 6}},
        // the left wall, with a window of 2 x 1.2 m downstairs
        {{0, 2.6f, 0}, {kWall, 5.3f, 6}},
        {{0, 0, 0}, {kWall, 1.0f, 6}},
        {{0, 2.2f, 0}, {kWall, 2.7f, 6}},
        {{0, 0, 0}, {kWall, 2.7f, 2}},
        {{0, 0, 4}, {kWall, 2.7f, 6}},
    };
}
struct Room {
    const char* name;
    const char* file;
    Vec3 eye, to;
};
const Room kRooms[4] = {{"down left, a window to the sun", "sun", {3.7f, 1.5f, 5.6f}, {0.8f, 0.9f, 1.0f}},
                        {"down right, no light", "dark", {7.6f, 1.5f, 5.6f}, {4.6f, 0.9f, 1.0f}},
                        {"up left, a red lamp", "lamp", {3.7f, 4.1f, 5.6f}, {0.8f, 3.6f, 1.0f}},
                        {"up right, no light", "dark_up", {7.6f, 4.1f, 5.6f}, {4.6f, 3.6f, 1.0f}}};

void addBox(RaySceneDesc& desc, const Box& b) {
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
    desc.materials.push_back({.baseColor = b.color});
    desc.meshes.push_back(std::move(m));
}
DrawItem itemOf(const Box& b) {
    DrawItem item;  // (the built-in cube stands on its position)
    const Vec3 size = b.hi - b.lo;
    const float position[3] = {(b.lo.x + b.hi.x) * 0.5f, b.lo.y, (b.lo.z + b.hi.z) * 0.5f}, scale[3] = {size.x, size.y, size.z};
    std::copy(position, position + 3, item.instance.position);
    std::copy(scale, scale + 3, item.instance.scale);
    item.instance.tint = packTint(linearToSrgb(b.color.x), linearToSrgb(b.color.y), linearToSrgb(b.color.z));
    return item;
}

const Vec3 kSunDirection = normalize(Vec3{0.6f, -0.7f, 0.35f});
constexpr float kSun[3] = {4.0f, 3.8f, 3.4f}, kLamp[3] = {3.0f, 0.3f, 0.2f};
constexpr float kSky[3][3] = {{0.8f, 1.0f, 1.3f}, {0.9f, 0.9f, 0.9f}, {0.3f, 0.3f, 0.3f}};

// The same scene for the path tracer and for the renderer.
struct Scene {
    std::vector<Box> boxes = houseBoxes();
    bool sun = true, lamp = true, sky = true;
    Vec3 lampAt{2, 4.4f, 3};

    RaySceneDesc traced() const {
        RaySceneDesc d;
        const auto rgb = [&](const float* c, bool on) { return on ? Vec3{c[0], c[1], c[2]} : Vec3{}; };
        d.sky = {rgb(kSky[0], sky), rgb(kSky[1], sky), rgb(kSky[2], sky)};
        if (sun) d.lights.push_back({.type = RayLight::Type::Directional, .direction = kSunDirection, .color = rgb(kSun, true), .size = 0.005f});
        if (lamp) d.lights.push_back({.type = RayLight::Type::Point, .position = lampAt, .color = rgb(kLamp, true), .range = 8, .size = 0.02f});
        for (const Box& b : boxes) addBox(d, b);
        return d;
    }
    std::vector<DrawItem> drawn() const {
        std::vector<DrawItem> items;
        for (size_t i = 0; i < boxes.size(); ++i) {
            items.push_back(itemOf(boxes[i]));
            items.back().entity = static_cast<uint32_t>(i + 1);
        }
        return items;
    }
    void light(SceneLighting& l) const {
        l.sunDirection = kSunDirection * -1.0f;
        std::copy_n(kSun, 3, l.sunColor);
        l.sunCastShadows = true;
        l.sunIntensity = sun ? 10000.0f : 0.0f;
        l.ambientIntensity = sky ? 10000.0f : 0.0f;
        std::copy_n(kSky[0], 3, l.ambientSky);
        std::copy_n(kSky[1], 3, l.ambientEquator);
        std::copy_n(kSky[2], 3, l.ambientGround);
        l.lights.clear();
        if (!lamp) return;
        SceneLight s;
        s.id = 77;
        s.position = lampAt;
        std::copy_n(kLamp, 3, s.color);
        s.intensity = kUnit * 4.0f * kPi * kPi;  // lumens
        s.range = 8.0f;
        s.castShadows = true;
        l.lights.push_back(s);
    }
};

using Picture = std::vector<Vec3>;  // linear, in the path tracer's units on a surface of kWhite

struct Stage {
    AppWindow& app;
    SceneRenderer& renderer;
    PathTracer& tracer;
    std::string picture;
    float one = 1.0f;  // what a pixel of kWhite shows in the light 1
    float black = 0.0f;  // and one without any (dithering)
    float gain = 1.0f;   // brighter pictures of dim rooms: 2^stops
    QualityLevel quality;

    static SceneView look(Vec3 from, Vec3 to) {
        SceneView v;
        v.cameraPosition = from;
        v.view = lookAt(from, to, {0, 1, 0});
        v.fovY = 1.2f;
        v.farPlane = 300.0f;
        v.projection = perspective(v.fovY, static_cast<float>(W) / static_cast<float>(H), v.nearPlane, v.farPlane);
        v.drawGrid = false;
        v.environment.exposure.mode = 0;
        v.environment.exposure.fixedEV = 13.5f;
        v.environment.bloom.intensity = 0.0f;
        v.environment.liveLight.enabled = g_way == Way::LiveLight ? 1 : 0;
        v.environment.surfaceCache.enabled = g_way == Way::SurfaceCache || g_way == Way::OwnTree ? 1 : 0;
        v.environment.ssgi.enabled = g_way == Way::Screen ? 1 : 0;
        v.environment.surfaceCache.smallDetail = g_smallDetail;
        return v;
    }
    int frame = 0;
    void render(SceneView& view, const std::vector<DrawItem>& items, bool cut = false) {
        view.cut = cut;
        view.time = static_cast<float>(frame++) / 60.0f;
        view.deltaTime = 1.0f / 60.0f;
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { renderer.render(cmd, index, view, items); });
    }
    std::vector<uint8_t> pixels() const { return rhi::readTexture(app.device(), renderer.colorImage(), W, H); }
    Picture read() const {
        const auto rgba = pixels();
        Picture out(size_t{W} * H);
        for (size_t i = 0; i < out.size(); ++i) {
            const auto c = [&](size_t k) { return srgbToLinear(static_cast<float>(rgba[i * 4 + k]) / 255.0f) / (one * gain); };
            out[i] = {c(0), c(1), c(2)};
        }
        return out;
    }
    void save(const std::string& name, const Picture& p) const {
        if (picture.empty()) return;
        std::ofstream out(picture + "_" + name + ".ppm", std::ios::binary);
        out << "P6\n" << W << " " << H << "\n255\n";
        for (const Vec3& c : p)
            for (const float v : {c.x, c.y, c.z}) out.put(static_cast<char>(static_cast<uint8_t>(std::clamp(linearToSrgb(std::min(v * one * gain, 1.0f)), 0.0f, 1.0f) * 255.0f + 0.5f)));
    }
    static float mean(const Picture& p) {
        double sum = 0.0;
        for (const Vec3& c : p) sum += luminance(c);
        return static_cast<float>(sum / static_cast<double>(p.size()));
    }
};

// What the path tracer says, every `step`th pixel (index, light on it times its color / kWhite).
std::vector<std::pair<uint32_t, Vec3>> truthOf(const Stage& s, const Scene& scene, const SceneView& view, uint32_t step, uint32_t samples = 128) {
    const RaySceneDesc desc = scene.traced();
    RaySceneData seen, data;
    std::string error;
    CHECK(buildRayScene(desc, {}, seen, &error));
    CHECK(buildRayScene(desc, {.trees = s.tracer.needsTrees()}, data, &error));
    const auto traced = s.tracer.createScene(std::move(data), &error);
    CHECK(traced != nullptr);
    if (!traced) return {};
    std::vector<Receiver> at;
    std::vector<std::pair<uint32_t, Vec3>> out;
    const float ty = std::tan(view.fovY * 0.5f), tx = ty * static_cast<float>(W) / static_cast<float>(H);
    const Mat4& m = view.view;
    const Vec3 right{m.m[0][0], m.m[1][0], m.m[2][0]}, up{m.m[0][1], m.m[1][1], m.m[2][1]}, back{m.m[0][2], m.m[1][2], m.m[2][2]};
    const Vec3 eye = view.cameraPosition;
    for (uint32_t y = step / 2; y < H; y += step)
        for (uint32_t x = step / 2; x < W; x += step) {
            const float u = ((static_cast<float>(x) + 0.5f) / static_cast<float>(W) * 2 - 1) * tx, v = (1 - (static_cast<float>(y) + 0.5f) / static_cast<float>(H) * 2) * ty;
            const Vec3 d = normalize(right * u + up * v - back);
            const RayHit hit = traceNearest(seen, eye, d);
            if (hit.t < 0.0f) continue;
            const Vec3 p = eye + d * hit.t;
            const uint32_t box = seen.instanceMesh[hit.instance];
            const Box& b = scene.boxes[box];
            Vec3 n;
            float best = 1e30f;
            const auto side = [&](float distance, Vec3 normal) {
                if (dot(normal, d) < 0.0f && std::abs(distance) < best) best = std::abs(distance), n = normal;
            };
            side(p.x - b.lo.x, {-1, 0, 0});
            side(p.x - b.hi.x, {1, 0, 0});
            side(p.y - b.lo.y, {0, -1, 0});
            side(p.y - b.hi.y, {0, 1, 0});
            side(p.z - b.lo.z, {0, 0, -1});
            side(p.z - b.hi.z, {0, 0, 1});
            at.push_back({p + n * 0.001f, Receiver::Kind::Surface, n, y * W + x});
            out.push_back({y * W + x, b.color * (1.0f / kWhite)});
        }
    auto job = s.tracer.createJob(traced, at, {.samples = samples, .bounces = 40, .portionMs = 100}, &error);
    CHECK(job != nullptr);
    if (!job) return {};
    job->finish();
    const auto results = job->results();
    for (size_t i = 0; i < out.size(); ++i) {
        const Vec3 l = results[i].light, c = out[i].second;
        out[i].second = {l.x * c.x, l.y * c.y, l.z * c.z};
    }
    return out;
}

struct Fit {
    float truth = 0, mean = 0, error = 0, median = 0;
};
Fit compare(const std::vector<std::pair<uint32_t, Vec3>>& truth, const Picture& p) {
    Fit f;
    std::vector<float> ratios;
    const float n = static_cast<float>(std::max<size_t>(truth.size(), 1));
    for (const auto& [pixel, light] : truth) {
        const float a = luminance(light), b = luminance(p[pixel]);
        f.truth += a / n;
        f.mean += b / n;
        f.error += std::abs(a - b) / n;
        if (a > 1e-3f) ratios.push_back(b / a);
    }
    if (!ratios.empty()) {
        std::nth_element(ratios.begin(), ratios.begin() + static_cast<std::ptrdiff_t>(ratios.size() / 2), ratios.end());
        f.median = ratios[ratios.size() / 2];
    }
    return f;
}

// What a white surface shows in the light 1, without live light.
void calibrate(Stage& s) {
    Scene open;
    open.boxes = {{{-30, -1, -30}, {30, 0, 30}}};
    SceneView v = Stage::look({0, 3, 0}, {0, 0, -2});
    v.lighting.sunIntensity = 0.0f;
    v.lighting.ambientIntensity = 10000.0f;
    for (int k = 0; k < 3; ++k) v.lighting.ambientSky[k] = v.lighting.ambientEquator[k] = v.lighting.ambientGround[k] = 1.0f;
    v.environment.liveLight.enabled = v.environment.surfaceCache.enabled = 0;
    for (int f = 0; f < 2; ++f) s.render(v, open.drawn(), f == 0);
    s.one = 1.0f;
    s.one = s.read()[size_t{H / 2} * W + W / 2].y;
    std::printf("  a white surface in the light 1 shows %.3f\n", static_cast<double>(s.one));
    CHECK(s.one > 0.02f && s.one < 0.5f);
    Scene night;
    night.sun = night.lamp = night.sky = false;
    SceneView dark = Stage::look(kRooms[1].eye, kRooms[1].to);
    night.light(dark.lighting);
    dark.environment.liveLight.enabled = dark.environment.surfaceCache.enabled = 0;
    for (int f = 0; f < 2; ++f) s.render(dark, night.drawn(), f == 0);
    s.black = Stage::mean(s.read());
    std::printf("  no light at all: %.4f\n", static_cast<double>(s.black));
}

void testRooms(Stage& s) {
    std::printf("a house with thin walls\n");
    const Scene scene;
    const auto items = scene.drawn();
    float bright = 0.0f;
    for (const Room& room : kRooms) {
        SceneView view = Stage::look(room.eye, room.to);
        scene.light(view.lighting);
        const auto start = std::chrono::steady_clock::now();
        s.render(view, items, true);
        s.render(view, items);
        const Picture early = s.read();  // (the first frame of a new map waits for its scene)
        for (int f = 2; f < g_frames; ++f) s.render(view, items);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / g_frames;
        const Picture lit = s.read();
        // how calm it is: the change of a pixel from frame to frame, and of the whole picture
        float change = 0.0f, whole = 0.0f;
        Picture last = lit;
        for (int f = 0; f < 8; ++f) {
            s.render(view, items);
            Picture next = s.read();
            float sum = 0.0f;
            for (uint32_t y = 0; y + 8 <= H; y += 8)  // (blocks of 8 x 8: the picture's dithering is not what flickers)
                for (uint32_t x = 0; x < W; x += 8) {
                    float block = 0.0f;
                    for (uint32_t i = 0; i < 64; ++i) block += luminance(next[(y + i / 8) * W + x + i % 8]) - luminance(last[(y + i / 8) * W + x + i % 8]);
                    sum += std::abs(block);
                }
            change = std::max(change, sum / static_cast<float>(next.size()));
            whole = std::max(whole, std::abs(Stage::mean(next) - Stage::mean(last)));
            last = std::move(next);
        }
        const auto truth = truthOf(s, scene, view, s.picture.empty() ? 5 : 1);
        const Fit f = compare(truth, lit);
        std::printf("  %-32s truth %.4f, live %.4f (typically %.2f of it), off by %.4f; frame to frame %.5f, as a whole %.5f; second frame %.4f; %.0f ms\n", room.name,
                    static_cast<double>(f.truth), static_cast<double>(f.mean), static_cast<double>(f.median), static_cast<double>(f.error), static_cast<double>(change),
                    static_cast<double>(whole), static_cast<double>(Stage::mean(early)), ms);
        s.save(std::string(room.file) + "_live", lit);
        s.save(std::string(room.file) + "_second_frame", early);
        if (!s.picture.empty()) {
            Picture p(lit.size());
            for (const auto& [pixel, light] : truth) p[pixel] = light;
            s.save(std::string(room.file) + "_path_traced", p);
        }
        if (f.truth > 0.01f) {
            bright = std::max(bright, f.truth);
            CHECK(std::abs(f.mean / f.truth - 1.0f) < 0.12f && std::abs(f.median - 1.0f) < 0.15f);
            CHECK(f.error < 0.2f * f.truth);
            CHECK(change < 0.01f * f.truth && whole < 0.004f * f.truth);
            CHECK(Stage::mean(early) > 0.5f * f.truth);  // (the light of two bounces, the rest follows within a second)
        }
        else CHECK(f.mean - s.black < 0.002f * bright);
    }
}

// A door between the bright room and the dark one: the light comes and goes with it, and what the cache knew of it too.
void testDoor(Stage& s) {
    std::printf("a door\n");
    Scene closed;
    closed.boxes.erase(closed.boxes.begin() + 7);  // the wall between the rooms, in pieces around a doorway of 1.2 x 2.1 m
    closed.boxes.push_back({{4, 2.15f, 0}, {4 + kInner, 5.3f, 6}});
    closed.boxes.push_back({{4, 0, 0}, {4 + kInner, 2.15f, 2.2f}});
    closed.boxes.push_back({{4, 0, 3.4f}, {4 + kInner, 2.15f, 6}});
    closed.lamp = false;
    Scene open = closed;
    closed.boxes.push_back({{4, 0, 2.15f}, {4 + kInner, 2.16f, 3.45f}});
    open.boxes.push_back({{4.07f, 0, 0.75f}, {4.07f + kInner, 2.16f, 2.05f}});  // slid along the wall
    const Room& room = kRooms[1];
    SceneView view = Stage::look(room.eye, room.to);
    closed.light(view.lighting);
    view.environment.exposure.fixedEV -= 4.0f;  // (little of the sun's light gets here)
    s.gain = 16.0f;
    const auto shut = closed.drawn(), wide = open.drawn();
    // (the engine's own trees are ready some frames later: until then the screen's light gets through the thin walls)
    for (int f = 0; f < (g_way == Way::OwnTree ? 100 : 40); ++f) s.render(view, shut, f == 0);
    const float before = Stage::mean(s.read());
    const auto truth = truthOf(s, open, view, 8, 1024);
    const auto after = [&](const std::vector<DrawItem>& items, std::initializer_list<int> frames) {
        std::vector<Picture> out;
        int f = 0;
        for (const int until : frames) {
            for (; f < until; ++f) s.render(view, items);
            out.push_back(s.read());
        }
        return out;
    };
    const auto opened = after(wide, {5, 15, 30, 60, 120, 300});
    const Fit f = compare(truth, opened.back());
    const float level = Stage::mean(opened.back());
    std::printf("  shut %.5f; open after 5, 15, 30, 60, 120, 300 frames: %.4f %.4f %.4f %.4f %.4f %.4f (truth %.4f, typically %.2f of it, off by %.4f)\n", static_cast<double>(before), static_cast<double>(Stage::mean(opened[0])),
                static_cast<double>(Stage::mean(opened[1])), static_cast<double>(Stage::mean(opened[2])), static_cast<double>(Stage::mean(opened[3])), static_cast<double>(Stage::mean(opened[4])), static_cast<double>(level),
                static_cast<double>(f.truth), static_cast<double>(f.median), static_cast<double>(f.error));
    s.save("door_open", opened.back());
    if (!s.picture.empty()) {
        Picture p(size_t{W} * H);
        for (const auto& [pixel, light] : truthOf(s, open, view, 1)) p[pixel] = light;
        s.save("door_open_path_traced", p);
    }
    const auto shutAgain = after(shut, {5, 15, 30, 60, 120});
    std::printf("  shut again:                                      %.4f %.4f %.4f %.4f %.4f\n", static_cast<double>(Stage::mean(shutAgain[0])), static_cast<double>(Stage::mean(shutAgain[1])),
                static_cast<double>(Stage::mean(shutAgain[2])), static_cast<double>(Stage::mean(shutAgain[3])), static_cast<double>(Stage::mean(shutAgain[4])));
    s.save("door_shut_again_30", shutAgain[2]);
    s.gain = 1.0f;
    const float black = s.black / 16.0f;
    CHECK(before - black < 0.005f * level);
    CHECK(std::abs(f.mean / f.truth - 1.0f) < (g_way == Way::LiveLight ? 0.35f : 0.15f));  // (live light: in a picture this small its places are up to a meter large and blur the doorway)
    // the light between the walls goes a bounce at a time: most of it within a second
    CHECK(Stage::mean(opened[3]) > 0.7f * level);
    CHECK(Stage::mean(shutAgain[3]) < 0.35f * level && Stage::mean(shutAgain[4]) < 0.15f * level);
}

// Jumping between rooms: the first frame there is neither black nor a flash.
void testCut(Stage& s) {
    std::printf("camera cuts\n");
    const Scene scene;
    const auto items = scene.drawn();
    SceneView a = Stage::look(kRooms[0].eye, kRooms[0].to), b = Stage::look(kRooms[2].eye, kRooms[2].to);
    scene.light(a.lighting);
    scene.light(b.lighting);
    for (int f = 0; f < 40; ++f) s.render(a, items, f == 0);
    const float inA = Stage::mean(s.read());
    s.render(b, items, true);
    const Picture first = s.read();
    for (int f = 0; f < 40; ++f) s.render(b, items);
    const float inB = Stage::mean(s.read());
    s.render(a, items, true);
    const Picture back = s.read();
    std::printf("  first frame in a room never seen: %.2f of what it settles at; back in the first: %.2f\n", static_cast<double>(Stage::mean(first) / inB), static_cast<double>(Stage::mean(back) / inA));
    s.save("cut_first_frame", first);
    CHECK(std::abs(Stage::mean(first) / inB - 1.0f) < 0.4f);
    CHECK(std::abs(Stage::mean(back) / inA - 1.0f) < 0.15f);
}

// A camera that slides past hundreds of things, more places than there is time to update in a frame: what comes into view must not
// show as stains, and nothing may go black from the edge of the picture on.
void testCrowded(Stage& s) {
    std::printf("a crowded yard, the camera slides\n");
    Scene scene;
    scene.lamp = false;
    scene.boxes = {{{-30, -1, -30}, {30, 0, 30}}, {{-12, 0, -12}, {-11.8f, 7, 12}}, {{11.8f, 0, -12}, {12, 7, 12}}, {{-12, 0, -12}, {12, 7, -11.8f}}, {{-12, 5, -12}, {12, 5.2f, 5}}};
    uint32_t state = 7;
    const auto any = [&](float lo, float hi) {
        state = state * 1664525u + 1013904223u;
        return lo + (hi - lo) * static_cast<float>(state >> 16) / 65536.0f;
    };
    for (int z = 0; z < 20; ++z)
        for (int x = 0; x < 20; ++x) {
            const Vec3 at{-11.0f + static_cast<float>(x) * 1.1f + any(0, 0.5f), 0, -11.0f + static_cast<float>(z) * 1.1f + any(0, 0.5f)};
            const float width = any(0.15f, 0.6f);
            scene.boxes.push_back({at, at + Vec3{width, any(0.4f, 3.0f), any(0.15f, 0.6f)}, {any(0.2f, 0.8f), any(0.2f, 0.8f), any(0.2f, 0.8f)}});
        }
    const auto items = scene.drawn();
    // (a table and a budget as much too small as the default ones are for a whole town)
    QualityLevel small = s.quality;
    small.liveLightPlaces = 1u << 13;
    small.liveLightUpdates = 1024;
    s.renderer.setQuality(small);
    const auto at = [&](int f) {
        const Vec3 side{0.02f * static_cast<float>(f), 0, 0};
        SceneView v = Stage::look(Vec3{-3, 3.6f, 1} + side, Vec3{-2, 1.0f, -9} + side);
        scene.light(v.lighting);
        return v;
    };
    for (int f = 0; f < (g_way == Way::OwnTree ? 120 : 60); ++f) {  // (the trees are made first)
        SceneView v = at(0);
        s.render(v, items, f == 0);
    }
    constexpr int kSteps = 25;
    for (int f = 1; f <= kSteps; ++f) {
        SceneView v = at(f);
        s.render(v, items);
    }
    const auto blocks = [&](const Picture& p) {
        std::vector<float> out(size_t{W / 10} * (H / 10));
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) out[size_t{y / 10} * (W / 10) + x / 10] += luminance(p[size_t{y} * W + x]) / 100.0f;
        return out;
    };
    const Picture moving = s.read();
    s.save("crowded_moving", moving);
    for (int f = 0; f < 40; ++f) {
        SceneView v = at(kSteps);
        s.render(v, items);
    }
    Picture still(size_t{W} * H);  // (a table this small never comes to rest: the mean of some frames)
    for (int f = 0; f < 16; ++f) {
        SceneView v = at(kSteps);
        s.render(v, items);
        const Picture p = s.read();
        for (size_t i = 0; i < p.size(); ++i) still[i] = still[i] + p[i] * (1.0f / 16.0f);
    }
    s.save("crowded_still", still);
    s.renderer.setQuality(s.quality);
    const auto a = blocks(moving), b = blocks(still);
    std::vector<float> off;
    for (size_t i = 0; i < a.size(); ++i) off.push_back(std::abs(a[i] - b[i]) / std::max(b[i], 0.01f));
    std::sort(off.begin(), off.end());
    const float median = off[off.size() / 2], most = off[off.size() * 9 / 10], worst = off[off.size() * 99 / 100];
    std::printf("  in motion against settled: typically %.1f %% off, a tenth more than %.1f %%, a hundredth more than %.1f %%\n", static_cast<double>(median * 100), static_cast<double>(most * 100), static_cast<double>(worst * 100));
    if (g_way != Way::LiveLight) CHECK(median < 0.09f && most < 0.25f && worst < 0.8f);
}

// Noon turns into night from one frame to the next: the light of the day must not stay behind in the averages.
void testNight(Stage& s) {
    std::printf("noon turns into night\n");
    Scene scene;
    scene.lamp = false;
    const auto items = scene.drawn();
    constexpr float kNight = 1.0f / 4096.0f;
    const auto view = [&](bool night) {
        SceneView v = Stage::look(kRooms[0].eye, kRooms[0].to);
        scene.light(v.lighting);
        if (night) {
            v.lighting.sunIntensity = 0.0f;
            v.lighting.ambientIntensity *= kNight;
            v.environment.exposure.fixedEV -= 12.0f + 1.0f;
        }
        return v;
    };
    for (int f = 0; f < (g_way == Way::OwnTree ? 120 : 80); ++f) {
        SceneView v = view(false);
        s.render(v, items, f == 0);
    }
    float level[4] = {};
    const int when[4] = {15, 45, 120, 240};
    for (int f = 1, at = 0; f <= when[3]; ++f) {
        SceneView v = view(true);
        s.render(v, items);
        if (f == when[at]) level[at++] = Stage::mean(s.read()) - s.black;
    }
    std::printf("  after 15, 45, 120, 240 frames: %.4f %.4f %.4f %.4f\n", static_cast<double>(level[0]), static_cast<double>(level[1]), static_cast<double>(level[2]), static_cast<double>(level[3]));
    CHECK(level[2] < level[3] * 1.3f && level[2] > level[3] * 0.6f);  // (the accumulation after the patches needs its time too)
}

// An arcade of dark stone beside a sunlit yard, seen from the shade. How far the eye is open must not change the light: what bounces in
// from the yard is then far brighter than white, and no accident.
void testShade(Stage& s) {
    std::printf("in the shade beside the sun\n");
    Scene scene;
    scene.lamp = false;
    scene.boxes = {{{-12, -1, -6}, {12, 0, 12}}, {{-12, 0, -6.3f}, {12, 4, -6}}, {{-12, 4, -6.3f}, {12, 4.3f, -2}}, {{-12.3f, 0, -6}, {-12, 4, 12}}, {{12, 0, -6}, {12.3f, 4, 12}}};
    for (int i = 0; i < 9; ++i) {
        const float x = -11.5f + 2.8f * static_cast<float>(i);
        scene.boxes.push_back({{x, 0, -2.5f}, {x + 0.6f, 4, -2}});
    }
    for (size_t i = 1; i < scene.boxes.size(); ++i) scene.boxes[i].color = {0.08f, 0.08f, 0.08f};  // (dark stone: the eye opens for it)
    const auto items = scene.drawn();
    SceneView view = Stage::look({-6.0f, 1.6f, -3.6f}, {3.0f, 1.5f, -6.0f});
    scene.light(view.lighting);
    const auto truth = truthOf(s, scene, view, 10, 512);
    const float usual = view.environment.exposure.fixedEV;
    float medians[2] = {};
    const float stops[2] = {2.0f, 6.0f};
    for (int k = 0; k < 2; ++k) {
        view.environment.exposure.fixedEV = usual - stops[k];
        s.gain = std::exp2(stops[k]);
        for (int f = 0; f < 120; ++f) s.render(view, items, f == 0);
        const Picture seen = s.read();
        s.save("shade_" + std::to_string(k), seen);
        // (only what neither picture cuts off at white)
        std::vector<std::pair<uint32_t, Vec3>> dim;
        for (const auto& t : truth)
            if (luminance(t.second) * s.one * 64.0f < 0.6f) dim.push_back(t);
        CHECK(dim.size() > truth.size() / 8);
        medians[k] = compare(dim, seen).median;
        std::printf("  the eye open by %.0f stops: %.2f of the truth (%zu points)\n", static_cast<double>(stops[k]), static_cast<double>(medians[k]), dim.size());
    }
    s.gain = 1.0f;
    // (the path tracer knows no highlights, and stone this dark gives back a quarter as much again that way)
    CHECK(medians[0] > 0.95f && medians[0] < 1.4f);
    CHECK(std::abs(medians[1] / medians[0] - 1.0f) < 0.06f);
}

// A mirror shows what is behind the camera, lit as it is.
void testMirror(Stage& s) {
    std::printf("a mirror\n");
    me::shadergraph::Graph graph;
    std::string error;
    CHECK(me::shadergraph::fromJson(nlohmann::json::parse(me::editor::standardLitGraph()), graph, &error));
    const ShaderHandle shader = s.renderer.createShader(compileGraph(s.app.device().caps(), graph, "live_mirror"), &error);
    MaterialFile file;
    file.values["_Metallic"] = {1, 0, 0, 0};
    file.values["_Smoothness"] = {1, 0, 0, 0};
    const MaterialHandle mirror = shader ? s.renderer.createMaterial(shader, file) : 0;
    CHECK(mirror != 0);
    Scene scene;
    scene.lamp = scene.sky = false;
    scene.boxes = {{{-10, -1, -10}, {10, 0, 10}, {0.1f, 0.1f, 0.1f}}, {{-1.5f, 0, -0.1f}, {1.5f, 3, 0}, {1, 1, 1}}, {{-3, 0, 6}, {3, 3, 6.2f}, {0.7f, 0.07f, 0.07f}}};
    auto items = scene.drawn();
    items[1].material = mirror;
    SceneView view = Stage::look({0, 1.5f, 3}, {0, 1.5f, 0});
    view.environment.liveLight.enabled = 1;  // (reflections are its part, whichever way the light is found)
    scene.light(view.lighting);
    for (int f = 0; f < 20; ++f) s.render(view, items, f == 0);
    const Picture with = s.read();
    view.environment.liveLight.reflections = 0;
    for (int f = 0; f < 20; ++f) s.render(view, items);
    const Picture without = s.read();
    view.environment.liveLight.reflections = 1;
    view.environment.ssr.enabled = 0;
    for (int f = 0; f < 20; ++f) s.render(view, items);
    const Picture alone = s.read();
    s.save("mirror", with);
    s.save("mirror_off", without);
    const size_t middle = size_t{H / 2} * W + W / 2 + 7;
    const float facing = std::max(kSunDirection.z, 0.0f), want = kSun[0] * facing;  // (its red is kWhite: 1 in the picture's units)
    const Vec3 is = with[middle];
    std::printf("  the wall behind the camera: %.3f %.3f %.3f (red about %.3f), without rays %.3f, without the screen's reflections %.3f\n", static_cast<double>(is.x), static_cast<double>(is.y),
                static_cast<double>(is.z), static_cast<double>(want), static_cast<double>(without[middle].x), static_cast<double>(alone[middle].x));
    CHECK(std::abs(is.x / want - 1.0f) < 0.15f && is.y < 0.2f * is.x);
    CHECK(without[middle].x < 0.1f * want && std::abs(alone[middle].x / want - 1.0f) < 0.15f);
    s.app.device().waitIdle();
    s.renderer.destroyMaterial(mirror);
    s.renderer.destroyShader(shader);
}

// A curtain in the doorway of a dark room, the sunlit room behind it: light shines through the cloth, whichever way the light is found.
void testCurtain(Stage& s) {
    std::printf("light through a curtain\n");
    me::shadergraph::Graph graph;
    std::string error;
    CHECK(me::shadergraph::fromJson(me::editor::surfaceGraph(SurfaceType::Leaves), graph, &error));
    const ShaderHandle shader = s.renderer.createShader(compileGraph(s.app.device().caps(), graph, "live_curtain"), &error);
    constexpr float kLets = 0.35f;
    MaterialFile file;
    file.values = {{"_BaseColor", {1, 1, 1, 1}}, {"_Smoothness", {0, 0, 0, 0}}, {"_Translucency", {kLets, 0, 0, 0}}, {"_TranslucencyColor", {1, 1, 1, 1}}, {"_Cutoff", {0, 0, 0, 0}}};
    const MaterialHandle cloth = shader ? s.renderer.createMaterial(shader, file) : 0;
    CHECK(cloth != 0);
    Scene scene;
    scene.lamp = false;
    scene.boxes.erase(scene.boxes.begin() + 7);  // the wall between the rooms, in pieces around a doorway of 1.3 x 2.2 m
    for (const Box& b : {Box{{4, 0, 0}, {4 + kInner, 5.3f, 0.75f}}, Box{{4, 0, 2.05f}, {4 + kInner, 5.3f, 6}}, Box{{4, 2.2f, 0.7f}, {4 + kInner, 5.3f, 2.1f}}}) scene.boxes.push_back(b);
    const Box curtain{{4.02f, 0, 0.7f}, {4.03f, 2.25f, 2.1f}, {0.6f, 0.6f, 0.6f}};
    scene.boxes.push_back(curtain);
    auto items = scene.drawn();
    items.back().material = cloth;

    // the light on both of its sides (nothing shines through it there: what that adds to the dark room is little)
    std::vector<Receiver> at;
    for (const float x : {curtain.hi.x + 0.001f, curtain.lo.x - 0.001f})
        for (int i = 0; i < 5; ++i)
            for (int k = 0; k < 9; ++k) at.push_back({{x, 0.2f + 0.22f * static_cast<float>(k), 0.95f + 0.2f * static_cast<float>(i)}, Receiver::Kind::Surface, {x > curtain.hi.x ? 1.0f : -1.0f, 0, 0}, static_cast<uint32_t>(at.size() + 1)});
    RaySceneData data;
    CHECK(buildRayScene(scene.traced(), {.trees = s.tracer.needsTrees()}, data, &error));
    const auto traced = s.tracer.createScene(std::move(data), &error);
    auto job = traced ? s.tracer.createJob(traced, at, {.samples = 2048, .bounces = 40, .portionMs = 100}, &error) : nullptr;
    CHECK(job != nullptr);
    if (!job) return;
    job->finish();
    float sides[2] = {};
    for (size_t i = 0; i < at.size(); ++i) sides[i < at.size() / 2 ? 0 : 1] += luminance(job->results()[i].light) / static_cast<float>(at.size() / 2);
    const float want = curtain.color.x / kWhite * (sides[0] + kLets * sides[1]);
    std::printf("  the light in front %.4f, behind %.4f: the curtain should show %.4f\n", static_cast<double>(sides[0]), static_cast<double>(sides[1]), static_cast<double>(want));

    struct Method {
        const char* name;
        bool rays, cache;
    };
    std::vector<Method> methods;
    if (g_way == Way::LiveLight) methods = {{"ray traced", true, false}, {"screen space", false, false}};
    else methods = {{"surface cache", false, true}};
    for (const Method& m : methods) {
        SceneView view = Stage::look({5.8f, 1.2f, 1.4f}, {4.03f, 1.1f, 1.4f});
        scene.light(view.lighting);
        view.environment.liveLight.enabled = m.rays;
        view.environment.surfaceCache.enabled = m.cache;
        view.environment.ssgi.enabled = 1;
        view.environment.exposure.fixedEV -= 2.0f;
        s.gain = 4.0f;
        for (int f = 0; f < g_frames * 2; ++f) s.render(view, items, f == 0);
        const Picture p = s.read();
        float is = 0.0f;
        for (uint32_t y = H / 2 - 20; y < H / 2 + 20; ++y)
            for (uint32_t x = W / 2 - 20; x < W / 2 + 20; ++x) is += luminance(p[size_t{y} * W + x]) / 1600.0f;
        std::printf("  %-14s %.4f (%+.2f stops)\n", m.name, static_cast<double>(is), static_cast<double>(std::log2(is / want)));
        s.save(std::string("curtain_") + (m.rays ? "rays" : m.cache ? "cache" : "screen"), p);
        CHECK(std::abs(std::log2(is / want)) < 0.6f);
        s.gain = 1.0f;
    }
    s.app.device().waitIdle();
    s.renderer.destroyMaterial(cloth);
    s.renderer.destroyShader(shader);
}

// The sun's shadows by rays: the same picture as with shadow maps, and as the path tracer's.
void testSun(Stage& s) {
    std::printf("the sun's shadows\n");
    Scene scene;
    scene.lamp = false;
    const auto items = scene.drawn();
    SceneView view = Stage::look({-5, 4.5f, -6}, {3, 1.0f, 3});
    scene.light(view.lighting);
    const auto truth = truthOf(s, scene, view, 5);
    Fit fits[2];
    for (const int rays : {0, 1}) {
        view.environment.liveLight.sunShadows = rays;
        for (int f = 0; f < 60; ++f) s.render(view, items, f == 0);
        const Picture p = s.read();
        s.save(rays ? "sun_rays" : "sun_maps", p);
        fits[rays] = compare(truth, p);
        std::printf("  %-12s truth %.4f, live %.4f, off by %.4f\n", rays ? "rays" : "shadow maps", static_cast<double>(fits[rays].truth), static_cast<double>(fits[rays].mean), static_cast<double>(fits[rays].error));
    }
    CHECK(std::abs(fits[1].mean / fits[1].truth - 1.0f) < 0.1f && fits[1].error < std::max(fits[0].error * 1.1f, 0.05f * fits[1].truth));
}

// A camera that walks and turns through a room: no trails, no flicker, the same light as standing there.
void testMoving(Stage& s) {
    std::printf("a moving camera\n");
    const Scene scene;
    const auto items = scene.drawn();
    const auto at = [&](int f) {
        const float t = static_cast<float>(f) / 60.0f;
        SceneView v = Stage::look({3.7f - 1.0f * t, 1.5f, 5.6f - 1.5f * t}, {0.8f + 1.5f * t, 0.9f, 1.0f});
        scene.light(v.lighting);
        return v;
    };
    for (int f = 0; f < 60; ++f) {
        SceneView v = at(0);
        s.render(v, items, f == 0);
    }
    float last = Stage::mean(s.read()), jump = 0.0f;
    for (int f = 1; f <= 60; ++f) {
        SceneView v = at(f);
        s.render(v, items);
        const float now = Stage::mean(s.read());
        jump = std::max(jump, std::abs(now - last));
        last = now;
    }
    const Picture walked = s.read();
    for (int f = 0; f < 60; ++f) {
        SceneView v = at(60);
        s.render(v, items);
    }
    const Picture stood = s.read();
    float off = 0.0f;
    for (size_t i = 0; i < stood.size(); ++i) off += std::abs(luminance(stood[i]) - luminance(walked[i])) / static_cast<float>(stood.size());
    const float level = Stage::mean(stood);
    std::printf("  after a walk %.4f, standing there %.4f, off by %.4f; largest jump of the whole picture in a frame %.4f\n", static_cast<double>(last), static_cast<double>(level), static_cast<double>(off),
                static_cast<double>(jump));
    s.save("walked", walked);
    CHECK(std::abs(last / level - 1.0f) < 0.08f && off < 0.1f * level && jump < 0.04f * level);
}

// The mean light of blocks of 16 x 12 pixels: what an eye takes for flicker or a stain, without the grain of single pixels.
std::vector<float> blocksOf(const Picture& p) {
    std::vector<float> out(size_t{W / 16} * (H / 12));
    for (uint32_t y = 0; y < H / 12 * 12; ++y)
        for (uint32_t x = 0; x < W; ++x) out[size_t{y / 12} * (W / 16) + x / 16] += luminance(p[size_t{y} * W + x]) / (16.0f * 12.0f);
    return out;
}
float apart(const std::vector<float>& a, const std::vector<float>& b) {  // on average, of the light in b
    float off = 0.0f, all = 0.0f;
    for (size_t i = 0; i < a.size(); ++i) {
        off += std::abs(a[i] - b[i]);
        all += b[i];
    }
    return off / std::max(all, 1e-6f);
}

// A dark room in which the sun shines on one small spot: few rays find it, and each of them is far brighter than all the others. With
// the camera at rest the light has to stand still: a rare bright ray is no change of the light.
void testSpot(Stage& s) {
    std::printf("a dark room with a small spot of sun\n");
    Scene scene;
    scene.lamp = scene.sky = false;
    scene.boxes.erase(scene.boxes.begin() + 3);  // the roof, in pieces around a hole of 25 x 25 cm
    constexpr Vec3 lo{5.0f, 5.2f, 2.5f}, hi{5.25f, 5.3f, 2.75f};
    scene.boxes.push_back({{0, lo.y, 0}, {lo.x, hi.y, 6}});
    scene.boxes.push_back({{hi.x, lo.y, 0}, {8, hi.y, 6}});
    scene.boxes.push_back({{lo.x, lo.y, 0}, {hi.x, hi.y, lo.z}});
    scene.boxes.push_back({{lo.x, lo.y, hi.z}, {hi.x, hi.y, 6}});
    const auto items = scene.drawn();
    SceneView view = Stage::look({7.6f, 4.1f, 0.6f}, {5.0f, 4.0f, 5.5f});
    scene.light(view.lighting);
    view.environment.exposure.fixedEV -= 7.0f;
    s.gain = 128.0f;
    for (int f = 0; f < 150; ++f) s.render(view, items, f == 0);
    std::vector<float> low = blocksOf(s.read()), high = low;
    for (int f = 0; f < 60; ++f) {
        s.render(view, items);
        if (f % 4 != 3) continue;
        const std::vector<float> now = blocksOf(s.read());
        for (size_t i = 0; i < now.size(); ++i) low[i] = std::min(low[i], now[i]), high[i] = std::max(high[i], now[i]);
    }
    s.save("spot", s.read());
    std::vector<float> swing;
    for (size_t i = 0; i < low.size(); ++i) swing.push_back(high[i] / std::max(low[i], 1e-9f) - 1.0f);
    std::sort(swing.begin(), swing.end());
    const float typical = swing[swing.size() / 2], tenth = swing[swing.size() * 9 / 10];
    std::printf("  light %.5f; over a second it goes up and down by %.1f %% in a typical block, by more than %.1f %% in a tenth of them\n", static_cast<double>(Stage::mean(s.read())), 100.0 * static_cast<double>(typical),
                100.0 * static_cast<double>(tenth));
    // and it has to be there: what cuts bright rays off takes most of this light
    const auto truth = truthOf(s, scene, view, 5, 4096);
    const Picture seen = s.read();
    double is = 0.0, should = 0.0;
    for (const auto& [at, light] : truth) {
        if (luminance(light) * s.one * s.gain > 0.6f) continue;  // (white in the picture)
        is += static_cast<double>(luminance(seen[at])), should += static_cast<double>(luminance(light));
    }
    std::printf("  all of it: %.2f of the truth\n", is / should);
    s.gain = 1.0f;
    if (g_way == Way::LiveLight) CHECK(typical < 0.05f && tenth < 0.14f && is > 0.63 * should);
}

// A lamp that is carried through a room, then switched off and on: the light goes along, without flicker and without a trail.
void testLamp(Stage& s) {
    std::printf("a moving lamp\n");
    Scene scene;
    const auto items = scene.drawn();
    SceneView view = Stage::look(kRooms[2].eye, kRooms[2].to);
    const auto place = [&](float t) {  // 2 m in a second, and back
        scene.lampAt = {2.0f - std::cos(t * kPi), 4.4f, 3.0f};
        scene.light(view.lighting);
    };
    place(0.0f);
    for (int f = 0; f < 80; ++f) s.render(view, items, f == 0);
    std::vector<std::vector<float>> seen;
    for (int f = 1; f <= 90; ++f) {  // there, and half of the way back
        place(static_cast<float>(f) / 60.0f);
        s.render(view, items);
        seen.push_back(blocksOf(s.read()));
    }
    // flicker: how far a frame is off the middle of the two around it
    float flicker = 0.0f, worst = 0.0f;
    for (size_t f = 1; f + 1 < seen.size(); ++f) {
        std::vector<float> middle(seen[f].size());
        for (size_t i = 0; i < middle.size(); ++i) middle[i] = (seen[f - 1][i] + seen[f + 1][i]) * 0.5f;
        const float off = apart(seen[f], middle);
        flicker += off / static_cast<float>(seen.size() - 2);
        worst = std::max(worst, off);
    }
    s.save("lamp_moving", s.read());
    for (int f = 0; f < 150; ++f) s.render(view, items);
    const auto settled = blocksOf(s.read());
    s.save("lamp_settled", s.read());
    const float behind = apart(seen.back(), settled);
    std::printf("  flicker %.2f %% of the light a frame (the worst one %.2f %%); in motion %.1f %% off what it settles at\n", static_cast<double>(flicker * 100.0f), static_cast<double>(worst * 100.0f), static_cast<double>(behind * 100.0f));
    float left[4] = {}, back[4] = {};
    const auto after = [&](bool lamp, float (&out)[4]) {
        scene.lamp = lamp;
        scene.light(view.lighting);
        for (int f = 1, k = 0; f <= 60; ++f) {
            s.render(view, items);
            if (f == 2 || f == 10 || f == 30 || f == 60) out[k++] = Stage::mean(s.read());
        }
    };
    const float level = Stage::mean(s.read());
    after(false, left);
    after(true, back);
    std::printf("  switched off, left after 2, 10, 30, 60 frames: %.3f %.3f %.3f %.3f; on again, there: %.3f %.3f %.3f %.3f\n", static_cast<double>(left[0] / level), static_cast<double>(left[1] / level), static_cast<double>(left[2] / level),
                static_cast<double>(left[3] / level), static_cast<double>(back[0] / level), static_cast<double>(back[1] / level), static_cast<double>(back[2] / level), static_cast<double>(back[3] / level));
    CHECK(flicker < 0.005f && worst < 0.02f);
    CHECK(behind < 0.12f);
    // (live light averages the lamps' light and the bounces together: slower)
    const bool patches = g_way != Way::LiveLight;
    CHECK((left[2] - s.black) / level < (patches ? 0.25f : 0.6f) && (left[3] - s.black) / level < (patches ? 0.1f : 0.4f));
    CHECK(back[3] / level > (patches ? 0.85f : 0.7f));
}

// Still objects share a structure for rays after a while. What moves, goes or comes back must be seen as if each had its own.
void testGroups(Stage& s) {
    std::printf("still objects in groups\n");
    Scene scene;
    scene.lamp = false;
    scene.boxes = {{{-12, -1, -12}, {12, 0, 12}}, {{-6, 0, -6.3f}, {6, 5, -6}}, {{-6.3f, 0, -6}, {-6, 5, 6}}};
    for (int i = 0; i < 5; ++i)
        for (int k = 0; k < 4; ++k) {
            const float x = -4.5f + 2.2f * static_cast<float>(i), z = -4.5f + 2.2f * static_cast<float>(k);
            scene.boxes.push_back({{x, 0, z}, {x + 0.3f, 2.5f + 0.4f * static_cast<float>(i), z + 0.3f}});
        }
    scene.boxes.push_back({{-1.5f, 0.2f, -5.6f}, {1.5f, 3.0f, -5.4f}, {0.9f, 0.05f, 0.05f}});
    const auto there = scene.drawn();
    auto moved = there, gone = there, ball = there;
    moved.back().instance.position[0] += 3.6f;
    moved.back().instance.yaw = 0.5f;
    gone.pop_back();
    static const MeshHandle round = s.renderer.addMesh(makeSphereMesh(0.5f, 24, 16));
    ball.back().mesh = round;
    SceneView view = Stage::look({1.0f, 2.0f, 4.0f}, {0.5f, 1.0f, -5.0f});
    view.environment.liveLight.sunShadows = 1;  // (rays that show what is there in the same frame, not only over many)
    scene.light(view.lighting);
    // The surface cache settles for longer than the frames below: both rounds begin with one that knows the place.
    if (g_way == Way::SurfaceCache)
        for (int f = 0; f < 400; ++f) s.render(view, there, f == 0);
    std::vector<Picture> seen[2];
    for (int joined = 0; joined < 2; ++joined) {
        QualityLevel q = s.quality;
        q.liveLightGroupTriangles = joined ? 500'000 : 0;
        s.renderer.setQuality(q);
        const auto run = [&](const std::vector<DrawItem>& items, int frames, bool cut = false) {
            for (int f = 0; f < frames; ++f) s.render(view, items, cut && f == 0);
            seen[joined].push_back(s.read());
        };
        run(there, 240, g_way != Way::SurfaceCache);  // (long enough for the structures that only the group used to be freed)
        run(moved, 2);
        run(moved, 120);
        run(gone, 2);
        run(gone, 60);
        run(there, 2);
        run(there, 160);  // (in a group again)
        run(ball, 2);
        run(ball, 60);
    }
    s.renderer.setQuality(s.quality);
    const char* names[] = {"still", "moved, after 2 frames", "moved", "gone, after 2 frames", "gone", "back, after 2 frames", "back again", "a ball, after 2 frames", "a ball"};
    for (size_t i = 0; i < seen[0].size(); ++i) {
        const auto with = blocksOf(seen[1][i]), without = blocksOf(seen[0][i]);
        const float off = apart(with, without), level = Stage::mean(seen[1][i]) / Stage::mean(seen[0][i]);
        // (an object at its old place shows in the few blocks it shades)
        std::vector<float> each(with.size());
        for (size_t b = 0; b < each.size(); ++b) each[b] = std::abs(with[b] - without[b]) / std::max(without[b], 1e-6f);
        std::sort(each.begin(), each.end());
        const float worst = each[each.size() * 99 / 100];
        s.save("groups_" + std::to_string(i), seen[1][i]);
        s.save("alone_" + std::to_string(i), seen[0][i]);
        std::printf("  %-22s blocks differ by %.2f %%, a hundredth by more than %.1f %%, the whole picture is %.3f of it\n", names[i], static_cast<double>(off * 100.0f), static_cast<double>(worst * 100.0f), static_cast<double>(level));
        // (the surface cache still gains about 1 % over a thousand frames, with groups in neither round too)
        CHECK(off < 0.02f && std::abs(level - 1.0f) < (g_way == Way::SurfaceCache ? 0.02f : 0.01f));
        CHECK(worst < 0.08f);  // (13 % when the rays' scene is not built again for another mesh)
    }
}

// A car that drives past houses and lamps, seen from its seat: what is inside goes along with the camera, through one place of the world
// after another. Its light may change as the surroundings pass, not from one frame to the next, and it has to be the light a car
// standing there has.
struct Drive {
    static constexpr float kSpeed = 22.0f;  // m/s, along -z
    Scene street;
    std::vector<Box> car;
    std::vector<SceneLight> lamps;
    bool night = false;

    explicit Drive(bool atNight) : night(atNight) {
        street.boxes = {{{-60, -1, -420}, {60, 0, 40}, {0.25f, 0.25f, 0.25f}}};
        for (int i = 0; i < 22; ++i) {  // white and red houses, near and far
            const float z = -18.0f * static_cast<float>(i), side = i % 2 ? 1.0f : -1.0f, x = side * (i % 3 ? 7.0f : 14.0f);
            street.boxes.push_back({{std::min(x, x + side * 6), 0, z - 8}, {std::max(x, x + side * 6), 5, z}, i % 4 == 1 ? Vec3{0.6f, 0.15f, 0.1f} : Vec3{0.8f, 0.8f, 0.75f}});
        }
        street.lamp = false;
        street.sun = !night;
        const Vec3 gray{0.3f, 0.3f, 0.3f}, dark{0.12f, 0.12f, 0.13f}, paint{0.6f, 0.1f, 0.08f};
        car = {
            {{-0.75f, 0.30f, -1.0f}, {0.75f, 0.35f, 1.4f}, dark},       // the floor
            {{-0.75f, 1.42f, -0.4f}, {0.75f, 1.46f, 1.4f}, gray},       // the roof
            {{-0.75f, 0.30f, -2.3f}, {0.75f, 0.92f, -1.0f}, paint},     // the bonnet
            {{-0.75f, 0.60f, -1.0f}, {0.75f, 0.95f, -0.65f}, dark},     // the dashboard
            {{-0.79f, 0.30f, -1.0f}, {-0.75f, 0.95f, 1.4f}, gray},      // the doors
            {{0.75f, 0.30f, -1.0f}, {0.79f, 0.95f, 1.4f}, gray},
            {{-0.79f, 0.95f, -0.75f}, {-0.72f, 1.46f, -0.65f}, gray},   // pillars
            {{0.72f, 0.95f, -0.75f}, {0.79f, 1.46f, -0.65f}, gray},
            {{-0.79f, 0.95f, 0.3f}, {-0.72f, 1.46f, 0.45f}, gray},
            {{0.72f, 0.95f, 0.3f}, {0.79f, 1.46f, 0.45f}, gray},
            {{-0.75f, 0.30f, 1.4f}, {0.75f, 1.46f, 1.44f}, gray},       // the back
            {{0.1f, 0.35f, 0.0f}, {0.6f, 1.05f, 0.5f}, dark},           // a seat
        };
        if (!night) return;
        for (int i = 0; i < 14; ++i) {  // along the road: white, green, red
            SceneLight l;
            l.id = 200 + static_cast<uint32_t>(i);
            l.position = {i % 2 ? 4.5f : -4.5f, 4.0f, -28.0f * static_cast<float>(i) - 10.0f};
            const float colors[3][3] = {{1.0f, 0.8f, 0.5f}, {0.1f, 1.0f, 0.2f}, {1.0f, 0.1f, 0.05f}};
            std::copy_n(colors[i % 3], 3, l.color);
            l.intensity = 900.0f;
            l.range = 14.0f;
            l.castShadows = true;
            lamps.push_back(l);
        }
    }
    static float at(int frame) { return -4.0f - kSpeed * static_cast<float>(frame) / 60.0f; }
    // the whole scene with the car at z, the car's boxes last
    Scene scene(float z) const {
        Scene out = street;
        for (Box b : car) {
            b.lo.z += z, b.hi.z += z;
            out.boxes.push_back(b);
        }
        return out;
    }
    SceneView view(float z) const {
        SceneView v = Stage::look({-0.35f, 1.15f, z + 0.35f}, {-0.1f, 1.02f, z - 1.0f});
        v.nearPlane = 0.05f;
        v.projection = perspective(v.fovY, static_cast<float>(W) / static_cast<float>(H), v.nearPlane, v.farPlane);
        street.light(v.lighting);
        if (night) {
            v.lighting.ambientIntensity = 0.02f;
            v.lighting.lights = lamps;
            v.environment.exposure.fixedEV = 1.0f;
        }
        return v;
    }
};

void testCabin(Stage& s, bool night) {
    std::printf("a car that drives past houses, %s\n", night ? "at night past lamps" : "in the sun");
    const Drive drive(night);
    // which pixels show the inside of the car: the same ones all the time
    std::vector<uint8_t> inside(size_t{W} * H);
    {
        const Scene scene = drive.scene(0.0f);
        RaySceneData seen;
        std::string error;
        CHECK(buildRayScene(scene.traced(), {}, seen, &error));
        const SceneView view = drive.view(0.0f);
        const float ty = std::tan(view.fovY * 0.5f), tx = ty * static_cast<float>(W) / static_cast<float>(H);
        const Mat4& m = view.view;
        const Vec3 right{m.m[0][0], m.m[1][0], m.m[2][0]}, up{m.m[0][1], m.m[1][1], m.m[2][1]}, back{m.m[0][2], m.m[1][2], m.m[2][2]};
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const float u = ((static_cast<float>(x) + 0.5f) / W * 2 - 1) * tx, v = (1 - (static_cast<float>(y) + 0.5f) / H * 2) * ty;
                const RayHit hit = traceNearest(seen, view.cameraPosition, normalize(right * u + up * v - back));
                const uint32_t box = hit.t < 0.0f ? 0 : seen.instanceMesh[hit.instance];
                inside[size_t{y} * W + x] = box >= drive.street.boxes.size() && box != drive.street.boxes.size() + 2;  // (not the bonnet)
            }
    }
    const auto cabin = [&](const Picture& p) {  // blocks that show nothing but the inside
        std::vector<float> out;
        for (uint32_t y = 0; y + 12 <= H; y += 12)
            for (uint32_t x = 0; x + 16 <= W; x += 16) {
                float sum = 0.0f;
                bool all = true;
                for (uint32_t j = 0; j < 12; ++j)
                    for (uint32_t i = 0; i < 16; ++i) {
                        all &= inside[size_t{y + j} * W + x + i] != 0;
                        sum += luminance(p[size_t{y + j} * W + x + i]) / (16.0f * 12.0f);
                    }
                if (all) out.push_back(sum);
            }
        return out;
    };
    const auto mean = [](const std::vector<float>& v) {
        float sum = 0.0f;
        for (const float x : v) sum += x / static_cast<float>(v.size());
        return sum;
    };
    const auto frame = [&](float z, bool cut) {
        SceneView v = drive.view(z);
        const auto items = drive.scene(z).drawn();
        s.render(v, items, cut);
    };
    for (int f = 0; f < g_frames; ++f) frame(Drive::at(0), f == 0);
    constexpr int kFrames = 150;
    std::vector<std::vector<float>> seen;
    for (int f = 1; f <= kFrames; ++f) {
        frame(Drive::at(f), false);
        const Picture p = s.read();
        seen.push_back(cabin(p));
        if (f >= 100 && f < 106) s.save(std::string(night ? "cabin_night_" : "cabin_day_") + std::to_string(f), p);
    }
    float jump = 0.0f, worst = 0.0f, level = 0.0f;  // the whole cabin from a frame to the next; flicker of its blocks
    for (const auto& b : seen) level += mean(b) / kFrames;
    float flicker = 0.0f;
    for (size_t f = 1; f + 1 < seen.size(); ++f) {
        std::vector<float> middle(seen[f].size());
        for (size_t i = 0; i < middle.size(); ++i) middle[i] = (seen[f - 1][i] + seen[f + 1][i]) * 0.5f;
        const float off = apart(seen[f], middle);
        flicker += off / static_cast<float>(seen.size() - 2);
        worst = std::max(worst, off);
        jump = std::max(jump, std::abs(mean(seen[f]) - mean(seen[f - 1])) / level);
    }
    // the same car standing still at some of these places. It drives the last bit of the way: one that was only put there has the light of
    // the world's probes and not of its own, and those are up to a quarter off (screen space)
    std::printf("  place: driving / standing\n ");
    float apartAll = 0.0f;
    int places = 0;
    for (int f = 30; f <= kFrames; f += 24, ++places) {
        for (int k = 3; k > 0; --k) frame(Drive::at(f - k), k == 3);
        for (int k = 0; k < g_frames; ++k) frame(Drive::at(f), false);
        const Picture p = s.read();
        const auto still = cabin(p);
        const float a = mean(seen[static_cast<size_t>(f - 1)]), b = mean(still);
        std::printf(" %.4f/%.4f", static_cast<double>(a), static_cast<double>(b));
        apartAll += apart(seen[static_cast<size_t>(f - 1)], still);
        if (f == 102) s.save(night ? "cabin_night_still" : "cabin_day_still", p);
    }
    std::printf("\n  flicker %.2f %% a frame (worst %.2f %%), largest jump of the whole cabin %.2f %%, %.1f %% off a car that stands there\n", 100.0 * static_cast<double>(flicker), 100.0 * static_cast<double>(worst),
                100.0 * static_cast<double>(jump), 100.0 * static_cast<double>(apartAll / static_cast<float>(places)));
    if (!night && g_way != Way::None) {  // (at night the lamps it passes light it up: what is printed is mostly theirs)
        CHECK(flicker < 0.01f);  // (13.9 % when the light stayed in the world and nobody asked what moves)
        CHECK(apartAll / static_cast<float>(places) < (g_way == Way::Screen ? 0.25f : 0.1f));  // (screen space: 162 %, as bright as the street)
    }
    if (!g_series.empty()) {
        std::ofstream out(g_series);
        for (const auto& b : seen) {
            for (const float x : b) out << x << ' ';
            out << '\n';
        }
    }
}

// The pixel a point of the world is seen in, or -1.
int pixelOf(const SceneView& view, Vec3 at) {
    const Mat4 toClip = view.projection * view.view;
    const float c[4] = {at.x, at.y, at.z, 1.0f};
    float clip[4] = {};
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column) clip[column] += c[row] * toClip.m[row][column];
    const float x = (clip[0] / clip[3] * 0.5f + 0.5f) * W, y = (clip[1] / clip[3] * 0.5f + 0.5f) * H;
    return clip[3] > 0.0f && x >= 0 && y >= 0 && x < W && y < H ? static_cast<int>(y) * static_cast<int>(W) + static_cast<int>(x) : -1;
}

// A ledge on a wall, seen from below: its narrow side is four pixels wide, and half of its length lies between the texels of the light. It has
// to be lit evenly, and about as it really is: neither black, as if its light came from behind, nor dashed.
void testLedge(Stage& s) {
    std::printf("a ledge on a wall\n");
    Scene scene;
    scene.sun = scene.sky = false;
    scene.lampAt = {-3.0f, 1.0f, -3.0f};
    scene.boxes = {{{-20, -1, -6}, {20, 0, 20}}, {{-20, 0, -7}, {20, 5, -6}}, {{-20, 3.0f, -6}, {20, 3.1f, -5.9f}}};
    const auto items = scene.drawn();
    SceneView view = Stage::look({3.0f, 1.6f, 1.0f}, {-2.0f, 3.0f, -6.0f});
    view.fovY = 0.12f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    scene.light(view.lighting);
    view.environment.exposure.fixedEV -= 2.0f;
    s.gain = 4.0f;
    const auto truth = truthOf(s, scene, view, 1, 256);
    for (int f = 0; f < g_frames * 2; ++f) s.render(view, items, f == 0);
    const Picture p = s.read();
    s.save("ledge", p);
    Picture t(p.size());
    for (const auto& [pixel, light] : truth) t[pixel] = light;
    s.save("ledge_path_traced", t);
    s.gain = 1.0f;
    std::vector<float> off;
    for (int i = 0; i <= 600; ++i) {
        const int at = pixelOf(view, {-6.0f + 7.0f * static_cast<float>(i) / 600.0f, 3.0f, -5.95f});
        if (at >= 0) off.push_back(std::log2(std::max(luminance(p[static_cast<size_t>(at)]), 1e-4f) / std::max(luminance(t[static_cast<size_t>(at)]), 1e-4f)));
    }
    std::sort(off.begin(), off.end());
    CHECK(off.size() > 50);
    if (off.size() <= 50) return;
    const float low = off[off.size() / 20], middle = off[off.size() / 2], high = off[off.size() * 19 / 20];
    std::printf("  its lower side against the truth, in stops: %.2f, the darkest twentieth %.2f, the brightest %.2f\n", static_cast<double>(middle), static_cast<double>(low), static_cast<double>(high));
    if (g_way != Way::Screen) CHECK(low > -0.45f && high < 0.45f);  // (-0.9 where a texel of its own is missing. Screen space misses the ground that is not in the picture)
}

// A car creeps past houses at night, seen from its seat, away from what its headlights light. Light is even along a kerb: texels
// at an edge that take neither of its sides for theirs are dark dots there, and the history draws them out into streaks beside a car.
void testHeadlights(Stage& s) {
    std::printf("a street beside a car's headlights\n");
    constexpr float kSpeed = 3.0f;  // m/s, along -z
    Scene street;
    street.sun = street.lamp = false;
    street.boxes = {{{-60, -1, -160}, {60, 0, 40}, {0.2f, 0.2f, 0.2f}}, {{3.0f, 0, -160}, {5.0f, 0.15f, 40}, {0.35f, 0.33f, 0.3f}}};  // the road, a pavement
    for (int i = 0; i < 9; ++i) {
        const float z = 8.0f - 14.0f * static_cast<float>(i);
        street.boxes.push_back({{5, 0, z - 12}, {12, 4, z}, {0.7f, 0.65f, 0.5f}});
        street.boxes.push_back({{4.9f, 0, z - 12}, {5, 0.5f, z}, {0.2f, 0.2f, 0.2f}});  // its darker foot
        street.boxes.push_back({{4.6f, 0.15f, z - 6}, {5, 0.4f, z - 4}, {0.5f, 0.5f, 0.5f}});  // a step
        street.boxes.push_back({{-13, 0, z - 9}, {-6, 4, z}, {0.5f, 0.2f, 0.15f}});
    }
    const auto items = street.drawn();
    const auto view = [&](float z) {
        SceneView v = Stage::look({-0.35f, 1.2f, z}, {4.0f, 0.3f, z - 6.0f});
        v.fovY = 0.45f;  // (close: the picture is small, and a texel of the light is eight of its pixels)
        v.projection = perspective(v.fovY, static_cast<float>(W) / static_cast<float>(H), v.nearPlane, v.farPlane);
        street.light(v.lighting);
        v.lighting.ambientIntensity = 0.02f;
        v.environment.exposure.fixedEV = 0.0f;
        for (int side = 0; side < 2; ++side) {
            SceneLight l;
            l.id = 300 + static_cast<uint32_t>(side);
            l.type = LightType::Spot;
            l.position = {side ? 0.6f : -0.6f, 0.7f, z - 2.0f};
            l.direction = normalize(Vec3{0.03f, -0.07f, -1.0f});
            l.right = normalize(cross(l.direction, Vec3{0, 1, 0}));
            l.up = cross(l.right, l.direction);
            l.color[0] = 1.0f, l.color[1] = 0.9f, l.color[2] = 0.7f;
            l.intensity = 6000.0f;
            l.range = 60.0f;
            l.innerAngle = 0.25f;
            l.outerAngle = 0.6f;
            l.castShadows = true;
            v.lighting.lights.push_back(l);
        }
        return v;
    };
    const auto at = [&](int frame) { return -kSpeed * static_cast<float>(frame) / 60.0f; };
    const auto frame = [&](float z, bool cut) {
        SceneView v = view(z);
        s.render(v, items, cut);
    };
    for (int f = 0; f < g_frames; ++f) frame(at(0), f == 0);
    const Picture stood = s.read();
    constexpr int kFrames = 120;
    for (int f = 1; f <= kFrames; ++f) frame(at(f), false);
    const Picture drove = s.read();
    s.save("headlights_stood", stood);
    s.save("headlights_drove", drove);
    // the light along a line down the street: how far the darkest fiftieth of it lies below what is around it, in stops
    const auto dark = [&](const Picture& p, float z, float x, float y) {
        const SceneView v = view(z);
        std::vector<float> light;
        for (float ahead = 3.0f; ahead < 9.0f; ahead *= 1.003f)
            if (const int pixel = pixelOf(v, {x, y, z - ahead}); pixel >= 0) light.push_back(luminance(p[static_cast<size_t>(pixel)]));
        std::vector<float> stops;
        const auto reach = static_cast<std::ptrdiff_t>(light.size() / 8);
        for (std::ptrdiff_t i = reach; i + reach < static_cast<std::ptrdiff_t>(light.size()); ++i) {
            std::vector<float> around(light.begin() + i - reach, light.begin() + i + reach + 1);
            std::nth_element(around.begin(), around.begin() + reach, around.end());
            stops.push_back(std::log2(std::max(light[static_cast<size_t>(i)], 1e-6f) / std::max(around[static_cast<size_t>(reach)], 1e-6f)));
        }
        std::sort(stops.begin(), stops.end());
        return stops.empty() ? -99.0f : stops[stops.size() / 50];
    };
    float worst = 0.0f;
    for (const bool driving : {false, true}) {
        const Picture& p = driving ? drove : stood;
        const float z = at(driving ? kFrames : 0);
        const float top = dark(p, z, 3.1f, 0.15f), side = dark(p, z, 3.0f, 0.09f);
        std::printf("  %-8s darkest places, in stops: a pavement at its kerb %.2f, the kerb %.2f\n", driving ? "driving" : "standing", static_cast<double>(top), static_cast<double>(side));
        worst = std::min({worst, top, side});
    }
    CHECK(worst > -0.25f);  // (-0.4 to -0.5 at the lowest quality when they were there)
}

// A camera that turns around fast: what comes into view was not on the screen before, and is lit at once.
void testTurn(Stage& s) {
    std::printf("a camera that turns fast\n");
    const Scene scene;
    const auto items = scene.drawn();
    const Vec3 eye{2.0f, 1.5f, 3.0f};
    const auto at = [&](float turn) {
        SceneView v = Stage::look(eye, eye + Vec3{-std::cos(turn), -0.2f, std::sin(turn)});
        scene.light(v.lighting);
        return v;
    };
    for (int f = 0; f < 80; ++f) {
        SceneView v = at(-1.2f);
        s.render(v, items, f == 0);
    }
    for (int f = 1; f <= 15; ++f) {  // 150 degrees in a quarter of a second
        SceneView v = at(-1.2f + 2.6f * static_cast<float>(f) / 15.0f);
        s.render(v, items);
    }
    std::vector<std::vector<float>> seen;
    for (int f = 0; f <= 150; ++f) {
        if (f == 0 || f == 4 || f == 14 || f == 40 || f == 150) seen.push_back(blocksOf(s.read()));
        if (f == 0) s.save("turned", s.read());
        SceneView v = at(1.4f);
        s.render(v, items);
    }
    s.save("turned_settled", s.read());
    const float off[4] = {apart(seen[0], seen[4]), apart(seen[1], seen[4]), apart(seen[2], seen[4]), apart(seen[3], seen[4])};
    std::printf("  off what it settles at when it stops, and 4, 14, 40 frames later: %.1f %.1f %.1f %.1f %%\n", static_cast<double>(off[0] * 100.0f), static_cast<double>(off[1] * 100.0f), static_cast<double>(off[2] * 100.0f),
                static_cast<double>(off[3] * 100.0f));
    CHECK(off[0] < 0.25f && off[2] < 0.12f);
}

// Ground that is no model (a terrain, through BakeGeometry.h) lights what stands on it, also where the camera does not see it.
void redGround(const World&, const BakeRegion& region, std::vector<BakeGeometry>& out) {
    auto mesh = std::make_shared<MeshData>();
    for (const Vec3 p : {Vec3{-1, 0, -1}, Vec3{-1, 0, 1}, Vec3{1, 0, 1}, Vec3{1, 0, -1}}) {
        MeshVertex v{};
        v.position[0] = p.x * region.range;
        v.position[2] = p.z * region.range;
        v.normal[1] = 1.0f;
        mesh->vertices.push_back(v);
    }
    mesh->indices = {0, 1, 2, 0, 2, 3};
    BakeGeometry g;
    g.mesh = std::move(mesh);
    g.transform.m[3][1] = static_cast<float>(-region.origin.exactY());
    g.colorWidth = g.colorHeight = 1;
    g.color = {219, 63, 63, 255};  // linear 0.7, 0.05, 0.05
    out.push_back(std::move(g));
}
void testGround(Stage& s) {
    std::printf("the ground\n");
    ComponentRegistry registry;
    registerBuiltins(registry);
    registry.finalize();
    World world(registry);
    addBakeGeometrySource(redGround);
    Scene scene;
    scene.lamp = scene.sky = false;
    scene.boxes = {{{-20, 0, -1}, {20, 12, 0}}};
    const auto items = scene.drawn();
    SceneView view = Stage::look({0, 4, 5}, {0, 4, 0});
    scene.light(view.lighting);
    view.lighting.sunDirection = {0, 1, 0};
    for (int f = 0; f < 80; ++f) {
        for (const ExtensionType& type : RendererExtensionRegistry::instance().types())
            if (std::string_view(type.id) == "me.livelight") type.collect(world, nullptr, view.lighting, view.lighting.extensions[type.id]);
        s.render(view, items, f == 0);
    }
    const Vec3 is = s.read()[size_t{H / 2} * W + W / 2];
    removeBakeGeometrySource(redGround);
    // half of what the wall sees is ground (as far as rays reach) that gives back 0.7 and 0.05 of the sun
    std::printf("  the wall over red ground: %.3f %.3f %.3f (about %.2f %.2f, a little less: rays end at 100 m)\n", static_cast<double>(is.x), static_cast<double>(is.y), static_cast<double>(is.z), 0.5 * 0.7 * 4.0, 0.5 * 0.05 * 3.8);
    CHECK(std::abs(is.x / 1.4f - 0.93f) < 0.12f && std::abs(is.y - 0.095f) < 0.05f);
}

// Leaves with a cutoff above every alpha are left out of the scene for rays, without a graphics card.
void testPassed() {
    std::printf("what rays pass\n");
    MaterialLook leaves;
    leaves.clip = true;
    leaves.baseMap = 1;
    leaves.cutoff = 2.0f;
    CHECK(raysPass(leaves));
    leaves.cutoff = 1.0f;  // (a full alpha still stops a ray)
    CHECK(!raysPass(leaves));
    leaves.cutoff = 2.0f;
    leaves.baseMap = 0;  // (without a texture nothing is cut)
    CHECK(!raysPass(leaves));
    leaves.baseMap = 1;
    leaves.clip = false;
    CHECK(!raysPass(leaves));
}

// Who moves with whom (LiveCarriers.h), without a graphics card.
void testCarriers() {
    std::printf("what moves as one\n");
    using Pose = LiveCarriers::Pose;
    LiveCarriers carriers;
    constexpr float kStep = 1.0f / 60.0f;
    Pose car = Pose::of({10, 0, 0}, 0, 0, 0), truck = Pose::of({10, 0, -30}, 3.1f, 0, 0);
    const Vec3 seat{0.4f, 0.8f, 0.5f};
    const auto frame = [&](float forward, float turn, bool cut = false) {
        const Pose wasCar = car, wasTruck = truck;
        car = car * Pose::of({0, 0, -forward}, turn, 0, 0);
        truck = truck * Pose::of({0, 0, -0.2f}, 0, 0, 0);
        const auto body = [](uint32_t entity, const Pose& now, const Pose& before, Vec3 half) {
            return LiveCarriers::Body{entity, now, before, half * -1.0f, half, 1.0f};
        };
        const Pose inside{.at = seat};
        const LiveCarriers::Body bodies[] = {body(1, car, wasCar, {0.8f, 0.7f, 2.0f}), body(2, car * inside, wasCar * inside, {0.3f, 0.4f, 0.3f}),
                                             body(3, truck, wasTruck, {1.2f, 1.5f, 4.0f})};
        carriers.update(bodies, kStep, cut);
    };
    frame(0.0f, 0.0f);
    CHECK(carriers.carrierOf(1) == 0);  // (it stands: the world's)
    for (int i = 0; i < 60; ++i) frame(0.35f, 0.01f);
    const uint32_t its = carriers.carrierOf(1);
    CHECK(its != 0 && carriers.carrierOf(2) == its);                          // the seat goes with the car
    CHECK(carriers.carrierOf(3) != 0 && carriers.carrierOf(3) != its);        // the truck does not
    if (its == 0) return;
    const uint32_t id = carriers[its - 1].id;
    CHECK(carriers[its - 1].moves && !carriers[its - 1].young);
    // a place on the seat stays the same place in the car's space, through a bend
    const Vec3 at = carriers[its - 1].pose.inverse().place(car.place(seat));
    for (int i = 0; i < 60; ++i) frame(0.35f, -0.02f);
    CHECK(carriers.carrierOf(1) == its && carriers[its - 1].id == id);
    CHECK(lengthSq(carriers[its - 1].pose.inverse().place(car.place(seat)) - at) < 0.01f * 0.01f);
    // it stops: nothing changes hands
    for (int i = 0; i < 120; ++i) frame(0.0f, 0.0f);
    CHECK(carriers.carrierOf(1) == its && carriers[its - 1].id == id && !carriers[its - 1].moves);
    // it is put somewhere else: that is no driving, and it begins anew when it does
    frame(60.0f, 0.0f);
    CHECK(carriers.carrierOf(1) == 0 && carriers.carrierOf(2) == 0);
    frame(0.35f, 0.0f);
    CHECK(carriers.carrierOf(1) != 0 && carriers.carrierOf(1) == carriers.carrierOf(2) && carriers[carriers.carrierOf(1) - 1].id != id);
    carriers.clear();
    CHECK(carriers.empty() && carriers.carrierOf(1) == 0);
    // another scene, whose walls have the numbers of what was there
    frame(1.5f, 0.0f, true);
    CHECK(carriers.empty());
}

int testGpu(ContextSettings context, const std::string& picture, const std::string& only, bool must) {
    setLogSink(sink);
    AppWindowSettings ws;
    ws.title = "livelight_tests";
    ws.width = W;
    ws.height = H;
    ws.context = context;
    ws.context.vsync = false;
    ws.shaderDirectory = g_shaders;
    ws.errorDialogs = false;
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU test: %s\n", error.c_str());
        return must ? 1 : 0;
    }
    if (g_way == Way::OwnTree) {
#ifdef _WIN32
        _putenv_s("ME_LIVE_LIGHT_TREE", "1");
#else
        setenv("ME_LIVE_LIGHT_TREE", "1", 1);
#endif
    }
    else if (!app.device().caps().rayQuery) {
        std::printf("  no GPU test: %s\n", app.device().caps().rayQueryReason.c_str());
        app.shutdown();
        return must ? 1 : 0;
    }
    g_apiErrors = 0;
    registerLiveLight();
    {
        auto tracer = PathTracer::create(app.device(), ws.shaderDirectory, PathTracer::Choice::Auto, &error);
        SceneRenderer renderer;
        const bool ready = tracer && renderer.init(app.device(), g_shaders, &error);
        if (!ready) std::printf("  %s\n", error.c_str());
        CHECK(ready);
        if (ready) {
            CHECK(app.setOffscreen(true, 64, 64));  // (real frames: the light in the world is kept from one to the next)
            Stage s{app, renderer, *tracer, picture};
            const auto target = renderer.createTarget();
            renderer.setTarget(target);
            renderer.ensureTarget(W, H);
            s.quality.antiAliasing = g_taa ? AntiAliasing::TAA : AntiAliasing::None;
            s.quality.surfaceCacheQuality = g_cacheQuality;
            renderer.setQuality(s.quality);
            renderer.setShadowSettings(ShadowSettings{});
            calibrate(s);
            if (g_way != Way::LiveLight) {  // (its pipelines are made when a view first asks for it)
                SceneView v = Stage::look(kRooms[0].eye, kRooms[0].to);
                s.render(v, Scene{}.drawn(), true);
            }
            app.device().waitPipelines();
            const auto wanted = [&](const char* name) { return only.empty() || std::string_view(name).find(only) != std::string_view::npos; };
            if (wanted("rooms")) testRooms(s);
            if (wanted("spot")) testSpot(s);
            if (wanted("door")) testDoor(s);
            if (wanted("cut")) testCut(s);
            if (wanted("crowded")) testCrowded(s);
            if (wanted("night")) testNight(s);
            if (wanted("shade")) testShade(s);
            if (wanted("mirror") && g_way != Way::OwnTree) testMirror(s);  // (reflections need the card's own rays)
            if (wanted("curtain")) testCurtain(s);
            if (wanted("sun")) testSun(s);
            if (wanted("moving")) testMoving(s);
            if (wanted("carried lamp")) testLamp(s);
            if (wanted("turn")) testTurn(s);
            if (wanted("ledge")) testLedge(s);
            if (wanted("headlights")) testHeadlights(s);
            if (wanted("cabin day")) testCabin(s, false);
            if (wanted("cabin night")) testCabin(s, true);
            if (wanted("ground")) testGround(s);
            if (wanted("still groups") && g_way != Way::OwnTree) testGroups(s);
            app.device().waitIdle();
            renderer.setTarget(0);
            renderer.destroyTarget(target);
            app.setOffscreen(false);
        }
        app.device().waitIdle();
        renderer.shutdown();
    }
    unregisterLiveLight();
    CHECK(g_apiErrors == 0);
    app.shutdown();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
    ContextSettings context;
    std::string picture, only;
    bool gpu = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--gpu") {
            gpu = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') picture = argv[++i];
        }
        else if (arg == "--only" && i + 1 < argc) only = argv[++i];
        else if (arg == "--frames" && i + 1 < argc) g_frames = std::max(std::atoi(argv[++i]), 2);
        else if (arg == "--quality" && i + 1 < argc) g_cacheQuality = static_cast<uint32_t>(std::clamp(std::atoi(argv[++i]), 1, 5));
        else if (arg == "--shaders" && i + 1 < argc) g_shaders = argv[++i];
        else if (arg == "--surface-cache") g_way = Way::SurfaceCache;
        else if (arg == "--small-detail" && i + 1 < argc) g_smallDetail = static_cast<float>(std::atof(argv[++i]));
        else if (arg == "--tree") g_way = Way::OwnTree;
        else if (arg == "--screen-space") g_way = Way::Screen;  // (for comparison: cabin)
        else if (arg == "--no-gi") g_way = Way::None;
        else if (arg == "--taa") g_taa = true;
        else if (arg == "--series" && i + 1 < argc) g_series = argv[++i];  // (cabin: every block of the inside, a line a frame)
        else if (arg == "--validation") context.validation = true;
        else if (std::string flagError; parseGraphicsFlag(argv[i], context, &flagError) && !flagError.empty()) std::printf("%s\n", flagError.c_str());
    }
    if (only.empty() || only == "passed") testPassed();
    if (only.empty() || only == "carriers") testCarriers();
    if (only == "carriers") return me::testing::report("livelight_tests");
    const char* skip = std::getenv("ME_TEST_SKIP_GPU");
    if (gpu || !skip || !*skip || *skip == '0')
        if (testGpu(context, picture, only, gpu) != 0) return 1;
    return me::testing::report("livelight_tests");
}

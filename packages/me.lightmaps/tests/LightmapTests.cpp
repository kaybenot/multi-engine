// Tests of me.lightmaps: the file, places in pages, texels and seams without a GPU; with one, a small courtyard is baked and
// drawn from its lightmaps, and compared with the same light drawn live and on paper.
//   lightmap_tests [--gpu [picture prefix]]     --gpu: a missing GPU is a failure; ME_TEST_SKIP_GPU=1 leaves that part out
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <random>
#include <string>
#include <thread>

#include "../render/LightmapRendering.h"
#include "DeferredLighting.h"
#include "LightmapBaker.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/lightmaps/LightmapComponents.h"
#include "me/netcode/NetComponents.h"
#include "me/packages/Package.h"
#include "me/render/AppWindow.h"
#include "me/render/WorldView.h"
#include "me/rendering/RenderingAssets.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"

namespace me {
std::unique_ptr<Package> createLightmapsPackage();
}

using namespace me;
using namespace me::lightmaps;
using namespace me::raytracing;
namespace fs = std::filesystem;

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }
float length(Vec3 v) { return std::sqrt(lengthSq(v)); }

fs::path testFolder() {
    const fs::path p = fs::temp_directory_path() / ("me_lightmap_tests_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(p / "Assets");
    return p;
}

Mat4 place(Vec3 at, Vec3 scale = {1, 1, 1}) {
    Mat4 m = Mat4::identity();
    m.m[0][0] = scale.x, m.m[1][1] = scale.y, m.m[2][2] = scale.z;
    m.m[3][0] = at.x, m.m[3][1] = at.y, m.m[3][2] = at.z;
    return m;
}

// ================================================================================== the file

void testFile(const fs::path& folder) {
    std::printf("file\n");
    LightmapHeader h;
    h.pageSize = 64;
    h.name = "Night";
    h.has[2] = true;
    h.pages.resize(17);
    for (uint32_t i = 0; i < 17; ++i) h.pages[i].min = {static_cast<float>(i), 0, 0}, h.pages[i].max = {static_cast<float>(i) + 1, 2, 3};
    LightmapObject o;
    o.mesh = 77;
    o.position = WorldPosition::at(1e6 + 0.125, -3.5, 2e6 + 0.0625);
    o.rect = {16, 8, 12, 20, 24};
    h.objects = {o};
    h.lights = {{4, {}, {0, -1, 0}, 2}};
    CHECK(h.lowTextures() == 2 && h.textures() == 19);
    const fs::path file = folder / "a" / "Night.lightmap";
    std::string error;
    const auto blocks = [](uint32_t texture, uint32_t layer) { return std::vector<uint8_t>(16 * 16 * 16, static_cast<uint8_t>(texture * 3 + layer)); };
    {
        LightmapWriter w;
        CHECK(w.begin(file, h, &error));
        CHECK(!w.add(19, LightmapLayer::Light, blocks(0, 0)) && !w.add(0, LightmapLayer::Light, {1, 2, 3}));
        for (uint32_t t = 19; t-- > 0;)
            for (uint32_t k = 0; k < 3; ++k) {
                if (t == 0 && k == 2) CHECK(!w.finish(&error) && !fs::exists(file));  // one is missing
                CHECK(w.add(t, static_cast<LightmapLayer>(k), blocks(t, k), &error));
            }
        CHECK(w.finish(&error));
    }
    {
        LightmapWriter dropped;  // a bake that was cancelled leaves the old file alone
        CHECK(dropped.begin(file, h, &error));
    }
    size_t files = 0;
    for (const auto& f : fs::directory_iterator(file.parent_path())) files += f.is_regular_file();
    CHECK(files == 1);

    auto f = vfs::open(file);
    LightmapHeader r;
    CHECK(f && readLightmapHeader(*f, r, &error));
    if (!f) return;
    CHECK(r.name == "Night" && r.pageSize == 64 && r.pages.size() == 17 && r.has[0] && r.has[2] && r.objects.size() == 1 && r.lights.size() == 1);
    CHECK(r.objects[0].position.exactX() == 1e6 + 0.125 && r.objects[0].rect.height == 24 && r.objects[0].axes[4] == 1.0f && r.lights[0].channel == 2);
    TextureData t;
    CHECK(readLightmapTexture(*f, r, 18, LightmapLayer::Mask, t) && t.format == TextureFormat::BC7 && t.mips[0] == blocks(18, 2));
    CHECK(readLightmapTexture(*f, r, 0, LightmapLayer::Light, t) && t.format == TextureFormat::BC6H && t.mips[0] == blocks(0, 0));
    CHECK(!readLightmapTexture(*f, r, 19, LightmapLayer::Light, t));

    // damaged files say so and nothing else happens
    std::vector<char> bytes(fs::file_size(file));
    std::ifstream(file, std::ios::binary).read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    std::mt19937 random(5);
    const fs::path broken = folder / "broken.lightmap";
    uint32_t refused = 0;
    for (int i = 0; i < 400; ++i) {
        std::vector<char> b = bytes;
        if (i % 4 == 0) b.resize(random() % b.size());
        else
            for (int k = 0; k < 4 && !b.empty(); ++k) b[random() % std::min<size_t>(b.size(), 1200)] = static_cast<char>(random());
        std::ofstream(broken, std::ios::binary).write(b.data(), static_cast<std::streamsize>(b.size()));
        auto g = vfs::open(broken);
        LightmapHeader x;
        if (!g || !readLightmapHeader(*g, x, &error)) ++refused;
        else
            for (const LightmapObject& y : x.objects) CHECK(y.rect.page < x.pages.size() && y.rect.x + y.rect.width <= x.pageSize);
    }
    CHECK(refused > 100);

    // places: the mesh's 0 and 1 are the middles of the first and the last texel, in the page and in its small version
    const LightmapTransform full = lightmapTransform(o.rect, 64, false), low = lightmapTransform(o.rect, 64, true);
    CHECK(near(full.offset[0] * 64, 8.5f, 1e-4f) && near((full.offset[0] + full.scale[0]) * 64, 27.5f, 1e-4f));
    CHECK(near(low.offset[0] * 64, 2.5f, 1e-4f) && near((low.offset[1] + low.scale[1]) * 64, 8.5f, 1e-4f));  // page 16: the first of its texture
}

// ================================================================================== places and texels

void testLayout() {
    std::printf("layout\n");
    MeshData cube = makeCubeMesh(), sphere = makeSphereMesh(), plane = makePlaneMesh();
    std::vector<BakeObject> objects;
    std::mt19937 random(3);
    const auto number = [&](float a, float b) { return a + (b - a) * static_cast<float>(random() % 10000) / 10000.0f; };
    for (int i = 0; i < 300; ++i) {
        BakeObject o;
        o.data = i % 3 == 0 ? &cube : i % 3 == 1 ? &sphere : &plane;
        o.toBake = place({number(-100, 100), 0, number(-100, 100)}, {number(0.2f, 4), number(0.2f, 4), number(0.2f, 4)});
        objects.push_back(o);
    }
    const LayoutSettings s{8.0f, 256};
    const Layout l = layoutObjects(objects, s);
    CHECK(l.rects.size() == objects.size() && l.pages > 1);
    std::vector<uint8_t> used(size_t{l.pages} * 256 * 256, 0);
    uint64_t area = 0;
    bool overlap = false;
    for (const LightmapRect& r : l.rects) {
        CHECK(r.x % 4 == 0 && r.y % 4 == 0 && r.width % 4 == 0 && r.height % 4 == 0 && r.x + r.width <= 256 && r.y + r.height <= 256 && r.page < l.pages);
        area += uint64_t{r.width} * r.height;
        for (uint32_t y = r.y; y < uint32_t{r.y} + r.height; ++y)
            for (uint32_t x = r.x; x < uint32_t{r.x} + r.width; ++x) overlap |= used[(size_t{r.page} * 256 + y) * 256 + x]++ != 0;
    }
    CHECK(!overlap);
    const double filled = static_cast<double>(area) / static_cast<double>(used.size());
    std::printf("  %zu objects on %u pages, %.0f%% filled\n", objects.size(), l.pages, filled * 100);
    CHECK(filled > 0.75);
    CHECK(layoutObjects(objects, s).rects[17].x == l.rects[17].x);  // the same again

    // the density that was asked for, on every side; an object larger than a page is cut down and said so
    BakeObject floor;
    floor.data = &plane;
    floor.toBake = place({}, {8, 1, 3});
    Layout one = layoutObjects({&floor, 1}, {10.0f, 1024});
    CHECK(one.rects[0].width >= 80 && one.rects[0].width <= 88 && one.rects[0].height >= 30 && one.rects[0].height <= 36 && one.notes.empty());
    floor.resolution = 2.0f;
    one = layoutObjects({&floor, 1}, {10.0f, 1024});
    CHECK(one.rects[0].width >= 160 && one.rects[0].width <= 168);
    one = layoutObjects({&floor, 1}, {1000.0f, 256});
    CHECK(one.rects[0].width == 256 && one.pages == 1 && one.notes.size() == 1);

    // texels of a plane lie on it, from corner to corner
    const std::vector<Texel> t = objectTexels(floor, 16, 8);
    Vec3 low{1e9f, 0, 1e9f}, high{-1e9f, 0, -1e9f};
    for (const Texel& x : t) {
        CHECK(x.chart != Texel::kNone && near(x.position.y, 0, 1e-5f) && x.normal.y > 0.999f);
        low = {std::min(low.x, x.position.x), 0, std::min(low.z, x.position.z)}, high = {std::max(high.x, x.position.x), 0, std::max(high.z, x.position.z)};
    }
    CHECK(near(low.x, -4, 1e-3f) && near(high.x, 4, 1e-3f) && near(low.z, -1.5f, 1e-3f) && near(high.z, 1.5f, 1e-3f));

    // a cube: no texel is wanted by two sides, points stay on the surface, also of a mirrored and squashed one
    for (const Vec3 scale : {Vec3{1, 1, 1}, Vec3{-2, 0.5f, 3}}) {
        BakeObject box;
        box.data = &cube;
        box.toBake = place({5, 1, 2}, scale);
        const Layout b = layoutObjects({&box, 1}, {8.0f, 256});
        uint32_t clashes = 0, on = 0, wrong = 0;
        for (const Texel& x : objectTexels(box, b.rects[0].width, b.rects[0].height, 0, 0, &clashes)) {
            if (x.chart == Texel::kNone) continue;
            ++on;
            const Vec3 q = x.position - Vec3{5, 1, 2};
            const Vec3 a{std::fabs(q.x / scale.x), q.y / scale.y, std::fabs(q.z / scale.z)};  // stands on y = 0
            const bool face = near(a.x, 0.5f, 1e-4f) || near(a.z, 0.5f, 1e-4f) || near(a.y, 0, 1e-4f) || near(a.y, 1, 1e-4f);
            // out of the box
            const Vec3 out = q - Vec3{0, scale.y * 0.5f, 0};
            wrong += !face || dot(out, x.normal) <= 0.0f || dot(x.normal, x.face) < 0.99f;
        }
        CHECK(clashes == 0 && on > 100 && wrong == 0);
        CHECK(objectSeams(box, b.rects[0].width, b.rects[0].height).empty());  // its edges are sharp: no light has to go on over them
    }
    // a sphere is cut open once: both sides of the cut are the same place
    BakeObject ball;
    ball.data = &sphere;
    ball.toBake = place({0, 0, 0}, {4, 4, 4});
    const std::vector<Texel> on = objectTexels(ball, 64, 32);
    const std::vector<SeamPoint> seams = objectSeams(ball, 64, 32);
    CHECK(!seams.empty());
    float worst = 0.0f;
    for (const SeamPoint& p : seams) {
        Vec3 at[2] = {};
        for (int side = 0; side < 2; ++side) {
            float sum = 0;
            for (int k = 0; k < 4; ++k) {
                if (p.weight[side][k] > 1e-3f) CHECK(on[p.texel[side][k]].chart != Texel::kNone);
                at[side] = at[side] + on[p.texel[side][k]].position * p.weight[side][k];
                sum += p.weight[side][k];
            }
            CHECK(near(sum, 1, 1e-4f));
        }
        worst = std::max(worst, length(at[0] - at[1]));
    }
    std::printf("  a sphere's seam: %zu points, both sides at most %.3f m apart\n", seams.size(), worst);
    CHECK(worst < 0.2f);
}

// Light from one direction and from everywhere, mixed: the light for other normals is what it should be.
void testBend() {
    std::printf("direction\n");
    const Vec3 n{0, 1, 0};
    float worst = 0.0f;
    for (const float share : {0.0f, 0.3f, 0.7f, 1.0f})
        for (const float angle : {0.0f, 0.5f, 0.8f, 1.0f}) {
            const Vec3 d{std::sin(angle), std::cos(angle), 0};
            const Vec3 m = d * share + n * ((1.0f - share) * 2.0f / 3.0f);
            const Vec3 bend = lightmapBend(m, n);
            // light that gives 1 at n: the directional part p, so that p + (1 - p) = 1
            for (const float tilt : {-0.4f, 0.4f}) {
                const Vec3 other{std::sin(tilt), std::cos(tilt), 0};
                const float expected = share * std::max(dot(other, d), 0.0f) / std::max(dot(n, d), 0.25f) + (1.0f - share);
                worst = std::max(worst, std::fabs(1.0f + dot(other - n, bend) - expected));
            }
        }
    std::printf("  normals tilted by 23 degrees: at most %.3f off\n", worst);
    CHECK(worst < 0.02f);
    CHECK(lengthSq(lightmapBend({}, n)) == 0.0f);

    // lights that reach the same place get different channels, others share them
    std::vector<RayLight> lights(8);
    for (size_t i = 0; i < lights.size(); ++i) lights[i].direct = false, lights[i].range = 3.0f, lights[i].position = {static_cast<float>(i) * 10.0f, 0, 0};
    lights[7].type = RayLight::Type::Directional;
    lights[6].direct = true;
    uint32_t left = 9;
    assignMaskChannels(lights, left);
    CHECK(left == 0 && lights[7].channel == 0 && lights[6].channel == RayLight::kNoChannel);
    for (size_t i = 0; i < 6; ++i) CHECK(lights[i].channel == 1);
    for (RayLight& l : lights) l.position = {};
    assignMaskChannels(lights, left);
    CHECK(left == 3);  // the sun and three lamps
}

// ================================================================================== with a GPU

EntityId model(World& w, Vec3 at, Vec3 scale, uint32_t tint, bool isStatic = true, BuiltinMesh mesh = BuiltinMesh::Cube) {
    const EntityId e = w.create();
    auto* t = w.add<Transform>(e);
    t->position = at;
    t->scale = scale;
    auto* m = w.add<Model>(e);
    m->mesh = static_cast<uint64_t>(mesh);
    m->tint = tint;
    if (isStatic) w.add(w.registry().idOf(kStaticName), e);
    return e;
}

struct Image {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
    Vec3 color(int cx, int cy) const {
        Vec3 sum;
        for (int y = cy - 1; y <= cy + 1; ++y)
            for (int x = cx - 1; x <= cx + 1; ++x) {
                const uint8_t* p = &rgba[(static_cast<size_t>(std::clamp(y, 0, static_cast<int>(height) - 1)) * width + static_cast<size_t>(std::clamp(x, 0, static_cast<int>(width) - 1))) * 4];
                sum = sum + Vec3{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])};
            }
        return sum * (1.0f / (9 * 255.0f));
    }
    void write(const std::string& path) const {
        std::ofstream out(path, std::ios::binary);
        out << "P6\n" << width << " " << height << "\n255\n";
        for (size_t i = 0; i < rgba.size(); i += 4) out.write(reinterpret_cast<const char*>(&rgba[i]), 3);
    }
};
double difference(const Image& a, const Image& b, uint32_t* off = nullptr) {
    double sum = 0;
    if (off) *off = 0;
    for (size_t i = 0; i < a.rgba.size(); i += 4) {
        int worst = 0;
        for (size_t k = 0; k < 3; ++k) {
            const int d = std::abs(a.rgba[i + k] - b.rgba[i + k]);
            sum += d;
            worst = std::max(worst, d);
        }
        if (off) *off += worst > 6;
    }
    return sum / static_cast<double>(a.rgba.size()) * 4.0 / 3.0;
}

// A courtyard under an even sky: a floor, a red wall, a roof on pillars, a lamp under it.
struct Courtyard {
    World& w;
    EntityId floor, wall, crate, sun, lamp, ambient, lightmaps;
    explicit Courtyard(World& world) : w(world) {
        floor = model(w, {0, 0, 0}, {14, 1, 14}, 0xFFC8C8C8u, true, BuiltinMesh::Plane);
        wall = model(w, {0, 0, -5}, {10, 4, 0.4f}, 0xFF3030C8u);
        model(w, {3.5f, 2.6f, -2.5f}, {5, 0.3f, 4.5f}, 0xFFC8C8C8u);
        model(w, {5.7f, 0, -0.6f}, {0.4f, 2.6f, 0.4f}, 0xFFC8C8C8u);
        model(w, {1.4f, 0, -0.6f}, {0.4f, 2.6f, 0.4f}, 0xFFC8C8C8u);
        crate = model(w, {-3, 0, 0}, {1.2f, 1.2f, 1.2f}, 0xFFC8C8C8u);
        sun = w.create();
        w.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0.7f, -0.9f, 0);
        auto* d = w.add<DirectionalLight>(sun);
        d->color = 0xFFFFFFFFu;
        d->intensity = 20000;
        lamp = w.create();
        w.add<Transform>(lamp)->position = {3.5f, 1.8f, -2.5f};
        auto* p = w.add<PointLight>(lamp);
        p->color = 0xFFFF8040u;  // blue
        p->intensity = 4 * kPi * 9000;
        p->range = 6;
        p->castShadows = 1;
        ambient = w.create();
        w.add<Transform>(ambient);
        *w.add<AmbientLight>(ambient) = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 10000};
        lightmaps = w.create();
        w.add<Transform>(lightmaps);
    }
    void modes(LightMode m) {
        w.get<DirectionalLight>(sun)->mode = static_cast<uint32_t>(m);
        w.get<PointLight>(lamp)->mode = static_cast<uint32_t>(m);
    }
};

int testGpu(const fs::path& folder, const std::string& picture, bool must) {
    std::printf("gpu\n");
    render::AppWindowSettings ws;
    ws.title = "lightmap_tests";
    ws.width = 320;
    ws.height = 200;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    ws.errorDialogs = false;
    render::AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU test: %s\n", error.c_str());
        return must ? 1 : 0;
    }
    render::deferred::registerDeferredLighting();
    const std::unique_ptr<Package> package = createLightmapsPackage();
    AssetDatabase assets;
    CHECK(assets.open(folder, &error));
    setActiveAssets(&assets);
    {
        rhi::Device& device = app.device();
        ComponentRegistry reg;
        registerBuiltins(reg);
        registerNetComponents(reg);
        registerRenderComponents(reg);
        package->registerComponents(reg);
        reg.finalize();
        World w(reg);
        Courtyard yard(w);
        render::SceneRenderer scene;
        CHECK(scene.init(device, ws.shaderDirectory, &error));
        scene.leanPipelines().setMode(render::LeanPipelines::Mode::Always);  // (without the code of what these views have none of)

        // ------------------------------------------------ drawing
        const uint32_t W = 480, H = 270;
        render::SceneView view;
        view.cameraPosition = {-1.0f, 6.5f, 9.5f};
        view.view = lookAt(view.cameraPosition, {0.4f, 0.6f, -1.2f}, {0, 1, 0});
        view.fovY = 1.0f;
        view.nearPlane = 0.1f;
        view.farPlane = 200;
        view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
        view.drawGrid = false;
        view.environment.exposure.mode = 0;
        view.environment.exposure.fixedEV = 14.5f;
        view.environment.bloom.intensity = 0;
        ShadowSettings shadows;
        shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
        scene.setShadowSettings(shadows);
        std::vector<render::DrawItem> items;
        const auto frame = [&](render::SceneRenderer::TargetHandle) {
            items.clear();
            render::collectDrawItems(w, scene, nullptr, items);
            const std::vector<render::ItemView> views = {render::itemView(view)};
            render::lightDrawItems(w, scene, views, items);
            view.lighting = {};
            render::collectLighting(w, view.lighting);
            device.immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        };
        const auto draw = [&](RenderPath path = RenderPath::ClusteredForward, AntiAliasing aa = AntiAliasing::None, int frames = 2) {
            const auto target = scene.createTarget();
            scene.setTarget(target);
            scene.ensureTarget(W, H);
            QualityLevel q;
            q.antiAliasing = aa;
            scene.setQuality(q);
            scene.setRenderPath(path);
            for (int f = 0; f < frames; ++f) {
                view.cut = f == 0;
                frame(target);
            }
            Image img{W, H, rhi::readTexture(device, scene.colorImage(), W, H)};
            device.waitIdle();
            scene.setTarget(0);
            scene.destroyTarget(target);
            return img;
        };
        const auto wait = [&](uint32_t pages) {  // until the pages are there
            for (int i = 0; i < 2000; ++i) {
                draw(RenderPath::ClusteredForward, AntiAliasing::None, 1);
                const render::LightmapStats s = render::lightmapStats(scene);
                // (nothing is presented here: what the bakes show is looked at anew every few pictures)
                if (i >= 14 && s.loadedPages >= pages && s.loading == 0) return s;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            CHECK(!"the pages were never loaded");
            return render::LightmapStats{};
        };
        const auto at = [&](const Image& img, Vec3 p) {
            float x = 0, y = 0, depth = 0;
            CHECK(projectToScreen(view.viewProj(), p, x, y, depth));
            return img.color(static_cast<int>(x * static_cast<float>(W)), static_cast<int>(y * static_cast<float>(H)));
        };
        const auto lum = [](Vec3 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; };
        const auto save = [&](const Image& img, const char* name) {
            if (!picture.empty()) img.write(picture + "_" + name + ".ppm");
        };

        // ------------------------------------------------ baking
        auto tracer = PathTracer::create(device, ws.shaderDirectory, PathTracer::Choice::Auto, &error);
        CHECK(tracer != nullptr);
        if (!tracer) std::printf("  %s\n", error.c_str());
        const auto bake = [&](const char* name, LightmapBakeSettings s) -> uint64_t {
            lightbaking::BakeScene seen;
            CHECK(lightbaking::collectBakeScene(w, {.origin = {1, 0, 0}}, seen, &error));
            BakeMeshes meshes;
            for (uint64_t id : seen.meshes) {
                MeshData m;
                if (id && builtinMesh(id, m)) meshes.try_emplace(id, std::make_shared<const MeshData>(std::move(m)));
            }
            s.name = name;
            const fs::path file = folder / "Assets" / (std::string(name) + ".lightmap");
            auto b = LightmapBake::start(*tracer, std::move(seen), std::move(meshes), s, file);
            b->finish();
            CHECK(b->done() && b->progress() == 1.0f);
            if (!b->error().empty()) std::printf("  bake: %s\n", b->error().c_str());
            CHECK(b->error().empty());
            const LightmapBake::Report& r = b->report();
            std::printf("  %s: %u objects on %u pages, %llu texels, %.1f s (GPU %.1f s), %llu kB\n", name, r.objects, r.pages, static_cast<unsigned long long>(r.texels), r.seconds,
                        r.gpuSeconds, static_cast<unsigned long long>(r.fileBytes >> 10));
            for (const std::string& n : r.notes) std::printf("    %s\n", n.c_str());
            assets.refresh();
            render::reloadLightmaps();
            return assets.ensure(file);
        };
        LightmapBakeSettings quick;
        quick.texelsPerMeter = 6;
        quick.pageSize = 128;
        quick.samples = 64;
        quick.bounces = 4;
        quick.shadowSamples = 16;
        quick.portionMs = 200;
        if (!tracer) return 1;

        const Vec3 open{-4.5f, 0, 4.5f}, roofed{3.2f, 0, -1.2f}, crateTop{-3, 1.2f, 0};
        const Image live = draw();
        save(live, "live");
        yard.modes(LightMode::Baked);
        const uint64_t day = bake("Day", quick);
        w.add<Lightmaps>(yard.lightmaps)->data = day;
        w.get<Lightmaps>(yard.lightmaps)->fade = 0;
        const render::LightmapStats loaded = wait(1);
        std::printf("  %u of %u pages loaded, %u objects, %llu kB\n", loaded.loadedPages, loaded.pages, loaded.objects, static_cast<unsigned long long>(loaded.gpuBytes >> 10));
        CHECK(loaded.objects == 6 && loaded.loadedPages == loaded.pages);
        const Image baked = draw();
        save(baked, "baked");
        std::printf("  open floor: live %.3f, baked %.3f; crate %.3f, %.3f; under the roof %.3f, %.3f (blue / red %.2f, %.2f)\n", lum(at(live, open)), lum(at(baked, open)),
                    lum(at(live, crateTop)), lum(at(baked, crateTop)), lum(at(live, roofed)), lum(at(baked, roofed)), at(live, roofed).z / at(live, roofed).x,
                    at(baked, roofed).z / at(baked, roofed).x);
        CHECK(near(lum(at(baked, open)), lum(at(live, open)), 0.03f));  // sun and sky, nothing near
        CHECK(near(lum(at(baked, crateTop)), lum(at(live, crateTop)), 0.03f));
        CHECK(lum(at(baked, roofed)) < lum(at(live, roofed)));  // the sky does not shine through the roof
        CHECK(at(baked, roofed).z > at(baked, roofed).x);       // the lamp

        // ------------------------------------------------ the same picture whichever way it is drawn
        uint32_t off = 0;
        const Image deferredPicture = draw(RenderPath::Deferred);
        double mean = difference(baked, deferredPicture, &off);
        save(deferredPicture, "deferred");
        std::printf("  deferred: mean %.3f, %u pixels off by more than 6\n", mean, off);
        CHECK(mean < 0.4 && off < W * H / 200);
        mean = difference(baked, draw(RenderPath::ClusteredForward, AntiAliasing::MSAA4), &off);
        std::printf("  MSAA: mean %.3f, %u\n", mean, off);
        CHECK(mean < 1.0 && off < W * H / 20);
        mean = difference(draw(RenderPath::ClusteredForward, AntiAliasing::MSAA4), draw(RenderPath::Deferred, AntiAliasing::MSAA4), &off);
        std::printf("  deferred with MSAA: mean %.3f, %u\n", mean, off);
        CHECK(mean < 0.5 && off < W * H / 100);

        // ------------------------------------------------ little memory: the small versions
        w.get<Lightmaps>(yard.lightmaps)->memoryMB = 0;
        const render::LightmapStats small = wait(loaded.pages > 1 ? 1 : 0);
        const Image coarse = draw();
        mean = difference(baked, coarse);
        std::printf("  with the least memory: %u of %u pages, %llu kB, mean %.3f off\n", small.loadedPages, small.pages, static_cast<unsigned long long>(small.gpuBytes >> 10), mean);
        CHECK(small.gpuBytes <= loaded.gpuBytes && mean < 4.0);
        w.get<Lightmaps>(yard.lightmaps)->memoryMB = 256;

        // ------------------------------------------------ an object that was moved has no light in the bake
        w.get<Transform>(yard.crate)->position.x -= 1.0f;
        CHECK(wait(0).objects == 5);
        w.get<Transform>(yard.crate)->position.x += 1.0f;
        CHECK(wait(loaded.pages).objects == 6);

        // ------------------------------------------------ day and night
        w.get<DirectionalLight>(yard.sun)->intensity = 0;
        w.get<AmbientLight>(yard.ambient)->intensity = 200;
        const uint64_t night = bake("Night", quick);
        Lightmaps* maps = w.get<Lightmaps>(yard.lightmaps);
        maps->next = night;
        maps->blend = 1.0f;
        wait(1);
        const Image dark = draw();
        maps->blend = 0.5f;
        wait(1);
        const Image between = draw();
        save(dark, "night");
        std::printf("  night: open floor %.3f, half way %.3f, day %.3f\n", lum(at(dark, open)), lum(at(between, open)), lum(at(baked, open)));
        CHECK(lum(at(dark, open)) < 0.2f && lum(at(dark, open)) < lum(at(between, open)) - 0.1f && lum(at(between, open)) < lum(at(baked, open)) - 0.05f);
        CHECK(at(dark, roofed).z > 1.3f * at(dark, roofed).x);
        maps->next = 0;
        maps->blend = 0;
        w.get<DirectionalLight>(yard.sun)->intensity = 20000;
        w.get<AmbientLight>(yard.ambient)->intensity = 10000;

        // ------------------------------------------------ Mixed lights: near shadows live, far ones from the mask
        yard.modes(LightMode::Mixed);
        const uint64_t mixed = bake("Mixed", quick);
        maps->data = mixed;
        wait(1);
        const Image nearShadows = draw();
        save(nearShadows, "mixed");
        shadows.distance = 0.5f;  // no live shadow reaches anything in the picture
        scene.setShadowSettings(shadows);
        const Image farShadows = draw();
        const Image farDeferred = draw(RenderPath::Deferred);
        save(farShadows, "mixed_far");
        maps->data = 0;
        wait(0);
        const Image without = draw();
        maps->data = mixed;
        const Vec3 along = rotate(w.get<Transform>(yard.sun)->rotation, Vec3{0, 0, -1});
        const Vec3 shaded = Vec3{1.6f, 2.6f, -2.0f} + along * (2.6f / -along.y), shade{shaded.x, 0, shaded.z};  // of the roof's near corner
        std::printf("  the roof's shadow: %.3f live, %.3f from the mask, %.3f without either; open %.3f, %.3f\n", lum(at(nearShadows, shade)), lum(at(farShadows, shade)),
                    lum(at(without, shade)), lum(at(nearShadows, open)), lum(at(farShadows, open)));
        CHECK(near(lum(at(farShadows, shade)), lum(at(nearShadows, shade)), 0.05f) && lum(at(farShadows, shade)) < lum(at(without, shade)) - 0.05f);
        CHECK(near(lum(at(farShadows, open)), lum(at(nearShadows, open)), 0.02f));
        CHECK(difference(nearShadows, farShadows) < 3.0);
        CHECK(difference(farDeferred, farShadows) < 0.5);
        shadows.distance = 150;
        scene.setShadowSettings(shadows);

        // ------------------------------------------------ occlusion alone: the live sky, less of it where it is covered
        yard.modes(LightMode::Live);
        LightmapBakeSettings occlusion = quick;
        occlusion.occlusionOnly = true;
        maps->data = bake("Occlusion", occlusion);
        wait(1);
        const Image shadowed = draw();
        save(shadowed, "occlusion");
        const Vec3 corner{-2.5f, 0, -4.6f};
        std::printf("  occlusion: open %.3f (live %.3f), by the wall %.3f (live %.3f)\n", lum(at(shadowed, open)), lum(at(live, open)), lum(at(shadowed, corner)), lum(at(live, corner)));
        CHECK(near(lum(at(shadowed, open)), lum(at(live, open)), 0.02f));
        CHECK(lum(at(shadowed, corner)) < lum(at(live, corner)) - 0.03f);

        // ------------------------------------------------ a bake that is given up leaves nothing behind
        {
            lightbaking::BakeScene seen;
            CHECK(lightbaking::collectBakeScene(w, {}, seen, &error));
            BakeMeshes meshes;
            MeshData m;
            builtinMesh(static_cast<uint64_t>(BuiltinMesh::Cube), m);
            meshes[static_cast<uint64_t>(BuiltinMesh::Cube)] = std::make_shared<const MeshData>(std::move(m));
            LightmapBakeSettings much = quick;
            much.samples = 1 << 20;
            auto b = LightmapBake::start(*tracer, std::move(seen), std::move(meshes), much, folder / "Assets" / "Dropped.lightmap");
            for (int i = 0; i < 200 && b->progress() == 0.0f; ++i) b->update(), std::this_thread::sleep_for(std::chrono::milliseconds(5));
            CHECK(!b->done());
            b.reset();
            CHECK(!fs::exists(folder / "Assets" / "Dropped.lightmap") && !fs::exists(folder / "Assets" / "Dropped.lightmap.writing"));
        }
        device.waitIdle();
        scene.shutdown();
    }
    setActiveAssets(nullptr);
    app.shutdown();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
    const bool gpu = argc > 1 && std::strcmp(argv[1], "--gpu") == 0;
    const fs::path folder = testFolder();
    testFile(folder);
    testLayout();
    testBend();
    int result = 0;
    const char* skip = std::getenv("ME_TEST_SKIP_GPU");
    if (gpu || !skip || !*skip || *skip == '0') result = testGpu(folder, gpu && argc > 2 ? argv[2] : "", gpu);
    std::error_code ec;
    fs::remove_all(folder, ec);
    return result ? result : me::testing::report("lightmap_tests");
}

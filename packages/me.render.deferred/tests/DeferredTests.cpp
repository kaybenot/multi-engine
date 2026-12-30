// Tests of the deferred lighting path that need no GPU: the render path setting, the lighting path registry and
// how a renderer picks a path (or falls back to clustered forward), which shaders can be drawn into the G-buffer,
// their G-buffer stages in compiled shader files, and the G-buffer's packing (what a surface keeps of itself).
#include <cmath>
#include <cstdio>
#include <string>

#include <nlohmann/json.hpp>

#include "DeferredLighting.h"
#include "me/assets/Material.h"
#include "me/render/LightingPath.h"
#include "me/render/ScreenEffects.h"
#include "me/render/deferred/GBuffer.h"
#include "me/rendering/RenderingSettings.h"
#include "me/testing/Check.h"

using namespace me;
using namespace me::render;
using namespace me::render::deferred;

namespace {

bool near(float a, float b, float tolerance) { return std::fabs(a - b) <= tolerance; }

void testRenderPathSetting() {
    std::printf("render path setting\n");
    RenderPath path = RenderPath::ClusteredForward;
    CHECK(renderPathFromName("deferred", path) && path == RenderPath::Deferred);
    CHECK(renderPathFromName("clusteredForward", path) && path == RenderPath::ClusteredForward);
    CHECK(!renderPathFromName("forward+", path) && path == RenderPath::ClusteredForward);  // unknown: unchanged
    CHECK(std::string(renderPathName(RenderPath::Deferred)) == "deferred");

    RenderingSettings s;
    CHECK(s.renderPath == RenderPath::ClusteredForward);  // the default
    s.read(nlohmann::json{{"renderPath", "deferred"}});
    CHECK(s.renderPath == RenderPath::Deferred);
    const nlohmann::json saved = s.write();
    CHECK(saved.value("renderPath", "") == "deferred");
    RenderingSettings again;
    again.read(saved);
    CHECK(again.renderPath == RenderPath::Deferred);
    // names a newer engine may write, and projects without the key: clustered forward
    s.read(nlohmann::json{{"renderPath", "visibilityBuffer"}});
    CHECK(s.renderPath == RenderPath::ClusteredForward);
    s.renderPath = RenderPath::Deferred;
    s.read(nlohmann::json::object());
    CHECK(s.renderPath == RenderPath::ClusteredForward);
}

void testRegistry() {
    std::printf("lighting path registry\n");
    LightingPathRegistry& registry = LightingPathRegistry::instance();
    CHECK(registry.forPath(RenderPath::Deferred, rhi::Tier::Full) == nullptr);  // the package is not loaded: forward
    const uint64_t before = registry.version();
    registerDeferredLighting();
    registerDeferredLighting();  // a second package object (another PackageSet)
    CHECK(registry.version() > before);
    const LightingPathType* type = registry.forPath(RenderPath::Deferred, rhi::Tier::Compat);
    CHECK(type && type->id == kLightingPathId && type->create);
    CHECK(registry.forPath(RenderPath::Deferred, rhi::Tier::Full) == type);
    CHECK(registry.forPath(RenderPath::ClusteredForward, rhi::Tier::Full) == nullptr);  // the renderer's own path
    CHECK(registry.find(kLightingPathId) == type);
    unregisterDeferredLighting();
    CHECK(registry.find(kLightingPathId) != nullptr);  // the other package object still has it
    unregisterDeferredLighting();
    CHECK(registry.find(kLightingPathId) == nullptr);
    CHECK(registry.forPath(RenderPath::Deferred, rhi::Tier::Full) == nullptr);
    unregisterDeferredLighting();  // more removals than registrations: nothing happens
    CHECK(registry.types().empty());

    // a path that needs the Full tier is not chosen on a Compat device
    LightingPathType full = deferredLightingType();
    full.id = "test.full";
    full.tier = rhi::Tier::Full;
    registry.add(full);
    CHECK(registry.forPath(RenderPath::Deferred, rhi::Tier::Compat) == nullptr);
    CHECK(registry.forPath(RenderPath::Deferred, rhi::Tier::Full) != nullptr);
    LightingPathType dataOnly = full;  // no create(): never chosen
    dataOnly.create = nullptr;
    registry.add(dataOnly);  // replaces "test.full"
    CHECK(registry.types().size() == 1);
    CHECK(registry.forPath(RenderPath::Deferred, rhi::Tier::Full) == nullptr);
    registry.remove("test.full");
    CHECK(registry.types().empty());

    // before init() (or after a failed one) it records nothing: the renderer then lights forward
    std::unique_ptr<LightingPath> path = createDeferredLighting();
    CHECK(path && !path->acceptsView(LightingPathView{}));
    CHECK(path->gbufferFormats().size() == 3);
    CHECK(path->gbufferFormats()[kGBufferNormals] == ScreenEffects::kNormalFormat);  // the prepass draws into it too
    path->shutdown();
}

void testEligibility() {
    std::printf("G-buffer eligibility\n");
    CompiledShader s;
    s.vertexSpirv = {1};
    s.fragmentSpirv = {1};
    CHECK(!gbufferEligible(s));  // no G-buffer stage (unlit, or compiled before it existed)
    s.gbufferSpirv = {1};
    CHECK(gbufferEligible(s));
    s.state.alphaClip = true;
    s.state.cull = CullMode::Off;
    CHECK(gbufferEligible(s));  // clipping and culling happen in the G-buffer pass too
    s.state.depthTest = DepthTest::Less;
    CHECK(gbufferEligible(s));
    s.state.depthTest = DepthTest::Always;
    CHECK(!gbufferEligible(s));  // relies on the forward pass's order
    s.state.depthTest = DepthTest::LessEqual;
    for (const SurfaceType type : {SurfaceType::Skin, SurfaceType::ClearCoat, SurfaceType::Cloth, SurfaceType::Glass}) {
        s.state.surface = type;
        CHECK(!gbufferEligible(s));  // the G-buffer has no room for what these material types add
    }
    s.state.surface = SurfaceType::Leaves;
    CHECK(gbufferEligible(s));
    s.state.surface = SurfaceType::Standard;
    CHECK(gbufferEligible(s));
    s.state.depthWrite = false;
    CHECK(!gbufferEligible(s));
    s.state.depthWrite = true;
    s.state.transparent = true;
    CHECK(!gbufferEligible(s));
    s.state.transparent = false;
    s.state.vertexSource = static_cast<uint8_t>(ShaderVertexSource::ParticleMesh);
    CHECK(!gbufferEligible(s));
    s.state.vertexSource = 0;
    s.state.fullScreen = true;
    CHECK(!gbufferEligible(s));
}

void testCompiledShaderStages() {
    std::printf("G-buffer stages in compiled shaders\n");
    CompiledShader s;
    s.name = "Lit";
    s.vertexSpirv = {0x07230203u, 1, 2};
    s.fragmentSpirv = {0x07230203u, 3};
    s.gbufferSpirv = {0x07230203u, 4, 5, 6};
    s.compatVertexSpirv = {7};
    s.compatFragmentSpirv = {8};
    s.compatGBufferSpirv = {9, 10};
    const std::vector<uint8_t> bytes = serializeCompiledShader(s);
    CompiledShader read;
    std::string error;
    CHECK(deserializeCompiledShader(bytes.data(), bytes.size(), read, &error));
    CHECK(read.gbufferSpirv == s.gbufferSpirv && read.compatGBufferSpirv == s.compatGBufferSpirv && read.wgslGBuffer.empty());
    CHECK(read.fragmentSpirv == s.fragmentSpirv && read.compatFragmentSpirv == s.compatFragmentSpirv);
    CHECK(read.useCompatStages() && read.gbufferSpirv == s.compatGBufferSpirv && read.compatGBufferSpirv.empty());

    // a shader without one (unlit, or a file from before the G-buffer): loads, and has none
    CompiledShader unlit = s;
    unlit.gbufferSpirv.clear();
    unlit.compatGBufferSpirv.clear();
    const std::vector<uint8_t> unlitBytes = serializeCompiledShader(unlit);
    CHECK(unlitBytes.size() < bytes.size());
    CompiledShader readUnlit;
    readUnlit.gbufferSpirv = {1};  // cleared by reading
    CHECK(deserializeCompiledShader(unlitBytes.data(), unlitBytes.size(), readUnlit, &error));
    CHECK(readUnlit.gbufferSpirv.empty() && readUnlit.compatGBufferSpirv.empty());
    CHECK(readUnlit.compatFragmentSpirv == s.compatFragmentSpirv);
}

void testPacking() {
    std::printf("G-buffer packing\n");
    CHECK(gbufferBytesPerPixel() == 20);
    CHECK(roundToHalf(1.0f) == 1.0f && roundToHalf(0.5f) == 0.5f && roundToHalf(2048.0f) == 2048.0f);
    CHECK(roundToHalf(2049.0f) == 2048.0f);  // 11 significant bits
    CHECK(std::isinf(roundToHalf(70000.0f)));

    // the cleared targets have no surface; every written one has
    GBufferSurface s;
    CHECK(!decodeGBuffer(clearedGBuffer(), s));
    GBufferSurface black;
    black.baseColor = {0, 0, 0};
    black.occlusion = 0.0f;
    black.smoothness = black.metallic = 0.0f;
    CHECK(decodeGBuffer(encodeGBuffer(black), s));

    // normals: every direction (both hemispheres, the axes, the folds) within a fraction of a degree
    float worst = 0.0f;
    for (int i = 0; i <= 40; ++i)
        for (int j = 0; j <= 80; ++j) {
            const float theta = 3.14159265f * static_cast<float>(i) / 40.0f, phi = 6.2831853f * static_cast<float>(j) / 80.0f;
            const Vec3 n{std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi)};
            GBufferSurface in;
            in.normal = n;
            GBufferSurface out;
            decodeGBuffer(encodeGBuffer(in), out);
            const float c = std::clamp(dot(normalize(n), out.normal), -1.0f, 1.0f);
            worst = std::max(worst, std::acos(c));
        }
    for (const Vec3 axis : {Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, -1, 0}, Vec3{0, 0, 1}, Vec3{0, 0, -1}}) {
        GBufferSurface in, out;
        in.normal = axis;
        decodeGBuffer(encodeGBuffer(in), out);
        worst = std::max(worst, std::acos(std::clamp(dot(axis, out.normal), -1.0f, 1.0f)));
    }
    std::printf("  worst normal error %.4f degrees\n", worst * 57.29578f);
    CHECK(worst < 0.15f / 57.29578f);

    // base color: 8 bits in sRGB, so dark colors keep their steps; occlusion linear in 8 bits
    for (float v : {0.0f, 0.002f, 0.01f, 0.1f, 0.5f, 0.9f, 1.0f}) {
        GBufferSurface in, out;
        in.baseColor = {v, v * 0.5f, 1.0f - v};
        in.occlusion = v;
        decodeGBuffer(encodeGBuffer(in), out);
        CHECK(near(linearToSrgb(out.baseColor.x), linearToSrgb(v), 0.5f / 255.0f + 1e-5f));
        CHECK(near(linearToSrgb(out.baseColor.z), linearToSrgb(1.0f - v), 0.5f / 255.0f + 1e-5f));
        CHECK(near(out.occlusion, v, 0.5f / 255.0f + 1e-6f));
    }
    {
        GBufferSurface in, out;
        in.baseColor = {2.0f, -1.0f, 0.5f};  // outside 0..1: clamped (the forward path lights the raw value)
        decodeGBuffer(encodeGBuffer(in), out);
        CHECK(near(out.baseColor.x, 1.0f, 1e-6f) && near(out.baseColor.y, 0.0f, 1e-6f));
    }
    // smoothness, metallic: half floats between 1 and 2 (steps of 1/1024); a selected object's metallic is coarser
    for (float v : {0.0f, 0.13f, 0.5f, 0.77f, 1.0f}) {
        GBufferSurface in, out;
        in.smoothness = v;
        in.metallic = 1.0f - v;
        decodeGBuffer(encodeGBuffer(in), out);
        CHECK(near(out.smoothness, std::max(v, 1.0f / 1024.0f), 1.0f / 2048.0f + 1e-6f) && near(out.metallic, 1.0f - v, 1.0f / 2048.0f + 1e-6f));
        CHECK(out.highlight == 0.0f);
        in.highlight = 1.0f;
        decodeGBuffer(encodeGBuffer(in), out);
        CHECK(near(out.metallic, 1.0f - v, 1.0f / 128.0f + 1e-6f) && out.highlight == 1.0f);
    }
    // emission: HDR, relative precision of a half float, clamped below infinity
    {
        GBufferSurface in, out;
        in.emission = {0.25f, 40.0f, 1.0e6f};
        decodeGBuffer(encodeGBuffer(in), out);
        CHECK(near(out.emission.x, 0.25f, 0.25f / 1024.0f) && near(out.emission.y, 40.0f, 40.0f / 1024.0f));
        CHECK(std::isfinite(out.emission.z) && out.emission.z >= 64000.0f);
    }
    // the editor's selection highlight rides on the coverage channel
    for (float h : {0.0f, 0.3f, 1.0f}) {
        GBufferSurface in, out;
        in.highlight = h;
        CHECK(decodeGBuffer(encodeGBuffer(in), out) && near(out.highlight, h, 0.5f / kHighlightSteps + 1e-6f));
    }
    // in the shadow of its own relief: every combination comes back, and none is taken for a surface without one
    for (int m = 0; m <= 15; ++m)
        for (int h = 0; h <= 15; ++h)
            for (int l = 0; l <= 30; ++l) {
                GBufferSurface in, out;
                in.metallic = static_cast<float>(m) / 15.0f;
                in.highlight = static_cast<float>(h) / kHighlightSteps;
                in.reliefSun = static_cast<float>(l) / 31.0f;
                const GBufferTexels t = encodeGBuffer(in);
                CHECK(t.target2[3] >= 64.0f && std::isfinite(t.target2[3]) && decodeGBuffer(t, out));
                CHECK(near(out.metallic, in.metallic, 1e-6f) && near(out.highlight, in.highlight, 1e-6f) && near(out.reliefSun, in.reliefSun, 1e-6f) && !out.leaves);
            }
    {
        GBufferSurface in, out;
        in.metallic = in.highlight = 1.0f;  // the largest value without one
        CHECK(encodeGBuffer(in).target2[3] < 48.0f && decodeGBuffer(encodeGBuffer(in), out) && out.reliefSun == 1.0f);
    }
    // leaves: what they let through in place of the emission, exact unless they glow
    {
        GBufferSurface in, out;
        in.leaves = true;
        in.through = {0.7f, 0.05f, 1.5f};
        in.metallic = 0.25f;
        in.highlight = 1.0f;
        CHECK(decodeGBuffer(encodeGBuffer(in), out) && out.leaves);
        CHECK(near(out.through.x, 0.7f, 0.001f) && near(out.through.y, 0.05f, 0.0001f) && near(out.through.z, 1.5f, 0.001f));
        CHECK(out.emission.x == 0.0f && near(out.metallic, 0.25f, 1.0f / 64.0f) && out.highlight == 1.0f);
        in.through = {0, 0, 0};
        CHECK(decodeGBuffer(encodeGBuffer(in), out) && out.leaves && out.through.x == 0.0f);
        float worstGlow = 0.0f, worstThrough = 0.0f;
        for (float e = 1e-4f; e < 60000.0f; e *= 1.37f)
            for (float t = 0.0f; t <= 1.0f; t += 0.05f) {
                in.emission = {e, 0.0f, e * 0.01f};
                in.through = {t, 1.0f - t, 1.0f};
                CHECK(decodeGBuffer(encodeGBuffer(in), out) && out.leaves);
                worstGlow = std::max(worstGlow, std::fabs(out.emission.x / e - 1.0f));
                worstThrough = std::max({worstThrough, std::fabs(out.through.x - t), std::fabs(out.through.y - 1.0f + t)});
                CHECK(out.emission.y == 0.0f && out.through.z == 1.0f);
            }
        std::printf("  glowing leaves: emission within %.1f %%, what they let through within %.3f\n", worstGlow * 100.0f, worstThrough);
        CHECK(worstGlow < 0.007f && worstThrough < 0.07f);
        CHECK(!decodeGBuffer(clearedGBuffer(), out));
    }
}

}  // namespace

int main() {
    testRenderPathSetting();
    testRegistry();
    testEligibility();
    testCompiledShaderStages();
    testPacking();
    return me::testing::report("deferred_tests");
}

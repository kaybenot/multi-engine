// Which way finds the light from the surroundings: the map, the quality level and the player (globalIlluminationOf).
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

#include <nlohmann/json.hpp>

#include "me/rendering/Environment.h"
#include "me/rendering/QualityOptions.h"
#include "me/rendering/RenderingSettings.h"
#include "me/rendering/TextureStreaming.h"
#include "me/testing/Check.h"

using namespace me;

namespace {

bool is(const GlobalIlluminationChoice& c, bool rayTraced, bool surfaceCache, bool screenSpace) {
    return c.rayTraced == rayTraced && c.surfaceCache == surfaceCache && c.screenSpace == screenSpace;
}

QualityLevel level(GlobalIllumination method = GlobalIllumination::Effects) {
    QualityLevel q;
    q.liveLightQuality = q.surfaceCacheQuality = q.ssgiQuality = 2;
    q.giMethod = static_cast<uint32_t>(method);
    return q;
}

void testMap() {
    std::printf("the map\n");
    EnvironmentSettings env;
    env.liveLight.enabled = env.surfaceCache.enabled = env.ssgi.enabled = 0;
    CHECK(is(globalIlluminationOf(env, level()), false, false, false));
    env.ssgi.enabled = 1;
    CHECK(is(globalIlluminationOf(env, level()), false, false, true));
    env.surfaceCache.enabled = env.liveLight.enabled = 1;
    CHECK(is(globalIlluminationOf(env, level()), true, true, true));

    // a method by its name: the simpler ones stand by, whatever the effects say
    env.gi.method = static_cast<int32_t>(GlobalIllumination::SurfaceCache);
    CHECK(is(globalIlluminationOf(env, level()), false, true, true));
    env.liveLight.enabled = env.surfaceCache.enabled = env.ssgi.enabled = 0;
    CHECK(is(globalIlluminationOf(env, level()), false, true, true));
    env.gi.method = static_cast<int32_t>(GlobalIllumination::RayTraced);
    CHECK(is(globalIlluminationOf(env, level()), true, true, true));
    env.gi.method = static_cast<int32_t>(GlobalIllumination::Baked);
    env.ssgi.enabled = 1;
    CHECK(is(globalIlluminationOf(env, level()), false, false, false));
}

void testLevel() {
    std::printf("the quality level\n");
    EnvironmentSettings env;
    env.liveLight.enabled = env.surfaceCache.enabled = env.ssgi.enabled = 0;
    // it says how, not whether: a map without global illumination stays without
    CHECK(is(globalIlluminationOf(env, level(GlobalIllumination::RayTraced)), false, false, false));
    env.gi.method = static_cast<int32_t>(GlobalIllumination::Baked);
    CHECK(is(globalIlluminationOf(env, level(GlobalIllumination::RayTraced)), false, false, false));
    env.gi.method = 0;
    env.ssgi.enabled = 1;
    CHECK(is(globalIlluminationOf(env, level(GlobalIllumination::SurfaceCache)), false, true, true));
    CHECK(is(globalIlluminationOf(env, level(GlobalIllumination::Baked)), false, false, false));
    // a quality of 0 turns a method off, the next one runs
    QualityLevel q = level(GlobalIllumination::RayTraced);
    q.liveLightQuality = 0;
    CHECK(is(globalIlluminationOf(env, q), false, true, true));
    q.surfaceCacheQuality = 0;
    CHECK(is(globalIlluminationOf(env, q), false, false, true));
}

void testPlayer() {
    std::printf("the player\n");
    EnvironmentSettings env;
    env.surfaceCache.enabled = 1;
    env.liveLight.enabled = env.ssgi.enabled = 0;
    shadowOverrides().giMethod = static_cast<int>(GlobalIllumination::ScreenSpace);
    CHECK(is(globalIlluminationOf(env, withQualityOverrides(level(GlobalIllumination::RayTraced))), false, false, true));
    shadowOverrides().giMethod = -1;
    shadowOverrides().surfaceCacheQuality = 0;
    CHECK(is(globalIlluminationOf(env, withQualityOverrides(level())), false, false, false));
    shadowOverrides().surfaceCacheQuality = 9;
    CHECK(withQualityOverrides(level()).surfaceCacheQuality == kSurfaceCacheLevels);
    // anti-aliasing and the render path; values that are none leave the project's
    QualityLevel smooth = level();
    smooth.antiAliasing = AntiAliasing::TAA;
    CHECK(withQualityOverrides(smooth).antiAliasing == AntiAliasing::TAA);
    shadowOverrides().antiAliasing = static_cast<int>(AntiAliasing::MSAA4);
    CHECK(withQualityOverrides(smooth).antiAliasing == AntiAliasing::MSAA4);
    shadowOverrides().antiAliasing = 99;
    CHECK(withQualityOverrides(smooth).antiAliasing == AntiAliasing::TAA);
    CHECK(withRenderPathOverride(RenderPath::Deferred) == RenderPath::Deferred);
    shadowOverrides().renderPath = static_cast<int>(RenderPath::ClusteredForward);
    CHECK(withRenderPathOverride(RenderPath::Deferred) == RenderPath::ClusteredForward);
    // ambient occlusion where the quality level has none, and none where it has it
    QualityLevel occluded = level();
    occluded.ambientOcclusion = false;
    CHECK(!withQualityOverrides(occluded).ambientOcclusion);
    shadowOverrides().ambientOcclusion = 1;
    CHECK(withQualityOverrides(occluded).ambientOcclusion);
    occluded.ambientOcclusion = true;
    shadowOverrides().ambientOcclusion = 0;
    CHECK(!withQualityOverrides(occluded).ambientOcclusion);
    shadowOverrides().renderPath = 99;
    CHECK(withRenderPathOverride(RenderPath::Deferred) == RenderPath::Deferred);
    shadowOverrides() = {};
}

void testSettings() {
    std::printf("settings\n");
    RenderingSettings s;
    s.qualityLevels = RenderingSettings::defaultQualityLevels();
    s.qualityLevels[0].giMethod = static_cast<uint32_t>(GlobalIllumination::Baked);
    s.qualityLevels[1].surfaceCacheQuality = 3;
    s.qualityLevels[1].surfaceCacheRays = 5;
    s.qualityLevels[1].surfaceCacheFrameRays = 7000;
    s.qualityLevels[1].surfaceCacheFrames = 2;
    s.qualityLevels[2].giMethod = static_cast<uint32_t>(GlobalIllumination::RayTraced);
    RenderingSettings read;
    read.read(s.write());
    CHECK(read.qualityLevels.size() == 4);
    CHECK(read.qualityLevels[0].giMethod == static_cast<uint32_t>(GlobalIllumination::Baked) && read.qualityLevels[2].giMethod == static_cast<uint32_t>(GlobalIllumination::RayTraced));
    CHECK(read.qualityLevels[1].surfaceCacheQuality == 3 && read.qualityLevels[1].giMethod == 0);
    CHECK(read.qualityLevels[1].surfaceCacheRays == 5 && read.qualityLevels[1].surfaceCacheFrameRays == 7000 && read.qualityLevels[1].surfaceCacheFrames == 2 && read.qualityLevels[1].surfaceCachePatchPixels == 0);
    shadowOverrides().surfaceCacheRays = 0;  // (the player goes back to the quality's own)
    shadowOverrides().surfaceCacheResolution = 8;
    CHECK(withQualityOverrides(read.qualityLevels[1]).surfaceCacheRays == 0 && withQualityOverrides(read.qualityLevels[1]).surfaceCacheResolution == 8);
    shadowOverrides() = {};

    // the player's quality of screen-space reflections: 0 turns them off, a level turns them on
    QualityLevel mirrors = level();
    mirrors.screenSpaceReflections = true;
    mirrors.ssrQuality = 4;
    CHECK(withQualityOverrides(mirrors).ssrQuality == 4);
    shadowOverrides().ssrQuality = 0;
    CHECK(!withQualityOverrides(mirrors).screenSpaceReflections);
    shadowOverrides().ssrQuality = 1;
    mirrors.screenSpaceReflections = false;
    CHECK(withQualityOverrides(mirrors).screenSpaceReflections && withQualityOverrides(mirrors).ssrQuality == 1);
    shadowOverrides().ssrQuality = 99;
    CHECK(withQualityOverrides(mirrors).ssrQuality == 4);
    shadowOverrides() = {};

    // Projects saved with the four levels of 0.10 look as before.
    const auto saved = [](const char* text) {
        QualityLevel q;
        q.read(nlohmann::json::parse(text));
        return q;
    };
    CHECK(saved(R"({"surfaceCacheQuality": 0})").surfaceCacheQuality == 0);
    CHECK(saved(R"({"surfaceCacheQuality": 1})").surfaceCacheQuality == 3);
    CHECK(saved(R"({"surfaceCacheQuality": 2})").surfaceCacheQuality == 4);
    CHECK(saved(R"({"surfaceCacheQuality": 4})").surfaceCacheQuality == 5);
    const QualityLevel between = saved(R"({"surfaceCacheQuality": 3, "surfaceCacheRays": 9})");
    CHECK(between.surfaceCacheQuality == 5 && between.surfaceCachePatchPixels == 24 && between.surfaceCacheRays == 9 && between.surfaceCacheFrameRays == 96000);
    CHECK(saved(R"({"surfaceCacheQuality": 1, "surfaceCacheLevel": 2})").surfaceCacheQuality == 2);
    CHECK(saved("{}").surfaceCacheQuality == QualityLevel{}.surfaceCacheQuality);
}

// Every value of a quality level can be read and changed by a game's menu, or a preset changes something nobody can see.
void testOptions() {
    std::printf("every value of a level\n");
    std::set<std::string> names;
    for (const QualityOption& o : qualityOptions()) CHECK(names.insert(o.name).second);
    const nlohmann::json written = QualityLevel{}.write();
    for (const auto& [key, value] : written.items()) {
        if (key == "name" || key == "upscaler" || key == "frameGenerator" || key == "screenSpaceReflections") continue;  // texts; part of ssrQuality
        if (!names.count(key)) std::printf("  no QualityOption for %s\n", key.c_str());
        CHECK(names.count(key));
    }
    for (const std::string& name : names) CHECK(written.contains(name));

#ifdef ME_QUALITY_OPTIONS_CS
    // C# has the same names, with a capital first letter
    std::ifstream file(ME_QUALITY_OPTIONS_CS);
    std::string source((std::istreambuf_iterator<char>(file)), {});
    source = source.substr(0, source.find("class GraphicsSettings"));
    size_t values = 0;
    for (size_t at = 0; (at = source.find(",\n", at)) != std::string::npos; ++at) ++values;
    CHECK(values == names.size());
    for (std::string name : names) {
        name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
        if (source.find("\n    " + name + ",\n") == std::string::npos) std::printf("  C# has no %s\n", name.c_str());
        CHECK(source.find("\n    " + name + ",\n") != std::string::npos);
    }
#endif

    // Taking every value of another level by itself gives that level: The Road's Low with everything set as in Ultra was not Ultra.
    const auto levels = RenderingSettings::defaultQualityLevels();
    for (const QualityOption& o : qualityOptions()) {
        CHECK(!qualityChoice(o));
        setQualityChoice(o, o.get(levels[3]));
        CHECK(qualityChoice(o) == o.get(levels[3]));
    }
    nlohmann::json changed = withQualityOverrides(levels[0]).write(), wanted = levels[3].write();
    changed.erase("name");
    wanted.erase("name");
    CHECK(changed == wanted);
    upscalingOverrides().upscaler = "fsr";
    resetQualityChoices();
    CHECK(withQualityOverrides(levels[0]).write() == levels[0].write());

    // the calls C# had before say the same as the options
    const QualityOption& reflections = *findQualityOption("ssrQuality");
    shadowOverrides().ssrQuality = 2;
    CHECK(qualityChoice(reflections) == 2.0f && reflections.get(withQualityOverrides(levels[0])) == 2.0f);
    CHECK(reflections.get(levels[0]) == 0.0f);  // off there
    setQualityChoice(*findQualityOption("textureMemoryMB"), 777.0f);
    CHECK(textureStreamingOverride().memoryMB == 777);
    setQualityChoice(reflections, std::nullopt);
    CHECK(shadowOverrides().ssrQuality == -1);
    resetQualityChoices();
    CHECK(textureStreamingOverride().memoryMB == -1);

    // what the renderer cannot take becomes what it can
    setQualityChoice(*findQualityOption("fogSlices"), 1.0f);
    setQualityChoice(*findQualityOption("cloudsQuality"), 1e12f);
    setQualityChoice(*findQualityOption("decalResolution"), 700.0f);
    const QualityLevel odd = withQualityOverrides(levels[2]);
    CHECK(odd.fogSlices == 16 && odd.cloudsQuality == 3 && odd.decalResolution == 512);
    resetQualityChoices();
    CHECK(!findQualityOption("name") && !findQualityOption("nothing"));

    // the level in use
    CHECK(currentQualityLevel() == 2);
    setProjectQuality({levels[0], levels[3]}, 0);
    CHECK(currentQualityLevel() == 0);
    setActiveQualityLevel(7);
    CHECK(currentQualityLevel() == 1 && projectQualityLevels()[1].name == "Ultra");
    setActiveQualityLevel(-1);
}

}  // namespace

int main() {
    testMap();
    testLevel();
    testPlayer();
    testSettings();
    testOptions();
    return me::testing::report("global_illumination_tests");
}

// Tests of package me.vfx that need no GPU: the spawn programs (rates, bursts, loops), property
// overrides, the compiled effect file format.
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "me/vfx/VfxEffect.h"
#include "me/vfx/VfxRuntime.h"

using namespace me;
using namespace me::vfx;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

EffectValue constant(float v) {
    EffectValue e;
    e.constant = {v, 0, 0, 0};
    return e;
}

void testRate() {
    std::printf("constant rate\n");
    SpawnContext c;
    SpawnBlock b;
    b.type = SpawnBlockType::ConstantRate;
    b.a = constant(30.0f);
    c.blocks.push_back(b);
    Spawner s;
    std::vector<std::array<float, 4>> values;
    CHECK(s.step(c, 1.0f / 60.0f, values, 0, 1) == 0);  // not started
    s.start();
    uint32_t total = 0;
    for (int i = 0; i < 120; ++i) total += s.step(c, 1.0f / 60.0f, values, 0, 1);
    CHECK(total >= 59 && total <= 60);
    s.stop();
    CHECK(s.step(c, 1.0f, values, 0, 1) == 0);
}

void testBursts() {
    std::printf("bursts and loops\n");
    SpawnContext c;
    c.duration = 1.0f;
    c.loops = 3;
    SpawnBlock burst;
    burst.type = SpawnBlockType::SingleBurst;
    burst.a = constant(10.0f);
    burst.b = constant(0.5f);
    c.blocks.push_back(burst);
    SpawnBlock periodic;
    periodic.type = SpawnBlockType::PeriodicBurst;
    periodic.a = constant(2.0f);
    periodic.b = constant(0.0f);
    periodic.c = constant(0.25f);
    c.blocks.push_back(periodic);
    Spawner s;
    std::vector<std::array<float, 4>> values;
    s.start();
    uint32_t total = 0;
    for (int i = 0; i < 400 && !s.finished(); ++i) total += s.step(c, 0.01f, values, 0, 1);
    CHECK(s.finished());
    // per loop: 10 (single) + 2 x bursts at 0, 0.25, 0.5, 0.75, 1.0 = 20; 3 loops
    CHECK(total == 60);
}

void testProperties() {
    std::printf("property values\n");
    SpawnContext c;
    SpawnBlock b;
    b.type = SpawnBlockType::ConstantRate;
    b.a.property = 0;
    c.blocks.push_back(b);
    Spawner s;
    s.start();
    std::vector<std::array<float, 4>> values = {{100.0f, 0, 0, 0}};
    CHECK(s.step(c, 0.5f, values, 0, 1) == 50);
    PropertyOverrides o = parseOverrides("Rate=40; Color = 1,0.5,0.25,1;Bad;=3");
    CHECK(o.size() == 2);
    CHECK(o[0].first == "Rate" && o[0].second[0] == 40.0f);
    CHECK(o[1].first == "Color" && o[1].second[2] == 0.25f && o[1].second[3] == 1.0f);
    setOverride(o, "Rate", {12, 0, 0, 0});
    CHECK(o.size() == 2 && o[0].second[0] == 12.0f);
    CHECK(formatOverrides(o) == "Rate=12;Color=1,0.5,0.25,1");
}

void testFile() {
    std::printf("compiled effect file\n");
    CompiledEffect e;
    e.name = "Test";
    e.propertyShader.name = "props";
    e.propertyShader.vertexSpirv = {0x07230203, 1, 2};
    e.propertyShader.fragmentSpirv = {0x07230203, 3};
    e.propertyShader.state.vertexSource = static_cast<uint8_t>(ShaderVertexSource::ParticleQuad);
    ShaderProperty p;
    p.name = "Rate";
    p.reference = "_Rate";
    p.value = {20, 0, 0, 0};
    e.propertyShader.properties.push_back(p);
    EffectSystem s;
    s.name = "Sparks";
    s.capacity = 5000;
    s.stride = 4;
    s.initSpirv = {1, 2, 3};
    s.updateSpirv = {4, 5};
    SpawnContext sc;
    SpawnBlock b;
    b.type = SpawnBlockType::PeriodicBurst;
    b.a.property = 0;
    sc.blocks.push_back(b);
    sc.startEvents = {"OnPlay", "Hit"};
    s.spawners.push_back(sc);
    s.directEvents.push_back({"Explode", 200});
    s.eventTargets = {1};
    EffectOutput o;
    o.kind = OutputKind::Quad;
    o.sort = true;
    o.shader = e.propertyShader;
    s.outputs.push_back(o);
    EffectOutput light;
    light.kind = OutputKind::Light;
    s.outputs.push_back(light);
    s.lights = true;
    e.systems.push_back(s);
    const auto path = std::filesystem::temp_directory_path() / "me_vfx_test.vfxc";
    std::string error;
    CHECK(writeCompiledEffect(path, e, &error));
    CompiledEffect r;
    CHECK(readCompiledEffect(path, r, &error));
    CHECK(r.name == "Test" && r.properties.size() == 1 && r.findProperty("_Rate") == 0 && r.findProperty("Rate") == 0);
    CHECK(r.propertyShader.state.vertexSource == static_cast<uint8_t>(ShaderVertexSource::ParticleQuad));
    CHECK(r.systems.size() == 1);
    if (!r.systems.empty()) {
        const EffectSystem& q = r.systems[0];
        CHECK(q.capacity == 5000 && q.stride == 4 && q.initSpirv.size() == 3 && q.updateSpirv.size() == 2);
        CHECK(q.spawners.size() == 1 && q.spawners[0].blocks[0].type == SpawnBlockType::PeriodicBurst && q.spawners[0].blocks[0].a.property == 0);
        CHECK(q.spawners[0].startEvents.size() == 2 && q.directEvents.size() == 1 && q.directEvents[0].count == 200);
        CHECK(q.eventTargets.size() == 1 && q.eventTargets[0] == 1 && q.lights);
        CHECK(q.outputs.size() == 2 && q.outputs[0].sort && q.outputs[0].shader.fragmentSpirv.size() == 2 && q.outputs[1].kind == OutputKind::Light);
    }
    std::filesystem::remove(path);
}

void testRuntime() {
    std::printf("runtime requests\n");
    VfxRuntime& rt = VfxRuntime::instance();
    const World* w = reinterpret_cast<const World*>(uintptr_t{0x1000});
    EffectEvent e;
    e.name = "Hit";
    rt.sendEvent(w, 7, e);
    rt.setOverride(w, 7, "Rate", {5, 0, 0, 0});
    OneShot shot;
    shot.asset = 42;
    const uint64_t id = rt.playOneShot(w, shot);
    auto r = rt.take(w);
    CHECK(r.events[7].size() == 1 && r.overrides[7].size() == 1 && r.oneShots.size() == 1);
    auto again = rt.take(w);
    CHECK(again.events.empty() && again.overrides.size() == 1 && again.oneShots.size() == 1);  // events once, the rest kept
    rt.report(id, 0, true);
    CHECK(rt.take(w).oneShots.empty());  // finished one-shots go
    CHECK(entityEffectId(w, 7) != entityEffectId(reinterpret_cast<const World*>(uintptr_t{0x2000}), 7));
    rt.forget(w);
}

}  // namespace

int main() {
    testRate();
    testBursts();
    testProperties();
    testFile();
    testRuntime();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

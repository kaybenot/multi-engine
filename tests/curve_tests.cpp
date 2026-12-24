// The engine's curve of keys (me/core/Curve.h, docs/design/curves.md): reading it, its ends, adding keys without changing
// the shape, JSON, curves in components (scenes, the network). Run: build/bin/curve_tests
//   curve_tests --write tests/curves.json    the samples that Engine.Managed.Tests compares the C# side with
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Curve.h"
#include "me/net/BitStream.h"
#include "me/replication/Protocol.h"
#include "me/runtime/PlaySession.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"

using namespace me;
using nlohmann::json;

namespace {

bool near(float a, float b, float by = 1e-4f) { return std::fabs(a - b) <= by; }

CurveKey key(float time, float value, CurveInterpolation interpolation = CurveInterpolation::Cubic, CurveTangent tangent = CurveTangent::Clamped) {
    CurveKey k;
    k.time = time;
    k.value = value;
    k.interpolation = interpolation;
    k.tangent = tangent;
    return k;
}

CurveKey byHand(float time, float value, float in, float out, float inWeight = 1.0f / 3.0f, float outWeight = 1.0f / 3.0f) {
    CurveKey k = key(time, value, CurveInterpolation::Cubic, in == out ? CurveTangent::Free : CurveTangent::Broken);
    k.inTangent = in, k.outTangent = out, k.inWeight = inWeight, k.outWeight = outWeight;
    return k;
}

// A bit of everything, its slopes all set by hand.
Curve sample() {
    Curve c;
    c.keys = {byHand(-1, 2, 0, 1), key(0, 1, CurveInterpolation::Constant), key(0.5f, 3, CurveInterpolation::Linear), byHand(1.5f, -1, 2, -3, 0.2f, 0.9f), byHand(4, 0.5f, 1, 1, 0.8f)};
    tidyCurve(c);
    return c;
}

void testReading() {
    const Curve none;
    CHECK(none.evaluate(3.0f) == 0.0f && none.slope(3.0f) == 0.0f && none.keyAt(1.0f) == -1);
    const Curve one = Curve::lines({{2, 5}});
    CHECK(one.evaluate(-10) == 5 && one.evaluate(2) == 5 && one.evaluate(100) == 5);

    const Curve lines = Curve::lines({{1, 10}, {0, 0}, {3, 0}});  // sorted
    CHECK(lines.keys.front().time == 0 && near(lines.evaluate(0.25f), 2.5f) && near(lines.evaluate(2), 5) && lines.evaluate(1) == 10);
    CHECK(near(lines.slope(0.5f), 10) && near(lines.slope(2), -5));

    const Curve eased = Curve::eased({{0, 0}, {1, 1}});
    for (float t = 0; t <= 1.0f; t += 0.05f) CHECK(near(eased.evaluate(t), t * t * (3 - 2 * t)));

    Curve steps = Curve::lines({{0, 1}, {1, 2}, {2, 3}});
    for (CurveKey& k : steps.keys) k.interpolation = CurveInterpolation::Constant;
    CHECK(steps.evaluate(0.999f) == 1 && steps.evaluate(1) == 2 && steps.evaluate(5) == 3);

    // smooth without going past the keys; Auto may
    Curve smooth;
    smooth.keys = {key(0, 0), key(1, 0), key(1.2f, 1), key(3, 1)};
    smooth.updateTangents();
    float low = 1e9f, high = -1e9f;
    for (float t = 0; t < 3; t += 0.01f) low = std::min(low, smooth.evaluate(t)), high = std::max(high, smooth.evaluate(t));
    CHECK(low >= -1e-5f && high <= 1 + 1e-5f);
    for (CurveKey& k : smooth.keys) k.tangent = CurveTangent::Auto;
    smooth.updateTangents();
    for (float t = 0; t < 3; t += 0.01f) high = std::max(high, smooth.evaluate(t));
    CHECK(high > 1.01f);

    // slopes against small steps
    const Curve all = sample();
    for (float t : {-0.7f, -0.2f, 0.3f, 0.9f, 1.7f, 2.9f, 3.8f}) {
        const float h = 1e-2f, step = (all.evaluate(t + h) - all.evaluate(t - h)) / (2 * h);
        CHECK(near(all.slope(t), step, 0.02f * std::max(1.0f, std::fabs(step))));
    }
    // two keys at one time: a jump
    const Curve jump = Curve::lines({{0, 0}, {1, 1}, {1, 5}, {2, 6}});
    CHECK(near(jump.evaluate(0.999f), 0.999f) && near(jump.evaluate(1), 5) && near(jump.evaluate(1.5f), 5.5f));
    CHECK(all.evaluate(NAN) == all.keys.back().value && std::isfinite(all.slope(NAN)) && std::isfinite(all.evaluate(INFINITY)));
}

void testEnds() {
    Curve c = Curve::lines({{1, 0}, {3, 4}});
    c.before = c.after = CurveWrap::Loop;
    CHECK(near(c.evaluate(3.5f), 1) && near(c.evaluate(0.5f), 3) && near(c.evaluate(101.5f), 1));
    c.before = c.after = CurveWrap::PingPong;
    CHECK(near(c.evaluate(3.5f), 3) && near(c.evaluate(0.5f), 1) && near(c.evaluate(5.5f), 1) && near(c.slope(3.5f), -2));
    c.before = c.after = CurveWrap::Extend;
    CHECK(near(c.evaluate(4), 6) && near(c.evaluate(0), -2) && near(c.slope(10), 2));
    c.before = CurveWrap::Hold;
    CHECK(c.evaluate(0) == 0 && near(c.evaluate(4), 6));
}

void testAddingKeys() {
    // a key added on the curve leaves its shape, with handles of any reach too
    Curve before = sample();
    before.keys[0].tangent = before.keys[4].tangent = CurveTangent::Auto;  // (these follow from their neighbours)
    before.keys[3].outWeight = 0.7f, before.keys[4].inWeight = 0.5f;
    tidyCurve(before);
    Curve after = before;
    for (float t : {-0.5f, 0.2f, 0.8f, 2.0f, 2.5f, 3.9f}) {
        const int at = after.insertKey(t);
        CHECK(near(after.keys[static_cast<size_t>(at)].time, t));
    }
    CHECK(after.keys.size() == before.keys.size() + 6);
    float worst = 0;
    for (float t = -1.5f; t < 4.5f; t += 0.01f) worst = std::max(worst, std::fabs(after.evaluate(t) - before.evaluate(t)));
    CHECK(worst < 5e-3f);
    std::printf("  shape after adding 6 keys: off by at most %g\n", static_cast<double>(worst));
    CHECK(after.insertKey(2.0f) == after.insertKey(2.0f) && after.keys.size() == before.keys.size() + 6);

    Curve set = Curve::lines({{0, 0}, {2, 2}});
    CHECK(set.setKey(1, 5) == 1 && set.keys.size() == 3 && set.keys[1].interpolation == CurveInterpolation::Linear);
    CHECK(set.setKey(1, 7) == 1 && set.keys.size() == 3 && set.evaluate(1) == 7);
}

void testJson() {
    CHECK(curveToJson(Curve::lines({{0, 1}, {2, 3}})).dump() == "[[0.0,1.0],[2.0,3.0]]");
    CHECK(curveToJson(Curve{}).dump() == "[]");
    for (int wrap = 0; wrap < 4; ++wrap) {
        Curve c = sample(), back;
        c.before = static_cast<CurveWrap>(wrap);
        c.after = static_cast<CurveWrap>(3 - wrap);
        CHECK(curveFromJson(json::parse(curveToJson(c).dump()), back) && back == c);
    }
    Curve untouched = Curve::lines({{0, 1}});
    for (const char* wrong : {"3", "\"a\"", "null", "{}", "[1,2]", "[[1]]", "[[0,\"x\"]]", "{\"keys\":5}", "[{\"v\":1}]"})
        CHECK(!curveFromJson(json::parse(wrong), untouched) && untouched.keys.size() == 1);
    Curve odd;
    CHECK(curveFromJson(json::parse(R"([{"t":1,"v":2,"interp":"?","inWeight":7},[0,1]])"), odd) && odd.keys[0].time == 0 && odd.keys[1].interpolation == CurveInterpolation::Cubic);
}

// ------------------------------------------------------------------ in components

struct Gun {
    int32_t damage = 0;
    CurveId falloff = 0;
};

void testNumbers() {
    CHECK(internCurve({}) == 0 && curveOf(0).empty() && curveOf(12345).empty());
    const CurveId a = internCurve(sample());
    CHECK(a != 0 && a == internCurve(sample()) && curveOf(a) == sample());
    Curve other = sample();
    other.after = CurveWrap::Loop;
    CHECK(internCurve(other) != a);
    Curve backwards = Curve::lines({{1, 1}, {0, 0}});
    CHECK(internCurve(backwards) == internCurve(Curve::lines({{0, 0}, {1, 1}})));

#ifndef __EMSCRIPTEN__  // no threads there
    // from several threads at once
    std::vector<std::vector<CurveId>> ids(4);
    std::vector<std::thread> threads;
    for (auto& list : ids)
        threads.emplace_back([&list] {
            for (int i = 0; i < 500; ++i) {
                list.push_back(internCurve(Curve::lines({{0, static_cast<float>(i)}, {1, 1}})));
                if (curveOf(list.back()).keys[0].value != static_cast<float>(i)) list.back() = 0;
            }
        });
    for (std::thread& t : threads) t.join();
    CHECK(ids[0] == ids[1] && ids[0] == ids[2] && ids[0] == ids[3] && std::find(ids[0].begin(), ids[0].end(), CurveId{0}) == ids[0].end());
#endif
}

void addGun(ComponentRegistry& reg) {
    CHECK(reg.add<Gun>("T.Gun", {ME_FIELD(Gun, damage, Int, Reliable), ME_FIELD(Gun, falloff, Curve, Reliable)}));
}

Curve longCurve(int keys, float first) {
    std::vector<std::pair<float, float>> points;
    for (int i = 0; i < keys; ++i) points.emplace_back(static_cast<float>(i), i == 0 ? first : static_cast<float>(i % 17));
    return Curve::lines(points);
}

void testScenesAndFields() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    addGun(reg);
    reg.finalize();
    World world(reg);
    const EntityId e = world.create();
    world.add<Gun>(e)->falloff = internCurve(sample());
    const EntityId plain = world.create();
    world.add<Gun>(plain);
    const json saved = json::parse(scene::saveWorld(world, true).dump());
    CHECK(saved.dump().find("\"falloff\":[") != std::string::npos);
    World loaded(reg);
    CHECK(scene::loadWorld(loaded, saved, nullptr, nullptr, true));
    CHECK(loaded.get<Gun>(e) && curveOf(loaded.get<Gun>(e)->falloff) == sample() && loaded.get<Gun>(plain)->falloff == 0);

    const ComponentDesc& desc = reg.get(reg.id<Gun>());
    for (const Curve& c : {Curve{}, sample(), longCurve(5000, 1)}) {
        Gun gun{7, internCurve(c)}, back;
        BitWriter w;
        proto::writeFields(w, desc, reinterpret_cast<const uint8_t*>(&gun), 3);
        BitReader r(w.bytes());
        CHECK(proto::readFields(r, desc, reinterpret_cast<uint8_t*>(&back), 3) && back.damage == 7 && back.falloff == gun.falloff);
        if (c.empty()) continue;
        // cut short: refused
        const auto bytes = w.bytes();
        BitReader cut(bytes.first(bytes.size() / 2));
        CHECK(!proto::readFields(cut, desc, reinterpret_cast<uint8_t*>(&back), 3));
    }
    BitWriter lie;  // says it has a billion keys
    lie.writeVarUInt(1000000000);
    BitReader r(lie.bytes());
    Gun gun;
    CHECK(!proto::readFields(r, desc, reinterpret_cast<uint8_t*>(&gun), 2) && gun.falloff == 0);
}

// ------------------------------------------------------------------ in a game with a client

struct GunServer : IServerListener {
    MapInstance& map;
    EntityId gun = 0;
    int ticks = 0;
    explicit GunServer(MapInstance& m) : map(m) {}
    void onStart() override {
        gun = map.world().create();
        map.world().add<Gun>(gun)->falloff = internCurve(longCurve(3000, 1));  // far more than fits a packet
    }
    void onTick(float) override {
        if (++ticks == 30) map.world().get<Gun>(gun)->falloff = internCurve(longCurve(3000, 2));
        if (ticks == 60) map.world().get<Gun>(gun)->falloff = internCurve(sample());
    }
};

struct GunModule : IGameModule {
    const char* name() const override { return "curves"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry&) override {
        addGun(c);
        return true;
    }
    std::unique_ptr<IServerListener> createServerListener(MapInstance& m) override { return std::make_unique<GunServer>(m); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
};

void testReplication() {
    GunModule module;
    PlaySettings settings;
    settings.network = {.latencyMs = 40, .jitterMs = 10, .lossPercent = 10};
    PlaySession session(module, settings);
    CHECK(session.start());
    std::vector<CurveId> seen;
    for (int i = 0; i < 60 * 6; ++i) {
        session.update(1.0f / 60.0f);
        World& w = session.client(0).world();
        for (EntityId e : w.entitiesWith(w.registry().id<Gun>()))
            if (const CurveId id = w.get<Gun>(e)->falloff; seen.empty() || seen.back() != id) seen.push_back(id);
    }
    for (const CurveId id : seen) std::printf("  the client saw a curve of %zu keys\n", curveOf(id).keys.size());
    CHECK((seen == std::vector<CurveId>{internCurve(longCurve(3000, 1)), internCurve(longCurve(3000, 2)), internCurve(sample())}));
}

// ------------------------------------------------------------------ samples for the C# side

json samples() {
    json all = json::array();
    for (int wrap = 0; wrap < 4; ++wrap) {
        Curve c = sample();
        c.before = c.after = static_cast<CurveWrap>(wrap);
        json points = json::array();
        for (int i = -40; i <= 90; ++i) {
            const float t = static_cast<float>(i) * 0.11f;
            points.push_back({t, c.evaluate(t)});
        }
        all.push_back({{"curve", curveToJson(c)}, {"points", points}});
    }
    return all;
}

void testSamples() {
    std::ifstream in(ME_CURVE_SAMPLES);
    const json file = json::parse(in, nullptr, false);
    CHECK(file.is_array() && file.size() == 4);
    if (!file.is_array()) return;
    for (const json& entry : file) {
        Curve c;
        CHECK(curveFromJson(entry["curve"], c));
        bool same = true;
        for (const json& p : entry["points"]) same &= near(c.evaluate(p[0].get<float>()), p[1].get<float>(), 1e-3f);
        CHECK(same);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--write") {
        std::ofstream(argv[2]) << samples().dump() << "\n";
        return 0;
    }
    testReading();
    testEnds();
    testAddingKeys();
    testJson();
    testNumbers();
    testScenesAndFields();
    testReplication();
    testSamples();
    return me::testing::report("curves");
}

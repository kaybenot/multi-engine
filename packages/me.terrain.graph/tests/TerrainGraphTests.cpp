// CPU tests of terrain graphs: every node evaluates, the same seed gives the same result bit for
// bit with any number of threads, two terrains side by side meet without seams (noise, warp, blur,
// hydraulic and thermal erosion, flow), the cache recomputes only what changed, files round trip,
// generating into terrain data keeps the sculpting, painting and volumes, and the sample (graph +
// material) works together.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "GraphEvaluator.h"
#include "me/core/Hash.h"
#include "me/core/JobSystem.h"
#include "me/terrain/TerrainMaterial.h"
#include "me/terrain/TerrainVolumes.h"
#include "me/testing/Check.h"

using namespace me;
using namespace me::terraingraph;

namespace {

uint64_t hashOf(const EvalResult& r) {
    uint64_t h = fnv1a64(std::string_view(reinterpret_cast<const char*>(r.heights.data()), r.heights.size() * sizeof(float)));
    for (const TerrainMask& m : r.masks)
        h = fnv1a64(std::string_view(reinterpret_cast<const char*>(m.values.data()), m.values.size()), fnv1a64(m.name, h));
    return h;
}

// mountains: fBm + ridged, warped, eroded; masks of flow, deposition and slope
Graph mountains() {
    Graph g;
    const NodeId fbm = g.add("noise.fbm", 0, 0);
    g.find(fbm)->values = {{"Scale", 200.0f}, {"Octaves", 5.0f}, {"Amplitude", 40.0f}};
    const NodeId ridged = g.add("noise.ridged", 0, 200);
    g.find(ridged)->values = {{"Scale", 150.0f}, {"Amplitude", 60.0f}, {"Noise", 1.0f}};
    const NodeId add = g.add("math.add", 200, 100);
    g.connect(fbm, 0, add, 0);
    g.connect(ridged, 0, add, 1);
    const NodeId warp = g.add("warp.domain", 400, 100);
    g.find(warp)->values = {{"Strength", 12.0f}, {"Scale", 120.0f}};
    g.connect(add, 0, warp, 0);
    const NodeId blur = g.add("filter.blur", 500, 100);
    g.find(blur)->values = {{"Radius", 3.0f}};
    g.connect(warp, 0, blur, 0);
    const NodeId hydro = g.add("erosion.hydraulic", 600, 100);
    g.find(hydro)->values = {{"Drops", 0.5f}, {"Lifetime", 20.0f}};
    g.connect(blur, 0, hydro, 0);
    const NodeId thermal = g.add("erosion.thermal", 800, 100);
    g.find(thermal)->values = {{"Iterations", 8.0f}};
    g.connect(hydro, 0, thermal, 0);
    const NodeId out = g.add("output.height", 1000, 100);
    g.connect(thermal, 0, out, 0);
    const NodeId flow = g.add("output.mask", 1000, 300);
    g.find(flow)->texts["Name"] = "Flow";
    g.connect(hydro, 1, flow, 0);
    const NodeId dep = g.add("output.mask", 1000, 400);
    g.find(dep)->texts["Name"] = "Deposition";
    g.connect(hydro, 2, dep, 0);
    const NodeId slope = g.add("mask.slope", 900, 500);
    g.connect(thermal, 0, slope, 0);
    const NodeId slopeOut = g.add("output.mask", 1000, 500);
    g.find(slopeOut)->texts["Name"] = "Slope";
    g.connect(slope, 0, slopeOut, 0);
    const NodeId acc = g.add("mask.flow", 900, 600);
    g.find(acc)->values = {{"Iterations", 24.0f}};
    g.connect(thermal, 0, acc, 0);
    const NodeId accOut = g.add("output.mask", 1000, 600);
    g.find(accOut)->texts["Name"] = "Rivers";
    g.connect(acc, 0, accOut, 0);
    return g;
}

EvalRequest request(float x, float z, uint32_t seed = 7) {
    EvalRequest r;
    r.origin = {x, 0.0f, z};
    r.size = 128.0f;
    r.resolution = 129;
    r.maskResolution = 128;
    r.seed = seed;
    return r;
}
}  // namespace

int main(int argc, char** argv) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "me_terrain_graph_tests";
    std::filesystem::create_directories(dir);

    // The same heights on every platform: a server and its clients generate terrains each for themselves. These numbers are
    // compared on all that CI builds for; they change only when a node is meant to give something else.
    constexpr uint64_t kEveryNode = 0xbb1bf37ab41604b0ull, kMountains = 0x46f1556a15eaa1c6ull;

    std::printf("every node\n");
    {
        uint64_t all = 0;
        // each node type alone, fed by noise where it takes an input: it evaluates without errors
        for (const NodeDef& def : NodeLibrary::instance().all()) {
            if (def.output || def.id == "input.heightmap") continue;
            Graph g;
            const NodeId src = g.add("noise.fbm", 0, 0);
            const NodeId n = g.add(def.id, 200, 0);
            if (!def.inputs.empty() && def.inputs[0].type != PortType::Curve) g.connect(src, 0, n, 0);
            const NodeId out = g.add("output.height", 400, 0);
            if (!def.outputs.empty() && def.outputs[0].type != PortType::Curve) g.connect(n, 0, out, 0);
            else g.connect(src, 0, out, 0);
            Evaluator e(2);
            EvalResult r;
            const bool ok = e.evaluate(g, request(0, 0), r);
            if (!ok || !r.nodeErrors.empty()) std::printf("  %s: %s\n", def.id.c_str(), r.error.empty() && !r.nodeErrors.empty() ? r.nodeErrors.begin()->second.c_str() : r.error.c_str());
            CHECK(ok && r.nodeErrors.empty());
            bool finite = true;
            for (float h : r.heights) finite &= std::isfinite(h);
            CHECK(finite);
            const uint64_t h = hashOf(r);
            all = fnv1a64(std::string_view(reinterpret_cast<const char*>(&h), sizeof(h)), all);
            if (argc > 1) std::printf("  %-24s %016llx\n", def.id.c_str(), static_cast<unsigned long long>(h));  // (which one differs)
        }
        std::printf("  hash %016llx\n", static_cast<unsigned long long>(all));
        CHECK(all == kEveryNode);
        // the heightmap node reads a file
        Heightmap map;
        map.width = map.height = 17;
        for (uint32_t i = 0; i < 17 * 17; ++i) map.values.push_back(static_cast<uint16_t>(i * 200));
        CHECK(writeHeightmap(dir / "in.png", map));
        Graph g;
        const NodeId hm = g.add("input.heightmap", 0, 0);
        g.find(hm)->texts["File"] = "0123";
        g.find(hm)->values["Max Height"] = 100.0f;
        g.connect(hm, 0, g.add("output.height", 200, 0), 0);
        Evaluator e(1);
        e.setHeightmapReader([&](const std::string& id, Heightmap& out) { return id == "0123" && readHeightmap(dir / "in.png", out); });
        EvalResult r;
        CHECK(e.evaluate(g, request(0, 0), r) && r.nodeErrors.empty());
        CHECK(std::abs(r.heights[0]) < 1e-3f && std::abs(r.heights.back() - 100.0f * 288.0f * 200.0f / 65535.0f) < 0.01f);
    }

    std::printf("determinism\n");
    {
        const Graph g = mountains();
        EvalResult one, many, again;
        Evaluator e1(1), e8(8), e3(3);
        CHECK(e1.evaluate(g, request(0, 0), one) && one.nodeErrors.empty());
        CHECK(e8.evaluate(g, request(0, 0), many));
        CHECK(e3.evaluate(g, request(0, 0), again));
        CHECK(one.masks.size() == 4);
        CHECK(hashOf(one) == hashOf(many) && hashOf(one) == hashOf(again));
        std::printf("  hash %016llx (1, 3 and 8 threads)\n", static_cast<unsigned long long>(hashOf(one)));
        CHECK(hashOf(one) == kMountains);
        // another seed: other mountains
        EvalResult other;
        CHECK(e1.evaluate(g, request(0, 0, 8), other) && hashOf(other) != hashOf(one));
        // heights move, masks are masks
        float lo = 1e9f, hi = -1e9f;
        for (float h : one.heights) lo = std::min(lo, h), hi = std::max(hi, h);
        CHECK(hi - lo > 10.0f);
        int wet = 0;
        for (uint8_t v : one.masks[0].values) wet += v > 128 ? 1 : 0;
        CHECK(wet > 0 && wet < 128 * 128);
    }

    std::printf("seams\n");
    {
        const Graph g = mountains();
        Evaluator e(4);
        EvalResult west, east, north;
        CHECK(e.evaluate(g, request(0, 0), west));
        CHECK(e.evaluate(g, request(128, 0), east));
        CHECK(e.evaluate(g, request(0, 128), north));
        float worst = 0.0f, worstNorth = 0.0f;
        for (int z = 0; z < 129; ++z) worst = std::max(worst, std::abs(west.heights[static_cast<size_t>(z) * 129 + 128] - east.heights[static_cast<size_t>(z) * 129]));
        for (int x = 0; x < 129; ++x) worstNorth = std::max(worstNorth, std::abs(west.heights[128 * 129 + static_cast<size_t>(x)] - north.heights[static_cast<size_t>(x)]));
        std::printf("  largest difference at the shared edges: %g m, %g m\n", worst, worstNorth);
        CHECK(worst == 0.0f && worstNorth == 0.0f);
        // terrains elsewhere in the world: different heights (world space, not a copy)
        CHECK(std::abs(west.heights[64 * 129 + 64] - east.heights[64 * 129 + 64]) > 1e-3f);
        // a terrain overlapping half of another: the same values everywhere they overlap, not just at an edge
        EvalResult middle;
        CHECK(e.evaluate(g, request(64, 0), middle));
        float overlap = 0.0f;
        for (int z = 0; z < 129; ++z)
            for (int x = 0; x <= 64; ++x)
                overlap = std::max(overlap, std::abs(west.heights[static_cast<size_t>(z) * 129 + static_cast<size_t>(x + 64)] - middle.heights[static_cast<size_t>(z) * 129 + static_cast<size_t>(x)]));
        bool masksMatch = true;
        for (size_t m = 0; m < west.masks.size(); ++m)
            for (int z = 0; z < 128; ++z)
                for (int x = 0; x < 64; ++x)
                    masksMatch &= west.masks[m].values[static_cast<size_t>(z) * 128 + static_cast<size_t>(x + 64)] == middle.masks[m].values[static_cast<size_t>(z) * 128 + static_cast<size_t>(x)];
        std::printf("  largest difference where two terrains overlap: %g m\n", overlap);
        CHECK(overlap == 0.0f && masksMatch);
    }

    std::printf("blocks of hydraulic erosion\n");
    {
        // nothing shows where one block ends: the ground is as rough there as anywhere else, and so is the flow
        EvalRequest wide = request(-200.0f, 40.0f);
        wide.size = 512.0f;
        wide.resolution = 513;
        wide.maskResolution = 512;
        Evaluator e;
        EvalResult r;
        CHECK(e.evaluate(mountains(), wide, r));
        const auto h = [&](int x, int z) { return r.heights[static_cast<size_t>(z) * 513 + static_cast<size_t>(x)]; };
        double edge = 0, inside = 0;
        int edges = 0, insides = 0;
        for (int z = 1; z < 512; ++z)
            for (int x = 1; x < 512; ++x) {
                const int gx = ((x - 200) % 128 + 128) % 128, gz = ((z + 40) % 128 + 128) % 128;  // place in the block
                const double bend = std::abs(h(x - 1, z) + h(x + 1, z) + h(x, z - 1) + h(x, z + 1) - 4.0f * h(x, z));
                if (gx < 16 || gx >= 112 || gz < 16 || gz >= 112) edge += bend, ++edges;
                else inside += bend, ++insides;
            }
        std::printf("  roughness %.4f m at the edges of blocks, %.4f m inside\n", edge / edges, inside / insides);
        CHECK(edge / edges > 0.85 * inside / insides && edge / edges < 1.15 * inside / insides);
        if (argc > 2) {  // --image <file>: the relief to look at
            std::ofstream out(argv[2], std::ios::binary);
            out << "P5 511 511 255\n";
            for (int z = 1; z < 512; ++z)
                for (int x = 1; x < 512; ++x) out.put(static_cast<char>(std::clamp(128.0f + 60.0f * (h(x + 1, z) - h(x - 1, z)) + 60.0f * (h(x, z + 1) - h(x, z - 1)), 0.0f, 255.0f)));
        }
    }

    std::printf("cache\n");
    {
        Graph g = mountains();
        Evaluator e(2);
        EvalResult r;
        CHECK(e.evaluate(g, request(0, 0), r));
        const size_t all = e.computedLast();
        CHECK(e.evaluate(g, request(0, 0), r) && e.computedLast() == 0);
        // only the slope mask changes: it and its output again, nothing upstream
        for (Node& n : g.nodes)
            if (n.type == "mask.slope") n.values["Min"] = 20.0f;
        CHECK(e.evaluate(g, request(0, 0), r) && e.computedLast() == 2);
        CHECK(all > 10);
        // another terrain: everything again
        CHECK(e.evaluate(g, request(128, 0), r) && e.computedLast() == all);
    }

    std::printf("files and errors\n");
    {
        const Graph g = mountains();
        CHECK(saveGraph(dir / "m.terraingraph", g));
        Graph back;
        CHECK(loadGraph(dir / "m.terraingraph", back));
        CHECK(back.nodes.size() == g.nodes.size() && back.links.size() == g.links.size());
        EvalResult a, b;
        Evaluator e(2);
        CHECK(e.evaluate(g, request(0, 0), a));
        Evaluator f(2);
        CHECK(f.evaluate(back, request(0, 0), b) && hashOf(a) == hashOf(b));
        Graph empty;
        EvalResult r;
        CHECK(!e.evaluate(empty, request(0, 0), r) && !r.error.empty());
        Graph loop = makeDefaultGraph();
        const NodeId x = loop.add("math.add", 0, 0), y = loop.add("math.add", 0, 0);
        CHECK(loop.connect(x, 0, y, 0) && !loop.connect(y, 0, x, 0));
        CHECK(!loop.connect(loop.add("input.curve", 0, 0), 0, x, 0));  // a curve into a field
        // curves: straight lines are pairs of numbers as before the engine's curve, anything else keeps its keys; none: x
        Graph curved = makeDefaultGraph();
        const NodeId curve = curved.add("input.curve", 0, 0);
        CHECK(curved.find(curve)->curve == Curve::lines({{0, 0}, {1, 1}}));
        CHECK(toJson(curved)["nodes"].back()["curve"] == nlohmann::json({{0.0, 0.0}, {1.0, 1.0}}));
        curved.find(curve)->curve = Curve::eased({{0, 1}, {0.5f, 0}, {1, 2}});
        curved.find(curve)->curve.after = CurveWrap::Loop;
        Graph again;
        CHECK(fromJson(toJson(curved), again) && again.find(curve)->curve == curved.find(curve)->curve);
        CHECK(evaluateCurve(Curve{}, 0.3f) == 0.3f && evaluateCurve(Curve::lines({{0, 2}, {1, 4}}), 0.5f) == 3.0f);
        nlohmann::json j = toJson(g);
        j["version"] = kGraphVersion + 1;
        Graph newer;
        CHECK(!fromJson(j, newer));
    }

    std::printf("shared by threads\n");
    {
        // what play mode in the editor does: many terrains of one graph at a time, on the job system
        const Graph g = mountains();
        constexpr int kTerrains = 24;
        std::vector<EvalResult> alone(kTerrains), together(kTerrains);
        const auto at = [](size_t i) { return request(static_cast<float>(i % 5) * 128.0f, static_cast<float>(i / 5) * 128.0f); };
        for (size_t i = 0; i < alone.size(); ++i) {
            Evaluator e(2);
            CHECK(e.evaluate(g, at(i), alone[i]));
        }
        SharedEvaluator shared;
        std::atomic<int> failed{0};
        for (int round = 0; round < 3; ++round) {
            JobSystem::instance().parallelFor(kTerrains, 1, [&](size_t begin, size_t end, unsigned) {
                for (size_t i = begin; i < end; ++i) {
                    if (i % 7 == 0) shared.clearFiles();
                    if (!shared.evaluate(g, at(i), together[i])) ++failed;
                }
            });
            CHECK(failed == 0);
            for (size_t i = 0; i < alone.size(); ++i) CHECK(together[i].heights == alone[i].heights && together[i].nodeErrors.empty());
        }
    }

    std::printf("into terrain data\n");
    {
        // a terrain with sculpting, painting and a volume: generating again keeps them
        TerrainData d;
        d.create(129, 128.0f, 0.0f, 128);
        d.baseHeights()[50 * 129 + 50] += 3.0f;  // sculpted
        d.basePaint()[1][(10 * 128 + 10) * 4] = 255;
        PlacedVolume hill{defaultVolume(TerrainShape::Hill), {100.0f, 0.0f, 100.0f}, 0.0f, 1};
        const std::vector<PlacedVolume> volumes{hill};
        Evaluator e(2);
        EvalResult r;
        CHECK(e.evaluate(mountains(), request(0, 0), r));
        d.setGenerated(r.heights);
        d.setMasks(r.masks);
        composeTerrain(d, {0, 0, 0}, volumes, {0, 0, 129, 129});
        CHECK(std::abs(d.deltaAt(50 * 129 + 50) - 3.0f) < 1e-4f);
        CHECK(std::abs(d.baseHeights()[50 * 129 + 50] - (r.heights[50 * 129 + 50] + 3.0f)) < 1e-4f);
        CHECK(d.paintAt(false, 4, 10, 10) == 255 && d.mask("Flow") && d.mask("Rivers"));
        CHECK(d.height(100.0f, 100.0f) > d.baseHeights()[100 * 129 + 100] + 1.0f);  // the hill on top
    }

    std::printf("sample\n");
    {
        const std::filesystem::path sample = ME_TERRAIN_GRAPH_SAMPLE;
        Graph g;
        std::string error;
        CHECK(loadGraph(sample / "Mountains.terraingraph", g, &error));
        TerrainMaterial material;
        CHECK(material.load(sample / "Mountains.terrainmat", &error));
        Evaluator e(4);
        EvalResult r;
        CHECK(e.evaluate(g, request(0, 0), r) && r.nodeErrors.empty());
        // every mask the material reads comes out of the graph
        for (const TerrainLayer& l : material.layers)
            if (l.rule.usesMask()) CHECK(std::any_of(r.masks.begin(), r.masks.end(), [&](const TerrainMask& m) { return m.name == l.rule.mask; }));
        CHECK(r.masks.size() == 3);
        // composed: the mask layers show up in the paint
        TerrainData d;
        d.create(129, 128.0f, 0.0f, 128);
        d.setGenerated(r.heights);
        d.setMasks(r.masks);
        composeTerrain(d, {0, 0, 0}, {}, {0, 0, 129, 129}, &material);
        int baked = 0;
        for (int z = 0; z < 128; ++z)
            for (int x = 0; x < 128; ++x) baked += d.paintAt(true, 1, x, z) + d.paintAt(true, 2, x, z) + d.paintAt(true, 3, x, z) > 0 ? 1 : 0;
        std::printf("  %d of %d texels baked\n", baked, 128 * 128);
        CHECK(baked > 0);
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

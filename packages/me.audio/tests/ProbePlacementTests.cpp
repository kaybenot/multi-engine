// Acoustic probes along a navigation mesh (me/audio/AcousticGround.h), on meshes baked by me.navigation: every place one can
// walk to reaches a probe, the probes lead everywhere one can walk to, and nowhere else are any.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numeric>
#include <vector>

#include "me/audio/AcousticGround.h"
#include "me/audio/AcousticTiles.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavMeshBuild.h"
#include "me/navigation/NavQuery.h"
#include "me/navigation/NavWalkable.h"
#include "me/testing/Check.h"

using namespace me;
using namespace me::audio;

namespace {

void box(nav::BakeInput& in, Vec3 center, Vec3 size) {
    nav::MeshSource m;
    nav::appendBox(m, center, size * 0.5f, Quat{});
    nav::finishSource(m);
    in.bounds.add(m.bounds);
    in.meshes.push_back(std::move(m));
}

std::shared_ptr<const nav::NavMeshSet> bake(const nav::BakeInput& in) {
    nav::NavMeshBake baked;
    std::string error;
    CHECK(nav::bakeNavMesh(in, nullptr, baked));
    std::shared_ptr<const nav::NavMeshSet> set = nav::createNavMeshSet(baked, &error);
    CHECK(set != nullptr);
    return set;
}

AcousticProbeVolume volumeOf(Vec3 center, Vec3 size, float spacing) {
    AcousticProbeVolume v;
    v.center = center;
    v.axes[0] = {size.x * 0.5f, 0, 0};
    v.axes[1] = {0, size.y * 0.5f, 0};
    v.axes[2] = {0, 0, size.z * 0.5f};
    v.spacing = spacing;
    return v;
}

// Places all over the mesh, `step` apart, whose probe would be inside the volume.
std::vector<nav::NavPoint> placesOn(const nav::NavQuery& query, const nav::AreaFilter& all, const AcousticProbeVolume& v, float step) {
    std::vector<nav::NavPoint> out;
    const Vec3 half{v.axes[0].x, v.axes[1].y, v.axes[2].z};
    for (float y = -half.y; y <= half.y; y += 1.0f)
        for (float z = -half.z; z <= half.z; z += step)
            for (float x = -half.x; x <= half.x; x += step) {
                nav::NavPoint p;
                if (!query.samplePosition(v.center + Vec3{x, y, z}, 0.05f, all, p) || !insideVolume(v, Vec3(p.position) + Vec3{0, v.height, 0})) continue;
                out.push_back(p);
            }
    return out;
}

// What acousticProbesOnGround() promises, checked with queries of its own. Returns how many groups of probes that lead to
// each other there are.
int check(const nav::LoadedAgentMesh& agent, const NavigationSettings& settings, const AcousticProbeVolume& v, const std::vector<AcousticProbePoint>& probes,
          float step = 0.4f) {
    nav::NavQuery query;
    CHECK(query.init(agent.mesh.get()));
    nav::AreaFilter all;
    all.setAreas(settings, ~0u);
    const Vec3 up{0, v.height, 0};
    // (a line that ends there, but on another floor, is not one)
    const auto straight = [&](Vec3 from, Vec3 to) {
        nav::NavHit hit;
        return !query.linecast(from, to, all, hit) && std::fabs(hit.position.y - to.y) < 0.5f;
    };
    // each stands on the mesh, at its height
    for (const AcousticProbePoint& p : probes) {
        nav::NavPoint on;
        CHECK(insideVolume(v, p.position) && p.radius == v.spacing);
        CHECK(query.samplePosition(p.position - up, 0.05f, all, on) && std::fabs(on.position.y - (p.position.y - v.height)) < 0.3f);
    }
    std::vector<int> group(probes.size());
    std::iota(group.begin(), group.end(), 0);
    const auto root = [&](int i) {
        while (group[static_cast<size_t>(i)] != i) i = group[static_cast<size_t>(i)];
        return i;
    };
    for (size_t a = 0; a < probes.size(); ++a)
        for (size_t b = 0; b < a; ++b)
            if (lengthSq(probes[a].position - probes[b].position) <= 4.0f * v.spacing * v.spacing + 0.01f &&
                straight(probes[a].position - up, probes[b].position - up))
                group[static_cast<size_t>(root(static_cast<int>(a)))] = root(static_cast<int>(b));
    // every place reaches one in a straight line
    const std::vector<nav::NavPoint> places = placesOn(query, all, v, step);
    CHECK(places.size() > 20);
    size_t alone = 0;
    for (const nav::NavPoint& place : places)
        if (std::none_of(probes.begin(), probes.end(), [&](const AcousticProbePoint& p) {
                return lengthSq(p.position - up - Vec3(place.position)) <= p.radius * p.radius && straight(place.position, p.position - up);
            }))
            ++alone;
    std::printf("    %zu probes, %zu places, %zu of them reach none\n", probes.size(), places.size(), alone);
    CHECK(alone * 200 <= places.size());  // (a few between the ways looked at, in corners)
    // one can walk between probes exactly when they lead to each other
    for (size_t i = 1; i < probes.size(); ++i)
        CHECK(query.isReachable(probes[0].position - up, probes[i].position - up, all) == (root(0) == root(static_cast<int>(i))));
    int groups = 0;
    for (size_t i = 0; i < group.size(); ++i) groups += group[i] == static_cast<int>(i);
    return groups;
}

// A house 16 x 8 m: two rooms, a door between them, a corridor of 1.6 m around a corner; a table, a closed closet and the
// roof (which one can stand on but not get to).
nav::BakeInput house() {
    nav::BakeInput in;
    const auto wall = [&](Vec3 from, Vec3 to) { box(in, (from + to) * 0.5f + Vec3{0, 1.5f, 0}, Vec3{to.x - from.x + 0.2f, 3.0f, to.z - from.z + 0.2f}); };
    box(in, {8, -0.5f, 4}, {16.2f, 1, 8.2f});
    wall({0, 0, 0}, {16, 0, 0});
    wall({0, 0, 8}, {16, 0, 8});
    wall({0, 0, 0}, {0, 0, 8});
    wall({16, 0, 0}, {16, 0, 8});
    wall({7, 0, 0}, {7, 0, 4});       // between the rooms; the door at z 4.1 .. 5.6
    wall({7, 0, 5.7f}, {7, 0, 8});
    wall({14.2f, 0, 1.8f}, {14.2f, 0, 8});  // the corridor along x 14.3 .. 15.9, open at z 0.1 .. 1.7
    box(in, {3, 0.4f, 2}, {1.6f, 0.8f, 0.8f});  // the table
    wall({10, 0, 6}, {10, 0, 8});     // the closet: 2 x 2 m
    wall({10, 0, 6}, {12, 0, 6});
    wall({12, 0, 6}, {12, 0, 8});
    return in;
}

void testHouse() {
    std::printf("  a house\n");
    const nav::BakeInput in = house();
    const auto set = bake(in);
    if (!set || set->agents.empty()) return;
    const auto grounds = nav::walkableGrounds(set);
    CHECK(grounds.size() == 1);
    for (const float spacing : {1.0f, 2.0f, 4.0f}) {
        const AcousticProbeVolume v = volumeOf({8, 1.4f, 4}, {16, 2.8f, 8}, spacing);
        const std::vector<AcousticProbePoint> probes = acousticProbesOnGround(grounds, v);
        const int groups = check(set->agents[0], in.settings, v, probes);
        const auto within = [&](float x0, float z0, float x1, float z1) {
            return std::count_if(probes.begin(), probes.end(), [&](const AcousticProbePoint& p) { return p.position.x > x0 && p.position.x < x1 && p.position.z > z0 && p.position.z < z1; });
        };
        // the closet is dropped by the navigation bake (smaller than its smallest region): all the rest is one group
        CHECK(groups == 1 && within(10, 6, 12, 8) == 0);
        CHECK(within(2.2f, 1.6f, 3.8f, 2.4f) == 0);  // none on or in the table
        CHECK(within(14.3f, 3, 16, 8) > 0);       // the corridor
        // about as many as a grid needs: 128 m2
        CHECK(static_cast<float>(probes.size()) < 128.0f / (spacing * spacing) + 24.0f);
    }
    // the volume decides, not the mesh; turned, the grid turns with it
    AcousticProbeVolume part = volumeOf({3, 1.4f, 4}, {4, 2.8f, 4}, 1.0f);
    CHECK(check(set->agents[0], in.settings, part, acousticProbesOnGround(grounds, part)) == 1);
    CHECK(acousticProbesOnGround(grounds, volumeOf({100, 0, 0}, {10, 10, 10}, 1.0f)).empty());
    CHECK(acousticProbesOnGround({}, part).empty());
    CHECK(acousticProbesOnGround(grounds, part, [] { return true; }).empty());
}

// Two floors above each other and stairs between them; over them small characters fit where the large ones do not.
void testFloorsAndSizes() {
    std::printf("  floors, stairs, two sizes of characters\n");
    nav::BakeInput in;
    box(in, {2, -0.5f, 0}, {24, 1, 12});
    box(in, {-4, 2.9f, 0}, {12, 0.2f, 12});  // the upper floor, x -10 .. 2, its top at 3 m
    for (int i = 0; i < 15; ++i) box(in, {9.25f - 0.5f * static_cast<float>(i), 0.1f * static_cast<float>(i + 1), -4.5f}, {0.5f, 0.2f * static_cast<float>(i + 1), 2.0f});
    box(in, {6, 0.95f, 4}, {4, 0.1f, 4});  // a platform one crawls under (0.9 m)
    NavAgentType rat;
    rat.name = "Rat";
    rat.radius = 0.2f;
    rat.height = 0.5f;
    rat.maxClimb = 0.2f;
    in.settings.agentTypes.insert(in.settings.agentTypes.begin(), rat);
    const auto set = bake(in);
    if (!set || set->agents.size() != 2) return;
    const auto grounds = nav::walkableGrounds(set);
    CHECK(grounds.size() == 2 && grounds[0]->height() > 1.5f && grounds[1]->height() == 0.5f);
    const AcousticProbeVolume v = volumeOf({2, 2.5f, 0}, {24, 5, 12}, 2.0f);
    const std::vector<AcousticProbePoint> large = acousticProbesOnGround({grounds[0]}, v);
    CHECK(check(*set->find("Humanoid"), in.settings, v, large) == 2);  // (what one can walk to, and the top of the platform)
    const auto at = [](const std::vector<AcousticProbePoint>& probes, float y0, float y1) {
        return std::count_if(probes.begin(), probes.end(), [&](const AcousticProbePoint& p) { return p.position.y > y0 && p.position.y < y1; });
    };
    CHECK(at(large, 1.4f, 1.7f) > 20 && at(large, 4.4f, 4.7f) > 10 && at(large, 1.9f, 4.2f) > 0);  // both floors and the stairs
    // the small ones add what is under the platform, at their height, and nothing much where the large ones walk
    const std::vector<AcousticProbePoint> both = acousticProbesOnGround(grounds, v);
    const auto crawl = std::count_if(both.begin(), both.end(), [](const AcousticProbePoint& p) {
        return std::fabs(p.position.x - 6) < 2 && std::fabs(p.position.z - 4) < 2 && p.position.y > 0.3f && p.position.y < 0.6f;
    });
    std::printf("    %zu for the large ones, %zu for both, %td under the platform\n", large.size(), both.size(), crawl);
    CHECK(crawl > 0 && both.size() > large.size() && both.size() < large.size() * 3 / 2);
}

// Several tiles of the mesh with obstacles: how long it takes, and that nothing is lost at the tiles' borders.
void testLargeGround() {
    std::printf("  a yard of 120 x 120 m\n");
    nav::BakeInput in;
    box(in, {0, -0.5f, 0}, {120, 1, 120});
    uint32_t seed = 7;
    const auto random = [&](float range) {
        seed = seed * 1664525u + 1013904223u;
        return (static_cast<float>(seed >> 8) / 16777216.0f - 0.5f) * range;
    };
    for (int i = 0; i < 160; ++i) {
        const float x = random(110), z = random(110), w = 2.0f + std::fabs(random(12)), d = 0.4f + std::fabs(random(4));
        box(in, {x, 1.5f, z}, {w, 3, d});
    }
    const auto set = bake(in);
    if (!set || set->agents.empty()) return;
    const AcousticProbeVolume v = volumeOf({0, 1.4f, 0}, {120, 2.8f, 120}, 3.0f);
    const auto start = std::chrono::steady_clock::now();
    const std::vector<AcousticProbePoint> probes = acousticProbesOnGround(nav::walkableGrounds(set), v);
    std::printf("    placed in %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    check(set->agents[0], in.settings, v, probes, 1.1f);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    testHouse();
    testFloorsAndSizes();
    testLargeGround();
    return me::testing::report("probe_placement_tests");
}

// CPU tests of the water simulation: wave heights match the wind, the simulation is
// deterministic, height queries invert the choppy displacement, lakes / rivers / the ocean are
// found where they are.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

#include "me/water/WaterSimulation.h"
#include "me/world/Builtins.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

using namespace me;

namespace {
int g_failures = 0, g_checks = 0;
#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(cond)) {                                                              \
            ++g_failures;                                                           \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                           \
    } while (0)
}  // namespace

int main() {
    std::printf("spectrum\n");
    {
        // Pierson-Moskowitz: significant height ~ 0.21 U^2 / g
        for (float wind : {5.0f, 8.0f, 12.0f}) {
            WaterSimulation sim({0, wind, 30.0f, 1});
            const float hs = sim.significantHeight(10.0, 1.0f), expected = 0.21f * wind * wind / 9.81f;
            std::printf("  wind %.0f m/s: Hs %.2f m (Pierson-Moskowitz %.2f), patches %.0f / %.1f / %.1f m\n", wind, hs, expected, sim.patchSize(0),
                        sim.patchSize(1), sim.patchSize(2));
            CHECK(hs > expected * 0.5f && hs < expected * 2.0f);
        }
        WaterSimulation lake({static_cast<uint32_t>(WaterType::Lake), 8.0f, 30.0f, 1});
        WaterSimulation ocean({0, 8.0f, 30.0f, 1});
        CHECK(lake.significantHeight(3.0, 1.0f) < 0.5f * ocean.significantHeight(3.0, 1.0f));
    }
    std::printf("determinism\n");
    {
        WaterSimulation a({0, 9.0f, 10.0f, 7}), b({0, 9.0f, 10.0f, 7}), c({0, 9.0f, 10.0f, 8});
        bool same = true, different = false;
        for (int i = 0; i < 50; ++i) {
            const float x = i * 3.7f, z = i * -2.3f;
            const double t = 1.0 + i * 0.37;
            const float ha = a.height(x, z, t, 1.0f, 1.0f), hb = b.height(x, z, t, 1.0f, 1.0f);
            same &= ha == hb;
            different |= std::abs(ha - c.height(x, z, t, 1.0f, 1.0f)) > 1e-3f;
        }
        CHECK(same);       // the same spectrum: bit for bit the same waves
        CHECK(different);  // another seed: other waves
        // the waves move: a point goes up and down over time
        float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < 40; ++i) {
            const float h = a.height(5.0f, 5.0f, i * 0.25, 1.0f, 1.0f);
            lo = std::min(lo, h);
            hi = std::max(hi, h);
        }
        std::printf("  a point over 10 s: %.2f .. %.2f m\n", lo, hi);
        CHECK(hi - lo > 0.2f);
    }
    std::printf("choppy inversion\n");
    {
        WaterSimulation sim({0, 10.0f, 0.0f, 3});
        // the displaced point of the found start point is where we asked
        float worst = 0.0f;
        for (int i = 0; i < 30; ++i) {
            const float x = i * 4.1f, z = i * 1.3f;
            float px = x, pz = z;
            for (int k = 0; k < 4; ++k) {
                const Vec3 d = sim.displacement(px, pz, 2.0, 1.0f, 1.0f);
                px = x - d.x;
                pz = z - d.z;
            }
            const Vec3 d = sim.displacement(px, pz, 2.0, 1.0f, 1.0f);
            worst = std::max(worst, std::abs(px + d.x - x) + std::abs(pz + d.z - z));
        }
        std::printf("  worst horizontal error %.4f m\n", worst);
        CHECK(worst < 0.05f);
    }
    std::printf("speed and height bound\n");
    {
        WaterSimulation sim({0, 10.0f, 20.0f, 5});
        // a new time every query: the whole simulation runs each time (as it does every frame)
        const int steps = 20;
        float highest = 0.0f;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < steps; ++i) highest = std::max(highest, std::abs(sim.displacement(1.0f, 2.0f, 3.0 + i * 0.016, 1.0f, 1.0f).y));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / steps;
        // the same times again: kept (several hosts ask for different times in one frame)
        const auto again = std::chrono::steady_clock::now();
        for (int i = steps - 4; i < steps; ++i) sim.displacement(7.0f, 8.0f, 3.0 + i * 0.016, 1.0f, 1.0f);
        const double cachedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - again).count() / 4;
        for (int i = 0; i < 400; ++i) highest = std::max(highest, std::abs(sim.displacement(i * 1.7f, i * -0.9f, 5.0 + i * 0.05, 1.0f, 1.0f).y));
        std::printf("  %.3f ms per time step (%.4f ms kept), highest wave %.2f m, bound %.2f m\n", ms, cachedMs, highest, sim.heightBound());
        CHECK(highest <= sim.heightBound());
        CHECK(cachedMs < ms);
    }
    std::printf("water in a world\n");
    {
        ComponentRegistry reg;
        registerBuiltins(reg);
        registerWaterComponents(reg);
        reg.finalize();
        World world(reg);
        const EntityId ocean = world.create();
        world.add<Transform>(ocean)->position = {0, 0, 0};
        *world.add<WaterSurface>(ocean) = WaterSurface{};
        const EntityId lake = world.create();
        Transform* lt = world.add<Transform>(lake);
        lt->position = {100, 12, 0};
        lt->rotation = quatFromYawPitchRoll(0.5f);
        lt->scale = {1, 1, 1};
        WaterSurface ls;
        ls.type = static_cast<uint32_t>(WaterType::River);
        ls.size = {20, 3, 60};
        ls.currentSpeed = 2.0f;
        *world.add<WaterSurface>(lake) = ls;
        const WaterSample atSea = sampleWater(world, {-50, -3, 20}, 4.0);
        CHECK(atSea.found && atSea.entity == ocean && std::abs(atSea.height) < 3.0f && atSea.depth > 0.0f);
        const WaterSample inRiver = sampleWater(world, {100, 11, 0}, 4.0);
        CHECK(inRiver.found && inRiver.entity == lake && std::abs(inRiver.height - 12.0f) < 1.0f);
        // the current flows along the river's -Z
        const Vec3 forward{-std::sin(0.5f), 0.0f, -std::cos(0.5f)};
        std::printf("  river current %.2f %.2f %.2f\n", inRiver.current.x, inRiver.current.y, inRiver.current.z);
        CHECK(std::abs(dot(inRiver.current, forward) - 2.0f) < 1e-3f);
        // outside the river's box: the ocean
        const WaterSample beside = sampleWater(world, {100, 11, 80}, 4.0);
        CHECK(beside.found && beside.entity == ocean);
        // the edge of a river is calm
        CHECK(waterEdgeFade(ls, 9.9f, 0.0f) < 0.1f && waterEdgeFade(ls, 0.0f, 0.0f) == 1.0f);
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

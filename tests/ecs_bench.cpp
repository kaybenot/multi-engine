// Benchmark of the entity/component store (me/world/World.h): lookups, iteration, structural changes.
// Run it in Release: build/Release/bin/ecs_bench [entities]. Numbers: docs/design/ecs.md.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "me/world/World.h"

using namespace me;

namespace {

struct Position {
    float x = 0, y = 0, z = 0;
};
struct Velocity {
    float x = 0, y = 0, z = 0;
};
struct Health {
    int value = 100;
};

double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Best of `rounds` runs, in nanoseconds per operation.
template <class F>
double measure(size_t operations, int rounds, F&& run) {
    double best = 1e300;
    for (int r = 0; r < rounds; ++r) {
        const double start = seconds();
        run();
        best = std::min(best, seconds() - start);
    }
    return best * 1e9 / static_cast<double>(operations);
}

volatile float g_sink = 0;

}  // namespace

int main(int argc, char** argv) {
    const size_t count = argc > 1 ? static_cast<size_t>(std::atoll(argv[1])) : 100000;
    ComponentRegistry registry;
    registry.add<Position>("Bench.Position", {});
    registry.add<Velocity>("Bench.Velocity", {});
    registry.add<Health>("Bench.Health", {});
    registry.finalize();
    const ComponentId positionId = registry.id<Position>(), velocityId = registry.id<Velocity>(), healthId = registry.id<Health>();

    World world(registry);
    std::vector<EntityId> entities;
    entities.reserve(count);
    std::mt19937 rng(12345);
    // every entity has a position, half of them move, a tenth has health: like a map with scenery
    for (size_t i = 0; i < count; ++i) {
        const EntityId e = world.create();
        entities.push_back(e);
        auto* p = static_cast<Position*>(world.add(positionId, e));
        p->x = static_cast<float>(i);
        if (i % 2 == 0) static_cast<Velocity*>(world.add(velocityId, e))->x = 1.0f;
        if (i % 10 == 0) world.add(healthId, e);
    }
    std::vector<EntityId> shuffled = entities;
    std::shuffle(shuffled.begin(), shuffled.end(), rng);

    std::printf("ecs benchmark: %zu entities (%zu with Velocity, %zu with Health)\n", count, world.entitiesWith(velocityId).size(),
                world.entitiesWith(healthId).size());
    const int rounds = 7;

    {  // get() by component id, entities in random order (what gameplay code does with an entity it was handed)
        const double ns = measure(shuffled.size(), rounds, [&] {
            float sum = 0;
            for (EntityId e : shuffled) sum += static_cast<const Position*>(world.get(positionId, e))->x;
            g_sink = sum;
        });
        std::printf("  get(id, entity), random order:            %7.2f ns\n", ns);
    }
    {  // the same in creation order
        const double ns = measure(entities.size(), rounds, [&] {
            float sum = 0;
            for (EntityId e : entities) sum += static_cast<const Position*>(world.get(positionId, e))->x;
            g_sink = sum;
        });
        std::printf("  get(id, entity), creation order:          %7.2f ns\n", ns);
    }
    {  // get<T>(): the component id is looked up from the C++ type every call
        const double ns = measure(shuffled.size(), rounds, [&] {
            float sum = 0;
            for (EntityId e : shuffled) sum += world.get<Position>(e)->x;
            g_sink = sum;
        });
        std::printf("  get<T>(entity), random order:             %7.2f ns\n", ns);
    }
#ifdef ME_WORLD_HAS_VIEWS
    {  // a handle resolved once
        const ComponentHandle<Position> position(registry);
        const double ns = measure(shuffled.size(), rounds, [&] {
            float sum = 0;
            for (EntityId e : shuffled) sum += world.get(position, e)->x;
            g_sink = sum;
        });
        std::printf("  get(handle, entity), random order:        %7.2f ns\n", ns);
    }
    {  // a component type looked up by name (what code did every frame) against a set of handles resolved once
        const size_t lookups = 1000000;
        const double byName = measure(lookups * 3, rounds, [&] {
            uint32_t sum = 0;
            for (size_t i = 0; i < lookups; ++i)
                sum += registry.idOf("Bench.Position") + registry.idOf("Bench.Velocity") + registry.idOf("Bench.Health");
            g_sink = static_cast<float>(sum);
        });
        struct Handles {
            Handles() = default;
            explicit Handles(const ComponentRegistry& r) : position(r, "Bench.Position"), velocity(r, "Bench.Velocity"), health(r, "Bench.Health") {}
            ComponentHandle<Position> position;
            ComponentHandle<Velocity> velocity;
            ComponentHandle<Health> health;
        };
        const double bySet = measure(lookups * 3, rounds, [&] {
            uint32_t sum = 0;
            for (size_t i = 0; i < lookups; ++i) {
                const Handles& h = resolvedComponents<Handles>(registry);
                sum += h.position.id + h.velocity.id + h.health.id;
            }
            g_sink = static_cast<float>(sum);
        });
        std::printf("  idOf(name):                               %7.2f ns per component\n", byName);
        std::printf("  resolvedComponents<Set>(registry):        %7.2f ns per component (3 in the set)\n", bySet);
    }
#endif
    {  // a component most entities do not have
        const double ns = measure(shuffled.size(), rounds, [&] {
            int found = 0;
            for (EntityId e : shuffled) found += world.get(healthId, e) != nullptr;
            g_sink = static_cast<float>(found);
        });
        std::printf("  get(id, entity), 90%% misses:              %7.2f ns\n", ns);
    }
    {  // alive()
        const double ns = measure(shuffled.size(), rounds, [&] {
            int found = 0;
            for (EntityId e : shuffled) found += world.alive(e);
            g_sink = static_cast<float>(found);
        });
        std::printf("  alive(entity), random order:              %7.2f ns\n", ns);
    }
    {  // one component, storage order
        const double ns = measure(count, rounds, [&] {
            float sum = 0;
            world.forEachWith(positionId, [&](EntityId, const void* data) { sum += static_cast<const Position*>(data)->x; });
            g_sink = sum;
        });
        std::printf("  forEachWith(Position):                    %7.2f ns per entity\n", ns);
    }
    {  // two components the way C++ code joined them so far: the entities of one, get() of the other
        const size_t movers = world.entitiesWith(velocityId).size();
        const double ns = measure(movers, rounds, [&] {
            float sum = 0;
            world.forEachWith(velocityId, [&](EntityId e, const void* data) {
                if (const auto* p = static_cast<const Position*>(world.get(positionId, e))) sum += p->x + static_cast<const Velocity*>(data)->x;
            });
            g_sink = sum;
        });
        std::printf("  forEachWith(Velocity) + get(Position):    %7.2f ns per entity\n", ns);
    }
#ifdef ME_WORLD_HAS_VIEWS
    {
        const ComponentHandle<Position> position(registry);
        const ComponentHandle<Velocity> velocity(registry);
        const size_t movers = world.entitiesWith(velocityId).size();
        const double ns = measure(movers, rounds, [&] {
            float sum = 0;
            world.view(position, velocity).each([&](EntityId, Position& p, Velocity& v) { sum += p.x + v.x; });
            g_sink = sum;
        });
        std::printf("  view(Position, Velocity).each:            %7.2f ns per entity\n", ns);
    }
    {
        const ComponentHandle<Position> position(registry);
        const ComponentHandle<Velocity> velocity(registry);
        const ComponentHandle<Health> health(registry);
        size_t matched = 0;
        world.view(position, velocity, health).each([&](EntityId, Position&, Velocity&, Health&) { ++matched; });
        const double ns = measure(std::max<size_t>(matched, 1), rounds, [&] {
            float sum = 0;
            world.view(position, velocity, health).each([&](EntityId, Position& p, Velocity& v, Health& h) { sum += p.x + v.x + static_cast<float>(h.value); });
            g_sink = sum;
        });
        std::printf("  view(Position, Velocity, Health).each:    %7.2f ns per entity (%zu match)\n", ns, matched);
    }
#endif
    {  // structural changes: add and remove a component on every tenth entity
        std::vector<EntityId> some;
        for (size_t i = 5; i < entities.size(); i += 10) some.push_back(entities[i]);
        const double ns = measure(some.size() * 2, rounds, [&] {
            for (EntityId e : some) world.add(healthId, e);
            for (EntityId e : some) world.remove(healthId, e);
        });
        std::printf("  add + remove a component:                 %7.2f ns per change\n", ns);
    }
    {  // entities come and go (projectiles, effects)
        const size_t churn = std::min<size_t>(count, 20000);
        std::vector<EntityId> made(churn);
        const double ns = measure(churn * 2, rounds, [&] {
            for (size_t i = 0; i < churn; ++i) {
                made[i] = world.create();
                world.add(positionId, made[i]);
                world.add(velocityId, made[i]);
            }
            for (size_t i = 0; i < churn; ++i) world.destroy(made[i]);
        });
        std::printf("  create (2 components) / destroy:          %7.2f ns per entity change\n", ns);
    }
    std::printf("  memory: %.1f MB (approximateBytes)\n", static_cast<double>(world.approximateBytes()) / (1024.0 * 1024.0));
    return 0;
}

// Runtime object of package me.water: the water components, and on servers the buoyancy system
// (bodies with Buoyancy float on the same waves the clients draw).
#include <algorithm>

#include "me/packages/Package.h"
#include "me/physics/PhysicsComponents.h"
#include "me/physics/PhysicsWorld.h"
#include "me/runtime/WorldHost.h"
#include "me/water/WaterSimulation.h"
#include "me/world/Builtins.h"
#ifdef ME_WATER_RENDERING
#include "../render/WaterRendering.h"
#endif

namespace me {
namespace {

constexpr float kWaterDensity = 1000.0f;  // kg/m³

class BuoyancySystem final : public HostSystem {
public:
    explicit BuoyancySystem(WorldHost& instance) : instance_(instance) {}
    // forces for the simulation of this tick
    SystemPhase phase() const override { return SystemPhase::PrePhysics; }
    void update(World& world, float dt) override {
        PhysicsWorld* physics = instance_.hostPhysics();
        struct Components {  // resolved once per registry, not every tick (me/world/ComponentRegistry.h)
            Components() = default;
            explicit Components(const ComponentRegistry& r) : buoyancy(r, kBuoyancyName), transform(r, kTransformName), body(r, kRigidBodyName) {}
            ComponentHandle<Buoyancy> buoyancy;
            ComponentHandle<Transform> transform;
            ComponentHandle<RigidBody> body;
        };
        const Components& c = resolvedComponents<Components>(world.registry());
        if (!physics || !c.buoyancy || !c.transform || !c.body) return;
        const double time = instance_.hostTime();
        // every body that floats: the entities with all three components (the forces of entities do not depend on each other)
        world.view(c.buoyancy, c.transform, c.body).each([&](EntityId e, Buoyancy& b, Transform& t, RigidBody& body) {
            const WorldPosition p = t.position + b.offset;
            const WaterSample w = sampleWater(world, p, time);
            if (!w.found) return;
            const float height = std::max(b.height, 0.01f);
            const float submerged = std::clamp((w.height - (p.y - height * 0.5f)) / height, 0.0f, 1.0f);
            if (submerged <= 0.0f) return;
            const Vec3 relative = body.velocity - w.current;
            const Vec3 force = Vec3{0.0f, kWaterDensity * 9.81f * std::max(b.volume, 0.0f) * submerged, 0.0f} - relative * (std::max(b.drag, 0.0f) * submerged);
            physics->addImpulse(e, force * dt);
        });
    }

private:
    WorldHost& instance_;
};

class WaterPackage final : public Package, public WorldHooks {
public:
#ifdef ME_WATER_RENDERING
    WaterPackage() { render::registerWaterRendering(); }  // the renderer draws the surfaces while the package is on
    ~WaterPackage() override { render::unregisterWaterRendering(); }
#endif
    void registerComponents(ComponentRegistry& registry) override { registerWaterComponents(registry); }
    void onServerWorldCreated(WorldHost& instance) override { instance.addHostSystem(std::make_unique<BuoyancySystem>(instance)); }
};

}  // namespace

std::unique_ptr<Package> createWaterPackage() { return std::make_unique<WaterPackage>(); }

}  // namespace me

#pragma once
// What game code asks of effects at run time, waiting for the renderer to pick it up
// (process-wide; client side). C# VisualEffects.* calls end up here; the renderer's world
// collection (collectLighting -> SceneLighting::effects) takes the requests of the world it
// draws every frame and reports back how the effects are doing.
//
//   events        VisualEffects.SendEvent(entity, "Hit", position): Spawn contexts listening
//                 to "Hit" start (or stop), Event contexts named "Hit" spawn particles
//   overrides     VisualEffects.SetFloat / SetVector / SetColor: exposed property values set by
//                 this client only (on top of the component's replicated `properties`)
//   one-shots     VisualEffects.PlayOneShot(effect, position): an effect without an entity that
//                 goes away when it is finished (its systems stopped spawning, no particle left)
//   status        living particles per effect (a frame or two old), finished one-shots
#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/rendering/VfxEffect.h"

namespace me {
class World;
}

namespace me::vfx {

struct OneShot {
    uint64_t id = 0;
    uint64_t asset = 0;
    WorldPosition position;  // (an offset from `follow` when it is set)
    float yaw = 0.0f, pitch = 0.0f, roll = 0.0f;
    float scale = 1.0f;
    EntityId follow = kInvalidEntity;  // moves with this entity (it stops when the entity is gone)
    PropertyOverrides overrides;
    uint32_t seed = 0;
    double created = 0.0;              // seconds (runtime clock)
};

// The renderer's id of an entity's effect (stable while the entity lives).
uint64_t entityEffectId(const World* world, EntityId entity);

class VfxRuntime {
public:
    static VfxRuntime& instance();

    void sendEvent(const World* world, EntityId entity, EffectEvent event);
    void setOverride(const World* world, EntityId entity, const std::string& name, std::array<float, 4> value);
    void clearOverrides(const World* world, EntityId entity);
    uint64_t playOneShot(const World* world, OneShot shot);  // returns its id
    void sendOneShotEvent(uint64_t oneShot, EffectEvent event);
    void stopOneShot(uint64_t oneShot);

    // ---- the renderer side (per frame, for the world being drawn)
    struct WorldRequests {
        std::unordered_map<EntityId, std::vector<EffectEvent>> events;
        std::unordered_map<EntityId, PropertyOverrides> overrides;  // kept (not drained)
        std::vector<OneShot> oneShots;                              // living ones (kept until finished)
        std::unordered_map<uint64_t, std::vector<EffectEvent>> oneShotEvents;
    };
    // Takes the world's pending events (they are delivered once) and copies the rest.
    WorldRequests take(const World* world);
    // Living particles of an effect instance (sum of its systems) and whether it is finished
    // (nothing spawns any more and no particle is left). Finished one-shots are removed.
    void report(uint64_t id, uint32_t alive, bool finished);
    uint32_t aliveCount(uint64_t id) const;
    // Drops everything about a world (it is being destroyed).
    void forget(const World* world);

private:
    struct PerWorld {
        WorldRequests requests;
    };
    mutable std::mutex mutex_;
    std::unordered_map<const World*, PerWorld> worlds_;
    std::unordered_map<uint64_t, std::pair<uint32_t, bool>> status_;
    uint64_t nextOneShot_ = 1;
};

}  // namespace me::vfx

#pragma once
// Decals placed by game code without an entity (C# Decals.Place: bullet holes, blood, footprints), per world, on the client
// that shows them. The renderer's world collection draws them after the world's Decal components (docs/design/decals.md).
// They stay until their lifetime is over, the entity they are attached to is gone, or more than the project's limit of
// newer ones were placed (RenderingSettings::maxPlacedDecals): then the oldest fade out.
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/rendering/RenderComponents.h"

namespace me {
class World;

struct PlacedDecal {
    uint64_t id = 0;
    Decal decal;
    WorldPosition position;            // the middle of its box; attached: meters from the entity, along its axes
    Quat rotation;                     // attached: relative to the entity's
    EntityId attachedTo = kInvalidEntity;
    float lifetime = 0.0f;             // seconds it stays; 0: until the limit takes it
    float fadeOut = 1.0f;              // seconds of fading at the end (of its lifetime, or when the limit takes it)
    double placed = 0.0;               // seconds (PlacedDecals::now)
    double ends = 0.0;                 // when it is gone; 0: not decided
};

class PlacedDecals {
public:
    static PlacedDecals& instance();
    /// Seconds of the clock the times are on.
    static double now();

    /// Decals a world keeps (0: no limit).
    void setLimit(uint32_t limit);
    uint32_t limit() const;

    /// Returns its id. `placed` and `ends` are set here.
    uint64_t place(const World* world, PlacedDecal decal, double time = now());
    bool remove(uint64_t id);
    void clear(const World* world);
    void forget(const World* world) { clear(world); }
    size_t count(const World* world, double time = now()) const;

    /// The living ones, in the order they were placed. Their opacity has the fading in it; attached ones whose entity is
    /// gone are dropped.
    void collect(const World* world, std::vector<PlacedDecal>& out, double time = now());

private:
    void enforceLimit(std::vector<PlacedDecal>& list, double time) const;

    mutable std::mutex mutex_;
    std::unordered_map<const World*, std::vector<PlacedDecal>> worlds_;
    uint32_t limit_ = 1024;
    uint64_t next_ = 1;
};

}  // namespace me

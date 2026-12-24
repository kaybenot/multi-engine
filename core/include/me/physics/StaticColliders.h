#pragma once
// Things to bump into that are neither entities nor worth keeping in memory everywhere: the trunks of a forest, the posts
// of a fence. A package
// that knows where they stand registers a source; the physics package asks it for those near bodies, characters and
// queries and makes static bodies of them. Neither knows the other.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/core/Types.h"

namespace me {

class World;

// A capsule standing on its lower end, or a box standing on its lower side.
struct StaticCapsule {
    EntityId entity = kInvalidEntity;  // whom a hit names (the terrain a tree grows on)
    WorldPosition foot;                // world space
    Quat rotation;
    float radius = 0.3f, height = 2.0f;  // m, the height with both round ends
    Vec3 box;                            // m, half of a box's size (its Y is up from `foot`); y = 0: a capsule
    bool walkable = false;               // boxes: navigation meshes lead over it (a bridge), not only around it
};

struct StaticColliderRect {
    float x0 = 0, z0 = 0, x1 = 0, z1 = 0;  // world space, x0 <= x < x1
};

// The things of one world as they are now. Must not change once handed out; called from several threads.
class StaticColliderField {
public:
    virtual ~StaticColliderField() = default;
    // Those with their foot in the rectangle, always the same for the same rectangle. May take a while (reads files).
    virtual void collect(const StaticColliderRect& rect, std::vector<StaticCapsule>& out) const = 0;
    // They will be asked for soon: whatever takes long is started in the background.
    virtual void prepare(const StaticColliderRect& /*rect*/) const {}
    // Between which heights they are there, quickly and roughly. False: none.
    virtual bool heights(const StaticColliderRect& rect, float& low, float& high) const = 0;
    // How far one may reach beyond its foot on the ground plane (m).
    virtual float reach() const = 0;
    // The same things as the files on disk have them, for work in the background that takes long (baking a navigation
    // mesh): nothing the editor changes meanwhile is read. nullptr: there is none, this one is safe to use.
    virtual std::shared_ptr<const StaticColliderField> saved() const { return nullptr; }
    // Of saved(): the same number, the same things. Quick (when files were written, not what is in them).
    virtual uint64_t savedStamp() const { return 0; }
};

// Called at every sync of a physics world, on the thread of the world: what is in it now; `last` as long as nothing
// changed, nullptr when there is nothing.
using StaticColliderSource = std::function<std::shared_ptr<const StaticColliderField>(const World& world, const std::shared_ptr<const StaticColliderField>& last)>;

ME_EXPORT void addStaticColliderSource(const std::string& id, StaticColliderSource source);  // replaces one with this id
ME_EXPORT void removeStaticColliderSource(const std::string& id);
// Every source, by id.
ME_EXPORT std::vector<std::pair<std::string, StaticColliderSource>> staticColliderSources();

}  // namespace me

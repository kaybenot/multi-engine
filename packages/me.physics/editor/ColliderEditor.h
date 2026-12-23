#pragma once
// Colliders in the Scene view: their outlines (every shape, also the parts of another entity's body, Collider.body) and
// the Edit Collider tool with handles for sizes, place and rotation. The Inspector's part is in PhysicsEditor.cpp.
#include <filesystem>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/SceneTools.h"
#include "me/physics/ColliderParts.h"

namespace me::editor {

inline constexpr const char* kColliderToolId = "me.physics.collider";

// Where the space of an entity's Collider is in the world (its center and rotation come on top).
struct ColliderPose {
    Vec3 position;
    Quat rotation;
    Vec3 scale{1.0f, 1.0f, 1.0f};
    EntityId body = kInvalidEntity;  // whose body the shape belongs to: the entity itself, or the end of Collider.body
};

// False: nowhere (no Transform, a body that is gone, references that go in a circle). `viewer`: during play, the client
// whose drawn positions count.
bool colliderPose(const World& world, EntityId e, const ClientHost* viewer, ColliderPose& pose);
// The entities whose Colliders make the body of `body`: its own first, then its parts by entity.
std::vector<EntityId> shapesOfBody(const World& world, EntityId body);

class ColliderOutlines {
public:
    explicit ColliderOutlines(EditorContext& context) : context_(context) {}
    using Line = std::function<void(Vec3, Vec3)>;
    void draw(const World& world, EntityId e, const Collider& c, const ColliderPose& pose, const Line& line);

private:
    // Edges of a model's collision mesh or of its convex hull (pairs of points); read again when the file changes.
    struct Edges {
        std::filesystem::file_time_type stamp{};
        std::vector<Vec3> points;
    };
    const Edges& edges(uint64_t asset, bool hull);
    EditorContext& context_;
    std::unordered_map<uint64_t, Edges> edges_[2];
};

// The palette tool: drag the dots of the selected collider's outline to resize it, the arrows (or rings) to move (or
// turn) it; a click on the dot of another shape of the same body goes on with that one.
class ColliderTool {
public:
    // `addPart`: gives the body one more shape and selects it (PhysicsEditor).
    ColliderTool(EditorContext& context, std::function<void(EntityId body)> addPart) : context_(context), addPart_(std::move(addPart)) {}
    void registerTool(ScenePalette& palette);

private:
    struct Handle {
        int kind = 0;    // what it changes (Kind)
        Vec3 position;   // in the shape's own space, from its center
        Vec3 direction;  // the way it is dragged, there
    };
    std::vector<Handle> handles(const Collider& c, const ColliderMeasures& m) const;
    static Collider resized(const Collider& start, const ColliderMeasures& m, Vec3 scale, const Handle& handle, float by, bool bothSides);
    void scene(SceneToolInput& view);
    void options();
    void endDrag();

    struct Drag {
        EntityId entity = kInvalidEntity;
        size_t handle = 0;
        Handle grabbed;
        Collider start;
        ColliderMeasures measures;
        Vec3 origin, direction;  // the line it moves along, in the world
        float grabbedAt = 0.0f;
    };
    EditorContext& context_;
    std::function<void(EntityId)> addPart_;
    std::optional<Drag> drag_;
    bool turning_ = false;  // the gizmo turns the shape instead of moving it
    bool gizmoUsed_ = false;
};

}  // namespace me::editor

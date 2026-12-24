#pragma once
// The system that keeps the soft bodies of a running world: in a client's world it simulates every one for looks and gives
// the renderer their vertices (me/rendering/DeformedMesh.h); on a server it only has those with
// SoftBodySimulate::Server, which its physics simulates with everything else.
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/rendering/DeformedMesh.h"
#include "me/rendering/SkinnedPose.h"
#include "me/runtime/HostSystem.h"
#include "me/softbody/SoftBodyComponents.h"
#include "me/softbody/SoftBodyModel.h"

namespace me {

class WorldHost;

// Project Settings > Soft Bodies (ProjectSettings/SoftBodies.json).
struct SoftBodySettings {
    static constexpr const char* kSection = "SoftBodies";
    float simulationRate = 60.0f;   // clients: steps per second (a server steps with its physics)
    uint32_t maxStepsPerFrame = 4;  // clients: a slower frame than this many steps makes soft bodies slower, not the game
    float followRate = 8.0f;        // clients: per second, how fast their copy of a server's soft body goes to where that is
    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// The wind at a point: the sum of the Wind components of the world. `time`: the world's clock.
Vec3 windAt(const World& world, const WorldPosition& position, double time);
// What moving air does to particles in `dt` seconds, added to `out` (one speed per particle).
void applyAir(const SoftBodyShape& shape, const std::vector<WorldPosition>& positions, const std::vector<Vec3>& velocities, const std::vector<float>& masses, float ropeRadius, bool closed, float drag,
              const std::function<Vec3(const WorldPosition&)>& wind, float dt, std::vector<Vec3>& out);

class SoftBodySystem final : public HostSystem {
public:
    SoftBodySystem(WorldHost& host, const SoftBodySettings& settings);
    ~SoftBodySystem() override;

    // clients: after the poses and attachments; servers: before the physics step
    SystemPhase phase() const override;
    std::string_view name() const override { return "me.softbody"; }
    void update(World& world, float dt) override;
    void describe(nlohmann::json& out) const override;

    bool deformed(EntityId e, DeformedMesh& out) const;
    size_t count() const { return bodies_.size(); }

    // ---- for game code (C#: SoftBodies)
    void addImpulse(EntityId e, Vec3 impulse);
    // Pushes the particles within `radius` of a point away from it: `speed` m/s in the middle, none at the edge.
    void push(const WorldPosition& center, float radius, float speed);
    // The particles in the world, along a rope from its start, along a cloth row by row; empty: no such soft body.
    const std::vector<WorldPosition>& particles(EntityId e);

    // The system of a running world (null: none; the editor's scene).
    static SoftBodySystem* forWorld(const World& world);

private:
    struct Body {
        std::shared_ptr<const SoftBodyModel> model;
        std::shared_ptr<const MeshData> mesh;
        std::shared_ptr<const void> collision;
        std::shared_ptr<const SoftBodyPaint> paint;
        uint64_t key = 0;
        Transform at;                       // of the last update
        Transform attachedAt;
        bool attached = false;
        bool placed = false;
        Transform written;                  // servers: what was written into the Transform last
        std::vector<Vec3> previous, current;  // clients: after the last two steps, in the entity's space
        std::vector<MeshVertex> vertices;
        Vec3 boundsMin, boundsMax;
        uint64_t drawnHash = 0;
        bool resting = false;               // asleep, and its vertices are those of where it sleeps
        uint32_t seen = 0;
    };
    struct Pose {
        SkinPose skin;
        bool found = false;
    };

    SoftBodies* simulation() const;
    bool refresh(World& world, EntityId e, const SoftBody& component, Body& body, const Transform& at, const Transform* attached);
    bool ready(const World& world, EntityId e, const SoftBody& component, uint64_t& mesh, Body& body, uint64_t& key) const;
    void bring(SoftBodies& soft, EntityId e, const SoftBody& component, Body& body, const Transform& at, const Transform* attached);
    void updateClient(World& world, float dt);
    void updateServer(World& world, float dt);
    // What works on a soft body in one step: the air, and what makes jelly stand still again.
    void act(World& world, SoftBodies& soft, EntityId e, const SoftBody& c, const Body& b, float dt);
    void draw(const World& world, EntityId e, const SoftBody& c, Body& b, float share);
    void wearer(const World& world, EntityId e, SoftBodies& soft) const;

    WorldHost& host_;
    SoftBodySettings settings_;
    std::unordered_map<EntityId, Body> bodies_;
    std::unordered_map<uint64_t, std::weak_ptr<const SoftBodyModel>> models_;  // the same flag twice is one
    float left_ = 0.0f;  // clients: seconds not simulated yet
    uint32_t frame_ = 0;
    std::vector<WorldPosition> targets_, positions_;
    std::vector<Vec3> velocities_, blow_, local_;
    std::vector<float> masses_;
};

// The vertices of soft bodies outside a running game (the editor's scene): at rest.
class SoftBodyPreview {
public:
    bool deformed(const World& world, EntityId e, DeformedMesh& out);

private:
    struct Entry {
        uint64_t key = 0;
        std::vector<MeshVertex> vertices;
        DeformedMesh mesh;
    };
    std::unordered_map<EntityId, Entry> entries_;
    const World* world_ = nullptr;
};

}  // namespace me

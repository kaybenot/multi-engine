#pragma once
// Plays the audio of a client world (one system per ClientHost, added by the package). Every frame:
//   - the listener: the AudioListener entity with the highest priority, else the camera that draws;
//   - AudioEmitter components: plays their event when a client first has the entity (PlayOnStart)
//     and whenever Audio.Play bumps `sequence`, stops on Audio.Stop, follows the entity, fades its
//     sounds out when the entity goes away;
//   - sounds C# started on an entity (Audio.Start(event, entity)) follow it too;
//   - AcousticGeometry boxes go to the engine (and its spatializer: occlusion, reverb).
// Sounds of the world stop when the client goes away (end of play mode, disconnect).
#include <unordered_map>
#include <vector>

#include "me/audio/AudioComponents.h"
#include "me/audio/AudioEngine.h"
#include "me/replication/HostSystem.h"
#include "me/world/Builtins.h"

namespace me {
class ClientHost;
}

namespace me::audio {

// The world-space box of an AcousticGeometry on an entity with this Transform (center moved by the
// component's `center`, axes turned and scaled like the entity).
AcousticBox acousticBoxOf(const AcousticGeometry& g, const Transform& t);

class AudioSystem final : public HostSystem {
public:
    explicit AudioSystem(ClientHost& client);
    ~AudioSystem() override;
    void update(World& world, float dt) override;

    // C#: Audio.PlayOneShot / Audio.Start. attachTo: an entity to follow (kInvalidEntity = stay at `position`).
    InstanceId play(AssetId event, const PlayParams& params, EntityId attachTo = kInvalidEntity);
    Owner owner() const { return &world_; }
    const Listener& listener() const { return listener_; }

private:
    struct EmitterState {
        uint32_t sequence = 0;
        AssetId event = 0;
        uint32_t flags = 0;  // the emitter's flags last frame (it may be gone when the entity is)
        bool started = false;
        std::vector<InstanceId> instances;
        uint64_t seen = 0;
    };
    bool worldPose(World& world, EntityId e, Vec3& position, Vec3& forward, Vec3* up = nullptr) const;
    void updateListener(World& world);
    void updateEmitters(World& world);
    void updateGeometry(World& world);

    ClientHost& client_;
    World& world_;
    Listener listener_;
    std::unordered_map<EntityId, EmitterState> emitters_;
    std::unordered_map<InstanceId, EntityId> attached_;  // sounds following an entity (Audio.Start)
    uint64_t frame_ = 0;
    std::vector<AcousticBox> boxes_;
};

}  // namespace me::audio

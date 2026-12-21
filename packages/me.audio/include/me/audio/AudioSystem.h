#pragma once
// Plays the audio of a client world (one system per client WorldHost, added by the package). Every frame:
//   - the listener: the AudioListener entity with the highest priority, else the camera that draws;
//   - AudioEmitter components: plays their event whenever Audio.Play bumps `sequence`, and when a client
//     first has the entity (PlayOnStart) what is still to be heard of it: a loop, or the rest of a one-shot
//     that started less than its length ago (AudioEmitter::playedAt); stops on Audio.Stop, follows the
//     entity, fades its sounds out when the entity goes away;
//   - sounds C# started on an entity (Audio.Start(event, entity)) follow it too;
//   - AcousticGeometry boxes go to the engine (and its spatializer: occlusion, reverb).
// Sounds of the world stop when the client goes away (end of play mode, disconnect) and stand still while
// the server is paused.
//
// On the server (one AudioEmitterClock per map instance) nothing plays: it stamps emitters with the time
// they were played at, so clients that come later know how old a sound is.
#include <unordered_map>
#include <vector>

#include "me/audio/AudioComponents.h"
#include "me/audio/AudioEngine.h"
#include "me/runtime/WorldHost.h"
#include "me/world/Builtins.h"

namespace me::audio {

// The world-space box of an AcousticGeometry on an entity with this Transform (center moved by the
// component's `center`, axes turned and scaled like the entity).
AcousticBox acousticBoxOf(const AcousticGeometry& g, const Transform& t);

class AudioSystem final : public HostSystem {
public:
    explicit AudioSystem(WorldHost& client);
    // After animation and physics put things where they are this frame.
    SystemPhase phase() const override { return SystemPhase::Audio; }
    std::string_view name() const override { return "me.audio"; }
    ~AudioSystem() override;
    void update(World& world, float dt) override;

    // C#: Audio.PlayOneShot / Audio.Start. attachTo: an entity to follow (kInvalidEntity = stay at `position`).
    InstanceId play(AssetId event, const PlayParams& params, EntityId attachTo = kInvalidEntity);
    Owner owner() const { return &world_; }
    const Listener& listener() const { return listener_; }

    // The music player (C#: Audio.Music): one piece per channel. Starting another crossfades over `crossfade`
    // seconds, at once or on the playing piece's next beat / bar (quantize >= 0, a Quantize).
    InstanceId playMusic(const std::string& channel, AssetId event, float crossfade, int quantize);
    void stopMusic(const std::string& channel, float fade);
    InstanceId music(const std::string& channel) const;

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
    float eventLength(AssetId event);

    WorldHost& client_;
    World& world_;
    Listener listener_;
    std::unordered_map<EntityId, EmitterState> emitters_;
    std::unordered_map<InstanceId, EntityId> attached_;  // sounds following an entity (Audio.Start)
    uint64_t frame_ = 0;
    std::vector<AcousticBox> boxes_;
    // triangle geometry: what each entity gave last time (rebuilt only when its asset or Transform changed)
    struct MeshSource {
        uint64_t revision = 0;
        AcousticMesh mesh;
        uint64_t seen = 0;
    };
    std::unordered_map<EntityId, MeshSource> meshSources_;
    std::vector<AcousticMesh> meshes_;
    uint64_t geometryPass_ = 0;
    bool meshesChanged_ = false;
    ComponentId modelId_ = kInvalidComponent, terrainId_ = kInvalidComponent;
    const FieldDesc* modelMesh_ = nullptr;
    const FieldDesc* terrainData_ = nullptr;
    std::unordered_map<AssetId, float> eventLengths_;  // seconds of an event's timeline (one-shots)
    bool paused_ = false;
    std::unordered_map<std::string, InstanceId> music_;  // the music player's channels
    int32_t musicTypes_[4] = {-1, -1, -1, -1};           // EventBus types: beat, bar, marker, section
    void emitMusicEvents(World& world);
    // component ids and fields of this world's registry, looked up once
    ComponentId listenerId_ = kInvalidComponent, cameraId_ = kInvalidComponent, emitterId_ = kInvalidComponent;
    ComponentId paramsId_ = kInvalidComponent, geometryId_ = kInvalidComponent, transformId_ = kInvalidComponent;
    const FieldDesc* listenerPriority_ = nullptr;
    const FieldDesc* cameraPriority_ = nullptr;
    const FieldDesc* cameraTexture_ = nullptr;  // Camera.targetTexture: such cameras draw into a texture, nobody hears from them
};

// Server: stamps AudioEmitter::playedAt (see AudioComponents.h).
class AudioEmitterClock final : public HostSystem {
public:
    explicit AudioEmitterClock(WorldHost& instance) : instance_(instance) {}
    SystemPhase phase() const override { return SystemPhase::Audio; }
    void update(World& world, float dt) override;

private:
    WorldHost& instance_;
    std::unordered_map<EntityId, uint32_t> sequences_;
    uint64_t pass_ = 0;
    std::unordered_map<EntityId, uint64_t> seen_;
};

}  // namespace me::audio

#pragma once
// Plays the audio of a client world (one system per client WorldHost, added by the package). Every frame:
//   - the listener: the AudioListener entity with the highest priority, else the camera that draws;
//   - AudioEmitter components: plays their event whenever Audio.Play bumps `sequence`, and when a client
//     first has the entity (PlayOnStart) what is still to be heard of it: a loop, or the rest of a one-shot
//     that started less than its length ago (AudioEmitter::playedAt); stops on Audio.Stop, follows the
//     entity, fades its sounds out when the entity goes away;
//   - sounds C# started on an entity (Audio.Start(event, entity)) follow it too;
//   - AcousticGeometry (boxes, the triangles of models and terrain) goes to the engine (and its spatializer:
//     occlusion, reverb), and so do the baked files of AcousticProbes (baked reverb, pathing);
//   - the sound bank of the map the client is in (a game build's Audio/Banks.json) is loaded, the last one let go of.
// Sounds of the world stop when the client goes away (end of play mode, disconnect) and stand still while
// the server is paused.
//
// On the server (one AudioEmitterClock per map instance) nothing plays: it stamps emitters with the time
// they were played at, so clients that come later know how old a sound is.
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/audio/AudioComponents.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AcousticTiles.h"
#include "me/core/JobSystem.h"
#include "me/runtime/WorldHost.h"
#include "me/world/Builtins.h"

namespace me::audio {

// The world-space box of an AcousticGeometry on an entity with this Transform (center moved by the
// component's `center`, axes turned and scaled like the entity).
AcousticBox acousticBoxOf(const AcousticGeometry& g, const Transform& t);

// Where the triangles of an acoustic mesh come from (AcousticShape::Mesh): the model's collision mesh
// (Library/Imported/<id>.col, static models), else its render mesh (<id>.mesh: skinned models, models not imported
// again since collision meshes came, built-in shapes such as the cube of Entity > 3D Object). False when the model
// has neither. `from` says which ("collision mesh", "model mesh", "built-in mesh"). Any thread.
bool readAcousticTriangles(const AssetDatabase& assets, AssetId model, std::vector<Vec3>& vertices, std::vector<uint32_t>& indices,
                           const char** from = nullptr);
// The same moved to world space by a Transform, with the id, revision and material of the result left as they are.
bool acousticMeshOf(const AssetDatabase& assets, AssetId model, const Transform& t, AcousticMesh& out, const char** from = nullptr);

// The world-space probe volume of an AcousticProbes on an entity with this Transform (like acousticBoxOf).
AcousticProbeVolume acousticProbeVolumeOf(const AcousticProbes& p, const Transform& t);

// Every AcousticGeometry of a world as the spatializer gets it (boxes, and triangles read now: the editor's Bake of
// AcousticProbes). `worldTransform` gives an entity's Transform in world space (false: leave the entity out).
// Returns how many entities had triangles that could not be read.
int collectAcousticGeometry(const World& world, const AssetDatabase& assets, const std::function<bool(EntityId, Transform&)>& worldTransform,
                            std::vector<AcousticBox>& boxes, std::vector<AcousticMesh>& meshes);

// The probes placed by hand (AcousticProbe) and the places of the emitters whose reflections are to be baked
// (kAudioEmitterBakeReflections; several at one place are one), added to a bake's input. A sound's radius is how far its
// event is heard and what the probes there reach: call it when `input` has all its probes, for every world of the bake.
void collectAcousticProbePoints(const World& world, const std::function<bool(EntityId, Transform&)>& worldTransform, std::vector<AcousticProbePoint>& probes);
void collectBakedSounds(const World& world, const std::function<bool(EntityId, Transform&)>& worldTransform,
                        const std::function<std::shared_ptr<const AudioEventDesc>(AssetId)>& eventOf, AcousticBakeInput& input);

// The tiles of baked probe files (AcousticProbes::data) are read once and kept while the listener is near: after baking one again, the editor calls this
// so that every world reads them again.
void acousticProbesChanged();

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
    bool worldPose(World& world, EntityId e, WorldPosition& position, Vec3& forward, Vec3* up = nullptr) const;
    void updateListener(World& world);
    void updateEmitters(World& world);
    void updateGeometry(World& world);
    void updateProbes(World& world);
    float eventLength(AssetId event, int depth = 0);

    WorldHost& client_;
    World& world_;
    Listener listener_;
    std::unordered_map<EntityId, EmitterState> emitters_;
    std::unordered_map<InstanceId, EntityId> attached_;  // sounds following an entity (Audio.Start)
    uint64_t frame_ = 0;
    std::vector<AcousticBox> boxes_;
    // triangle geometry: what each entity gave last time (rebuilt only when its asset, Transform or material
    // changed). Files are read on a background job; until it is done the entity keeps what it had.
    struct MeshSource {
        uint64_t revision = 0;
        AcousticMesh mesh;
        uint64_t seen = 0;
        uint64_t loadingRevision = 0;
        JobSystem::Handle job;
        std::shared_ptr<AcousticMesh> loading;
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
    // baked probes: the files of the world's AcousticProbes, their tiles around the listener (read on background jobs;
    // acousticProbesChanged() reads them again)
    ComponentId probesId_ = kInvalidComponent;
    struct ProbeFile;
    std::unordered_map<AssetId, std::unique_ptr<ProbeFile>> probeFiles_;
    uint64_t probeGeneration_ = 0;
    uint64_t probePass_ = 0;
    // the sound bank of the map the client is in (SoundBanks.h): loaded when it gets there, let go of when it leaves
    std::string bankMap_;
    bool bankLoaded_ = false;
    void updateBank();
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

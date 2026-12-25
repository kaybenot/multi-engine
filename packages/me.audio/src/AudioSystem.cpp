#include "me/audio/AudioSystem.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "me/assets/AssetAliases.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/GeneratedAssets.h"
#include "me/assets/Mesh.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/audio/AcousticTiles.h"
#include "me/audio/AudioComponents.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/core/VirtualFiles.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/HeightFieldCollision.h"

namespace me::audio {

namespace fs = std::filesystem;

namespace {

// Rotation axes of an entity (R = Ry(yaw) * Rx(pitch) * Rz(roll)): forward = -Z, up = +Y.
void axesOf(const Transform& t, Vec3& forward, Vec3& up) {
    float r[3][3];
    rotationMatrix(t.rotation, r);
    forward = {-r[0][2], -r[1][2], -r[2][2]};
    up = {r[0][1], r[1][1], r[2][1]};
}

// An int32 field of a component known by name only (Camera.priority of package me.rendering).
bool readIntField(const World& world, ComponentId id, EntityId e, const FieldDesc* field, int32_t& out) {
    const auto* data = static_cast<const uint8_t*>(world.get(id, e));
    if (!data || !field || field->size != 4) return false;
    std::memcpy(&out, data + field->offset, 4);
    return true;
}

// A uint64 field (an asset id) of a component known by name only (Model.mesh, Terrain.data).
uint64_t readAssetField(const World& world, ComponentId id, EntityId e, const FieldDesc* field) {
    const auto* data = id != kInvalidComponent ? static_cast<const uint8_t*>(world.get(id, e)) : nullptr;
    if (!data || !field || field->size != 8) return 0;
    uint64_t value = 0;
    std::memcpy(&value, data + field->offset, 8);
    return value;
}

uint64_t hashBytes(const void* data, size_t size, uint64_t h) {
    for (size_t i = 0; i < size; ++i) h = (h ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ull;
    return h;
}

Vec3 transformPoint(const Transform& t, const float r[3][3], Vec3 p) {
    const Vec3 s{p.x * t.scale.x, p.y * t.scale.y, p.z * t.scale.z};
    return {t.position.x + r[0][0] * s.x + r[0][1] * s.y + r[0][2] * s.z, t.position.y + r[1][0] * s.x + r[1][1] * s.y + r[1][2] * s.z,
            t.position.z + r[2][0] * s.x + r[2][1] * s.y + r[2][2] * s.z};
}

// The triangles of a height field for sound: every `step`-th sample (holes leave their cells out).
void heightFieldTriangles(const HeightFieldCollision& hf, const Transform& t, AcousticMesh& out) {
    constexpr uint32_t kSide = 96;  // samples per side sound gets at most
    const uint32_t step = std::max<uint32_t>(1, (hf.samples + kSide - 2) / (kSide - 1));
    const uint32_t n = (hf.samples - 1) / step + 1;
    float r[3][3];
    rotationMatrix(t.rotation, r);
    std::vector<uint8_t> hole(static_cast<size_t>(n) * n, 0);
    out.vertices.reserve(static_cast<size_t>(n) * n);
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t x = 0; x < n; ++x) {
            const uint32_t sx = std::min(x * step, hf.samples - 1), sz = std::min(z * step, hf.samples - 1);
            float h = hf.heights[static_cast<size_t>(sz) * hf.samples + sx];
            if (h == kHeightFieldHole) {
                hole[static_cast<size_t>(z) * n + x] = 1;
                h = 0.0f;
            }
            out.vertices.push_back(transformPoint(t, r, {static_cast<float>(sx) * hf.cellSize, h, static_cast<float>(sz) * hf.cellSize}));
        }
    for (uint32_t z = 0; z + 1 < n; ++z)
        for (uint32_t x = 0; x + 1 < n; ++x) {
            const uint32_t a = z * n + x, b = a + 1, c = a + n, d = c + 1;
            if (hole[a] || hole[b] || hole[c] || hole[d]) continue;
            out.indices.insert(out.indices.end(), {a, c, b, b, c, d});
        }
}

const FieldDesc* fieldOf(const ComponentRegistry& registry, ComponentId id, const char* name) {
    if (id == kInvalidComponent) return nullptr;
    for (const FieldDesc& f : registry.get(id).fields)
        if (f.name == name) return &f;
    return nullptr;
}

}  // namespace

AcousticBox acousticBoxOf(const AcousticGeometry& g, const Transform& t) {
    float r[3][3];
    rotationMatrix(t.rotation, r);
    const float half[3] = {0.5f * g.size.x * t.scale.x, 0.5f * g.size.y * t.scale.y, 0.5f * g.size.z * t.scale.z};
    const float offset[3] = {g.center.x * t.scale.x, g.center.y * t.scale.y, g.center.z * t.scale.z};
    AcousticBox box;
    box.center = t.position;
    for (int i = 0; i < 3; ++i) {
        const Vec3 axis{r[0][i], r[1][i], r[2][i]};
        box.center = box.center + axis * offset[i];
        box.axes[i] = axis * std::fabs(half[i]);
    }
    box.material = g.material;
    return box;
}

namespace {

// readAcousticTriangles() by the files (a background job: no asset database there).
bool readTriangles(AssetId model, const fs::path& colFile, const fs::path& meshFile, std::vector<Vec3>& vertices, std::vector<uint32_t>& indices,
                   const char** from) {
    vertices.clear();
    indices.clear();
    if (!model) return false;
    if (CollisionMesh col; !isBuiltinAsset(model) && readCollisionMesh(colFile, col) && !col.indices.empty()) {
        vertices = std::move(col.vertices);
        indices = std::move(col.indices);
        if (from) *from = "collision mesh";
        return true;
    }
    MeshData mesh;
    const bool builtin = builtinMesh(model, mesh);
    if (!builtin && !readMesh(meshFile, mesh)) return false;
    if (mesh.indices.empty()) return false;
    // a skinned mesh in its bind pose: what sound meets of a character or a moving part is rarely more than that
    vertices.reserve(mesh.vertices.size());
    for (const MeshVertex& v : mesh.vertices) vertices.push_back({v.position[0], v.position[1], v.position[2]});
    indices = std::move(mesh.indices);
    if (from) *from = builtin ? "built-in mesh" : "model mesh";
    return true;
}

bool meshOf(AssetId model, const fs::path& colFile, const fs::path& meshFile, const Transform& t, AcousticMesh& out, const char** from) {
    std::vector<Vec3> local;
    if (!readTriangles(model, colFile, meshFile, local, out.indices, from)) {
        out.vertices.clear();
        return false;
    }
    float r[3][3];
    rotationMatrix(t.rotation, r);
    out.vertices.clear();
    out.vertices.reserve(local.size());
    for (const Vec3& v : local) out.vertices.push_back(transformPoint(t, r, v));
    return true;
}

}  // namespace

bool readAcousticTriangles(const AssetDatabase& assets, AssetId model, std::vector<Vec3>& vertices, std::vector<uint32_t>& indices, const char** from) {
    return readTriangles(model, assets.importedPath(model, ".col"), assets.importedPath(model, ".mesh"), vertices, indices, from);
}

bool acousticMeshOf(const AssetDatabase& assets, AssetId model, const Transform& t, AcousticMesh& out, const char** from) {
    return meshOf(model, assets.importedPath(model, ".col"), assets.importedPath(model, ".mesh"), t, out, from);
}

AcousticProbeVolume acousticProbeVolumeOf(const AcousticProbes& p, const Transform& t) {
    AcousticGeometry box;
    box.size = p.size;
    box.center = p.center;
    const AcousticBox b = acousticBoxOf(box, t);
    AcousticProbeVolume v;
    v.center = b.center;
    for (int i = 0; i < 3; ++i) v.axes[i] = b.axes[i];
    v.spacing = p.spacing;
    v.height = p.height;
    return v;
}

int collectAcousticGeometry(const World& world, const AssetDatabase& assets, const std::function<bool(EntityId, Transform&)>& worldTransform,
                            std::vector<AcousticBox>& boxes, std::vector<AcousticMesh>& meshes) {
    const ComponentRegistry& registry = world.registry();
    const ComponentId geometryId = registry.idOf(kAcousticGeometryName);
    if (geometryId == kInvalidComponent) return 0;
    const ComponentId modelId = registry.idOf("MultiEngine.Model"), terrainId = registry.idOf("MultiEngine.Terrain");
    const FieldDesc* modelMesh = fieldOf(registry, modelId, "mesh");
    const FieldDesc* terrainData = fieldOf(registry, terrainId, "data");
    int missing = 0;
    for (EntityId e : world.entitiesWith(geometryId)) {
        const auto* g = static_cast<const AcousticGeometry*>(world.get(geometryId, e));
        Transform t;
        if (!g || !worldTransform(e, t)) continue;
        const auto shape = static_cast<AcousticShape>(g->shape);
        if (shape == AcousticShape::Box) {
            boxes.push_back(acousticBoxOf(*g, t));
            continue;
        }
        AcousticMesh mesh;
        mesh.id = e;
        mesh.revision = 1;
        mesh.material = g->material;
        if (shape == AcousticShape::Terrain) {
            const uint64_t asset = readAssetField(world, terrainId, e, terrainData);
            HeightFieldCollision hf;
            const fs::path hcol = asset ? assets.importedPath(originalAsset(asset), ".hcol") : fs::path();
            if (asset && GeneratedAssets::instance().prepare(hcol) && readHeightFieldCollision(hcol, hf) && hf.samples >= 2) heightFieldTriangles(hf, t, mesh);
        } else {
            const uint64_t asset = g->mesh ? g->mesh : readAssetField(world, modelId, e, modelMesh);
            acousticMeshOf(assets, asset, t, mesh);
        }
        if (mesh.indices.empty()) ++missing;
        else meshes.push_back(std::move(mesh));
    }
    return missing;
}

void collectAcousticProbePoints(const World& world, const std::function<bool(EntityId, Transform&)>& worldTransform, std::vector<AcousticProbePoint>& probes) {
    const ComponentId id = world.registry().idOf(kAcousticProbeName);
    if (id == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(id)) {
        const auto* p = static_cast<const AcousticProbe*>(world.get(id, e));
        Transform t;
        if (p && p->radius > 0.0f && worldTransform(e, t)) probes.push_back({t.position, p->radius});
    }
}

void collectBakedSounds(const World& world, const std::function<bool(EntityId, Transform&)>& worldTransform,
                        const std::function<std::shared_ptr<const AudioEventDesc>(AssetId)>& eventOf, AcousticBakeInput& input) {
    const ComponentId id = world.registry().idOf(kAudioEmitterName);
    if (id == kInvalidComponent) return;
    // the listener uses probes this far from it: those just beyond the sound's reach count as well
    float reach = input.floorProbes ? input.volume.spacing : 0.0f;
    for (const AcousticProbePoint& p : input.probes) reach = std::max(reach, p.radius);
    for (EntityId e : world.entitiesWith(id)) {
        const auto* em = static_cast<const AudioEmitter*>(world.get(id, e));
        Transform t;
        if (!em || !(em->flags & kAudioEmitterBakeReflections) || !worldTransform(e, t)) continue;
        // (an emitter without an event gets one in game code: heard as far as an event by default)
        std::shared_ptr<const AudioEventDesc> event = em->event ? eventOf(em->event) : nullptr;
        const AudioEventDesc byDefault;
        const float heard = (event ? *event : byDefault).effectiveCullDistance();
        const float radius = heard > 0.0f ? heard + reach : 1e6f;  // (no rolloff: heard everywhere)
        const auto same = std::find_if(input.sounds.begin(), input.sounds.end(), [&](const AcousticSoundPoint& s) { return lengthSq(s.position - t.position) < 1e-4f; });
        if (same == input.sounds.end()) input.sounds.push_back({t.position, radius});
        else same->radius = std::max(same->radius, radius);
    }
}

namespace {
std::atomic<uint64_t> g_probeGeneration{1};
}

void acousticProbesChanged() { ++g_probeGeneration; }

AudioSystem::AudioSystem(WorldHost& client) : client_(client), world_(client.hostWorld()) {
    AudioEngine::instance().addWorld(owner());
    const ComponentRegistry& registry = world_.registry();
    listenerId_ = registry.idOf(kAudioListenerName);
    cameraId_ = registry.idOf("MultiEngine.Camera");  // package me.rendering, when it is there
    emitterId_ = registry.idOf(kAudioEmitterName);
    paramsId_ = registry.idOf(kAudioParametersName);
    geometryId_ = registry.idOf(kAcousticGeometryName);
    probesId_ = registry.idOf(kAcousticProbesName);
    transformId_ = registry.idOf(kTransformName);
    modelId_ = registry.idOf("MultiEngine.Model");      // package me.rendering
    terrainId_ = registry.idOf("MultiEngine.Terrain");  // package me.terrain
    modelMesh_ = fieldOf(registry, modelId_, "mesh");
    terrainData_ = fieldOf(registry, terrainId_, "data");
    listenerPriority_ = fieldOf(registry, listenerId_, "priority");
    cameraPriority_ = fieldOf(registry, cameraId_, "priority");
    cameraTexture_ = fieldOf(registry, cameraId_, "targetTexture");
    // the music clock's events on the world's EventBus
    const char* names[4] = {kAudioBeatName, kAudioBarName, kAudioMarkerName, kAudioSectionChangedName};
    for (int k = 0; k < 4; ++k)
        musicTypes_[k] = world_.events().registerType<AudioMusicEvent>(names[k], {
                                                                                     ME_FIELD(AudioMusicEvent, instance, UInt, None),
                                                                                     ME_FIELD(AudioMusicEvent, bar, Int, None),
                                                                                     ME_FIELD(AudioMusicEvent, beat, Int, None),
                                                                                     ME_FIELD(AudioMusicEvent, audioTime, Float, None),
                                                                                     ME_FIELD(AudioMusicEvent, latency, Float, None),
                                                                                     ME_FIELD(AudioMusicEvent, name, String, None),
                                                                                 });
}

void AudioSystem::emitMusicEvents(World& world) {
    AudioEngine& engine = AudioEngine::instance();
    const std::vector<MusicEvent> events = engine.takeMusicEvents(owner());
    if (events.empty()) return;
    const float latency = static_cast<float>(engine.outputLatency());
    for (const MusicEvent& e : events) {
        const int32_t type = musicTypes_[static_cast<int>(e.kind)];
        if (type < 0 || world.events().type(static_cast<uint32_t>(type)).layout.size != sizeof(AudioMusicEvent)) continue;
        AudioMusicEvent ev;
        ev.instance = e.instance;
        ev.bar = e.bar;
        ev.beat = e.beat;
        ev.audioTime = e.audioTime;
        ev.latency = latency;
        std::snprintf(ev.name, sizeof(ev.name), "%s", e.name.c_str());
        world.events().emit(static_cast<uint32_t>(type), &ev, "Audio");
    }
}

InstanceId AudioSystem::playMusic(const std::string& channel, AssetId event, float crossfade, int quantize) {
    AudioEngine& engine = AudioEngine::instance();
    InstanceId& current = music_[channel];
    if (current && !engine.playing(current)) current = 0;
    PlayParams p;
    p.owner = owner();
    p.fadeIn = std::max(0.0f, crossfade);
    if (current && quantize >= 0) p.atFrame = engine.quantizedFrame(current, static_cast<Quantize>(std::clamp(quantize, 0, 4)));
    const InstanceId next = event ? engine.play(event, p) : 0;
    if (current) engine.stopAt(current, std::max(0.01f, crossfade), p.atFrame);
    current = next;
    return next;
}

void AudioSystem::stopMusic(const std::string& channel, float fade) {
    auto it = music_.find(channel);
    if (it == music_.end()) return;
    if (it->second) AudioEngine::instance().stopAt(it->second, std::max(0.0f, fade));
    music_.erase(it);
}

InstanceId AudioSystem::music(const std::string& channel) const {
    auto it = music_.find(channel);
    return it != music_.end() && AudioEngine::instance().playing(it->second) ? it->second : 0;
}

void AudioSystem::updateBank() {
    const std::string_view map = client_.hostMap();
    if (map == bankMap_) return;
    AudioEngine& engine = AudioEngine::instance();
    if (bankLoaded_) engine.unloadBank(bankMap_);
    bankMap_ = std::string(map);
    bankLoaded_ = !bankMap_.empty() && engine.loadBank(bankMap_);
}

AudioSystem::~AudioSystem() {
    if (bankLoaded_) AudioEngine::instance().unloadBank(bankMap_);
    AudioEngine::instance().removeWorld(owner());  // its sounds stop, and everything the engine kept for it goes
}

bool AudioSystem::worldPose(World& /*world*/, EntityId e, WorldPosition& position, Vec3& forward, Vec3* up) const {
    Transform t;
    if (!client_.hostTransform(e, t)) return false;  // where it is shown (interpolated), else its component
    Vec3 u;
    axesOf(t, forward, u);
    position = t.position;
    if (up) *up = u;
    return true;
}

InstanceId AudioSystem::play(AssetId event, const PlayParams& params, EntityId attachTo) {
    PlayParams p = params;
    p.owner = owner();
    if (attachTo != kInvalidEntity) {
        if (!world_.alive(attachTo)) return 0;
        p.positioned = worldPose(world_, attachTo, p.position, p.forward) || p.positioned;
    }
    const InstanceId id = AudioEngine::instance().play(event, p);
    if (id && attachTo != kInvalidEntity) attached_[id] = attachTo;
    return id;
}

void AudioSystem::updateListener(World& world) {
    EntityId best = kInvalidEntity;
    int32_t bestPriority = 0;
    auto consider = [&](ComponentId id, const FieldDesc* priorityField, const FieldDesc* textureField) {
        if (id == kInvalidComponent) return;
        for (EntityId e : world.entitiesWith(id)) {
            if (textureField && readAssetField(world, id, e, textureField) != 0) continue;  // a camera that draws into a render texture
            int32_t priority = 0;
            readIntField(world, id, e, priorityField, priority);
            if (best == kInvalidEntity || priority > bestPriority || (priority == bestPriority && e < best)) {
                best = e;
                bestPriority = priority;
            }
        }
    };
    consider(listenerId_, listenerPriority_, nullptr);
    if (best == kInvalidEntity) consider(cameraId_, cameraPriority_, cameraTexture_);  // no AudioListener: hear from the camera that draws
    Listener l;
    if (best != kInvalidEntity) worldPose(world, best, l.position, l.forward, &l.up);
    listener_ = l;
    AudioEngine::instance().setListener(owner(), listener_);
}

void AudioSystem::updateEmitters(World& world) {
    AudioEngine& engine = AudioEngine::instance();
    const ComponentId emitterId = emitterId_;
    const ComponentId paramsId = paramsId_;
    // the event's local parameters found in the entity's AudioParameters
    auto forEachParameter = [&](EntityId e, AssetId event, auto&& fn) {
        const auto* params = paramsId != kInvalidComponent ? static_cast<const AudioParameters*>(world.get(paramsId, e)) : nullptr;
        if (!params) return;
        const auto desc = engine.event(event);
        if (!desc) return;
        for (const AudioParameterDesc& pd : desc->parameters)
            if (const int slot = params->find(parameterHash(pd.name)); slot >= 0) fn(pd.name, params->values()[slot]);
    };
    if (emitterId != kInvalidComponent) {
        for (EntityId e : world.entitiesWith(emitterId)) {
            const auto* em = static_cast<const AudioEmitter*>(world.get(emitterId, e));
            if (!em) continue;
            EmitterState& s = emitters_[e];
            s.seen = frame_;
            s.flags = em->flags;
            std::erase_if(s.instances, [&](InstanceId id) { return !engine.playing(id); });
            const bool stopped = (em->flags & kAudioEmitterStopped) != 0;
            WorldPosition position;
            Vec3 forward{0, 0, -1};
            const bool posed = worldPose(world, e, position, forward);
            auto start = [&](float from) {
                if (!em->event) return;
                const auto desc = engine.event(em->event);
                if (desc && desc->loops()) {  // a looping event restarts; one-shots may overlap
                    for (InstanceId id : s.instances) engine.stop(id);
                    s.instances.clear();
                }
                PlayParams p;
                p.owner = owner();
                p.positioned = posed;
                p.position = position;
                p.forward = forward;
                p.volume = em->volume;
                p.pitch = em->pitch;
                p.startTime = from;
                forEachParameter(e, em->event, [&](const std::string& name, float value) { p.parameters.emplace_back(name, value); });
                if (InstanceId id = engine.play(em->event, p)) s.instances.push_back(id);
            };
            if (!s.started) {
                s.started = true;
                s.sequence = em->sequence;
                s.event = em->event;
                if ((em->flags & kAudioEmitterPlayOnStart) && !stopped && em->event) {
                    // how old the sound is for this client (0: just played, or a local entity)
                    const float age = em->playedAt > 0.0f ? static_cast<float>(std::max(0.0, client_.hostTime() - static_cast<double>(em->playedAt))) : 0.0f;
                    const auto desc = engine.event(em->event);
                    if (age < 0.25f || (desc && desc->loops())) start(0.0f);  // fresh, or a state that goes on: from its start
                    else if (age < eventLength(em->event)) start(age);  // a one-shot under way: what is left of it
                    // else: a one-shot that is over is not played again for those who come late
                }
            } else if (em->sequence != s.sequence || em->event != s.event) {
                const bool replay = em->sequence != s.sequence;
                s.sequence = em->sequence;
                if (em->event != s.event) {  // another event: what played stops
                    for (InstanceId id : s.instances) engine.stop(id);
                    s.instances.clear();
                    s.event = em->event;
                }
                if (!stopped && (replay || (em->flags & kAudioEmitterPlayOnStart))) start(0.0f);
            }
            if (stopped && !s.instances.empty()) {
                for (InstanceId id : s.instances) engine.stop(id);
                s.instances.clear();
            }
            for (InstanceId id : s.instances) {
                if (posed) engine.setPosition(id, position, forward);
                engine.setVolume(id, em->volume);
                engine.setPitch(id, em->pitch);
                forEachParameter(e, em->event, [&](const std::string& name, float value) { engine.setParameter(id, name, value); });
            }
        }
    }
    // entities that went away (or lost their emitter): fade out, or let their sounds finish
    for (auto it = emitters_.begin(); it != emitters_.end();) {
        if (it->second.seen == frame_) {
            ++it;
            continue;
        }
        const bool finish = (it->second.flags & kAudioEmitterFinishOnDestroy) != 0;
        for (InstanceId id : it->second.instances) {
            if (finish) engine.release(id);
            else engine.stop(id);
        }
        it = emitters_.erase(it);
    }
}

// Seconds of an event's timeline with its longest sound (remembered: the lengths come from the files).
float AudioSystem::eventLength(AssetId event, int depth) {
    if (const auto it = eventLengths_.find(event); it != eventLengths_.end()) return it->second;
    AudioEngine& engine = AudioEngine::instance();
    float length = 0.0f;
    eventLengths_[event] = 0.0f;  // (an event that nests itself)
    if (const auto desc = engine.event(event)) {
        float longest = 0.0f;
        for (AssetId sound : desc->allSounds()) longest = std::max(longest, engine.soundLength(sound));
        if (depth < 8)  // a nested event's clip without a length lasts as long as that event
            for (AssetId nested : desc->nestedEvents()) longest = std::max(longest, eventLength(nested, depth + 1));
        length = desc->timelineLength(longest) / std::max(0.05f, semitonesToPitch(desc->pitchSemitones));
    }
    eventLengths_[event] = length;
    return length;
}

// AcousticGeometry of the world: boxes, and the triangles of collision meshes and terrain (the engine passes
// them on only when they change; an entity's triangles are read and transformed again only when its asset or
// Transform changed).
void AudioSystem::updateGeometry(World& world) {
    const ComponentId geometryId = geometryId_;
    const ComponentId transformId = transformId_;
    boxes_.clear();
    ++geometryPass_;
    bool changed = meshesChanged_;
    meshesChanged_ = false;
    if (geometryId != kInvalidComponent && transformId != kInvalidComponent) {
        AssetDatabase* assets = activeAssets();
        for (EntityId e : world.entitiesWith(geometryId)) {
            const auto* g = static_cast<const AcousticGeometry*>(world.get(geometryId, e));
            Transform t;
            if (!client_.hostTransform(e, t)) continue;
            const auto shape = static_cast<AcousticShape>(g->shape);
            if (shape == AcousticShape::Box) {
                boxes_.push_back(acousticBoxOf(*g, t));
                continue;
            }
            // (a terrain that is dug up keeps the sound of the original)
            const uint64_t asset = shape == AcousticShape::Terrain ? originalAsset(readAssetField(world, terrainId_, e, terrainData_))
                                                                    : (g->mesh ? g->mesh : readAssetField(world, modelId_, e, modelMesh_));
            if (!asset || !assets) continue;
            uint64_t revision = hashBytes(&asset, sizeof(asset), 1469598103934665603ull);
            revision = hashBytes(&t, sizeof(Transform), revision);
            const uint64_t made = RuntimeMeshes::instance().revision(asset);  // (a mesh of game code: made, replaced or removed)
            revision = hashBytes(&made, sizeof(made), revision);
            revision = hashBytes(&g->shape, sizeof(g->shape), revision);
            revision = hashBytes(&g->material, sizeof(g->material), revision);
            MeshSource& source = meshSources_[e];
            source.seen = geometryPass_;
            // a new asset, Transform or material: its triangles are read (and moved) on a background job
            if (source.revision != revision && source.loadingRevision != revision) {
                auto result = std::make_shared<AcousticMesh>();
                result->id = e;
                result->revision = revision;
                result->material = g->material;
                source.loading = result;
                source.loadingRevision = revision;
                const bool terrain = shape == AcousticShape::Terrain;
                const fs::path hcol = terrain ? assets->importedPath(asset, ".hcol") : fs::path();
                const fs::path col = assets->importedPath(asset, ".col"), mesh = assets->importedPath(asset, ".mesh");
                source.job = JobSystem::instance().run(
                    [result, terrain, hcol, col, mesh, asset, t] {
                        if (terrain) {
                            HeightFieldCollision hf;
                            if (GeneratedAssets::instance().prepare(hcol) && readHeightFieldCollision(hcol, hf) && hf.samples >= 2) heightFieldTriangles(hf, t, *result);
                        } else {
                            meshOf(asset, col, mesh, t, *result, nullptr);
                        }
                    },
                    JobSystem::Priority::Background);
            }
            if (source.job.valid() && source.job.done()) {
                source.mesh = std::move(*source.loading);
                source.revision = source.loadingRevision;
                source.loading.reset();
                source.job = {};
                changed = true;
            }
        }
    }
    // (a job of an entity that went away finishes on its own: it holds what it writes)
    if (std::erase_if(meshSources_, [&](const auto& entry) { return entry.second.seen != geometryPass_; }) > 0) changed = true;
    if (changed) {
        meshes_.clear();
        for (const auto& [e, source] : meshSources_)
            if (!source.mesh.indices.empty()) meshes_.push_back(source.mesh);
        std::sort(meshes_.begin(), meshes_.end(), [](const AcousticMesh& x, const AcousticMesh& y) { return x.id < y.id; });
    }
    AudioEngine::instance().setGeometry(owner(), boxes_, meshes_);
}

// A baked file of an AcousticProbes: its table of tiles, and the tiles near the listener.
struct AudioSystem::ProbeFile {
    struct Table {
        AcousticProbeFile file;
        std::string error;
    };
    struct Tile {
        std::shared_ptr<const std::vector<uint8_t>> data;  // in memory: the engine has it
        std::shared_ptr<std::vector<uint8_t>> loading;     // what the job writes (empty when it failed)
        JobSystem::Handle job;
        bool broken = false;
    };
    fs::path path;
    float loadDistance = 0.0f;  // of the components that use it (0: everything)
    uint64_t seen = 0;
    std::shared_ptr<Table> table;
    JobSystem::Handle tableJob;
    std::vector<Tile> tiles;  // once the table is read
    bool broken = false;
};

// The baked acoustics around the listener to the engine: of each AcousticProbes' file, the tiles nearer than its load
// distance (a tile stays until the listener is a quarter farther away, so walking along a border loads nothing twice).
void AudioSystem::updateProbes(World& world) {
    constexpr float kKeep = 1.25f;
    const uint64_t generation = g_probeGeneration.load();
    bool changed = false;
    if (generation != probeGeneration_) {  // baked again
        changed = !probeFiles_.empty();
        probeFiles_.clear();  // (jobs still reading hold what they write)
        probeGeneration_ = generation;
    }
    ++probePass_;
    const AssetDatabase* assets = activeAssets();
    if (probesId_ != kInvalidComponent)
        for (EntityId e : world.entitiesWith(probesId_)) {
            const auto* p = static_cast<const AcousticProbes*>(world.get(probesId_, e));
            if (!p || !p->data) continue;
            auto& file = probeFiles_[p->data];
            if (!file) {
                file = std::make_unique<ProbeFile>();
                if (const AssetInfo* info = assets ? assets->find(p->data) : nullptr) {
                    file->path = info->path;
                    file->table = std::make_shared<ProbeFile::Table>();
                    file->tableJob = JobSystem::instance().run(
                        [table = file->table, path = file->path] {
                            const std::unique_ptr<vfs::File> f = vfs::open(path, &table->error);
                            if (f && !readAcousticProbeFile(*f, table->file) && table->error.empty()) table->error = "not a baked file of this version (bake it again)";
                        },
                        JobSystem::Priority::Background);
                } else {
                    file->broken = true;
                    logWarn("audio: the baked acoustics {} are not in the project", AssetDatabase::idToString(p->data));
                }
            }
            const float distance = std::max(0.0f, p->loadDistance);
            if (file->seen != probePass_) file->loadDistance = distance;
            else file->loadDistance = file->loadDistance == 0.0f || distance == 0.0f ? 0.0f : std::max(file->loadDistance, distance);
            file->seen = probePass_;
        }
    if (std::erase_if(probeFiles_, [&](const auto& entry) { return entry.second->seen != probePass_; }) > 0) changed = true;

    std::vector<std::pair<float, std::pair<ProbeFile*, size_t>>> wanted;  // tiles to read, by distance
    for (auto& [id, file] : probeFiles_) {
        if (file->broken || !file->table) continue;
        if (file->tiles.empty()) {
            if (!file->tableJob.done()) continue;
            if (!file->table->error.empty()) {
                logWarn("audio: the baked acoustics {} cannot be read: {}", AssetDatabase::idToString(id), file->table->error);
                file->broken = true;
                continue;
            }
            file->tiles.resize(file->table->file.tiles.size());
        }
        for (size_t i = 0; i < file->tiles.size(); ++i) {
            ProbeFile::Tile& tile = file->tiles[i];
            if (tile.broken) continue;
            const float distance = file->loadDistance > 0.0f ? distanceToVolume(file->table->file.tiles[i].volume, listener_.position) : 0.0f;
            const bool close = distance <= file->loadDistance * (tile.data || tile.loading ? kKeep : 1.0f);
            if (!close) {
                changed = changed || tile.data;
                tile = {};
            } else if (tile.loading && tile.job.done()) {
                if (tile.loading->empty()) {
                    logWarn("audio: a tile of the baked acoustics {} cannot be read", AssetDatabase::idToString(id));
                    tile.broken = true;
                } else {
                    tile.data = std::move(tile.loading);
                    changed = true;
                }
                tile.loading.reset();
                tile.job = {};
            } else if (!tile.data && !tile.loading) {
                wanted.push_back({distance, {file.get(), i}});
            }
        }
    }
    std::sort(wanted.begin(), wanted.end());
    for (const auto& [distance, which] : wanted) {
        ProbeFile::Tile& tile = which.first->tiles[which.second];
        const AcousticTile& at = which.first->table->file.tiles[which.second];
        tile.loading = std::make_shared<std::vector<uint8_t>>();
        tile.job = JobSystem::instance().run(
            [out = tile.loading, path = which.first->path, offset = at.offset, size = static_cast<size_t>(at.size)] {
                const std::unique_ptr<vfs::File> f = vfs::open(path);
                if (!f) return;
                out->resize(size);
                if (f->read(offset, out->data(), size) != size) out->clear();
            },
            JobSystem::Priority::Background);
    }
    if (!changed) return;
    std::vector<std::shared_ptr<const std::vector<uint8_t>>> data;
    for (const auto& [id, file] : probeFiles_)
        for (const ProbeFile::Tile& tile : file->tiles)
            if (tile.data) data.push_back(tile.data);
    AudioEngine::instance().setProbes(owner(), std::move(data));
}

void AudioSystem::update(World& world, float /*dt*/) {
    ME_PROFILE_SCOPE("Audio: update");
    ++frame_;
    AudioEngine& engine = AudioEngine::instance();
    if (frame_ % 15 == 0) {  // the profiler's Audio module and the performance statistics
        static const perf::MetricId instances = perf::metric("Audio: events playing", perf::Unit::Count, perf::Kind::Value, "Audio");
        static const perf::MetricId sounds = perf::metric("Audio: voices", perf::Unit::Count, perf::Kind::Value, "Audio");
        static const perf::MetricId virtualEvents = perf::metric("Audio: virtual events", perf::Unit::Count, perf::Kind::Value, "Audio");
        static const perf::MetricId voices3d = perf::metric("Audio: 3D voices", perf::Unit::Count, perf::Kind::Value, "Audio");
        static const perf::MetricId mixing = perf::metric("Audio: mixing a block", perf::Unit::Milliseconds, perf::Kind::Value, "Audio");
        static const perf::MetricId late = perf::metric("Audio: late blocks", perf::Unit::Count, perf::Kind::Value, "Audio");
        const AudioStats st = engine.stats();
        perf::set(mixing, st.mixPeakMs);
        perf::set(late, static_cast<float>(st.lateBlocks));
        perf::set(instances, st.instances);
        perf::set(sounds, st.voices);
        perf::set(virtualEvents, st.virtualInstances);
        perf::set(voices3d, st.voices3d);
    }
    // a paused server: the world stands still, and so do its sounds
    if (client_.hostPaused() != paused_) {
        paused_ = client_.hostPaused();
        engine.setOwnerPaused(owner(), paused_);
    }
    updateListener(world);
    updateEmitters(world);
    updateGeometry(world);
    updateProbes(world);
    updateBank();
    emitMusicEvents(world);
    for (auto it = attached_.begin(); it != attached_.end();) {
        WorldPosition position;
        Vec3 forward;
        if (!engine.playing(it->first)) {
            it = attached_.erase(it);
        } else if (!world.alive(it->second) || !worldPose(world, it->second, position, forward)) {
            engine.stop(it->first);
            it = attached_.erase(it);
        } else {
            engine.setPosition(it->first, position, forward);
            ++it;
        }
    }
    // once per frame of the process, after every world's system (the package's FrameHooks); without such a frame, here
    if (!engine.frameDriven()) engine.update();
}

void AudioEmitterClock::update(World& world, float /*dt*/) {
    struct Components {
        Components() = default;
        explicit Components(const ComponentRegistry& r) : emitter(r, kAudioEmitterName) {}
        ComponentHandle<AudioEmitter> emitter;
    };
    const ComponentId emitterId = resolvedComponents<Components>(world.registry()).emitter.id;  // once per registry, not every tick
    if (emitterId == kInvalidComponent) return;
    // never 0: that means "not stamped"
    const float t = std::max(1e-3f, static_cast<float>(instance_.hostTime()));
    ++pass_;
    world.forEachWith(emitterId, [&](EntityId e, void* data) {
        auto* em = static_cast<AudioEmitter*>(data);
        seen_[e] = pass_;
        const auto [it, added] = sequences_.try_emplace(e, em->sequence);
        if (added) {
            if (em->playedAt == 0.0f) em->playedAt = t;  // it appeared: played now (a loaded saved game keeps its stamp)
        } else if (it->second != em->sequence) {
            it->second = em->sequence;
            em->playedAt = t;  // Audio.Play
        }
    });
    if (sequences_.size() != world.entitiesWith(emitterId).size()) {  // some went away
        std::erase_if(sequences_, [&](const auto& entry) { return seen_[entry.first] != pass_; });
        std::erase_if(seen_, [&](const auto& entry) { return entry.second != pass_; });
    }
}

}  // namespace me::audio

#include "me/audio/AudioSystem.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/audio/AudioComponents.h"
#include "me/core/Math.h"
#include "me/replication/ClientHost.h"

namespace me::audio {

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

AudioSystem::AudioSystem(ClientHost& client) : client_(client), world_(client.world()) { AudioEngine::instance().addWorld(owner()); }

AudioSystem::~AudioSystem() {
    AudioEngine::instance().stopOwner(owner(), true);
    AudioEngine::instance().removeWorld(owner());
}

bool AudioSystem::worldPose(World& world, EntityId e, Vec3& position, Vec3& forward, Vec3* up) const {
    Transform t;
    if (!client_.sampleTransform(e, t)) {
        const ComponentId id = world.registry().idOf(kTransformName);
        const auto* stored = id != kInvalidComponent ? static_cast<const Transform*>(world.get(id, e)) : nullptr;
        if (!stored) return false;
        t = *stored;
    }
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
    const ComponentRegistry& registry = world.registry();
    EntityId best = kInvalidEntity;
    int32_t bestPriority = 0;
    auto consider = [&](ComponentId id, const FieldDesc* priorityField) {
        if (id == kInvalidComponent) return;
        for (EntityId e : world.entitiesWith(id)) {
            int32_t priority = 0;
            readIntField(world, id, e, priorityField, priority);
            if (best == kInvalidEntity || priority > bestPriority || (priority == bestPriority && e < best)) {
                best = e;
                bestPriority = priority;
            }
        }
    };
    const ComponentId listenerId = registry.idOf(kAudioListenerName);
    consider(listenerId, fieldOf(registry, listenerId, "priority"));
    if (best == kInvalidEntity) {  // no AudioListener: hear from the camera that draws
        const ComponentId cameraId = registry.idOf("MultiEngine.Camera");
        consider(cameraId, fieldOf(registry, cameraId, "priority"));
    }
    Listener l;
    if (best != kInvalidEntity) worldPose(world, best, l.position, l.forward, &l.up);
    listener_ = l;
    AudioEngine::instance().setListener(owner(), listener_);
}

void AudioSystem::updateEmitters(World& world) {
    AudioEngine& engine = AudioEngine::instance();
    const ComponentId emitterId = world.registry().idOf(kAudioEmitterName);
    const ComponentId paramsId = world.registry().idOf(kAudioParametersName);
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
            Vec3 position, forward{0, 0, -1};
            const bool posed = worldPose(world, e, position, forward);
            auto start = [&] {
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
                forEachParameter(e, em->event, [&](const std::string& name, float value) { p.parameters.emplace_back(name, value); });
                if (InstanceId id = engine.play(em->event, p)) s.instances.push_back(id);
            };
            if (!s.started) {
                s.started = true;
                s.sequence = em->sequence;
                s.event = em->event;
                if ((em->flags & kAudioEmitterPlayOnStart) && !stopped) start();
            } else if (em->sequence != s.sequence || em->event != s.event) {
                const bool replay = em->sequence != s.sequence;
                s.sequence = em->sequence;
                if (em->event != s.event) {  // another event: what played stops
                    for (InstanceId id : s.instances) engine.stop(id);
                    s.instances.clear();
                    s.event = em->event;
                }
                if (!stopped && (replay || (em->flags & kAudioEmitterPlayOnStart))) start();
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

// AcousticGeometry boxes, world space (the engine passes them on only when they change).
void AudioSystem::updateGeometry(World& world) {
    const ComponentId geometryId = world.registry().idOf(kAcousticGeometryName);
    const ComponentId transformId = world.registry().idOf(kTransformName);
    boxes_.clear();
    if (geometryId != kInvalidComponent && transformId != kInvalidComponent) {
        for (EntityId e : world.entitiesWith(geometryId)) {
            const auto* g = static_cast<const AcousticGeometry*>(world.get(geometryId, e));
            Transform t;
            if (!client_.sampleTransform(e, t)) {
                const auto* stored = static_cast<const Transform*>(world.get(transformId, e));
                if (!stored) continue;
                t = *stored;
            }
            boxes_.push_back(acousticBoxOf(*g, t));
        }
    }
    AudioEngine::instance().setGeometry(owner(), boxes_);
}

void AudioSystem::update(World& world, float /*dt*/) {
    ME_PROFILE_SCOPE("Audio: update");
    ++frame_;
    AudioEngine& engine = AudioEngine::instance();
    if (frame_ % 15 == 0) {  // the profiler's Audio module and the performance statistics
        static const perf::MetricId instances = perf::metric("Audio: events playing", perf::Unit::Count, perf::Kind::Value, "Audio");
        static const perf::MetricId sounds = perf::metric("Audio: sounds", perf::Unit::Count, perf::Kind::Value, "Audio");
        static const perf::MetricId voices3d = perf::metric("Audio: 3D voices", perf::Unit::Count, perf::Kind::Value, "Audio");
        const AudioStats st = engine.stats();
        perf::set(instances, st.instances);
        perf::set(sounds, st.sounds);
        perf::set(voices3d, st.voices3d);
    }
    updateListener(world);
    updateEmitters(world);
    updateGeometry(world);
    for (auto it = attached_.begin(); it != attached_.end();) {
        Vec3 position, forward;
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
    engine.update();
}

}  // namespace me::audio

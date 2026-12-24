// Package me.audio.steamaudio: Steam Audio (phonon) as the spatializer of package me.audio.
//
// One IPLContext and one HRTF for the process (created when the audio engine starts), and per 3D
// sound a voice with Steam Audio's effects, run on the audio thread in blocks of the engine's
// frameSize:
//
//   input (1-2 ch) -> direct effect (distance attenuation, air absorption, occlusion, transmission)
//                  -> binaural effect (HRTF, headphones)      -> stereo
//                     or panning effect (speakers, mono in)  -> stereo
//   input (mono)   -> path effect (baked paths around corners, binaural or panned) -> + stereo
//   input (mono)   -> the room's reverb, shared by every voice (below), or, for the few sounds that ask for it, a
//                     convolution with their own reflections (SoundReflections.h)
//
// The reverb is one reflection effect for all voices (the listener's room has one reverb): each voice adds
// its send, sample by sample, to a shared ring (SharedReverb), and the engine mixes the effect's output once
// per block through Spatializer::processReverb(). A voice costs its direct path only, however many play, and
// a sound's tail rings on after the sound (and its voice) are gone. The reverb is parametric (a decay per band:
// cheap, a room's character) or, with "reverbType": "convolution", the simulated impulse response itself in
// ambisonics (echoes, early reflections, the direction they come from), decoded for the listener's orientation
// (binaurally on headphones).
//
// The engine may ask for any number of frames, so a voice collects input until a whole block is
// there and plays its output one block later (frameSize samples of latency, ~11 ms at 512 / 48 kHz).
//
// Acoustics (Acoustics below): the acoustic geometry of the world heard becomes an IPLScene: one static mesh
// for all AcousticGeometry boxes and one per triangle mesh (models, terrain), each rebuilt only when it changed
// (Steam Audio's materials). Every 3D sound has an IPLSource; each frame the main thread sets their inputs, runs
// the direct simulation (occlusion: volumetric or raycast, transmission through the materials) and hands the
// results to the voices. A thread of its own runs, a few times a second, the reflection simulation of a source at
// the listener (the room's reverb) and the pathing of every sound. Structural changes (the scene, probes, adding /
// removing sources) need the simulator idle: they wait (try_lock, next frame) while that thread runs.
//
// Baked probes (setProbes(), files of AcousticProbes the editor baked with bake()): where the listener is near a probe of a
// volume baked with reverb, the reverb comes from its probes (no ray tracing, and no geometry needed); with
// pathing, every sound also reaches the listener along the shortest baked path (through a door, around a corner),
// spatialized from the direction the path arrives from. A sound with reflections of its own at a place they were baked
// for gets them from the probes around the listener instead of rays. Without geometry and probes there is neither occlusion nor
// reverb (open air).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>
#include <phonon.h>

#include "me/audio/AcousticTiles.h"
#include "me/audio/Plugin.h"
#include "me/audio/SpatialEffect.h"
#include "me/audio/Spatializer.h"
#include "SoundReflections.h"

#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/packages/Package.h"

namespace me {

namespace {

using namespace me::audio;
namespace fs = std::filesystem;

void IPLCALL phononLog(IPLLogLevel level, const char* message) {
    std::string text = message ? message : "";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    if (level == IPL_LOGLEVEL_ERROR) logError("steam audio: {}", text);
    else if (level == IPL_LOGLEVEL_WARNING) logWarn("steam audio: {}", text);
    else logDebug("steam audio: {}", text);
}

IPLVector3 ipl(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

IPLCoordinateSpace3 coordinates(Vec3 origin, Vec3 forward, Vec3 up) {
    const float len = std::sqrt(lengthSq(forward));
    const Vec3 ahead = len > 1e-6f ? forward * (1.0f / len) : Vec3{0, 0, -1};
    Vec3 right = cross(ahead, up);
    const float rl = std::sqrt(lengthSq(right));
    right = rl > 1e-6f ? right * (1.0f / rl) : Vec3{1, 0, 0};
    return {ipl(right), ipl(cross(right, ahead)), ipl(ahead), ipl(origin)};
}

// The convolution reverb's level against the parametric one (measured in SteamAudioProbeTests: the same rooms).
constexpr float kConvolutionLevel = 0.2f;

int ambisonicChannels(int order) { return (order + 1) * (order + 1); }

std::vector<IPLMaterial> materials() {
    std::vector<IPLMaterial> out;
    for (uint32_t i = 0; i < acousticMaterialCount(); ++i) {
        const AcousticMaterial& m = acousticMaterial(i);
        out.push_back({{m.absorption[0], m.absorption[1], m.absorption[2]}, m.scattering, {m.transmission[0], m.transmission[1], m.transmission[2]}});
    }
    return out;
}

// One static mesh of the 12 triangles of each box, wound outwards. Null when there are no boxes or it failed.
IPLStaticMesh boxesMesh(IPLScene scene, const std::vector<AcousticBox>& boxes) {
    if (boxes.empty()) return nullptr;
    const std::vector<IPLMaterial> mats = materials();
    std::vector<IPLVector3> vertices;
    std::vector<IPLTriangle> triangles;
    std::vector<IPLint32> materialIndices;
    static const int kFaces[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    for (const AcousticBox& b : boxes) {
        const IPLint32 base = static_cast<IPLint32>(vertices.size());
        for (int c = 0; c < 8; ++c) {
            const float sx = (c & 1) ? 1.0f : -1.0f, sy = (c & 2) ? 1.0f : -1.0f, sz = (c & 4) ? 1.0f : -1.0f;
            vertices.push_back(ipl(b.center + b.axes[0] * sx + b.axes[1] * sy + b.axes[2] * sz));
        }
        const IPLint32 material = static_cast<IPLint32>(b.material < acousticMaterialCount() ? b.material : 0);
        for (const auto& f : kFaces) {
            triangles.push_back({{base + f[0], base + f[1], base + f[2]}});
            triangles.push_back({{base + f[0], base + f[2], base + f[3]}});
            materialIndices.push_back(material);
            materialIndices.push_back(material);
        }
    }
    IPLStaticMeshSettings ms{};
    ms.numVertices = static_cast<IPLint32>(vertices.size());
    ms.numTriangles = static_cast<IPLint32>(triangles.size());
    ms.numMaterials = static_cast<IPLint32>(mats.size());
    ms.vertices = vertices.data();
    ms.triangles = triangles.data();
    ms.materialIndices = materialIndices.data();
    ms.materials = const_cast<IPLMaterial*>(mats.data());
    IPLStaticMesh mesh = nullptr;
    if (iplStaticMeshCreate(scene, &ms, &mesh) != IPL_STATUS_SUCCESS) return nullptr;
    return mesh;
}

// A static mesh of a triangle mesh (indices out of range are skipped). Null when it has no triangle.
IPLStaticMesh triangleMesh(IPLScene scene, const AcousticMesh& m, int* count = nullptr) {
    if (count) *count = 0;
    const size_t n = m.indices.size() / 3;
    if (n == 0 || m.vertices.empty()) return nullptr;
    const std::vector<IPLMaterial> mats = materials();
    std::vector<IPLVector3> vertices;
    vertices.reserve(m.vertices.size());
    for (const Vec3& v : m.vertices) vertices.push_back(ipl(v));
    std::vector<IPLTriangle> triangles;
    triangles.reserve(n);
    const auto limit = static_cast<uint32_t>(m.vertices.size());
    for (size_t i = 0; i < n; ++i) {
        const uint32_t i0 = m.indices[i * 3], i1 = m.indices[i * 3 + 1], i2 = m.indices[i * 3 + 2];
        if (i0 >= limit || i1 >= limit || i2 >= limit) continue;
        triangles.push_back({{static_cast<IPLint32>(i0), static_cast<IPLint32>(i1), static_cast<IPLint32>(i2)}});
    }
    if (triangles.empty()) return nullptr;
    std::vector<IPLint32> materialIndices(triangles.size(), static_cast<IPLint32>(m.material < acousticMaterialCount() ? m.material : 0));
    IPLStaticMeshSettings ms{};
    ms.numVertices = static_cast<IPLint32>(vertices.size());
    ms.numTriangles = static_cast<IPLint32>(triangles.size());
    ms.numMaterials = static_cast<IPLint32>(mats.size());
    ms.vertices = vertices.data();
    ms.triangles = triangles.data();
    ms.materialIndices = materialIndices.data();
    ms.materials = const_cast<IPLMaterial*>(mats.data());
    IPLStaticMesh mesh = nullptr;
    if (iplStaticMeshCreate(scene, &ms, &mesh) != IPL_STATUS_SUCCESS) return nullptr;
    if (count) *count = static_cast<int>(triangles.size());
    return mesh;
}

// ---- the probe file (.acoustics): me.audio's header (readAcousticProbeInfo), then a serialized probe batch
constexpr uint32_t kProbeFileVersion = 1;
constexpr size_t kProbeHeader = 4 + 4 * 4 + 14 * 4;

IPLBakedDataIdentifier reverbLayer() {
    IPLBakedDataIdentifier id{};
    id.type = IPL_BAKEDDATATYPE_REFLECTIONS;
    id.variation = IPL_BAKEDDATAVARIATION_REVERB;
    return id;
}
// The reflections of a sound at a fixed place (the same floats in the bake and in the game: layers are told apart by them)
IPLBakedDataIdentifier soundLayer(const AcousticSoundPoint& s) {
    IPLBakedDataIdentifier id{};
    id.type = IPL_BAKEDDATATYPE_REFLECTIONS;
    id.variation = IPL_BAKEDDATAVARIATION_STATICSOURCE;
    id.endpointInfluence = {ipl(s.position), s.radius};
    return id;
}
IPLBakedDataIdentifier pathingLayer() {
    IPLBakedDataIdentifier id{};
    id.type = IPL_BAKEDDATATYPE_PATHING;
    id.variation = IPL_BAKEDDATAVARIATION_DYNAMIC;
    return id;
}

// How far inside the volume `p` is from its nearest wall (meters, not counting floor and ceiling).
float depthInVolume(const AcousticProbeVolume& v, Vec3 p) {
    const Vec3 d = p - v.center;
    float depth = 1e30f;
    for (const int i : {0, 2}) {
        const float half = std::sqrt(lengthSq(v.axes[i]));
        depth = std::min(depth, half - std::fabs(dot(d, v.axes[i])) / std::max(half, 1e-4f));
    }
    return depth;
}

class SteamAudioVoice;

using ProbeData = std::shared_ptr<const std::vector<uint8_t>>;

// A loaded probe file (or a tile of one): its header and its batch (in the simulator while the world is heard).
struct ProbeSet {
    ProbeData data;
    AcousticProbeInfo info;
    AcousticProbeDetails details;  // (empty: baked before files had them)
    float largest = 0.0f;          // the radius of its largest probe
    IPLProbeBatch batch = nullptr;

    // A probe of it reaches the point.
    bool reaches(Vec3 p) const {
        return std::any_of(details.probes.begin(), details.probes.end(),
                           [&](const AcousticProbePoint& probe) { return lengthSq(p - probe.position) <= probe.radius * probe.radius; });
    }
    // It is the one for a listener there: inside the volume, near one of its probes (a few placed by hand leave gaps).
    bool covers(Vec3 p) const { return insideVolume(info.volume, p) && (details.probes.empty() || reaches(p)); }
    // It has the reflections of the sound for a listener there: a probe that reaches the listener is within the sound's radius.
    bool hears(const AcousticSoundPoint& sound, Vec3 p) const {
        return insideVolume(info.volume, p) && std::any_of(details.probes.begin(), details.probes.end(), [&](const AcousticProbePoint& probe) {
                   return lengthSq(p - probe.position) <= probe.radius * probe.radius && lengthSq(probe.position - sound.position) <= sound.radius * sound.radius;
               });
    }
};

// A batch being read on a background job (it keeps the context it is made in; what nobody takes is released).
struct LoadedProbes {
    LoadedProbes(IPLContext c, ProbeData d) : context(iplContextRetain(c)) { set.data = std::move(d); }
    ~LoadedProbes() {
        if (set.batch) iplProbeBatchRelease(&set.batch);
        iplContextRelease(&context);
    }
    LoadedProbes(const LoadedProbes&) = delete;
    LoadedProbes& operator=(const LoadedProbes&) = delete;
    void load();

    IPLContext context;
    ProbeSet set;
    const char* error = nullptr;
};
struct LoadingProbes {
    std::shared_ptr<LoadedProbes> result;
    JobSystem::Handle job;
};

void LoadedProbes::load() {
    const std::vector<uint8_t>* data = set.data.get();
    if (!data || !readAcousticProbeInfo(*data, set.info) || set.info.version > kProbeFileVersion || data->size() < kProbeHeader + 8) {
        error = "cannot be read";
        return;
    }
    uint64_t size = 0;
    std::memcpy(&size, data->data() + kProbeHeader, 8);
    if (size == 0 || size > data->size() - kProbeHeader - 8) {
        error = "is damaged";
        return;
    }
    IPLSerializedObjectSettings so{};
    so.data = const_cast<IPLbyte*>(reinterpret_cast<const IPLbyte*>(data->data() + kProbeHeader + 8));
    so.size = static_cast<IPLsize>(size);
    IPLSerializedObject object = nullptr;
    if (iplSerializedObjectCreate(context, &so, &object) != IPL_STATUS_SUCCESS || iplProbeBatchLoad(context, object, &set.batch) != IPL_STATUS_SUCCESS) {
        set.batch = nullptr;
        error = "cannot be loaded";
    } else {
        iplProbeBatchCommit(set.batch);
    }
    if (object) iplSerializedObjectRelease(&object);
    readAcousticProbeDetails(*data, set.details);
    for (const AcousticProbePoint& p : set.details.probes) set.largest = std::max(set.largest, p.radius);
}

// What the reflection thread needs of a voice: its source and where the sound is (set by the main thread).
struct VoiceSim {
    IPLSource source = nullptr;
    std::mutex mutex;
    Vec3 position, forward{0, 0, -1};
    std::atomic<bool> pathReady{false};  // its pathing outputs are for the batch in use
    IPLProbeBatch pathBatch = nullptr;   // the batch its paths are found in (under Acoustics::simulation)
};

// The simulation side, shared by the package and its voices (main thread unless noted).
struct Acoustics {
    // settings ("spatializer" of audio.project.json)
    bool enabled = true;
    bool volumetric = true;     // occlusion: volumetric (partly occluded sources) or raycast
    float occlusionRadius = 0.5f;
    bool reverb = true;
    bool convolution = false;   // "reverbType": "convolution" (an ambisonic impulse response) or "parametric"
    int order = 1;              // ambisonic order of the convolution reverb and the paths
    float reverbGain = 0.6f;
    int reverbRays = 4096;
    int reverbBounces = 16;
    float reverbDuration = 2.0f;
    float reverbInterval = 0.25f;  // seconds between reflection simulations
    bool pathing = true;        // baked paths of probes, where there are some
    float pathingGain = 1.0f;
    bool binauralReverb = true; // the convolution reverb decoded with the HRTF (else panned to the speakers)
    bool ownReflections = true; // sounds may have reflections of their own (SpatialParams::reflections)
    SoundReflectionSettings reflections;

    IPLContext context = nullptr;
    IPLAudioSettings audio{};
    IPLHRTF hrtf = nullptr;
    IPLSimulator simulator = nullptr;
    IPLScene scene = nullptr;
    IPLStaticMesh mesh = nullptr;  // the boxes
    struct BuiltMesh {
        uint64_t revision = 0;
        IPLStaticMesh mesh = nullptr;
        int triangles = 0;
    };
    std::unordered_map<uint64_t, BuiltMesh> meshes;  // AcousticMesh::id -> what is in the scene
    IPLSource listenerSource = nullptr;
    int boxes = 0;
    int triangles = 0;  // of the meshes
    std::atomic<bool> hasGeometry{false};

    // structural changes vs. the reflection thread
    std::mutex simulation;
    std::vector<SteamAudioVoice*> pendingAdd;
    std::vector<std::shared_ptr<VoiceSim>> pendingRemove;
    bool pendingGeometry = false;
    std::vector<AcousticBox> geometry;
    std::vector<AcousticMesh> geometryMeshes;
    // baked probes: the files (or tiles of them) wanted now, and those a background job is loading
    bool pendingProbes = false;
    std::vector<ProbeData> probeData;
    std::vector<LoadingProbes> loading;
    std::set<const void*> brokenProbes;  // could not be loaded: said once
    std::set<SteamAudioVoice*> voices;  // added to the simulator
    // guarded by `simulation`: what the reflection thread works with (only the main thread changes it, and reads it
    // without the lock)
    std::vector<std::shared_ptr<VoiceSim>> simVoices;
    std::vector<ProbeSet> probeSets;  // in the simulator

    // the reflection thread and its results (read by voices on the audio thread)
    std::thread thread;
    std::mutex wake;
    std::condition_variable cv;
    bool quit = false;
    bool soundWaits = false;      // guarded by wake: a sound got a reflection slot and has no response yet
    bool mainWaits = false;       // guarded by wake: the main thread has structural changes and found the simulation busy
    AcousticListener listener;    // guarded by wake

    // reflections per sound: made when the first sound asks for them (main thread, under `simulation`)
    std::unique_ptr<SoundReflections> sounds;
    std::atomic<SoundReflections*> soundsReady{nullptr};  // the same, for the audio thread
    bool soundsWanted = false, soundsFailed = false;      // main thread
    std::atomic<float> reverbTimes[3]{0.0f, 0.0f, 0.0f};
    std::atomic<bool> reverbValid{false};
    std::atomic<bool> bakedReverb{false};  // the reverb comes from probes now
    // the ambisonic order of the listener's response now: the project's, or lower where the probes were baked with less
    // (a response holds no more channels than its probes: reading more read past them)
    std::atomic<int> reverbOrder{1};
    std::atomic<bool> pathingActive{false};  // the listener is inside a volume baked with pathing
    std::atomic<int> probes{0};             // statistics: probes loaded

    // the listener for the audio thread (decoding the ambisonic reverb, the paths)
    std::mutex listenerAudio;
    IPLCoordinateSpace3 listenerSpace = coordinates({}, {0, 0, -1}, {0, 1, 0});

    // ---- the reverb every voice shares (audio thread only)
    // Voices add their sends to `send` at `cursor + i` while a block is mixed; the engine's call to
    // processReverb() takes what was written before `cursor`, runs the effect in blocks of the frame size and
    // moves the cursor on. A voice mixed after that call in the same block is heard one block later: nothing
    // for a reverb.
    struct SharedReverb {
        IPLReflectionEffect effect = nullptr;
        IPLAmbisonicsDecodeEffect decode = nullptr;  // convolution: the ambisonic output to stereo
        IPLint32 irSize = 0;
        std::vector<float> send;      // a ring of mono samples
        uint64_t cursor = 0;          // where this block's sends begin
        uint64_t taken = 0;           // sends before here went into the effect (a multiple of the block size)
        std::vector<float> in, out;   // one block, mono
        std::vector<float> ambi;      // convolution: one block of each ambisonic channel
        std::vector<float> stereo;    // one block of each of the 2 output channels
        std::vector<float> ready;     // the effect's output waiting to be mixed (a ring of stereo frames)
        size_t readyRead = 0, readyCount = 0;  // in frames
        uint64_t silentFrames = 0;    // since a send was last audible
        bool ringing = false;
    } shared;
    std::atomic<int> reverbVoices{0};  // statistics: voices that feed the shared reverb

    IPLCoordinateSpace3 audioListener() {
        std::lock_guard lock(listenerAudio);
        return listenerSpace;
    }
    // The probe set (with `reverb` or `pathing`) that covers the point, or null: the finest where several have it,
    // and of tiles that overlap the one the point is deepest in. Under `simulation`.
    const ProbeSet* probeSetAt(Vec3 p, bool wantPathing) const {
        const ProbeSet* best = nullptr;
        float bestDepth = 0.0f;
        for (const ProbeSet& set : probeSets) {
            if (!(wantPathing ? set.info.pathing : set.info.reverb) || !set.covers(p)) continue;
            const float depth = depthInVolume(set.info.volume, p);
            const float finer = best ? best->info.volume.spacing - set.info.volume.spacing : 1.0f;
            if (finer < -1e-3f || (finer <= 1e-3f && depth <= bestDepth)) continue;
            best = &set;
            bestDepth = depth;
        }
        return best;
    }
    // The ambisonic order every baked response around the point has (Steam Audio blends the probes of all of them).
    int bakedOrderAt(Vec3 p) const {
        int lowest = order;
        for (const ProbeSet& set : probeSets)
            if (set.info.reverb && (insideVolume(set.info.volume, p) || set.reaches(p))) lowest = std::min(lowest, set.info.order);
        return std::max(1, lowest);
    }
    // The baked reflections of a sound at `source` for a listener at `ear`. False: none were baked for that place, no probe
    // of theirs is near the listener, or they have a lower ambisonic order than the project plays (a response holds no more
    // channels than its probes): they are traced. Main thread, or under `simulation`.
    bool bakedSoundAt(Vec3 source, Vec3 ear, IPLBakedDataIdentifier* layer = nullptr) const {
        constexpr float kSamePlace = 0.1f;  // meters
        const AcousticProbeDetails::Sound* found = nullptr;
        for (const ProbeSet& set : probeSets)
            for (const AcousticProbeDetails::Sound& s : set.details.sounds) {
                if (lengthSq(s.position - source) > kSamePlace * kSamePlace) continue;
                if (s.order < reflections.order) return false;
                if (!found && set.hears(s, ear)) found = &s;
            }
        if (found && layer) *layer = soundLayer(*found);
        return found != nullptr;
    }
};

class SteamAudioVoice final : public SpatialVoice {
public:
    SteamAudioVoice(IPLContext context, IPLHRTF hrtf, IPLAudioSettings settings, IPLHRTFInterpolation interpolation, uint32_t channels,
                    std::shared_ptr<Acoustics> acoustics)
        : context_(context), hrtf_(hrtf), settings_(settings), interpolation_(interpolation), channels_(channels == 2 ? 2u : 1u),
          acoustics_(std::move(acoustics)) {
        const size_t frame = static_cast<size_t>(settings_.frameSize);
        for (auto* b : {&in_[0], &in_[1], &mono_, &out_[0], &out_[1], &path_[0], &path_[1]}) b->assign(frame, 0.0f);
        ring_.assign(frame * 2 * 2, 0.0f);  // 2 blocks of stereo frames
        ringCount_ = frame;                 // one block of silence: the latency that lets blocks fill up

        IPLDirectEffectSettings direct{};
        direct.numChannels = static_cast<IPLint32>(channels_);
        IPLBinauralEffectSettings binaural{};
        binaural.hrtf = hrtf_;
        IPLPanningEffectSettings panning{};
        panning.speakerLayout.type = IPL_SPEAKERLAYOUTTYPE_STEREO;
        ok_ = iplDirectEffectCreate(context_, &settings_, &direct, &direct_) == IPL_STATUS_SUCCESS &&
              iplBinauralEffectCreate(context_, &settings_, &binaural, &binaural_) == IPL_STATUS_SUCCESS &&
              iplPanningEffectCreate(context_, &settings_, &panning, &panning_) == IPL_STATUS_SUCCESS;
        Acoustics* a = acoustics_.get();
        if (!ok_ || !a || !a->simulator) return;
        if (a->pathing) {  // the baked paths of this sound, spatialized as they arrive
            IPLPathEffectSettings ps{};
            ps.maxOrder = a->order;
            ps.spatialize = IPL_TRUE;
            ps.speakerLayout.type = IPL_SPEAKERLAYOUTTYPE_STEREO;
            ps.hrtf = hrtf_;
            if (iplPathEffectCreate(context_, &settings_, &ps, &path_effect_) != IPL_STATUS_SUCCESS) path_effect_ = nullptr;
        }
        // a simulation source (added to the simulator by the package when it is idle)
        IPLSourceSettings ss{};
        ss.flags = static_cast<IPLSimulationFlags>(IPL_SIMULATIONFLAGS_DIRECT | (path_effect_ ? IPL_SIMULATIONFLAGS_PATHING : 0));
        sim_ = std::make_shared<VoiceSim>();
        if (iplSourceCreate(a->simulator, &ss, &sim_->source) != IPL_STATUS_SUCCESS) sim_.reset();
        else a->pendingAdd.push_back(this);
    }

    ~SteamAudioVoice() override {
        if (Acoustics* a = acoustics_.get()) {  // main thread
            if (a->sounds) a->sounds->release(reflections_);  // its echoes ring out
            std::erase(a->pendingAdd, this);
            if (a->voices.erase(this) && sim_) a->pendingRemove.push_back(sim_);  // removed when the simulator is idle
            else if (sim_ && sim_->source) iplSourceRelease(&sim_->source);
        }
        if (direct_) iplDirectEffectRelease(&direct_);
        if (binaural_) iplBinauralEffectRelease(&binaural_);
        if (panning_) iplPanningEffectRelease(&panning_);
        if (path_effect_) iplPathEffectRelease(&path_effect_);
    }

    bool ok() const { return ok_; }
    const std::shared_ptr<VoiceSim>& sim() const { return sim_; }

    // how much of the direct sound the geometry takes away (Steam Audio's occlusion is what gets through)
    float occlusion() const override { return simulated_.load(std::memory_order_acquire) ? 1.0f - occlusion_.load(std::memory_order_relaxed) : 0.0f; }

    // Main thread: where the source is for the next direct simulation (and the pathing of the reflection thread).
    void update(const SpatialParams& p) override {
        updateReflections(p);
        if (!sim_) return;
        const Acoustics& a = *acoustics_;
        {
            std::lock_guard lock(sim_->mutex);
            sim_->position = p.source;
            sim_->forward = p.sourceForward;
        }
        IPLSimulationInputs in{};
        in.flags = IPL_SIMULATIONFLAGS_DIRECT;
        in.directFlags = static_cast<IPLDirectSimulationFlags>(IPL_DIRECTSIMULATIONFLAGS_OCCLUSION | IPL_DIRECTSIMULATIONFLAGS_TRANSMISSION);
        in.source = coordinates(p.source, p.sourceForward, {0, 1, 0});
        in.distanceAttenuationModel.type = IPL_DISTANCEATTENUATIONTYPE_DEFAULT;
        in.airAbsorptionModel.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
        in.occlusionType = a.volumetric ? IPL_OCCLUSIONTYPE_VOLUMETRIC : IPL_OCCLUSIONTYPE_RAYCAST;
        in.occlusionRadius = a.occlusionRadius;
        in.numOcclusionSamples = 16;
        in.reverbScale[0] = in.reverbScale[1] = in.reverbScale[2] = 1.0f;
        in.numTransmissionRays = 4;
        iplSourceSetInputs(sim_->source, IPL_SIMULATIONFLAGS_DIRECT, &in);
    }

    // Main thread: a slot for the sound's own reflections while it wants them (the loudest sounds get them).
    void updateReflections(const SpatialParams& p) {
        Acoustics* a = acoustics_.get();
        if (!a || !a->ownReflections) return;
        const float score = p.reflections * std::clamp(p.spatialBlend, 0.0f, 1.0f) * p.distanceGain * p.volume;
        const bool has = reflections_.handle.load(std::memory_order_relaxed) != 0;
        const bool here = p.reflections > 0.0f && (a->hasGeometry.load() || a->bakedSoundAt(p.source, p.listener));
        reflectionsHere_.store(here, std::memory_order_release);
        if (!here) {
            // (it keeps the slot until the audio thread has gone back to the room's reverb)
            if (has && ownShare_.load(std::memory_order_acquire) <= 0.0f) a->sounds->release(reflections_);
            return;
        }
        if (!a->sounds) {
            a->soundsWanted = true;  // made in the package's update()
        } else if (has) {
            a->sounds->move(reflections_, score, p.source, p.sourceForward);
        } else if (score > 1e-4f && a->sounds->give(reflections_, score, p.source, p.sourceForward)) {
            {
                std::lock_guard lock(a->wake);
                a->soundWaits = true;
            }
            a->cv.notify_all();
        }
    }

    // Main thread, after a direct simulation: its results for the audio thread.
    void takeResults() {
        IPLSimulationOutputs out{};
        iplSourceGetOutputs(sim_->source, IPL_SIMULATIONFLAGS_DIRECT, &out);
        occlusion_.store(std::clamp(out.direct.occlusion, 0.0f, 1.0f), std::memory_order_relaxed);
        for (int b = 0; b < 3; ++b) transmission_[b].store(std::clamp(out.direct.transmission[b], 0.0f, 1.0f), std::memory_order_relaxed);
        simulated_.store(true, std::memory_order_release);
    }
    void clearResults() { simulated_.store(false, std::memory_order_release); }

    void process(const SpatialParams& params, const float* in, float* out, uint32_t frames) override {
        const uint32_t frame = static_cast<uint32_t>(settings_.frameSize);
        sendToReverb(params, in, frames);
        uint32_t done = 0;
        while (done < frames) {
            // take input up to the end of the block
            const uint32_t n = std::min(frames - done, frame - inFill_);
            for (uint32_t i = 0; i < n; ++i)
                for (uint32_t c = 0; c < channels_; ++c) in_[c][inFill_ + i] = in[(done + i) * channels_ + c];
            inFill_ += n;
            if (inFill_ == frame) {
                processBlock(params);
                inFill_ = 0;
            }
            // and give the same number of frames out of the ring
            for (uint32_t i = 0; i < n; ++i) {
                out[(done + i) * 2] = ring_[ringRead_ * 2];
                out[(done + i) * 2 + 1] = ring_[ringRead_ * 2 + 1];
                ringRead_ = (ringRead_ + 1) % ringFrames();
            }
            ringCount_ -= n;
            done += n;
        }
    }

private:
    size_t ringFrames() const { return ring_.size() / 2; }

    // The sound (mono, before the walls between it and the listener) into the room's reverb, a ring all voices share,
    // or into the slot of its own reflections; from one to the other smoothly.
    void sendToReverb(const SpatialParams& p, const float* in, uint32_t frames) {
        Acoustics* a = acoustics_.get();
        if (!a || a->shared.send.empty()) return;
        Acoustics::SharedReverb& s = a->shared;
        const float blend = std::clamp(p.spatialBlend, 0.0f, 1.0f);
        SoundReflections* sounds = a->soundsReady.load(std::memory_order_acquire);
        SoundReflections::Slot* slot = sounds ? sounds->sending(reflections_, s.cursor) : nullptr;
        const bool own = slot && p.reflections > 0.0f && reflectionsHere_.load(std::memory_order_acquire);
        // a little louder than the direct sound far away (reverb fills the room)
        const bool room = s.effect && p.reverb && blend > 0.0f && a->reverbValid.load(std::memory_order_acquire);
        const float roomGain = room ? std::sqrt(std::max(0.0f, p.distanceGain)) * a->reverbGain * blend : 0.0f;
        // the simulated response has the distance in it (1 / the length of each echo's way): what the event's own curve
        // makes louder or quieter than that goes on top
        const float distance = std::sqrt(lengthSq(p.source - p.listener));
        const float ownGain = own ? p.reflections * a->reflections.gain * p.distanceGain * std::max(1.0f, distance) * blend : ownGain_;
        float share = ownShare_.load(std::memory_order_relaxed);
        if (!sent_) {  // the sound begins: where it belongs at once
            sent_ = true;
            share = own ? 1.0f : 0.0f;
            ownGain_ = ownGain;
        }
        if (!room && !slot) {
            ownShare_.store(own ? share : 0.0f, std::memory_order_release);
            return;
        }
        const float target = own ? 1.0f : 0.0f;
        const float step = 1.0f / (0.03f * static_cast<float>(settings_.samplingRate));
        const float gainStep = (ownGain - ownGain_) / static_cast<float>(std::max(1u, frames));
        const size_t size = s.send.size(), slotSize = slot ? slot->send.size() : 1;
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(frames, size / 2));
        size_t at = static_cast<size_t>(s.cursor % size), slotAt = static_cast<size_t>(s.cursor % slotSize);
        for (uint32_t i = 0; i < n; ++i) {
            const float v = channels_ == 2 ? 0.5f * (in[i * 2] + in[i * 2 + 1]) : in[i];
            if (share != target) share = share < target ? std::min(target, share + step) : std::max(target, share - step);
            ownGain_ += gainStep;
            if (room) s.send[at] += roomGain * (1.0f - share) * v;
            if (slot) slot->send[slotAt] += ownGain_ * share * v;
            if (++at == size) at = 0;
            if (++slotAt == slotSize) slotAt = 0;
        }
        ownGain_ = ownGain;
        ownShare_.store(share, std::memory_order_release);
    }

    void processBlock(const SpatialParams& p) {
        const uint32_t frame = static_cast<uint32_t>(settings_.frameSize);
        const float blend = std::clamp(p.spatialBlend, 0.0f, 1.0f);
        float* inPtr[2] = {in_[0].data(), in_[1].data()};
        float* outPtr[2] = {out_[0].data(), out_[1].data()};
        IPLAudioBuffer inBuf{static_cast<IPLint32>(channels_), static_cast<IPLint32>(frame), inPtr};
        IPLAudioBuffer outBuf{2, static_cast<IPLint32>(frame), outPtr};

        Acoustics* a = acoustics_.get();
        // the mono input, before the direct effect changes `in_` (pathing and speaker panning take it)
        for (uint32_t i = 0; i < frame; ++i) mono_[i] = channels_ == 2 ? 0.5f * (in_[0][i] + in_[1][i]) : in_[0][i];
        float* monoPtr[1] = {mono_.data()};
        IPLAudioBuffer monoBuf{1, static_cast<IPLint32>(frame), monoPtr};

        // the sound along the baked paths (around corners, through doors): rendered before the direct path, added after
        bool pathed = false;
        if (path_effect_ && a && p.occlusion && blend > 0.0f && a->pathingActive.load(std::memory_order_acquire) &&
            sim_->pathReady.load(std::memory_order_acquire) && simulated_.load(std::memory_order_acquire) &&
            occlusion_.load(std::memory_order_relaxed) < 0.99f) {
            IPLSimulationOutputs outs{};
            iplSourceGetOutputs(sim_->source, IPL_SIMULATIONFLAGS_PATHING, &outs);
            IPLPathEffectParams pp = outs.pathing;
            pp.order = a->order;
            pp.binaural = p.hrtf ? IPL_TRUE : IPL_FALSE;
            pp.hrtf = hrtf_;
            pp.listener = a->audioListener();
            pp.normalizeEQ = IPL_FALSE;
            float* pathPtr[2] = {path_[0].data(), path_[1].data()};
            IPLAudioBuffer pathBuf{2, static_cast<IPLint32>(frame), pathPtr};
            if (pp.shCoeffs) {
                iplPathEffectApply(path_effect_, &pp, &monoBuf, &pathBuf);
                pathed = true;
            }
        }

        // distance attenuation (the event's curve), air absorption, occlusion and transmission, in place
        IPLDirectEffectParams direct{};
        direct.flags = IPL_DIRECTEFFECTFLAGS_APPLYDISTANCEATTENUATION;
        direct.distanceAttenuation = 1.0f + (p.distanceGain - 1.0f) * blend;
        if (p.airAbsorption && blend > 0.0f) {
            IPLAirAbsorptionModel model{};
            model.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
            float bands[IPL_NUM_BANDS] = {1, 1, 1};
            iplAirAbsorptionCalculate(context_, {p.source.x, p.source.y, p.source.z}, {p.listener.x, p.listener.y, p.listener.z}, &model, bands);
            for (int b = 0; b < IPL_NUM_BANDS; ++b) direct.airAbsorption[b] = 1.0f + (bands[b] - 1.0f) * blend;
            direct.flags = static_cast<IPLDirectEffectFlags>(direct.flags | IPL_DIRECTEFFECTFLAGS_APPLYAIRABSORPTION);
        }
        if (p.occlusion && a && a->hasGeometry.load(std::memory_order_relaxed) && simulated_.load(std::memory_order_acquire)) {
            direct.flags = static_cast<IPLDirectEffectFlags>(direct.flags | IPL_DIRECTEFFECTFLAGS_APPLYOCCLUSION | IPL_DIRECTEFFECTFLAGS_APPLYTRANSMISSION);
            direct.transmissionType = IPL_TRANSMISSIONTYPE_FREQDEPENDENT;
            direct.occlusion = 1.0f + (occlusion_.load(std::memory_order_relaxed) - 1.0f) * blend;
            for (int b = 0; b < IPL_NUM_BANDS; ++b) direct.transmission[b] = 1.0f + (transmission_[b].load(std::memory_order_relaxed) - 1.0f) * blend;
        }
        iplDirectEffectApply(direct_, &direct, &inBuf, &inBuf);

        const Vec3 d = directionInListenerSpace(p);
        if (p.hrtf) {
            IPLBinauralEffectParams binaural{};
            binaural.direction = {d.x, d.y, d.z};
            binaural.interpolation = interpolation_;
            binaural.spatialBlend = blend;
            binaural.hrtf = hrtf_;
            iplBinauralEffectApply(binaural_, &binaural, &inBuf, &outBuf);
        } else {
            // speakers: the panning effect takes mono; the unpanned part keeps the input's channels
            for (uint32_t i = 0; i < frame; ++i) mono_[i] = channels_ == 2 ? 0.5f * (in_[0][i] + in_[1][i]) : in_[0][i];
            IPLPanningEffectParams panning{};
            panning.direction = {d.x, d.y, d.z};
            iplPanningEffectApply(panning_, &panning, &monoBuf, &outBuf);
            if (blend < 1.0f)
                for (uint32_t i = 0; i < frame; ++i) {
                    out_[0][i] = out_[0][i] * blend + in_[0][i] * (1.0f - blend);
                    out_[1][i] = out_[1][i] * blend + in_[channels_ - 1][i] * (1.0f - blend);
                }
        }
        if (pathed) {
            // the paths bring what the walls take away: a sound in sight is heard directly (its path would double it)
            const float g = a->pathingGain * blend * (1.0f - occlusion_.load(std::memory_order_relaxed));
            for (uint32_t i = 0; i < frame; ++i) {
                out_[0][i] += path_[0][i] * g;
                out_[1][i] += path_[1][i] * g;
            }
        }
        // into the ring, interleaved
        size_t write = (ringRead_ + ringCount_) % ringFrames();
        for (uint32_t i = 0; i < frame; ++i) {
            ring_[write * 2] = out_[0][i];
            ring_[write * 2 + 1] = out_[1][i];
            write = (write + 1) % ringFrames();
        }
        ringCount_ += frame;
    }

    IPLContext context_;
    IPLHRTF hrtf_;
    IPLAudioSettings settings_;
    IPLHRTFInterpolation interpolation_;
    uint32_t channels_;
    IPLDirectEffect direct_ = nullptr;
    IPLBinauralEffect binaural_ = nullptr;
    IPLPanningEffect panning_ = nullptr;
    IPLPathEffect path_effect_ = nullptr;
    bool ok_ = false;
    std::shared_ptr<Acoustics> acoustics_;
    std::shared_ptr<VoiceSim> sim_;
    std::atomic<float> occlusion_{1.0f};
    std::atomic<float> transmission_[3]{1.0f, 1.0f, 1.0f};
    std::atomic<bool> simulated_{false};
    // the sound's own reflections: its slot, how much of the sound goes there (0: all into the room's reverb), its gain
    SoundReflections::Client reflections_;
    std::atomic<float> ownShare_{0.0f};
    std::atomic<bool> reflectionsHere_{false};  // there is geometry to trace them in, or they are baked
    float ownGain_ = 0.0f;  // audio thread
    bool sent_ = false;     // audio thread
    std::vector<float> in_[2], mono_, out_[2], path_[2];  // one block, deinterleaved
    uint32_t inFill_ = 0;
    std::vector<float> ring_;  // output waiting to be played, interleaved stereo
    size_t ringRead_ = 0;
    size_t ringCount_ = 0;  // frames in the ring
};

// Steam Audio's voices as the spatializer element of 3D events' chains (me/audio/SpatialEffect.h): "me.steamaudio".
std::unique_ptr<SpatialVoice> steamAudioVoice(uint32_t channels) {
    Spatializer* s = spatializer();
    return s ? s->createVoice(channels) : nullptr;
}
std::unique_ptr<AudioEffect> makeSteamAudioEffect() { return std::make_unique<SpatialVoiceEffect>(&steamAudioVoice); }
const PluginInfo kSteamAudioInfo{"me.steamaudio", "Steam Audio", "Spatial", 1, PluginKind::Effect, kPluginSpatial, spatialParams(), kSpatialParamCount,
                                 "Binaural 3D (HRTF), air absorption, occlusion through the scene's acoustic geometry, baked paths, the room's reverb or the sound's own reflections."};

// A bake's progress callback: the share of the whole bake this stage is, and the context to cancel in.
struct BakeProgress {
    const std::function<bool(float)>* progress = nullptr;
    IPLContext context = nullptr;
    float from = 0.0f, share = 1.0f;
    std::atomic<bool>* cancelled = nullptr;
    bool pathing = false;
    std::mutex mutex;  // (Steam Audio may call from its threads)
    float last = 0.0f, reported = 0.0f;
};

void IPLCALL bakeProgress(IPLfloat32 progress, void* user) {
    auto* state = static_cast<BakeProgress*>(user);
    if (!state->progress || !*state->progress || state->cancelled->load()) return;
    std::lock_guard lock(state->mutex);
    // the paths are baked in passes that count from 0 again: each gets half of what is left, so the bar never goes back
    if (state->pathing && progress < state->last) {
        state->from = state->reported;
        state->share = (1.0f - state->from) * 0.5f;
    }
    state->last = progress;
    state->reported = std::max(state->reported, std::clamp(state->from + progress * state->share, 0.0f, 1.0f));
    if (!(*state->progress)(state->reported)) {
        state->cancelled->store(true);
        if (state->pathing) iplPathBakerCancelBake(state->context);
        else iplReflectionsBakerCancelBake(state->context);
    }
}

class SteamAudioPackage final : public Package, public Spatializer {
public:
    SteamAudioPackage() {
        registerPlugin({&kSteamAudioInfo, &makeSteamAudioEffect});
        setSpatializer(this);
    }
    ~SteamAudioPackage() override {
        if (spatializer() == this) setSpatializer(nullptr);  // stops the sounds using our voices, then stop()
        unregisterPlugin("me.steamaudio");
        stop();
    }

    const char* name() const override { return "Steam Audio"; }
    const char* pluginId() const override { return "me.steamaudio"; }

    bool start(const SpatializerSetup& setup, std::string* error) override {
        stop();
        IPLContextSettings cs{};
        cs.version = STEAMAUDIO_VERSION;
        cs.logCallback = phononLog;
        cs.simdLevel = IPL_SIMDLEVEL_AVX2;
        if (iplContextCreate(&cs, &context_) != IPL_STATUS_SUCCESS) {
            if (error) *error = "iplContextCreate failed";
            context_ = nullptr;
            return false;
        }
        settings_.samplingRate = static_cast<IPLint32>(setup.sampleRate);
        settings_.frameSize = static_cast<IPLint32>(setup.frameSize);
        interpolation_ = IPL_HRTFINTERPOLATION_NEAREST;

        // settings ("spatializer" of Audio/audio.project.json)
        std::string hrtfFile = "default";
        float hrtfVolumeDb = 0.0f;
        if (setup.settings && setup.settings->is_object()) {
            const nlohmann::json& s = *setup.settings;
            hrtfFile = s.value("hrtf", hrtfFile);
            if (s.value("interpolation", std::string("nearest")) == "bilinear") interpolation_ = IPL_HRTFINTERPOLATION_BILINEAR;
            hrtfVolumeDb = s.value("hrtfVolumeDb", 0.0f);
        }
        IPLHRTFSettings hs{};
        hs.type = IPL_HRTFTYPE_DEFAULT;
        hs.volume = std::pow(10.0f, hrtfVolumeDb / 20.0f);
        hs.normType = IPL_HRTFNORMTYPE_NONE;
        std::vector<char> sofa;
        if (!hrtfFile.empty() && hrtfFile != "default") {
            fs::path file = fs::path(std::u8string(hrtfFile.begin(), hrtfFile.end()));
            if (file.is_relative()) file = fs::path(std::u8string(setup.audioDir.begin(), setup.audioDir.end())) / file;
            vfs::IStream in(file);
            sofa.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (sofa.empty()) {
                logWarn("steam audio: cannot read the HRTF {}: using the default one", file.generic_string());
            } else {
                hs.type = IPL_HRTFTYPE_SOFA;
                hs.sofaData = reinterpret_cast<const IPLuint8*>(sofa.data());
                hs.sofaDataSize = static_cast<int>(sofa.size());
            }
        }
        IPLerror r = iplHRTFCreate(context_, &settings_, &hs, &hrtf_);
        if (r != IPL_STATUS_SUCCESS && hs.type == IPL_HRTFTYPE_SOFA) {  // a broken file: the default HRTF
            logWarn("steam audio: the HRTF {} cannot be used: using the default one", hrtfFile);
            hs = IPLHRTFSettings{};
            hs.type = IPL_HRTFTYPE_DEFAULT;
            hs.volume = 1.0f;
            r = iplHRTFCreate(context_, &settings_, &hs, &hrtf_);
        }
        if (r != IPL_STATUS_SUCCESS) {
            if (error) *error = "iplHRTFCreate failed";
            stop();
            return false;
        }
        logInfo("steam audio {}.{}.{}: HRTF {}, {} interpolation", STEAMAUDIO_VERSION_MAJOR, STEAMAUDIO_VERSION_MINOR, STEAMAUDIO_VERSION_PATCH,
                hs.type == IPL_HRTFTYPE_SOFA ? hrtfFile : std::string("default"),
                interpolation_ == IPL_HRTFINTERPOLATION_BILINEAR ? "bilinear" : "nearest");
        startAcoustics(setup.settings);
        return true;
    }

    // ---- acoustics
    void startAcoustics(const nlohmann::json* settingsJson) {
        auto a = std::make_shared<Acoustics>();
        a->context = context_;
        a->audio = settings_;
        a->hrtf = hrtf_;
        if (settingsJson && settingsJson->is_object()) {
            const nlohmann::json& s = *settingsJson;
            a->enabled = s.value("acoustics", true);
            a->volumetric = s.value("occlusion", std::string("volumetric")) != "raycast";
            a->occlusionRadius = std::clamp(s.value("occlusionRadius", a->occlusionRadius), 0.01f, 10.0f);
            a->reverb = s.value("reverb", true);
            a->convolution = s.value("reverbType", std::string("parametric")) == "convolution";
            a->order = std::clamp(s.value("ambisonicOrder", a->order), 1, 3);
            a->reverbGain = std::clamp(s.value("reverbGain", a->reverbGain), 0.0f, 4.0f);
            a->reverbRays = std::clamp(s.value("reverbRays", a->reverbRays), 256, 32768);
            a->reverbBounces = std::clamp(s.value("reverbBounces", a->reverbBounces), 1, 64);
            a->reverbDuration = std::clamp(s.value("reverbDuration", a->reverbDuration), 0.1f, 10.0f);
            a->pathing = s.value("pathing", true);
            a->pathingGain = std::clamp(s.value("pathingGain", a->pathingGain), 0.0f, 4.0f);
            a->binauralReverb = s.value("binauralReverb", true);
            SoundReflectionSettings& r = a->reflections;
            a->ownReflections = s.value("reflections", true);
            r.maxSounds = std::max(0, s.value("reflectionsMaxSounds", r.maxSounds));
            r.rays = std::max(1, s.value("reflectionsRays", r.rays));
            r.bounces = std::max(1, s.value("reflectionsBounces", r.bounces));
            r.duration = std::max(0.05f, s.value("reflectionsDuration", r.duration));
            r.order = std::clamp(s.value("reflectionsOrder", r.order), 1, 3);  // (3: as far as Steam Audio's decoder goes)
            r.gain = std::max(0.0f, s.value("reflectionsGain", r.gain));
            r.interval = std::max(0.0f, s.value("reflectionsInterval", r.interval));
            r.threads = std::max(1, s.value("reflectionsThreads", r.threads));
            a->ownReflections = a->ownReflections && r.maxSounds > 0;
        }
        // a convolution reverb's response costs memory and time per second of it: shorter than a parametric one
        if (a->convolution) a->reverbDuration = std::min(a->reverbDuration, 2.0f);
        if (!a->enabled) return;
        IPLSimulationSettings ss{};
        ss.flags = static_cast<IPLSimulationFlags>(IPL_SIMULATIONFLAGS_DIRECT | (a->reverb ? IPL_SIMULATIONFLAGS_REFLECTIONS : 0) |
                                                   (a->pathing ? IPL_SIMULATIONFLAGS_PATHING : 0));
        ss.sceneType = IPL_SCENETYPE_DEFAULT;
        ss.reflectionType = a->convolution ? IPL_REFLECTIONEFFECTTYPE_CONVOLUTION : IPL_REFLECTIONEFFECTTYPE_PARAMETRIC;
        ss.maxNumOcclusionSamples = 16;
        ss.maxNumRays = a->reverbRays;
        ss.numDiffuseSamples = 32;
        ss.maxDuration = a->reverbDuration;
        ss.maxOrder = a->convolution ? a->order : 1;
        if (a->pathing) ss.maxOrder = std::max(ss.maxOrder, a->order);
        ss.maxNumSources = 512;
        ss.numThreads = 2;
        ss.numVisSamples = 4;
        ss.samplingRate = settings_.samplingRate;
        ss.frameSize = settings_.frameSize;
        if (iplSimulatorCreate(context_, &ss, &a->simulator) != IPL_STATUS_SUCCESS) {
            logWarn("steam audio: the acoustic simulation cannot start: no occlusion or reverb");
            return;
        }
        if (a->reverb || a->ownReflections) {  // what processReverb() mixes through
            Acoustics::SharedReverb& s = a->shared;
            const size_t frame = static_cast<size_t>(settings_.frameSize);
            s.send.assign(std::max<size_t>(frame * 16, 16384), 0.0f);
            s.stereo.assign(frame * 2, 0.0f);
            s.ready.assign(std::max<size_t>(frame * 16, 16384) * 2, 0.0f);
        }
        if (a->reverb) {
            IPLSourceSettings ls{};
            ls.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
            if (iplSourceCreate(a->simulator, &ls, &a->listenerSource) == IPL_STATUS_SUCCESS) {
                iplSourceAdd(a->listenerSource, a->simulator);
                iplSimulatorCommit(a->simulator);
                // the one reverb of the listener's room
                Acoustics::SharedReverb& s = a->shared;
                s.irSize = static_cast<IPLint32>(a->reverbDuration * static_cast<float>(settings_.samplingRate));
                IPLReflectionEffectSettings rs{};
                rs.type = a->convolution ? IPL_REFLECTIONEFFECTTYPE_CONVOLUTION : IPL_REFLECTIONEFFECTTYPE_PARAMETRIC;
                rs.irSize = s.irSize;
                rs.numChannels = a->convolution ? ambisonicChannels(a->order) : 1;
                bool ok = iplReflectionEffectCreate(context_, &settings_, &rs, &s.effect) == IPL_STATUS_SUCCESS;
                if (ok && a->convolution) {
                    IPLAmbisonicsDecodeEffectSettings ds{};
                    ds.speakerLayout.type = IPL_SPEAKERLAYOUTTYPE_STEREO;
                    ds.hrtf = hrtf_;
                    ds.maxOrder = a->order;
                    ok = iplAmbisonicsDecodeEffectCreate(context_, &settings_, &ds, &s.decode) == IPL_STATUS_SUCCESS;
                    if (!ok) iplReflectionEffectRelease(&s.effect);
                }
                if (ok) {
                    const size_t frame = static_cast<size_t>(settings_.frameSize);
                    s.in.assign(frame, 0.0f);
                    s.out.assign(frame, 0.0f);
                    s.ambi.assign(frame * static_cast<size_t>(ambisonicChannels(a->order)), 0.0f);
                } else {
                    s.effect = nullptr;
                    s.decode = nullptr;
                }
            } else {
                a->listenerSource = nullptr;
                a->reverb = false;
            }
        }
        if (a->reverb || a->pathing || a->ownReflections) a->thread = std::thread([raw = a.get()] { reflectionThread(*raw); });
        acoustics_ = std::move(a);
    }

    void stopAcoustics() {
        std::shared_ptr<Acoustics> a = std::move(acoustics_);
        if (!a) return;
        {
            std::lock_guard lock(a->wake);
            a->quit = true;
        }
        a->cv.notify_all();
        if (a->thread.joinable()) a->thread.join();
        // the engine destroyed every voice before stop(): only their sources wait for removal
        for (auto& v : a->pendingRemove) {
            iplSourceRemove(v->source, a->simulator);
            iplSourceRelease(&v->source);
        }
        a->pendingRemove.clear();
        a->simVoices.clear();
        a->soundsReady.store(nullptr);
        a->sounds.reset();
        for (ProbeSet& set : a->probeSets) {
            iplSimulatorRemoveProbeBatch(a->simulator, set.batch);
            iplProbeBatchRelease(&set.batch);
        }
        a->probeSets.clear();
        for (const LoadingProbes& l : a->loading) JobSystem::instance().wait(l.job);  // (this library may be unloaded next)
        a->loading.clear();
        if (a->shared.effect) iplReflectionEffectRelease(&a->shared.effect);  // the engine took its reverb node away before stop()
        if (a->shared.decode) iplAmbisonicsDecodeEffectRelease(&a->shared.decode);
        if (a->listenerSource) iplSourceRelease(&a->listenerSource);
        for (auto& [id, built] : a->meshes)
            if (built.mesh) iplStaticMeshRelease(&built.mesh);
        a->meshes.clear();
        if (a->mesh) iplStaticMeshRelease(&a->mesh);
        if (a->scene) iplSceneRelease(&a->scene);
        if (a->simulator) iplSimulatorRelease(&a->simulator);
    }

    // The reverb of where the listener is (a reflection simulation of a source at the listener: baked from the
    // probes there, else traced in the geometry) and the paths of every sound through the probes around the
    // listener, a few times a second, on this thread.
    static void reflectionThread(Acoustics& a) {
        using clock = std::chrono::steady_clock;
        auto after = [](float seconds) { return clock::now() + std::chrono::microseconds(static_cast<int64_t>(seconds * 1e6f)); };
        clock::time_point roomDue = after(a.reverbInterval), soundsDue = after(a.reflections.interval);
        std::unique_lock wakeLock(a.wake);
        while (!a.quit) {
            // the main thread found the simulation busy: it goes first (it asks once a frame)
            if (a.mainWaits) a.cv.wait_for(wakeLock, std::chrono::milliseconds(100), [&] { return a.quit || !a.mainWaits; });
            a.cv.wait_until(wakeLock, a.soundsReady.load() ? std::min(roomDue, soundsDue) : roomDue, [&] { return a.quit || a.soundWaits; });
            if (a.quit) break;
            const AcousticListener l = a.listener;
            const bool now = a.soundWaits;
            a.soundWaits = false;
            wakeLock.unlock();
            // the sounds' own reflections first: one that just started waits for its echoes
            if (SoundReflections* sounds = a.soundsReady.load(); sounds && (now || clock::now() >= soundsDue)) {
                std::lock_guard sim(a.simulation);
                sounds->simulate(coordinates(l.position, l.forward, l.up), a.hasGeometry.load(),
                                 [&](Vec3 source, IPLBakedDataIdentifier& layer) { return a.bakedSoundAt(source, l.position, &layer); });
                soundsDue = after(std::max(0.005f, a.reflections.interval));
            }
            if (clock::now() >= roomDue) {
                std::lock_guard sim(a.simulation);
                simulateRoom(a, l);
                roomDue = after(a.reverbInterval);
            }
            wakeLock.lock();
        }
    }

    static void simulateRoom(Acoustics& a, const AcousticListener& l) {
        IPLSimulationSharedInputs shared{};
        shared.listener = coordinates(l.position, l.forward, l.up);
        shared.numRays = a.reverbRays;
        shared.numBounces = a.reverbBounces;
        shared.duration = a.reverbDuration;
        shared.order = a.convolution ? a.order : 1;
        shared.irradianceMinDistance = 1.0f;
        // ---- the reverb
        const ProbeSet* baked = a.listenerSource ? a.probeSetAt(l.position, false) : nullptr;
        // the order of this response: a lower one is in use before the run (the audio thread reads fewer
        // channels of the last response), a higher one after it (the response has them then)
        const int order = a.convolution && baked ? a.bakedOrderAt(l.position) : shared.order;
        shared.order = order;
        if (order < a.reverbOrder.load()) a.reverbOrder.store(order, std::memory_order_release);
        if (a.listenerSource && (baked || a.hasGeometry.load())) {
            iplSimulatorSetSharedInputs(a.simulator, IPL_SIMULATIONFLAGS_REFLECTIONS, &shared);
            IPLSimulationInputs in{};
            in.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
            in.source = shared.listener;
            in.reverbScale[0] = in.reverbScale[1] = in.reverbScale[2] = 1.0f;
            in.baked = baked ? IPL_TRUE : IPL_FALSE;
            in.bakedDataIdentifier = reverbLayer();
            iplSourceSetInputs(a.listenerSource, IPL_SIMULATIONFLAGS_REFLECTIONS, &in);
            iplSimulatorRunReflections(a.simulator);
            a.reverbOrder.store(order, std::memory_order_release);
            IPLSimulationOutputs out{};
            iplSourceGetOutputs(a.listenerSource, IPL_SIMULATIONFLAGS_REFLECTIONS, &out);
            float longest = 0.0f;
            for (int b = 0; b < 3; ++b) {
                const float t = std::clamp(out.reflections.reverbTimes[b], 0.0f, 10.0f);
                a.reverbTimes[b].store(t, std::memory_order_relaxed);
                longest = std::max(longest, t);
            }
            // a convolution reverb has its response (reverb times are not estimated for it)
            a.reverbValid.store(a.convolution ? true : longest > 0.01f, std::memory_order_release);
            a.bakedReverb.store(baked != nullptr, std::memory_order_relaxed);
        } else {
            a.reverbValid.store(false, std::memory_order_release);
            a.bakedReverb.store(false, std::memory_order_relaxed);
        }
        // ---- the paths: every sound, through the probes of the volume the listener is in
        const ProbeSet* paths = a.pathing ? a.probeSetAt(l.position, true) : nullptr;
        for (const auto& v : a.simVoices) {
            if (!paths && !v->pathBatch) continue;  // it has none and gets none
            IPLSimulationInputs in{};
            {
                std::lock_guard lock(v->mutex);
                in.source = coordinates(v->position, v->forward, {0, 1, 0});
            }
            in.flags = paths ? IPL_SIMULATIONFLAGS_PATHING : static_cast<IPLSimulationFlags>(0);
            in.distanceAttenuationModel.type = IPL_DISTANCEATTENUATIONTYPE_DEFAULT;
            in.airAbsorptionModel.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
            in.pathingProbes = paths ? paths->batch : nullptr;
            in.visRadius = 0.5f;
            in.visThreshold = 0.1f;
            in.visRange = paths ? std::max(paths->info.volume.spacing, paths->largest) * 4.0f + 10.0f : 0.0f;
            in.pathingOrder = paths ? std::min(paths->info.order, a.order) : 1;
            in.enableValidation = IPL_FALSE;
            in.findAlternatePaths = IPL_FALSE;
            iplSourceSetInputs(v->source, IPL_SIMULATIONFLAGS_PATHING, &in);
            v->pathBatch = in.pathingProbes;
            if (!paths) v->pathReady.store(false, std::memory_order_release);
        }
        if (paths && !a.simVoices.empty()) {
            iplSimulatorSetSharedInputs(a.simulator, IPL_SIMULATIONFLAGS_PATHING, &shared);
            iplSimulatorRunPathing(a.simulator);
            for (const auto& v : a.simVoices) v->pathReady.store(true, std::memory_order_release);
        }
        a.pathingActive.store(paths != nullptr, std::memory_order_release);
    }

    // The scene after a change of the geometry (the simulator must be idle): the boxes' mesh is made again, and
    // of the triangle meshes only those that are new or changed.
    void applyGeometry(Acoustics& a) {
        if (!a.scene) {
            IPLSceneSettings sc{};
            sc.type = IPL_SCENETYPE_DEFAULT;
            if (iplSceneCreate(a.context, &sc, &a.scene) != IPL_STATUS_SUCCESS) {
                a.scene = nullptr;
                return;
            }
            iplSimulatorSetScene(a.simulator, a.scene);
            if (a.sounds) a.sounds->setScene(a.scene);
        }
        // ---- boxes
        if (a.mesh) {
            iplStaticMeshRemove(a.mesh, a.scene);
            iplStaticMeshRelease(&a.mesh);
        }
        a.boxes = static_cast<int>(a.geometry.size());
        a.mesh = boxesMesh(a.scene, a.geometry);
        if (a.mesh) iplStaticMeshAdd(a.mesh, a.scene);
        // ---- triangle meshes: gone ones leave, new and changed ones are built
        std::set<uint64_t> wanted;
        for (const AcousticMesh& m : a.geometryMeshes) wanted.insert(m.id);
        for (auto it = a.meshes.begin(); it != a.meshes.end();) {
            if (wanted.count(it->first)) {
                ++it;
                continue;
            }
            if (it->second.mesh) {
                iplStaticMeshRemove(it->second.mesh, a.scene);
                iplStaticMeshRelease(&it->second.mesh);
            }
            it = a.meshes.erase(it);
        }
        for (const AcousticMesh& m : a.geometryMeshes) {
            Acoustics::BuiltMesh& built = a.meshes[m.id];
            if (built.mesh && built.revision == m.revision) continue;
            if (built.mesh) {
                iplStaticMeshRemove(built.mesh, a.scene);
                iplStaticMeshRelease(&built.mesh);
            }
            built.revision = m.revision;
            built.mesh = triangleMesh(a.scene, m, &built.triangles);
            if (built.mesh) iplStaticMeshAdd(built.mesh, a.scene);
        }
        a.triangles = 0;
        bool any = a.mesh != nullptr;
        for (const auto& [id, built] : a.meshes) {
            a.triangles += built.triangles;
            any = any || built.mesh;
        }
        iplSceneCommit(a.scene);
        a.hasGeometry.store(any);
        if (!any) {
            if (!a.bakedReverb.load()) a.reverbValid.store(false);
            for (SteamAudioVoice* v : a.voices) v->clearResults();
        }
    }

    // Background jobs for the probe files wanted now that are neither in the simulator nor on their way.
    static void loadProbes(Acoustics& a) {
        std::erase_if(a.brokenProbes, [&](const void* p) { return std::none_of(a.probeData.begin(), a.probeData.end(), [&](const ProbeData& d) { return d.get() == p; }); });
        for (const ProbeData& data : a.probeData) {
            if (a.brokenProbes.count(data.get())) continue;
            if (std::any_of(a.probeSets.begin(), a.probeSets.end(), [&](const ProbeSet& s) { return s.data == data; })) continue;
            if (std::any_of(a.loading.begin(), a.loading.end(), [&](const LoadingProbes& l) { return l.result->set.data == data; })) continue;
            auto result = std::make_shared<LoadedProbes>(a.context, data);
            a.loading.push_back({result, JobSystem::instance().run([result] { result->load(); }, JobSystem::Priority::Background)});
        }
    }
    static bool probesArrived(const Acoustics& a) {
        return std::any_of(a.loading.begin(), a.loading.end(), [](const LoadingProbes& l) { return l.job.done(); });
    }

    // Probe files that are not wanted any more leave the simulator, loaded ones go in (the simulator must be idle).
    // The others stay as they are: where the listener is, nothing is interrupted.
    static void applyProbes(Acoustics& a) {
        for (auto it = a.probeSets.begin(); it != a.probeSets.end();) {
            if (std::find(a.probeData.begin(), a.probeData.end(), it->data) != a.probeData.end()) {
                ++it;
                continue;
            }
            // paths found in it must not be used: the voices forget them first
            for (const auto& v : a.simVoices) {
                if (v->pathBatch != it->batch) continue;
                IPLSimulationInputs in{};
                iplSourceSetInputs(v->source, IPL_SIMULATIONFLAGS_PATHING, &in);
                v->pathBatch = nullptr;
                v->pathReady.store(false);
            }
            iplSimulatorRemoveProbeBatch(a.simulator, it->batch);
            if (a.sounds && !it->details.sounds.empty()) a.sounds->removeProbes(it->batch);
            iplProbeBatchRelease(&it->batch);
            it = a.probeSets.erase(it);
        }
        for (auto it = a.loading.begin(); it != a.loading.end();) {
            if (!it->job.done()) {
                ++it;
                continue;
            }
            LoadedProbes& loaded = *it->result;
            if (std::find(a.probeData.begin(), a.probeData.end(), loaded.set.data) == a.probeData.end()) {
                // the listener went elsewhere meanwhile
            } else if (loaded.set.batch) {
                iplSimulatorAddProbeBatch(a.simulator, loaded.set.batch);
                if (a.sounds && !loaded.set.details.sounds.empty()) a.sounds->addProbes(loaded.set.batch);
                a.probeSets.push_back(loaded.set);
                loaded.set.batch = nullptr;  // ours now
            } else {
                logWarn("steam audio: a baked probe file {} (bake it again)", loaded.error ? loaded.error : "cannot be loaded");
                a.brokenProbes.insert(loaded.set.data.get());
            }
            it = a.loading.erase(it);
        }
        int probes = 0;
        for (const ProbeSet& set : a.probeSets) probes += iplProbeBatchGetNumProbes(set.batch);
        a.probes.store(probes);
    }

    void setGeometry(const std::vector<AcousticBox>& boxes) override { setGeometry(boxes, {}); }

    void setGeometry(const std::vector<AcousticBox>& boxes, const std::vector<AcousticMesh>& meshes) override {
        if (!acoustics_) return;
        acoustics_->geometry = boxes;
        acoustics_->geometryMeshes = meshes;
        acoustics_->pendingGeometry = true;
    }

    void setProbes(const std::vector<std::shared_ptr<const std::vector<uint8_t>>>& probes) override {
        if (!acoustics_) return;
        acoustics_->probeData = probes;
        acoustics_->pendingProbes = true;
    }

    // Audio thread, once per block: what the voices sent since the last call goes through the one reflection
    // effect; its output, a block of the frame size at a time, is handed out as it is asked for.
    bool processReverb(float* out, uint32_t frames) override {
        Acoustics* a = acoustics_.get();
        if (!a || a->shared.send.empty()) return false;
        Acoustics::SharedReverb& s = a->shared;
        SoundReflections* sounds = a->soundsReady.load(std::memory_order_acquire);
        const uint32_t frame = static_cast<uint32_t>(settings_.frameSize);
        const size_t sendSize = s.send.size(), readyFrames = s.ready.size() / 2;
        // sends written before the cursor are complete: into the effect, block by block
        if (s.cursor - s.taken > sendSize) {  // never read (a stall): dropped
            std::fill(s.send.begin(), s.send.end(), 0.0f);
            s.taken = s.cursor / frame * frame;
        }
        while (s.taken + frame <= s.cursor) {
            const uint64_t blockStart = s.taken;
            for (uint32_t i = 0; i < frame; ++i, ++s.taken) {
                float& v = s.send[static_cast<size_t>(s.taken % sendSize)];
                s.silentFrames = std::fabs(v) > 1e-5f ? 0 : s.silentFrames + 1;
                if (s.effect) s.in[i] = v;
                v = 0.0f;
            }
            // a silent room is not computed: after its tail (the reverb's length) nothing more comes out
            bool active = s.effect && s.silentFrames < static_cast<uint64_t>(s.irSize) + frame * 2;
            float* left = s.stereo.data();
            float* right = s.stereo.data() + frame;
            if (active && a->convolution) {
                // the impulse response of the listener's room, in ambisonics, then decoded for where they look
                IPLSimulationOutputs outs{};
                iplSourceGetOutputs(a->listenerSource, IPL_SIMULATIONFLAGS_REFLECTIONS, &outs);
                const int order = std::clamp(a->reverbOrder.load(std::memory_order_acquire), 1, a->order);
                const int channels = ambisonicChannels(order);
                std::fill(s.ambi.begin(), s.ambi.end(), 0.0f);
                float* ambi[16];
                for (int c = 0; c < channels; ++c) ambi[c] = s.ambi.data() + static_cast<size_t>(c) * frame;
                float* rin[1] = {s.in.data()};
                IPLAudioBuffer rinBuf{1, static_cast<IPLint32>(frame), rin};
                IPLAudioBuffer ambiBuf{channels, static_cast<IPLint32>(frame), ambi};
                IPLReflectionEffectParams rp = outs.reflections;
                rp.type = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
                rp.numChannels = channels;
                rp.irSize = std::min<IPLint32>(s.irSize, std::max<IPLint32>(1, rp.irSize));
                iplReflectionEffectApply(s.effect, &rp, &rinBuf, &ambiBuf, nullptr);
                IPLAmbisonicsDecodeEffectParams dp{};
                dp.order = order;
                dp.hrtf = a->hrtf;
                dp.orientation = a->audioListener();
                dp.binaural = a->binauralReverb ? IPL_TRUE : IPL_FALSE;
                float* st[2] = {left, right};
                IPLAudioBuffer stereoBuf{2, static_cast<IPLint32>(frame), st};
                iplAmbisonicsDecodeEffectApply(s.decode, &dp, &ambiBuf, &stereoBuf);
                // the simulated response is not normalized (its early part, from a source at the listener, is
                // strong): brought down to about the level of the parametric reverb of the same room
                bool finite = true;
                for (float& x : s.stereo) {
                    x *= kConvolutionLevel;
                    finite = finite && std::isfinite(x);
                }
                if (!finite) std::fill(s.stereo.begin(), s.stereo.end(), 0.0f);  // never NaN into the mix
            } else if (active) {
                IPLReflectionEffectParams rp{};
                rp.type = IPL_REFLECTIONEFFECTTYPE_PARAMETRIC;
                for (int b = 0; b < IPL_NUM_BANDS; ++b) rp.reverbTimes[b] = a->reverbTimes[b].load(std::memory_order_relaxed);
                rp.numChannels = 1;
                rp.irSize = s.irSize;
                float* rin[1] = {s.in.data()};
                float* rout[1] = {s.out.data()};
                IPLAudioBuffer rinBuf{1, static_cast<IPLint32>(frame), rin};
                IPLAudioBuffer routBuf{1, static_cast<IPLint32>(frame), rout};
                iplReflectionEffectApply(s.effect, &rp, &rinBuf, &routBuf, nullptr);
                std::copy(s.out.begin(), s.out.end(), left);
                std::copy(s.out.begin(), s.out.end(), right);
            } else {
                std::fill(s.stereo.begin(), s.stereo.end(), 0.0f);
            }
            // the sounds with reflections of their own
            if (sounds && sounds->mixBlock(blockStart, a->audioListener(), left, right)) active = true;
            s.ringing = active;
            if (s.readyCount + frame > readyFrames) {  // nobody takes the output (cannot happen while the engine mixes)
                s.readyRead = 0;
                s.readyCount = 0;
            }
            size_t write = (s.readyRead + s.readyCount) % readyFrames;
            for (uint32_t i = 0; i < frame; ++i) {
                s.ready[write * 2] = left[i];
                s.ready[write * 2 + 1] = right[i];
                if (++write == readyFrames) write = 0;
            }
            s.readyCount += frame;
        }
        s.cursor += frames;  // this block's sends begin here
        if (!s.ringing && s.readyCount == 0) return false;
        for (uint32_t i = 0; i < frames; ++i) {
            float l = 0.0f, r = 0.0f;
            if (s.readyCount > 0) {
                l = s.ready[s.readyRead * 2];
                r = s.ready[s.readyRead * 2 + 1];
                if (++s.readyRead == readyFrames) s.readyRead = 0;
                --s.readyCount;
            }
            out[i * 2] = l;
            out[i * 2 + 1] = r;
        }
        return true;
    }

    void update(const AcousticListener& listener) override {
        Acoustics* a = acoustics_.get();
        if (!a) return;
        if (a->pendingProbes) loadProbes(*a);
        const bool probesChange = a->pendingProbes || probesArrived(*a);
        const bool makeSounds = a->soundsWanted && !a->sounds && !a->soundsFailed;
        // structural changes when the reflection thread is not simulating (else next frame: it lets us go first then)
        const bool changes = a->pendingGeometry || probesChange || makeSounds || !a->pendingAdd.empty() || !a->pendingRemove.empty();
        const bool applied = changes && a->simulation.try_lock();
        if (applied) {
            if (a->pendingGeometry) applyGeometry(*a);
            for (auto& v : a->pendingRemove) {
                std::erase(a->simVoices, v);
                iplSourceRemove(v->source, a->simulator);
                iplSourceRelease(&v->source);
            }
            for (SteamAudioVoice* v : a->pendingAdd) {
                iplSourceAdd(v->sim()->source, a->simulator);
                a->voices.insert(v);
                a->simVoices.push_back(v->sim());
            }
            if (probesChange) applyProbes(*a);
            if (makeSounds) {
                a->sounds = SoundReflections::create(a->context, a->hrtf, a->audio, a->reflections, a->binauralReverb);
                a->soundsFailed = !a->sounds;
                if (!a->sounds) logWarn("steam audio: the reflections of sounds cannot start: they get the room's reverb");
                else if (a->scene) a->sounds->setScene(a->scene);
                if (a->sounds)
                    for (const ProbeSet& set : a->probeSets)
                        if (!set.details.sounds.empty()) a->sounds->addProbes(set.batch);
                a->soundsReady.store(a->sounds.get(), std::memory_order_release);
            }
            a->pendingRemove.clear();
            a->pendingAdd.clear();
            a->pendingGeometry = false;
            a->pendingProbes = false;
            iplSimulatorCommit(a->simulator);
            a->simulation.unlock();
        }
        {
            std::lock_guard lock(a->wake);
            a->listener = listener;
            a->mainWaits = changes && !applied;
        }
        if (applied) a->cv.notify_all();
        {
            std::lock_guard lock(a->listenerAudio);
            a->listenerSpace = coordinates(listener.position, listener.forward, listener.up);
        }
        if (!a->hasGeometry.load() || a->voices.empty()) return;
        // occlusion and transmission of every sound (cheap enough for the main thread)
        IPLSimulationSharedInputs shared{};
        shared.listener = coordinates(listener.position, listener.forward, listener.up);
        shared.numRays = a->reverbRays;
        shared.numBounces = a->reverbBounces;
        shared.duration = a->reverbDuration;
        shared.order = 1;
        shared.irradianceMinDistance = 1.0f;
        iplSimulatorSetSharedInputs(a->simulator, IPL_SIMULATIONFLAGS_DIRECT, &shared);
        iplSimulatorRunDirect(a->simulator);
        for (SteamAudioVoice* v : a->voices) v->takeResults();
    }

    std::string status() const override {
        const Acoustics* a = acoustics_.get();
        if (!a || !a->simulator) return "acoustics off";
        std::string s;
        if (!a->hasGeometry.load()) {
            s = "no acoustic geometry (open air)";
        } else {
            s = std::to_string(a->boxes) + (a->boxes == 1 ? " box" : " boxes");
            if (!a->meshes.empty())
                s += ", " + std::to_string(a->meshes.size()) + (a->meshes.size() == 1 ? " mesh (" : " meshes (") + std::to_string(a->triangles) + " triangles)";
        }
        if (const int probes = a->probes.load(); probes > 0) s += ", " + std::to_string(probes) + " probes";
        const char* baked = a->bakedReverb.load() ? "baked " : "";
        if (a->reverbValid.load() && a->convolution) {
            s += std::string(", ") + baked + "convolution reverb (order " + std::to_string(a->reverbOrder.load()) + ")";
        } else if (a->reverbValid.load()) {
            char buf[80];
            std::snprintf(buf, sizeof(buf), ", %sreverb %.2f / %.2f / %.2f s", baked, a->reverbTimes[0].load(), a->reverbTimes[1].load(), a->reverbTimes[2].load());
            s += buf;
        } else if (a->reverb && (a->hasGeometry.load() || a->probes.load() > 0)) {
            s += ", no reverb here";
        }
        if (a->pathingActive.load()) s += ", pathing";
        if (const int own = a->sounds ? a->sounds->inUse() : 0; own > 0) s += ", " + std::to_string(own) + (own == 1 ? " sound" : " sounds") + " with own reflections";
        const int waiting = a->sounds ? a->sounds->waiting() : 0, bakedSounds = a->sounds ? a->sounds->baked() : 0;
        if (waiting > 0 && bakedSounds > 0) s += " (" + std::to_string(waiting) + " waiting, " + std::to_string(bakedSounds) + " baked)";
        else if (waiting > 0) s += " (" + std::to_string(waiting) + " waiting)";
        else if (bakedSounds > 0) s += " (" + std::to_string(bakedSounds) + " baked)";
        return s;
    }

    void stop() override {
        stopAcoustics();
        if (hrtf_) iplHRTFRelease(&hrtf_);
        if (context_) iplContextRelease(&context_);
        hrtf_ = nullptr;
        context_ = nullptr;
    }

    std::unique_ptr<SpatialVoice> createVoice(uint32_t inputChannels) override {
        if (!context_ || !hrtf_) return nullptr;
        auto voice = std::make_unique<SteamAudioVoice>(context_, hrtf_, settings_, interpolation_, inputChannels, acoustics_);
        if (!voice->ok()) return nullptr;
        return voice;
    }

    // ---- baking (any thread; a context of its own, so it runs with or without the engine)
    bool bake(const AcousticBakeInput& input, AcousticBakeResult& result, const std::function<bool(float)>& progress, std::string* error) override {
        std::lock_guard bakeLock(bakeMutex_);  // Steam Audio bakes one thing at a time
        const AcousticBakeSettings& bs = input.settings;
        if (!bs.reverb && !bs.pathing && input.sounds.empty()) {
            if (error) *error = "nothing to bake: neither reverb nor pathing is on, and no sound has its reflections baked";
            return false;
        }
        struct Resources {
            IPLContext context = nullptr;
            IPLScene scene = nullptr;
            std::vector<IPLStaticMesh> meshes;
            IPLProbeArray array = nullptr;
            IPLProbeBatch batch = nullptr;
            IPLSerializedObject object = nullptr;
            ~Resources() {
                if (object) iplSerializedObjectRelease(&object);
                if (batch) iplProbeBatchRelease(&batch);
                if (array) iplProbeArrayRelease(&array);
                for (IPLStaticMesh& m : meshes) iplStaticMeshRelease(&m);
                if (scene) iplSceneRelease(&scene);
                if (context) iplContextRelease(&context);
            }
        } r;
        auto fail = [&](const char* why) {
            if (error) *error = why;
            return false;
        };
        IPLContextSettings cs{};
        cs.version = STEAMAUDIO_VERSION;
        cs.logCallback = phononLog;
        cs.simdLevel = IPL_SIMDLEVEL_AVX2;
        if (iplContextCreate(&cs, &r.context) != IPL_STATUS_SUCCESS) return fail("iplContextCreate failed");
        IPLSceneSettings sc{};
        sc.type = IPL_SCENETYPE_DEFAULT;
        if (iplSceneCreate(r.context, &sc, &r.scene) != IPL_STATUS_SUCCESS) return fail("iplSceneCreate failed");
        if (IPLStaticMesh m = boxesMesh(r.scene, input.boxes)) r.meshes.push_back(m);
        for (const AcousticMesh& mesh : input.meshes)
            if (IPLStaticMesh m = triangleMesh(r.scene, mesh)) r.meshes.push_back(m);
        if (r.meshes.empty()) return fail("there is no acoustic geometry to bake in (AcousticGeometry)");
        for (IPLStaticMesh m : r.meshes) iplStaticMeshAdd(m, r.scene);
        iplSceneCommit(r.scene);

        // probes over the floors inside the volume: a unit cube around the origin turned into the box
        const AcousticProbeVolume& v = input.volume;
        IPLProbeGenerationParams gp{};
        gp.type = IPL_PROBEGENERATIONTYPE_UNIFORMFLOOR;
        gp.spacing = std::max(0.25f, v.spacing);
        gp.height = std::max(0.1f, v.height);
        // (row-major: column c is the full extent along axis c, column 3 the center)
        const Vec3 columns[4] = {v.axes[0] * 2.0f, v.axes[1] * 2.0f, v.axes[2] * 2.0f, v.center};
        for (int c = 0; c < 4; ++c) {
            gp.transform.elements[0][c] = columns[c].x;
            gp.transform.elements[1][c] = columns[c].y;
            gp.transform.elements[2][c] = columns[c].z;
            gp.transform.elements[3][c] = c == 3 ? 1.0f : 0.0f;
        }
        if (iplProbeArrayCreate(r.context, &r.array) != IPL_STATUS_SUCCESS) return fail("iplProbeArrayCreate failed");
        if (input.floorProbes) iplProbeArrayGenerateProbes(r.array, r.scene, &gp);
        AcousticProbeDetails details;
        for (IPLint32 i = 0; i < iplProbeArrayGetNumProbes(r.array); ++i) {
            const IPLSphere s = iplProbeArrayGetProbe(r.array, i);
            details.probes.push_back({{s.center.x, s.center.y, s.center.z}, s.radius});
        }
        const size_t floor = details.probes.size();
        for (const AcousticProbePoint& p : input.probes)  // placed by hand
            if (p.radius > 0.0f && insideVolume(v, p.position)) details.probes.push_back(p);
        const int probes = static_cast<int>(details.probes.size());
        result.empty = probes <= 0;
        if (probes <= 0)
            return fail(input.floorProbes ? "no probe could be placed: the volume has no floor (acoustic geometry) inside it"
                                          : "no probe placed by hand (Acoustic Probe) is inside the volume");
        if (iplProbeBatchCreate(r.context, &r.batch) != IPL_STATUS_SUCCESS) return fail("iplProbeBatchCreate failed");
        if (floor > 0) iplProbeBatchAddProbeArray(r.batch, r.array);
        for (size_t i = floor; i < details.probes.size(); ++i) iplProbeBatchAddProbe(r.batch, {ipl(details.probes[i].position), details.probes[i].radius});
        // the sounds some probe here is near enough to
        const int soundOrder = std::clamp(bs.soundOrder, 1, 3);
        for (const AcousticSoundPoint& s : input.sounds) {
            const bool heard = std::any_of(details.probes.begin(), details.probes.end(),
                                           [&](const AcousticProbePoint& p) { return lengthSq(p.position - s.position) <= s.radius * s.radius; });
            if (heard) details.sounds.push_back({s, soundOrder});
        }
        iplProbeBatchCommit(r.batch);

        const int threads = bs.threads > 0 ? bs.threads : std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 1);
        const int order = std::clamp(bs.order, 1, 3);
        cancelled_ = false;
        BakeProgress state{&progress, r.context, 0.0f, 1.0f, &cancelled_, false, {}, 0.0f, 0.0f};
        // (the reverb and each sound take about as long: the same rays from every probe)
        const float reflectionBakes = (bs.reverb ? 1.0f : 0.0f) + static_cast<float>(details.sounds.size());
        const float bakeShare = 1.0f / (reflectionBakes + (bs.pathing ? 0.4f : 0.0f) + 1e-6f);
        const auto bakeReflections = [&](const IPLBakedDataIdentifier& layer, int flags, float simulated, float saved, int layerOrder) {
            IPLReflectionsBakeParams rp{};
            rp.scene = r.scene;
            rp.probeBatch = r.batch;
            rp.sceneType = IPL_SCENETYPE_DEFAULT;
            rp.identifier = layer;
            rp.bakeFlags = static_cast<IPLReflectionsBakeFlags>(flags);
            rp.numRays = std::clamp(bs.rays, 256, 65536);
            rp.numDiffuseSamples = 32;
            rp.numBounces = std::clamp(bs.bounces, 1, 128);
            rp.simulatedDuration = simulated;
            rp.savedDuration = saved;
            rp.order = layerOrder;
            rp.numThreads = threads;
            rp.irradianceMinDistance = 1.0f;
            rp.bakeBatchSize = 1;
            state.share = bakeShare;
            iplReflectionsBakerBake(r.context, &rp, bakeProgress, &state);
            state.from += bakeShare;
            return !cancelled_.load();
        };
        if (bs.reverb && !bakeReflections(reverbLayer(), IPL_REFLECTIONSBAKEFLAGS_BAKECONVOLUTION | IPL_REFLECTIONSBAKEFLAGS_BAKEPARAMETRIC,
                                          std::clamp(bs.duration * 2.0f, 0.5f, 10.0f),  // the decay is estimated from a longer response
                                          std::clamp(bs.duration, 0.1f, 4.0f), order))
            return fail("the bake was cancelled");
        const float echoes = std::max(0.05f, bs.soundDuration);
        for (const AcousticProbeDetails::Sound& s : details.sounds)
            if (!bakeReflections(soundLayer(s), IPL_REFLECTIONSBAKEFLAGS_BAKECONVOLUTION, echoes, echoes, soundOrder)) return fail("the bake was cancelled");
        if (bs.pathing) {
            IPLPathBakeParams pp{};
            pp.scene = r.scene;
            pp.probeBatch = r.batch;
            pp.identifier = pathingLayer();
            pp.numSamples = 4;
            pp.radius = 0.5f;
            pp.threshold = 0.1f;
            pp.visRange = std::max(1.0f, bs.visibilityRange);
            pp.pathRange = std::max(pp.visRange, bs.pathRange);
            pp.numThreads = threads;
            state.share = (1.0f - state.from) * 0.5f;
            state.last = 0.0f;
            state.pathing = true;
            iplPathBakerBake(r.context, &pp, bakeProgress, &state);
            if (cancelled_) return fail("the bake was cancelled");
        }
        IPLSerializedObjectSettings so{};
        if (iplSerializedObjectCreate(r.context, &so, &r.object) != IPL_STATUS_SUCCESS) return fail("iplSerializedObjectCreate failed");
        iplProbeBatchSave(r.batch, r.object);
        const uint64_t size = static_cast<uint64_t>(iplSerializedObjectGetSize(r.object));
        const IPLbyte* bytes = iplSerializedObjectGetData(r.object);
        if (!size || !bytes) return fail("the baked probes could not be saved");

        // me.audio's header (readAcousticProbeInfo), the batch's size and the batch, and what is in it
        std::vector<uint8_t>& out = result.data;
        out.clear();
        out.reserve(kProbeHeader + 8 + size);
        auto put = [&](const void* data, size_t n) { out.insert(out.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + n); };
        put("MEAC", 4);
        const uint32_t header[4] = {kProbeFileVersion, (bs.reverb ? 1u : 0u) | (bs.pathing ? 2u : 0u) | static_cast<uint32_t>(details.sounds.size()) << 8,
                                    static_cast<uint32_t>(order), static_cast<uint32_t>(probes)};
        put(header, sizeof(header));
        const float volume[14] = {v.center.x,  v.center.y,  v.center.z,  v.axes[0].x, v.axes[0].y, v.axes[0].z, v.axes[1].x,
                                  v.axes[1].y, v.axes[1].z, v.axes[2].x, v.axes[2].y, v.axes[2].z, gp.spacing, gp.height};
        put(volume, sizeof(volume));
        put(&size, 8);
        put(bytes, static_cast<size_t>(size));
        appendAcousticProbeDetails(out, details);
        result.probes = probes;
        result.summary = std::to_string(probes) + " probes" + acousticBakeContents(bs, details.sounds.size(), out.size());
        if (progress) progress(1.0f);
        return true;
    }

private:
    IPLContext context_ = nullptr;
    IPLHRTF hrtf_ = nullptr;
    IPLAudioSettings settings_{};
    IPLHRTFInterpolation interpolation_ = IPL_HRTFINTERPOLATION_NEAREST;
    std::shared_ptr<Acoustics> acoustics_;
    std::mutex bakeMutex_;
    std::atomic<bool> cancelled_{false};
};

}  // namespace

std::unique_ptr<Package> createSteamAudioPackage() { return std::make_unique<SteamAudioPackage>(); }

}  // namespace me

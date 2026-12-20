#pragma once
// Audio plugins: effects (sound in, sound out), instruments (notes in, sound out) and modulators (a value that
// moves). The effects me.audio ships with, the spatializers (the built-in panner, Steam Audio) and the effects a
// project's own package adds all register here, through the same calls; the editor builds a plugin's panel,
// automation lanes, its JSON and its description for AI assistants from what it says about itself.
//
// A minimal effect in a project package (Packages/<id>/Native, see the Packages page of the manual):
//
//   class Gain : public me::audio::AudioEffect {
//   public:
//       void prepare(uint32_t, uint32_t, uint32_t) override {}
//       void reset() override {}
//       void process(const me::audio::ProcessContext& c) override {
//           for (uint32_t ch = 0; ch < c.channels; ++ch)
//               for (uint32_t i = 0; i < c.frames; ++i) c.out[ch][i] = c.in[ch][i] * c.param(0, i);
//       }
//   };
//   const me::audio::ParamInfo kGainParams[] = {{"gain", "Gain", "x", 0.0f, 2.0f, 1.0f}};
//   const me::audio::PluginInfo kGainInfo{"com.studio.gain", "Gain", "Utility", 1, me::audio::PluginKind::Effect,
//                                         0, kGainParams, 1};
//   // in the package's constructor / destructor:
//   me::audio::registerPlugin({&kGainInfo, [] { return std::unique_ptr<me::audio::AudioEffect>(new Gain); }});
//   me::audio::unregisterPlugin("com.studio.gain");
//
// Rules of the audio thread (process()): no allocation, no lock, no I/O, no logging, no call into the engine.
// Everything a plugin needs memory for it allocates in prepare() (the control thread). Output that holds NaN or
// infinity is replaced by the plugin's input, the plugin is marked faulty and the engine logs it once.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/audio/SoundFile.h"
#include "me/audio/Spatializer.h"

namespace me::audio {

// Raised when the structures below change; a plugin built against another version is refused.
constexpr uint32_t kAudioPluginAbi = 1;

enum class PluginKind : uint8_t { Effect, Instrument, Modulator };

// How a parameter's range is laid out on its control: evenly, logarithmically (frequencies, times), or evenly
// in decibels.
enum class ParamScale : uint8_t { Linear, Log, Decibel };
enum class ParamType : uint8_t { Float, Toggle, Choice, Integer };

struct ParamInfo {
    const char* id;    // stable, in files and addresses: "frequency"
    const char* name;  // English UI text: "Frequency" (translated like every UI text)
    const char* unit;  // "Hz", "dB", "s", "ms", "%", "st", "x" or ""
    float min = 0.0f;
    float max = 1.0f;
    float defaultValue = 0.0f;
    ParamScale scale = ParamScale::Linear;
    ParamType type = ParamType::Float;
    const char* const* choices = nullptr;  // ParamType::Choice: `choiceCount` English names; the value is the index
    int choiceCount = 0;
    bool modulatable = true;          // automation, modulators and snapshots may move it
    float smoothingSeconds = 0.02f;   // how long a change takes to arrive (the engine ramps it)
    const char* group = nullptr;      // a heading on the generic panel ("Band 1")
};

enum PluginFlags : uint32_t {
    kPluginHasTail = 1u << 0,     // it keeps sounding after its input went silent (reverb, delay)
    kPluginHasLatency = 1u << 1,  // its output is late (look-ahead): latencyFrames() says by how much
    kPluginSidechain = 1u << 2,   // it takes a second input (a compressor keyed by another track or bus)
    kPluginSpatial = 1u << 3,     // it turns a source into stereo from the 3D scene (ProcessContext::spatial)
    kPluginMonoOnly = 1u << 4,    // its input must be mono
    kPluginStereoOnly = 1u << 5,  // it needs stereo (the chain is stereo from where it sits)
    kPluginHidden = 1u << 6,      // not offered in the editor's lists (the engine places it)
};

// A preset of a plugin: a name and the values it sets (by parameter id; the others go to their defaults).
struct PresetValue {
    const char* id;
    float value;
};
struct PluginPreset {
    const char* name;  // English UI text
    const PresetValue* values;
    int count;
};

struct PluginInfo {
    const char* id;        // "me.compressor", "com.studio.myfx"
    const char* name;      // "Compressor"
    const char* category;  // "Dynamics", "Filter", "Space", "Modulation", "Distortion", "Pitch", "Spatial", "Meter", "Utility"
    uint32_t version = 1;
    PluginKind kind = PluginKind::Effect;
    uint32_t flags = 0;
    const ParamInfo* params = nullptr;
    int paramCount = 0;
    const char* description = nullptr;  // one line for tooltips and assistants
    const PluginPreset* presets = nullptr;  // offered in the editor's device menu
    int presetCount = 0;
};

// Where the music is (instruments, tempo-synced effects). Without tempo: tempo 0 and positions in seconds.
struct Transport {
    double tempo = 0.0;      // beats per minute
    double beat = 0.0;       // beats since the event's start at the block's first frame
    int beatsPerBar = 4;
    double seconds = 0.0;    // timeline seconds at the block's first frame
    bool playing = true;
};

struct NoteEvent {
    uint32_t offset = 0;  // frame inside the block
    uint8_t key = 60;
    uint8_t velocity = 100;  // 0: note off
    uint16_t channel = 0;
};

// A parameter for one block: its value at the block's first frame and at its end (the engine ramps changes in a
// straight line; most of the time both are the same).
struct ParamValue {
    float start = 0.0f;
    float end = 0.0f;
    bool moving() const { return start != end; }
};

struct ProcessContext {
    const float* const* in = nullptr;  // planar, `channels` buffers of `frames` (effects; null for instruments)
    float* const* out = nullptr;       // planar, `outChannels` buffers (may be the same as `in`: process in place)
    uint32_t frames = 0;
    uint32_t channels = 2;
    uint32_t outChannels = 2;  // differs from `channels` only for spatial effects (1 or 2 in, 2 out)
    uint32_t sampleRate = 48000;
    const ParamValue* params = nullptr;  // one per ParamInfo
    const float* const* sidechain = nullptr;  // planar stereo key input, or null when nothing is routed to it
    const Transport* transport = nullptr;
    const NoteEvent* notes = nullptr;  // instruments: the notes of this block, in time order
    uint32_t noteCount = 0;
    const SpatialParams* spatial = nullptr;  // spatial effects

    // The parameter `index` at frame `i` of the block.
    float param(int index, uint32_t i) const {
        const ParamValue& p = params[index];
        return p.start == p.end || frames <= 1 ? p.end : p.start + (p.end - p.start) * static_cast<float>(i) / static_cast<float>(frames);
    }
};

class AudioEffect {
public:
    virtual ~AudioEffect() = default;
    // Control thread, before any process() and whenever the format changes: allocate here.
    virtual void prepare(uint32_t sampleRate, uint32_t maxFrames, uint32_t channels) = 0;
    // Control thread: forget what sounded (an instance that comes back after being virtual starts clean).
    virtual void reset() = 0;
    // Audio thread.
    virtual void process(const ProcessContext& context) = 0;
    // Frames it keeps sounding after its input went silent (kPluginHasTail), and how late its output is.
    virtual uint32_t tailFrames() const { return 0; }
    virtual uint32_t latencyFrames() const { return 0; }
    // Settings that are not parameters (an impulse response file, a sample map): JSON of its own, kept in the
    // file next to the parameters. Control thread.
    virtual bool saveState(nlohmann::json& /*out*/) const { return false; }
    virtual bool loadState(const nlohmann::json& /*in*/) { return true; }
    // Any thread: a number for the editor's panel to show (gain reduction in dB, the level of a meter), by index.
    virtual float readout(int /*index*/) const { return 0.0f; }
    // Any thread: it still has sound of its own to give though its input went silent (a room's reverb that is not
    // a fixed tail). The engine keeps its instance alive until this is false.
    virtual bool ringing() const { return false; }
    // Spatial effects, main thread, every frame the sound plays: the same view the audio thread will get (a
    // spatializer that simulates acoustics sets up its source here).
    virtual void spatialUpdate(const SpatialParams& /*params*/) {}
    // Optional, audio thread: the same as process() on interleaved buffers (`in`: context.channels, `out`:
    // context.outChannels; context.in / out are unused). A chain that is only this effect (and the fader) uses it
    // to save copying; return false when it is not supported.
    virtual bool processInterleaved(const ProcessContext& /*context*/, const float* /*in*/, float* /*out*/) { return false; }
};

struct PluginFactory {
    const PluginInfo* info = nullptr;
    std::unique_ptr<AudioEffect> (*create)() = nullptr;
};

// Registers a plugin (any thread; usually a package's constructor). False when `abi` is not this header's, the
// info is incomplete or the id is taken (the first one stays).
bool registerPlugin(const PluginFactory& factory, uint32_t abi = kAudioPluginAbi);
void unregisterPlugin(const char* id);
// The plugin with this id, or null.
const PluginFactory* findPlugin(const std::string& id);
// Every registered plugin (a copy: plugins may come and go while it is used).
std::vector<PluginFactory> plugins();
// A plugin as JSON, for tools and assistants: id, name, kind, category, description, flags, parameters (id, name,
// unit, min, max, default, scale, type, choices, group, modulatable) and preset names.
void describePlugin(const PluginInfo& info, nlohmann::json& out);
// Changes whenever a plugin is registered or unregistered.
uint64_t pluginRevision();

// The index of the parameter `id` in `info`, or -1.
int paramIndex(const PluginInfo& info, const std::string& id);

// A sound of the project (Audio/Sources) decoded at `sampleRate`, for a plugin's state that names one (an impulse
// response, a sampler's zones): through the active asset database and the engine's cache. Control thread
// (prepare / loadState). Null when it cannot be read.
std::shared_ptr<SoundData> loadPluginSound(uint64_t sound, uint32_t sampleRate);

}  // namespace me::audio

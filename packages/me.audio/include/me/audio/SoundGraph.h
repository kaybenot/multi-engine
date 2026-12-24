#pragma once
// Sounds made by a graph (*.soundgraph under Audio/Sources, docs/design/audio-graphs.md): oscillators, noise, plucked
// strings, struck bodies, envelopes, filters, formulas, grains of recordings and every effect plugin, wired together.
// The file is an audio asset like a recording: clips, samplers and impulse responses use it, the engine renders it
// when it is first needed (decodeSoundFile), and a game build ships the rendered sound. The same graph plays as an
// instrument (the plugin "me.soundgraph"): each key is a voice of its own.
//
//   {"version": 1, "length": 0.8, "channels": 1, "nodes": [
//     {"id": "body", "type": "osc", "params": {"shape": "Sine"}, "in": {"freq": "drop"}},
//     {"id": "drop", "type": "sweep", "params": {"from": 220, "to": 45, "time": 0.12}},
//     {"id": "amp",  "type": "env", "params": {"decay": 0.4, "sustain": 0}},
//     {"id": "vca",  "type": "multiply", "in": {"a": "body", "b": "amp"}},
//     {"id": "out",  "type": "output", "in": {"in": "vca"}}]}
//
// Signals run at the sample rate. Every node has one output. What an input gets is the sum of its links, each times its
// gain; a parameter that is wired takes that sum instead of its own value. A loop of nodes must go through a "delay".
// Frequencies are meant at the graph's root key: played as an instrument, the nodes that follow the key transpose.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/audio/Plugin.h"
#include "me/audio/SoundFile.h"
#include "me/core/Curve.h"

namespace me::audio {

inline constexpr const char* kSoundGraphExtension = ".soundgraph";

// ---- the catalogue of nodes
struct SoundNodeInput {
    const char* id;
    const char* name;  // English UI text
};
enum SoundNodeFlags : uint32_t {
    kNodeFormula = 1u << 0,  // SoundNode::text is a formula (formulaHelp())
    kNodeSound = 1u << 1,    // SoundNode::sound names a sound of the project
    kNodePoints = 1u << 2,   // it has a curve (SoundNode::curve)
    kNodeEffect = 1u << 3,   // SoundNode::text is an effect plugin's id, whose parameters it has
    kNodeMacro = 1u << 4,    // SoundNode::text is the name of a macro of the graph
    kNodeStereo = 1u << 5,   // its output is stereo whatever comes in
    kNodeMono = 1u << 6,     // its output is mono whatever comes in
    kNodeBreaksLoop = 1u << 7,  // a loop of nodes may go through it
};
struct SoundNodeInfo {
    const char* type;      // "osc"
    const char* name;      // "Oscillator"
    const char* category;  // "Sources", "Envelopes and modulation", "Math", "Filters", "Shaping", "Space", "Output"
    const char* description;
    const SoundNodeInput* inputs = nullptr;  // sounds it takes; parameters are inputs too (ParamInfo::modulatable)
    int inputCount = 0;
    const ParamInfo* params = nullptr;
    int paramCount = 0;
    uint32_t flags = 0;
};
const std::vector<SoundNodeInfo>& soundNodeTypes();
const SoundNodeInfo* findSoundNode(std::string_view type);
// The node types as JSON for tools and assistants.
void describeSoundNodes(nlohmann::json& out);
// The names a formula knows, one line each ("sin(x)", "t: seconds since the start").
const std::vector<std::pair<std::string, std::string>>& formulaHelp();

// ---- the file
struct SoundLink {
    std::string from;  // a node
    float gain = 1.0f;
};
struct SoundNode {
    std::string id;
    std::string type;
    std::vector<std::pair<std::string, float>> params;                   // missing: the default
    std::vector<std::pair<std::string, std::vector<SoundLink>>> inputs;  // by input or parameter id
    std::string text;                                                    // formula, effect plugin or macro name
    AssetId sound = 0;
    Curve curve;               // over seconds
    float x = 0.0f, y = 0.0f;  // its place on the editor's canvas

    float param(std::string_view id, float fallback) const;
    void setParam(std::string_view id, float value);
    const std::vector<SoundLink>* links(std::string_view input) const;  // null: nothing wired
    std::vector<SoundLink>& wire(std::string_view input);               // the input's links, made when it has none
    // The parameters it has: its type's, or those of its effect plugin.
    std::vector<ParamInfo> paramInfos() const;
};
// A value of the graph that the editor, a preset or an instrument track's automation sets ("Size", "Wetness").
struct SoundMacro {
    std::string name;
    float min = 0.0f, max = 1.0f, value = 0.5f;
};

struct SoundGraphDesc {
    float length = 1.0f;     // seconds; 0: until it is silent (at most 30 s)
    int channels = 1;        // 1 or 2
    uint32_t seed = 1;       // noise and random nodes: another seed is another take of the same sound
    int rootKey = 69;        // the key its frequencies are written for (69 = A4)
    float hold = 0.0f;       // seconds the key is held in a render, then envelopes go to their release (0: to the end)
    bool loop = false;       // the end is blended into the start: a seamless loop
    float loopFade = 0.25f;  // seconds of that blend
    bool normalize = true;   // the loudest sample ends at `peakDb`
    float peakDb = -1.0f;
    float fadeOut = 0.005f;  // seconds at the end (not for a loop)
    int oversample = 2;      // 1, 2 or 4: rendered at a multiple of the rate (less aliasing of drive, FM, formulas)
    std::vector<SoundMacro> macros;
    std::vector<SoundNode> nodes;

    SoundNode* find(std::string_view id);
    const SoundNode* find(std::string_view id) const;
    // A new node of a type with an id of its own ("osc1"); its place is the caller's.
    SoundNode& add(std::string_view type);
    void remove(std::string_view id);
    // Whether the sound of `from` reaches `to` without passing a node that may close a loop.
    bool reaches(std::string_view from, std::string_view to) const;
    // Wires a node into an input; false when it would close a loop, or names nothing.
    bool link(std::string_view from, std::string_view to, std::string_view input, float gain = 1.0f);
    // Places nodes without a place, left to right.
    void layout(bool all = false);
    std::vector<AssetId> sounds() const;

    nlohmann::json toJson() const;
    static SoundGraphDesc fromJson(const nlohmann::json& j);
    // A graph to start from: an oscillator with an envelope.
    static SoundGraphDesc starter();
};
bool readSoundGraph(const std::filesystem::path& file, SoundGraphDesc& out, std::string* error = nullptr);
bool writeSoundGraph(const std::filesystem::path& file, const SoundGraphDesc& desc, std::string* error = nullptr);
// Ready-made graphs (kick, laser, wind, ...), each a JSON graph with a name and a category.
struct SoundGraphPreset {
    const char* name;
    const char* category;
    const char* json;
};
const std::vector<SoundGraphPreset>& soundGraphPresets();

// ---- running it
// What is wrong with a graph (it still runs without the parts named).
struct SoundGraphIssue {
    std::string node;  // "" the graph
    std::string text;
};
// The decoded sound of an asset for "sample" and "grains" nodes, or null.
using SoundLoader = std::function<std::shared_ptr<const SoundData>(AssetId sound, uint32_t sampleRate)>;

// A graph made ready to run at a sample rate: checked, ordered, its sounds loaded. Shared by the voices that play it.
class SoundGraphProgram {
public:
    static std::shared_ptr<const SoundGraphProgram> build(const SoundGraphDesc& desc, uint32_t sampleRate, const SoundLoader& loader,
                                                          std::vector<SoundGraphIssue>* issues = nullptr);
    ~SoundGraphProgram();
    struct Impl;
    const Impl& impl() const { return *impl_; }

private:
    SoundGraphProgram();
    std::unique_ptr<Impl> impl_;
};

// One voice of a program. Made on the control thread; start(), release() and process() allocate nothing.
class SoundGraphVoice {
public:
    explicit SoundGraphVoice(std::shared_ptr<const SoundGraphProgram> program);
    ~SoundGraphVoice();
    // `variation`: added to the graph's seed (each note of an instrument its own noise).
    void start(int key, float velocity, uint32_t variation = 0);
    void release();
    void setMacro(int index, float value);
    // Adds the next `frames` samples, times `gain`, to `left` and `right`.
    void process(float* left, float* right, uint32_t frames, float gain = 1.0f);
    // The loudest sample of a node's output since the last call (the editor's canvas shows it).
    float takePeak(int node);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The whole sound. Null when it has no output.
std::shared_ptr<SoundData> renderSoundGraph(const SoundGraphDesc& desc, uint32_t sampleRate, const SoundLoader& loader = nullptr,
                                            std::vector<SoundGraphIssue>* issues = nullptr);

// Where the sounds that "sample" nodes name are: decoding threads have no asset database. The main thread shares it
// (the engine does when an event plays a graph, the editor and builds before they render one).
void shareSoundPaths(const AssetDatabase& assets);
void shareSoundPath(AssetId sound, const std::filesystem::path& file);
// The loader that reads them (what decodeSoundFile uses for a .soundgraph).
SoundLoader sharedSoundLoader();

// ---- measuring: what a sound is like in numbers (for assistants, who cannot listen)
struct SoundAnalysis {
    float seconds = 0.0f;
    float peakDb = -120.0f, rmsDb = -120.0f;
    float loudness = -120.0f;     // LUFS
    float attack = 0.0f;          // seconds to its loudest moment
    float decay20 = 0.0f;         // seconds from there until it is 20 dB quieter (to its end when it never is)
    float centroid = 0.0f;        // Hz: how bright it is
    float pitch = 0.0f;           // Hz: its fundamental where it is loudest, 0: noise
    float noisiness = 0.0f;       // 0 a tone .. 1 noise (spectral flatness)
    float width = 0.0f;           // 0 mono .. 1 the channels have nothing in common
    float loopSeam = 0.0f;        // the step from the last sample to the first (linear)
    std::vector<float> envelopeDb;   // the level of 16 equal parts
    std::vector<float> centroids;    // the brightness of each
    std::vector<std::pair<float, float>> bandsDb;  // centre (Hz), level of the octaves from 31 Hz to 16 kHz
    nlohmann::json toJson() const;
};
SoundAnalysis analyzeSound(const SoundData& sound);

}  // namespace me::audio

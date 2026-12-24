#pragma once
// The nodes of a sound graph as they run (me/audio/SoundGraph.h): each a kernel that works a block at a time on its
// inputs' and parameters' buffers. Kernels are made on the control thread; reset() and process() do not allocate.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "me/audio/SoundGraph.h"

namespace me::audio {

constexpr uint32_t kSoundBlock = 32;  // samples per block: the least delay of a loop, the step of slow parameters

// What a voice plays.
struct SoundNote {
    int key = 69;
    float hz = 440.0f;     // the key's frequency
    float ratio = 1.0f;    // the key against the graph's root key
    float velocity = 1.0f;
    uint32_t seed = 1;
    const float* macros = nullptr;  // in the macros' own units
};

struct SoundSignal {
    const float* l = nullptr;  // null: nothing is wired
    const float* r = nullptr;  // the same as l when mono
};

struct SoundBlock {
    uint32_t frames = 0;
    float rate = 48000.0f;
    uint64_t at = 0;            // frames since the voice started
    const float* gate = nullptr;  // 1 while the key is down
    const SoundSignal* in = nullptr;
    const float* const* params = nullptr;  // per parameter a value per frame
    float* l = nullptr;
    float* r = nullptr;  // null: a mono node
    const SoundNote* note = nullptr;
};

class SoundKernel {
public:
    virtual ~SoundKernel() = default;
    virtual void reset(const SoundNote& note) = 0;
    virtual void process(const SoundBlock& b) = 0;
    // A node that closes loops: its inputs of this block, once every node has run.
    virtual void feed(const SoundBlock&) {}
};

struct SoundKernelSetup {
    float rate = 48000.0f;
    bool stereo = false;  // its output is stereo
    uint32_t id = 0;      // a number of its own for its random values
    std::shared_ptr<const SoundData> sound;
    int macro = -1;
    std::string* error = nullptr;  // what it cannot do (a formula that does not parse)
};
// Null for a type without a kernel ("output") or when it cannot be made.
std::unique_ptr<SoundKernel> makeSoundKernel(const SoundNode& node, const SoundKernelSetup& setup);

struct SoundRandom {
    uint32_t s = 1;
    void seed(uint32_t a, uint32_t b) {
        s = a * 2654435761u ^ (b + 0x9e3779b9u) * 2246822519u;
        s ^= s >> 15;
        if (!s) s = 1;
        next();
        next();
    }
    uint32_t next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    float bipolar() { return static_cast<float>(static_cast<int32_t>(next())) * (1.0f / 2147483648.0f); }
    float unit() { return static_cast<float>(next() >> 8) * (1.0f / 16777216.0f); }
};

}  // namespace me::audio

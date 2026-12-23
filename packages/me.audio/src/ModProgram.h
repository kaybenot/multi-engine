#pragma once
// The modulations of one playing instance, resolved (me/audio/Modulation.h): targets as indexes into the
// instance's node and chains, sources with their running state. Built on the control thread when the instance is
// made real and again when its event changes (the audio thread then takes the new one over and carries the state of
// sources with the same id, so an LFO does not jump while its rate is dragged). The audio thread evaluates it once
// per block; the control thread only writes each target's `control` offset (curves against parameters).
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "me/audio/AudioEvent.h"
#include "me/audio/Modulation.h"

namespace me::audio {

class ModProgram {
public:
    struct Target {
        ModTargetKind kind = ModTargetKind::None;
        int track = -1;    // TrackVolume / TrackPitch, or the chain of a Param (-1: the event's; a clip's: its strip, AudioEventDesc::stripOf)
        int element = -1;  // Param: the element's index in its chain (as EffectChain::find gives it)
        int param = -1;    // Param: the parameter's index
        ModUnit unit = ModUnit::Range;
        float min = 0.0f, max = 1.0f;
        float random = 0.0f;  // the sum of its random sources, drawn when the program was built
        int firstSource = 0, sourceCount = 0;  // audio sources (Time, Lfo, Envelope, Follower)
        std::vector<int> curves;                // control thread: its curves against parameters (indexes into the event's modulations)
        std::atomic<float> control{0.0f};       // control thread: the sum of its curves against parameters
        float value = 0.0f;                     // audio thread: the offset this block (all sources)
        bool hasAudio = false;
    };
    struct Source {
        std::string id;
        Modulation m;     // a copy (rates, shapes, curves)
        double phase = 0.0;  // LFO
        float held = 0.0f;   // sample and hold
        float env = 0.0f;    // envelope: its value; follower: the level followed (0..1)
        float releaseFrom = 0.0f;
        bool releasedSeen = false;
        int followTrack = -1;                         // a track of the event, or
        const std::atomic<float>* followBus = nullptr;  // a bus's level (linear RMS)
        int carryFrom = -1;  // the source of the program it replaces with the same id (state carried over)
    };
    // What the audio thread knows of the instance this block.
    struct Clock {
        double timeline = 0.0;      // seconds on the event's timeline at the block's start
        double sinceStart = 0.0;    // seconds since the instance started
        double sinceRelease = -1.0; // seconds since it was released (< 0: not released)
        double blockSeconds = 0.0;
        double tempo = 0.0;         // beats per minute (0: none; synced LFOs use their rate)
        const float* trackLevels = nullptr;  // per track, linear RMS of the last block
    };

    // Resolves `desc`'s modulations against the chains the instance has (`chainOf(track)`: the chain of a track,
    // -1 the event's; its element ids). Random sources are drawn from `seed`. Targets without any source are left
    // out; so are orphaned ones (their track or effect is gone).
    using ElementIndex = int (*)(int track, const std::string& element, const void* user);
    static std::unique_ptr<ModProgram> build(const AudioEventDesc& desc, uint32_t seed, ElementIndex elementIndex, const void* user,
                                             const ModProgram* previous);

    std::deque<Target>& targets() { return targets_; }
    const std::deque<Target>& targets() const { return targets_; }
    bool empty() const { return targets_.empty(); }
    // tracks whose level a follower listens to
    const std::vector<uint8_t>& followedTracks() const { return followedTracks_; }

    // Audio thread: the state of sources carried from `old` (the program this one replaces).
    void carry(const ModProgram& old);
    // Audio thread: every target's offset for this block.
    void run(const Clock& clock);

private:
    std::deque<Target> targets_;  // (atomics: never moved)
    std::vector<Source> sources_;
    std::vector<uint8_t> followedTracks_;
    uint32_t noise_ = 1;  // sample and hold
};

namespace detail {
// A bus's level as modulation followers read it: one slot per bus name for the process's life (the strip writes
// it every block, linear RMS). Control thread for the lookup.
std::atomic<float>* busLevelSlot(const std::string& bus);
}  // namespace detail

}  // namespace me::audio

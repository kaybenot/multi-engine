#pragma once
// The page's speakers, for the web build (docs/design/web-builds.md, "Sound"). A browser has no audio thread the engine
// could mix on (no shared memory), so the engine mixes ahead on the page's thread and the browser's audio thread
// (an AudioWorklet) plays what it was sent:
//
//   feed (the game's frame, and a timer between frames): wanted() frames -> write() -> [the worklet's queue] -> speakers
//
// How far ahead (the lead) follows the page: a little more than the longest time between two feeds, so a game at
// 60 frames a second hears its sounds after some 30 ms and a slow one later, but without gaps.
//
// Browsers keep a page silent until the player presses a key or clicks: until then state() is Locked, and the engine
// lets its time pass without anyone hearing it.
//
// In the build with threads the timer is a thread of its own, so the sound does not depend on the game's frames.
#include <atomic>
#include <cstdint>
#include <thread>

namespace me::audio {

class WebOutput {
public:
    enum class State {
        Locked,   // waiting for the player's first key or click (or for the worklet to load)
        Playing,
        Stopped,  // paused, or the page is hidden: the engine's time stands still
    };

    WebOutput() = default;
    ~WebOutput() { close(); }
    WebOutput(const WebOutput&) = delete;
    WebOutput& operator=(const WebOutput&) = delete;

    // Opens the output and returns its sample rate; 0 when the page cannot play sound. `timer(user)` is called between
    // the game's frames, whenever the page's thread is free (about every 10 ms); with threads from another thread, for
    // which close() waits: it must not wait for a lock the caller of close() holds.
    uint32_t open(uint32_t sampleRate, uint32_t blockFrames, float maxLeadSeconds, void (*timer)(void*), void* user);
    void close();
    bool isOpen() const { return rate_ != 0; }

    State state() const;
    void pause(bool paused);

    // Frames to mix now. Call it at every feed (`now`: seconds of a steady clock).
    uint32_t wanted(double now);
    void write(const float* stereo, uint32_t frames);

    double latency() const;       // seconds from write() to the speakers
    uint64_t missedBlocks() const { return missed_; }  // reports of the worklet in which it had run out of sound

private:
    uint32_t rate_ = 0;
    double minLead_ = 0.0, maxLead_ = 0.0, lead_ = 0.0;  // seconds
    double lastFeed_ = -1.0;
    uint64_t missed_ = 0;
    int missedFrames_ = 0;
    int interval_ = 0;
    std::thread feeder_;  // with threads: calls `timer` instead of the interval
    std::atomic<bool> quit_{false};
};

}  // namespace me::audio

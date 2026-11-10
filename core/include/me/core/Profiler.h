#pragma once
// Profiling scopes for the whole engine (and modules, and C# through the native API).
//
//   void ServerHost::tick() {
//       ME_PROFILE_SCOPE("Server tick");
//       ...
//       ME_PROFILE_COUNTER("Entities", world_.entityCount());
//   }
//
// Frames: every main loop marks the start of its frames with ME_PROFILE_FRAME("Editor") /
// ("Server") / ("Client"). A recording uses one of these tracks to cut the timeline into frames
// (the editor's frames contain the play-mode server ticks and client updates).
//
// The data goes to a Sink, which the profiler module (modules/profiler) installs while it is
// recording. Without a sink - profiler module disabled, or not recording - a scope costs one
// predictable branch on a global pointer, nothing else. Define ME_PROFILING=0 to compile the
// scopes out completely.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#ifndef ME_PROFILING
#define ME_PROFILING 1
#endif

namespace me::profiling {

class Sink {
public:
    virtual ~Sink() = default;
    // `name` must stay valid for the whole program: a string literal or intern()ed.
    virtual void begin(const char* name) = 0;
    virtual void end() = 0;
    virtual void counter(const char* name, double value) = 0;
    // A main loop starts a new frame of `track` (string literal).
    virtual void frame(const char* track) = 0;
};

// Starting / stopping a recording from game code or a runtime (F9 in the game client,
// --profile on the dedicated server). Provided by the profiler module while it is enabled.
class Controller {
public:
    virtual ~Controller() = default;
    virtual bool recording() const = 0;
    // Frames are cut by `frameTrack`; at most `maxFrames` of the newest are kept.
    virtual void start(const char* frameTrack, uint32_t maxFrames) = 0;
    // Stops and writes the recording (.meprof, open it in the editor's Profiler window).
    virtual bool stop(const std::filesystem::path& file, std::string* error) = 0;
};
Controller* controller();  // nullptr: the profiler module is not enabled
void setController(Controller* controller);

// The current sink (nullptr = profiling off). Not inline: the sink lives in the core library
// and is shared by every package library (Export.h).
Sink* sink();
void setSink(Sink* sink);  // nullptr = profiling off

// A copy of `name` that lives until the process ends (the same text gives the same pointer).
const char* intern(std::string_view name);

class Scope {
public:
    explicit Scope(const char* name) : sink_(sink()) {
        if (sink_) sink_->begin(name);
    }
    ~Scope() {
        if (sink_) sink_->end();
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Sink* sink_;
};

inline void counter(const char* name, double value) {
    if (Sink* s = sink()) s->counter(name, value);
}

inline void frame(const char* track) {
    if (Sink* s = sink()) s->frame(track);
}

}  // namespace me::profiling

#define ME_PROFILE_CONCAT_(a, b) a##b
#define ME_PROFILE_CONCAT(a, b) ME_PROFILE_CONCAT_(a, b)
#if ME_PROFILING
#define ME_PROFILE_SCOPE(name) ::me::profiling::Scope ME_PROFILE_CONCAT(meProfileScope_, __LINE__)(name)
#define ME_PROFILE_FUNCTION() ME_PROFILE_SCOPE(__func__)
#define ME_PROFILE_COUNTER(name, value) ::me::profiling::counter(name, static_cast<double>(value))
#define ME_PROFILE_FRAME(track) ::me::profiling::frame(track)
#else
#define ME_PROFILE_SCOPE(name) ((void)0)
#define ME_PROFILE_FUNCTION() ((void)0)
#define ME_PROFILE_COUNTER(name, value) ((void)0)
#define ME_PROFILE_FRAME(track) ((void)0)
#endif

#pragma once
// Profiling zones for the whole engine and its packages.
//
//   void ServerHost::tick() {
//       ME_PROFILE_SCOPE("Server tick");
//       ...
//       ME_PROFILE_COUNTER("Entities", world_.entityCount());
//   }
//   void AssetDatabase::load(const Path& file) {
//       ME_PROFILE_SCOPE_TEXT("Load asset", file.filename().string());   // the text shows in the profiler
//   }
//   void Query::run() {
//       ME_PROFILE_SCOPE_VALUE("Query", matched);                          // a number with the zone
//   }
//   void Frame::waitForGpu() {
//       ME_PROFILE_WAIT("Wait for GPU");   // drawn as waiting: is the frame bound by the CPU or the GPU?
//   }
//
// Every zone made by the macros has a static description (name, file, line, function, flags)
// built at compile time: the profiler shows where a zone is and opens the file. Without a recording
// a zone costs one predictable branch on a global pointer, nothing else (no strings, no lookups).
// Define ME_PROFILING=0 to compile the zones out completely.
//
// Frames: every main loop marks the start of its frames with ME_PROFILE_FRAME("Editor") /
// ("Server") / ("Client"). A recording uses one of these tracks to cut the timeline into frames
// (the editor's frames contain the play-mode server ticks and client updates).
//
// The data goes to the receivers of zones (Sink): the profiler package's recorder while it records,
// the game's performance watches (MultiEngine.Performance.Watch) while there are any. With one
// receiver it gets the zones directly; with more, a router passes each zone to all of them.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <source_location>
#include <string>
#include <string_view>

#ifndef ME_PROFILING
#define ME_PROFILING 1
#endif

namespace me::profiling {

namespace zone_flag {
inline constexpr uint32_t Wait = 1;  ///< time spent waiting (GPU, vsync, a lock): shown apart from work
}

/// Where a zone is in the code. Made once per zone site at compile time (static, constant
/// initialized; C# zones: once per site at run time): zones pass a pointer to it. `name` null: the
/// function's name.
struct ZoneDesc {
    const char* name = nullptr;
    const char* file = nullptr;
    const char* function = nullptr;
    uint32_t line = 0;
    uint32_t color = 0;  ///< 0xRRGGBBAA, 0 = from the name
    uint32_t flags = 0;  ///< zone_flag
};
/// A zone site made at run time (C# zones): one description per (name, file, line), kept for the
/// whole program. All texts are copied.
const ZoneDesc* zoneSite(std::string_view name, std::string_view file, uint32_t line, std::string_view function, uint32_t flags = 0);

/// What a GPU zone is: a render graph pass, a labelled group of commands inside one, or a group of
/// passes the renderer declared (RenderGraph::beginGroup: its span).
enum class GpuZoneKind : uint8_t { Pass, Label, Group };

/// A span of GPU work on the CPU's clock: a render graph pass, a labelled group of commands inside
/// one (cascades, atlas tiles, VFX systems), or a group of passes ("Post-processing", "Bloom"). Sent
/// by the renderer while gpuTimeline() is on.
struct GpuZone {
    const char* name = "";   ///< interned
    const char* track = "";  ///< the graph's label ("Game", "Scene view"), interned
    uint16_t depth = 0;      ///< row: groups of passes first (0..), then the pass, then labels inside it
    int64_t start = 0;       ///< std::chrono::steady_clock, ns since its epoch
    int64_t end = 0;
    GpuZoneKind kind = GpuZoneKind::Pass;
};

class Sink {
public:
    virtual ~Sink() = default;
    /// A zone of a site described at compile time (the macros).
    virtual void begin(const ZoneDesc* zone) = 0;
    /// A zone with a name only (C#, names made at run time). `name` must stay valid for the whole
    /// program: a string literal or intern()ed.
    virtual void begin(const char* name) = 0;
    virtual void end() = 0;
    /// Adds a text / a number to the innermost open zone of this thread (copied when needed).
    virtual void arg(std::string_view text) { (void)text; }
    virtual void arg(double value) { (void)value; }
    /// Managed (C#) bytes allocated inside the innermost open zone of this thread.
    virtual void alloc(int64_t bytes) { (void)bytes; }
    virtual void counter(const char* name, double value) = 0;
    /// A main loop starts a new frame of `track` (string literal).
    virtual void frame(const char* track) = 0;
    /// GPU work, arriving a few frames after it was recorded (the GPU's results come late).
    virtual void gpu(const GpuZone& zone) { (void)zone; }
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

/// The receiver zones go to now (nullptr = no one listens: zones cost one branch). Not inline: it
/// lives in the core library and is shared by every package library (Export.h).
Sink* sink();
/// Adds / removes a receiver of zones (the recorder, performance watches). Several can listen at
/// once; each sees every zone.
void addReceiver(Sink* receiver);
void removeReceiver(Sink* receiver);
bool hasReceiver(Sink* receiver);

/// A copy of `name` that lives until the process ends (the same text gives the same pointer).
const char* intern(std::string_view name);
/// A short readable name of a zone site: its name, or the function's name without the return type,
/// calling convention and parameters ("me::render::SceneRenderer::render"). Interned.
const char* zoneName(const ZoneDesc* zone);

/// The recorder wants GPU zones: renderers then time their passes' label groups too and send every
/// measured pass and group (gpuZone). Off: passes are timed as always (statistics), nothing is sent.
bool gpuTimeline();
void setGpuTimeline(bool on);
/// How GPU times are put on the CPU's clock ("calibrated timestamps", "estimated from submits"), shown
/// with the GPU track. Set by the graphics backend.
const char* gpuClockNote();
void setGpuClockNote(const char* note);  // a string literal

/// Names the calling thread (debuggers, crash dumps, the profiler's lanes). Call once per thread at
/// its start: "Main", "Jobs 3", "Audio", "Asset loader".
void setThreadName(const char* name);
/// The name the calling thread was given, or nullptr.
const char* threadName();
/// The operating system's id of the calling thread.
uint64_t currentThreadId();
/// The engine's named threads (setThreadName), alive now: the profiler's sampler reads their call
/// stacks. `handle`: a Windows thread handle (suspend, get context), null elsewhere.
struct ThreadEntry {
    uint64_t id = 0;
    void* handle = nullptr;
    const char* name = nullptr;
};
void forEachThread(void (*fn)(const ThreadEntry& thread, void* user), void* user);

class Scope {
public:
    explicit Scope(const ZoneDesc* zone) : sink_(sink()) {
        if (sink_) sink_->begin(zone);
    }
    explicit Scope(const char* name) : sink_(sink()) {
        if (sink_) sink_->begin(name);
    }
    ~Scope() {
        if (sink_) sink_->end();
    }
    void arg(std::string_view text) const {
        if (sink_) sink_->arg(text);
    }
    void arg(double value) const {
        if (sink_) sink_->arg(value);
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

inline void gpuZone(const GpuZone& zone) {
    if (Sink* s = sink()) s->gpu(zone);
}

}  // namespace me::profiling

#define ME_PROFILE_CONCAT_(a, b) a##b
#define ME_PROFILE_CONCAT(a, b) ME_PROFILE_CONCAT_(a, b)
#if ME_PROFILING
#define ME_PROFILE_ZONE_(var, name, flags)                                                                           \
    static constexpr ::me::profiling::ZoneDesc ME_PROFILE_CONCAT(var, Desc){                                         \
        name, std::source_location::current().file_name(), std::source_location::current().function_name(),           \
        std::source_location::current().line(), 0, flags};                                                           \
    ::me::profiling::Scope var(&ME_PROFILE_CONCAT(var, Desc))
/// A zone until the end of the scope. `name`: a string literal.
#define ME_PROFILE_SCOPE(name) ME_PROFILE_ZONE_(ME_PROFILE_CONCAT(meProfileScope_, __LINE__), name, 0)
/// A zone named after the function.
#define ME_PROFILE_FUNCTION() ME_PROFILE_ZONE_(ME_PROFILE_CONCAT(meProfileScope_, __LINE__), nullptr, 0)
/// A zone with a text (a file, a system's name): the text is copied only while recording.
#define ME_PROFILE_SCOPE_TEXT(name, text)                                                    \
    ME_PROFILE_ZONE_(ME_PROFILE_CONCAT(meProfileScope_, __LINE__), name, 0);                 \
    ME_PROFILE_CONCAT(meProfileScope_, __LINE__).arg(std::string_view(text))
/// A zone with a number (how many entities, bytes, items).
#define ME_PROFILE_SCOPE_VALUE(name, value)                                                  \
    ME_PROFILE_ZONE_(ME_PROFILE_CONCAT(meProfileScope_, __LINE__), name, 0);                 \
    ME_PROFILE_CONCAT(meProfileScope_, __LINE__).arg(static_cast<double>(value))
/// Time spent waiting (GPU, present / vsync, a lock): shown as waiting in the profiler.
#define ME_PROFILE_WAIT(name) ME_PROFILE_ZONE_(ME_PROFILE_CONCAT(meProfileScope_, __LINE__), name, ::me::profiling::zone_flag::Wait)
#define ME_PROFILE_COUNTER(name, value) ::me::profiling::counter(name, static_cast<double>(value))
#define ME_PROFILE_FRAME(track) ::me::profiling::frame(track)
#else
#define ME_PROFILE_SCOPE(name) ((void)0)
#define ME_PROFILE_FUNCTION() ((void)0)
#define ME_PROFILE_SCOPE_TEXT(name, text) ((void)0)
#define ME_PROFILE_SCOPE_VALUE(name, value) ((void)0)
#define ME_PROFILE_WAIT(name) ((void)0)
#define ME_PROFILE_COUNTER(name, value) ((void)0)
#define ME_PROFILE_FRAME(track) ((void)0)
#endif

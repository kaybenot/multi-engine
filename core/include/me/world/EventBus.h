#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <typeindex>
#include <unordered_map>
#include <vector>

#include "me/core/Hash.h"
#include "me/world/ComponentRegistry.h"

namespace me {

// What C# reads directly (MultiEngine.Interop.EventChannelView): the events of one type that
// are still readable, oldest first. Layout is ABI.
struct EventChannelView {
    const uint8_t* data = nullptr;  // `count` events of `stride` bytes
    uint32_t count = 0;
    uint32_t stride = 0;
    uint64_t firstSeq = 0;  // sequence number of data[0] (per type, never reused)
};

// Local events of one world (the server, or one client): a way for gameplay, UI and engine
// modules to tell each other "this happened" without adding throw-away components to entities.
//
//   - Typed: an event type is a plain struct described like a component (name, size, fields),
//     so the editor can show any event's fields and C# reads it in place as `ref readonly T`.
//   - Deferred: emit() only queues a copy. Subscribers run in dispatch(), at safe points the
//     engine chooses (after each C# system callback, after gameplay, at the end of the frame),
//     never inside the emitter. So a subscriber may freely create / destroy entities without
//     invalidating references the emitting code still holds. Events emitted by a subscriber are
//     dispatched in the same dispatch() call, after the ones already queued (emission order).
//   - Two ways to consume: push (subscribe: a callback per event) and pull (channel(): every
//     event of this and the previous frame; each reader keeps its own cursor, so it sees every
//     event exactly once no matter whether it runs before or after the emitter in the frame).
//   - Local: events never leave their world. Server -> client and back is what RPCs are for
//     (an RPC handler often just emits an event for the rest of that side).
//
// Not thread-safe: one world = one thread, like World itself.
class EventBus {
public:
    using SubscriptionId = uint64_t;
    using Callback = std::function<void(const void* event)>;

    struct Stats {
        uint64_t emitted = 0;           // since the world started
        uint32_t emittedThisFrame = 0;
        uint32_t emittedLastFrame = 0;
        uint64_t dispatched = 0;        // events delivered (once per event, not per subscriber)
    };
    struct Subscriber {
        SubscriptionId id = 0;
        uint32_t type = 0;
        std::string name;         // "InventoryUi.OnItemPicked" (shown in the editor)
        bool reader = false;      // pull reader: listed, but has no callback
        uint64_t calls = 0;
        double seconds = 0.0;     // total time in the callback (measured only while tracing)
        Callback callback;
        bool alive = true;
    };
    struct TypeInfo {
        ComponentDesc layout;  // name, size, fields, defaults (sync modes are not used)
        uint32_t hash = 0;     // fnv1a32(name): stable between worlds, runs and languages
        Stats stats;
    };
    // One emitted event, recorded while tracing (the editor's Events window).
    struct TraceRecord {
        uint64_t id = 0;          // increasing, unique within this bus
        uint64_t frame = 0;
        uint32_t type = 0;
        uint64_t seq = 0;
        const char* source = nullptr;  // who emitted it: "System.Method", a module, "Editor"
        uint32_t handlers = 0;         // callbacks it reached (filled in when dispatched)
        bool dispatched = false;
        std::vector<uint8_t> data;
    };

    EventBus();
    ~EventBus();
    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    // ---- types
    // Returns the type's index (stable while the bus exists) or -1 if the description is invalid.
    // Registering a name again returns the same index; a different layout (hot reload) replaces
    // the old one and drops its queued events.
    int32_t registerType(ComponentDesc layout);
    template <class T>
    int32_t registerType(std::string name, std::vector<FieldDesc> fields = {}) {
        ComponentDesc d;
        d.name = std::move(name);
        d.size = static_cast<uint32_t>(sizeof(T));
        d.fields = std::move(fields);
        const T defaults{};
        d.defaults.assign(reinterpret_cast<const uint8_t*>(&defaults), reinterpret_cast<const uint8_t*>(&defaults) + sizeof(T));
        int32_t index = registerType(std::move(d));
        if (index >= 0) nativeTypes_[std::type_index(typeid(T))] = static_cast<uint32_t>(index);
        return index;
    }
    int32_t find(std::string_view name) const;
    int32_t findHash(uint32_t hash) const;
    template <class T>
    int32_t index() const {
        auto it = nativeTypes_.find(std::type_index(typeid(T)));
        return it == nativeTypes_.end() ? -1 : static_cast<int32_t>(it->second);
    }
    size_t typeCount() const { return channels_.size(); }
    const TypeInfo& type(uint32_t index) const { return channels_[index]->info; }

    // ---- emitting: copies layout.size bytes. `source` must outlive the bus (a literal or an
    // interned string, see profiling::intern); null = unknown.
    void emit(uint32_t type, const void* data, const char* source = nullptr);
    template <class T>
    void emit(const T& event, const char* source = nullptr) {
        int32_t i = index<T>();
        if (i >= 0) emit(static_cast<uint32_t>(i), &event, source);
    }

    // ---- push: the callback gets a pointer to the event (valid only during the call).
    SubscriptionId subscribe(uint32_t type, Callback callback, std::string name);
    template <class T, class F>
    SubscriptionId subscribe(F&& f, std::string name) {
        int32_t i = index<T>();
        if (i < 0) return 0;
        return subscribe(static_cast<uint32_t>(i), [fn = std::forward<F>(f)](const void* e) { fn(*static_cast<const T*>(e)); },
                         std::move(name));
    }
    // A pull reader, for the editor's list only (it reads channel() itself).
    SubscriptionId addReader(uint32_t type, std::string name);
    void unsubscribe(SubscriptionId id);

    // ---- pull: events of this and the previous frame. The pointer stays valid while the bus
    // exists; view.data moves when an event of the type is emitted.
    const EventChannelView* channel(uint32_t type) const { return type < channels_.size() ? &channels_[type]->view : nullptr; }
    template <class T>
    const T* begin(uint32_t type) const { return reinterpret_cast<const T*>(channels_[type]->view.data); }

    // ---- frame
    // Runs subscribers for everything emitted since the last dispatch (and whatever they emit).
    // Returns the number of events delivered. Re-entrant calls do nothing.
    size_t dispatch();
    // Dispatches, then drops the events of the previous frame. Hosts call it once per tick / frame.
    void endFrame();
    uint64_t frame() const { return frame_; }
    size_t pending() const { return queue_.size() - queueHead_; }
    // Number of undispatched events, read directly by C# (no call when there is nothing to do).
    const uint32_t* pendingCounter() const { return &pendingCount_; }
    uint32_t emittedThisFrame() const { return emittedThisFrame_; }

    // ---- debugging (the editor's Events window)
    void setTracing(bool on, size_t capacity = 5000);
    bool tracing() const { return tracing_; }
    const std::deque<TraceRecord>& trace() const { return trace_; }
    void clearTrace() { trace_.clear(); }
    void forEachSubscriber(const std::function<void(const Subscriber&)>& fn) const;
    size_t subscriberCount(uint32_t type) const;

    // One dispatch() delivers every event that waited when it started, however many, and at most this many of those the
    // subscribers emitted meanwhile (a guard against A -> B -> A loops); the rest comes with the next one.
    static constexpr size_t kMaxEmittedPerDispatch = 1u << 16;

private:
    struct Channel {
        EventChannelView view;  // C# keeps a pointer to this
        TypeInfo info;
        std::vector<uint8_t> storage;  // view.data points here
        uint64_t frameStartSeq = 0;    // first sequence number emitted in the current frame
        std::vector<std::unique_ptr<Subscriber>> subscribers;  // stable addresses: callbacks may subscribe
    };
    struct Pending {
        uint32_t type;
        uint64_t seq;
        uint64_t traceId;  // 0 = not traced
    };

    TraceRecord* traceRecord(uint64_t id);
    void compactSubscribers();

    std::vector<std::unique_ptr<Channel>> channels_;
    std::unordered_map<std::string, uint32_t> byName_;
    std::unordered_map<uint32_t, uint32_t> byHash_;
    std::unordered_map<std::type_index, uint32_t> nativeTypes_;
    std::unordered_map<SubscriptionId, uint32_t> subscriptionType_;
    SubscriptionId nextSubscription_ = 1;

    std::vector<Pending> queue_;
    size_t queueHead_ = 0;
    uint32_t pendingCount_ = 0;
    uint32_t emittedThisFrame_ = 0;
    bool dispatching_ = false;
    bool needsCompaction_ = false;
    bool loopWarned_ = false;
    uint64_t frame_ = 0;
    std::vector<uint8_t> scratch_;

    bool tracing_ = false;
    size_t traceCapacity_ = 5000;
    uint64_t nextTraceId_ = 1;
    std::deque<TraceRecord> trace_;
};

}  // namespace me

#include "me/world/EventBus.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "me/core/Log.h"

namespace me {
namespace {

bool sameLayout(const ComponentDesc& a, const ComponentDesc& b) {
    if (a.size != b.size || a.fields.size() != b.fields.size()) return false;
    for (size_t i = 0; i < a.fields.size(); ++i) {
        const FieldDesc& x = a.fields[i];
        const FieldDesc& y = b.fields[i];
        if (x.name != y.name || x.offset != y.offset || x.size != y.size || x.kind != y.kind) return false;
    }
    return true;
}

}  // namespace

EventBus::EventBus() = default;
EventBus::~EventBus() = default;

int32_t EventBus::registerType(ComponentDesc layout) {
    if (layout.name.empty() || layout.size == 0 || layout.size > 65536) {
        logError("event '{}': invalid size {}", layout.name, layout.size);
        return -1;
    }
    for (const FieldDesc& f : layout.fields) {
        if (f.offset + f.size > layout.size) {
            logError("event '{}': field '{}' lies outside the struct", layout.name, f.name);
            return -1;
        }
    }
    if (!layout.defaults.empty() && layout.defaults.size() != layout.size) layout.defaults.clear();
    for (FieldDesc& f : layout.fields) f.mode = SyncMode::None;  // events are never sent anywhere
    layout.stride = layout.size;

    auto existing = byName_.find(layout.name);
    if (existing != byName_.end()) {
        Channel& ch = *channels_[existing->second];
        if (!sameLayout(ch.info.layout, layout)) {
            // New code with a changed struct (hot reload): queued events of the old layout go.
            ch.view.firstSeq += ch.view.count;
            ch.view.count = 0;
            ch.storage.clear();
            ch.view.data = ch.storage.data();
            ch.view.stride = layout.size;
            ch.frameStartSeq = ch.view.firstSeq;
        }
        layout.id = ch.info.layout.id;
        ch.info.layout = std::move(layout);
        return static_cast<int32_t>(existing->second);
    }

    const uint32_t hash = fnv1a32(layout.name);
    if (auto clash = byHash_.find(hash); clash != byHash_.end()) {
        logError("event '{}': its id collides with '{}' - rename one of them", layout.name, channels_[clash->second]->info.layout.name);
        return -1;
    }
    const uint32_t index = static_cast<uint32_t>(channels_.size());
    auto ch = std::make_unique<Channel>();
    ch->view.stride = layout.size;
    layout.id = static_cast<ComponentId>(std::min<uint32_t>(index, 0xFFFE));
    ch->info.hash = hash;
    byName_.emplace(layout.name, index);
    byHash_.emplace(hash, index);
    ch->info.layout = std::move(layout);
    channels_.push_back(std::move(ch));
    return static_cast<int32_t>(index);
}

int32_t EventBus::find(std::string_view name) const {
    auto it = byName_.find(std::string(name));
    return it == byName_.end() ? -1 : static_cast<int32_t>(it->second);
}

int32_t EventBus::findHash(uint32_t hash) const {
    auto it = byHash_.find(hash);
    return it == byHash_.end() ? -1 : static_cast<int32_t>(it->second);
}

void EventBus::emit(uint32_t type, const void* data, const char* source) {
    if (type >= channels_.size() || !data) return;
    Channel& ch = *channels_[type];
    const uint32_t stride = ch.view.stride;
    const auto* bytes = static_cast<const uint8_t*>(data);

    // Re-emitting an event read from this very channel: copy it before the storage may move.
    uint8_t local[256];
    std::vector<uint8_t> big;
    if (!ch.storage.empty() && bytes >= ch.storage.data() && bytes < ch.storage.data() + ch.storage.size()) {
        if (stride <= sizeof(local)) {
            std::memcpy(local, bytes, stride);
            bytes = local;
        } else {
            big.assign(bytes, bytes + stride);
            bytes = big.data();
        }
    }

    const uint64_t seq = ch.view.firstSeq + ch.view.count;
    const size_t offset = ch.storage.size();
    ch.storage.resize(offset + stride);
    std::memcpy(ch.storage.data() + offset, bytes, stride);
    ch.view.data = ch.storage.data();
    ++ch.view.count;
    ++ch.info.stats.emitted;
    ++ch.info.stats.emittedThisFrame;
    ++emittedThisFrame_;

    uint64_t traceId = 0;
    if (tracing_) {
        TraceRecord r;
        r.id = traceId = nextTraceId_++;
        r.frame = frame_;
        r.type = type;
        r.seq = seq;
        r.source = source;
        r.data.assign(bytes, bytes + stride);
        trace_.push_back(std::move(r));
        while (trace_.size() > traceCapacity_) trace_.pop_front();
    }
    queue_.push_back({type, seq, traceId});
    pendingCount_ = static_cast<uint32_t>(pending());
}

EventBus::SubscriptionId EventBus::subscribe(uint32_t type, Callback callback, std::string name) {
    if (type >= channels_.size() || !callback) return 0;
    auto s = std::make_unique<Subscriber>();
    s->id = nextSubscription_++;
    s->type = type;
    s->name = std::move(name);
    s->callback = std::move(callback);
    const SubscriptionId id = s->id;
    channels_[type]->subscribers.push_back(std::move(s));
    subscriptionType_.emplace(id, type);
    return id;
}

EventBus::SubscriptionId EventBus::addReader(uint32_t type, std::string name) {
    if (type >= channels_.size()) return 0;
    auto s = std::make_unique<Subscriber>();
    s->id = nextSubscription_++;
    s->type = type;
    s->name = std::move(name);
    s->reader = true;
    const SubscriptionId id = s->id;
    channels_[type]->subscribers.push_back(std::move(s));
    subscriptionType_.emplace(id, type);
    return id;
}

void EventBus::unsubscribe(SubscriptionId id) {
    auto it = subscriptionType_.find(id);
    if (it == subscriptionType_.end()) return;
    for (auto& s : channels_[it->second]->subscribers)
        if (s->id == id) s->alive = false;  // the callback may be running right now: freed later
    subscriptionType_.erase(it);
    needsCompaction_ = true;
    if (!dispatching_) compactSubscribers();
}

void EventBus::compactSubscribers() {
    for (auto& ch : channels_) {
        auto& list = ch->subscribers;
        list.erase(std::remove_if(list.begin(), list.end(), [](const auto& s) { return !s->alive; }), list.end());
    }
    needsCompaction_ = false;
}

EventBus::TraceRecord* EventBus::traceRecord(uint64_t id) {
    if (id == 0 || trace_.empty() || id < trace_.front().id) return nullptr;
    const uint64_t index = id - trace_.front().id;  // ids are consecutive
    return index < trace_.size() ? &trace_[static_cast<size_t>(index)] : nullptr;
}

size_t EventBus::dispatch() {
    if (dispatching_ || queueHead_ >= queue_.size()) return 0;
    dispatching_ = true;
    size_t delivered = 0;
    const size_t limit = pending() + kMaxEmittedPerDispatch;
    const bool timed = tracing_;
    while (queueHead_ < queue_.size()) {
        if (delivered >= limit) {
            if (!loopWarned_) {
                logWarn("events: subscribers emitted more than {} events in one dispatch - do two subscribers emit each other's events? "
                        "The rest is delivered later.",
                        kMaxEmittedPerDispatch);
                loopWarned_ = true;
            }
            break;
        }
        const Pending p = queue_[queueHead_++];
        Channel& ch = *channels_[p.type];
        if (p.seq < ch.view.firstSeq || p.seq >= ch.view.firstSeq + ch.view.count) continue;  // dropped meanwhile
        const uint32_t stride = ch.view.stride;
        // A copy: subscribers may emit events of the same type, which can move the storage.
        const uint8_t* src = ch.view.data + static_cast<size_t>(p.seq - ch.view.firstSeq) * stride;
        scratch_.assign(src, src + stride);  // only dispatch() uses it, and dispatch() does not nest

        uint32_t handlers = 0;
        const size_t count = ch.subscribers.size();  // subscribers added now start with the next event
        for (size_t i = 0; i < count; ++i) {
            Subscriber* s = ch.subscribers[i].get();
            if (!s->alive || s->reader || !s->callback) continue;
            ++handlers;
            ++s->calls;
            auto start = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            try {
                s->callback(scratch_.data());
            } catch (const std::exception& e) {
                logError("event {}: subscriber {} threw: {}", ch.info.layout.name, s->name, e.what());
            } catch (...) {
                logError("event {}: subscriber {} threw an unknown exception", ch.info.layout.name, s->name);
            }
            if (timed) s->seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        }
        ++ch.info.stats.dispatched;
        ++delivered;
        if (TraceRecord* r = traceRecord(p.traceId)) {
            r->handlers = handlers;
            r->dispatched = true;
        }
    }
    if (queueHead_ >= queue_.size()) {
        queue_.clear();
        queueHead_ = 0;
    } else if (queueHead_ > 4096) {
        queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(queueHead_));
        queueHead_ = 0;
    }
    pendingCount_ = static_cast<uint32_t>(pending());
    dispatching_ = false;
    if (needsCompaction_) compactSubscribers();
    return delivered;
}

void EventBus::endFrame() {
    dispatch();
    for (auto& chp : channels_) {
        Channel& ch = *chp;
        // Events emitted before this frame started have been readable for two frames now.
        if (ch.frameStartSeq > ch.view.firstSeq) {
            const uint64_t drop = std::min<uint64_t>(ch.frameStartSeq - ch.view.firstSeq, ch.view.count);
            ch.storage.erase(ch.storage.begin(), ch.storage.begin() + static_cast<std::ptrdiff_t>(drop * ch.view.stride));
            ch.view.firstSeq += drop;
            ch.view.count -= static_cast<uint32_t>(drop);
            ch.view.data = ch.storage.data();
        }
        ch.frameStartSeq = ch.view.firstSeq + ch.view.count;
        ch.info.stats.emittedLastFrame = ch.info.stats.emittedThisFrame;
        ch.info.stats.emittedThisFrame = 0;
    }
    emittedThisFrame_ = 0;
    loopWarned_ = false;
    ++frame_;
}

void EventBus::setTracing(bool on, size_t capacity) {
    tracing_ = on;
    traceCapacity_ = std::max<size_t>(capacity, 16);
    while (trace_.size() > traceCapacity_) trace_.pop_front();
}

void EventBus::forEachSubscriber(const std::function<void(const Subscriber&)>& fn) const {
    for (const auto& ch : channels_)
        for (const auto& s : ch->subscribers)
            if (s->alive) fn(*s);
}

size_t EventBus::subscriberCount(uint32_t type) const {
    if (type >= channels_.size()) return 0;
    size_t n = 0;
    for (const auto& s : channels_[type]->subscribers) n += s->alive ? 1 : 0;
    return n;
}

}  // namespace me

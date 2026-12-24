#pragma once
// What played on an entity in the last moments, tick by tick (docs/design/animation-stage4.md): the server keeps it for
// entities with a recorded history (lag compensation), so their bones can be posed as they were before a clip or a state
// changed. Only numbers - which motion, its time, how far a fade was: about 60 bytes a layer and tick; bones are posed
// from them when game code asks.
#include <algorithm>
#include <cstdint>
#include <vector>

#include "me/netcode/NetTime.h"

namespace me::anim {

enum class PlayedLoop : uint8_t { Once, Loop, FromClip };

// A motion at a moment. Which one is the owner's number: a state of the layer's machine, or a clip of the entity's
// AnimationPlayer (AnimationServerSystem).
struct PlayedMotion {
    double time = 0.0;  // of a state: cycles; of a player's clip: seconds, of its blend tree: cycles
    float x = 0.0f, y = 0.0f;  // a blend tree's parameters
    int16_t motion = -1;       // -1: nothing
    PlayedLoop loop = PlayedLoop::Loop;
};
// A layer (an AnimationPlayer has one): what plays, and what it fades to.
struct PlayedLayer {
    PlayedMotion current, next;
    float fade = 0.0f;    // 0..1 of `next`
    float weight = 1.0f;  // of the layer
    uint16_t starts = 0;  // counts the motions that started: the same clip or state again is another one
};

// A ring of the last ticks.
class PlayHistory {
public:
    // Every tick, in order. Another number of layers or another capacity starts over.
    void record(Tick tick, const std::vector<PlayedLayer>& layers, uint32_t capacity) {
        capacity = std::max<uint32_t>(capacity, 2);
        if (layers.size() != layers_ || ticks_.size() != capacity) {
            layers_ = layers.size();
            ticks_.assign(capacity, 0);
            ring_.assign(capacity * layers_, PlayedLayer{});
            count_ = 0;
        }
        const size_t at = count_++ % ticks_.size();
        ticks_[at] = tick;
        std::copy(layers.begin(), layers.end(), ring_.begin() + static_cast<std::ptrdiff_t>(at * layers_));
    }
    void clear() { count_ = 0; }
    bool empty() const { return count_ == 0; }

    // What played at `time`: between two ticks a mix of both, or the nearer one where a motion started between them;
    // the nearest one outside the recorded span. False: nothing recorded.
    bool at(NetTime time, uint32_t tickRate, std::vector<PlayedLayer>& out) const {
        const uint64_t n = std::min<uint64_t>(count_, ticks_.size());
        if (n == 0) return false;
        uint64_t i = count_ - 1;  // the newest at or before `time`
        while (i > count_ - n && tickToTime(tickOf(i), tickRate) > time) --i;
        const PlayedLayer* a = layersOf(i);
        out.assign(a, a + layers_);
        const NetTime ta = tickToTime(tickOf(i), tickRate);
        if (time <= ta || i + 1 == count_) return true;
        const PlayedLayer* b = layersOf(i + 1);
        const double t = static_cast<double>(time - ta) / static_cast<double>(std::max<NetTime>(tickToTime(tickOf(i + 1), tickRate) - ta, 1));
        for (size_t l = 0; l < layers_; ++l) out[l] = between(a[l], b[l], t);
        return true;
    }
    size_t bytes() const { return ticks_.capacity() * sizeof(Tick) + ring_.capacity() * sizeof(PlayedLayer); }

private:
    Tick tickOf(uint64_t i) const { return ticks_[i % ticks_.size()]; }
    const PlayedLayer* layersOf(uint64_t i) const { return ring_.data() + i % ticks_.size() * layers_; }
    static PlayedMotion between(const PlayedMotion& a, const PlayedMotion& b, double t) {
        PlayedMotion m = a;
        m.time += (b.time - a.time) * t;
        m.x += (b.x - a.x) * static_cast<float>(t);
        m.y += (b.y - a.y) * static_cast<float>(t);
        return m;
    }
    static PlayedLayer between(const PlayedLayer& a, const PlayedLayer& b, double t) {
        if (a.starts != b.starts || a.current.motion != b.current.motion || a.next.motion != b.next.motion) return t < 0.5 ? a : b;
        PlayedLayer m = a;
        m.current = between(a.current, b.current, t);
        m.next = between(a.next, b.next, t);
        m.fade += (b.fade - a.fade) * static_cast<float>(t);
        m.weight += (b.weight - a.weight) * static_cast<float>(t);
        return m;
    }

    std::vector<Tick> ticks_;
    std::vector<PlayedLayer> ring_;  // ticks_.size() * layers_
    size_t layers_ = 0;
    uint64_t count_ = 0;
};

}  // namespace me::anim

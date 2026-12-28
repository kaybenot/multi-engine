#pragma once
// Things that move together: a car with all that is in it, a train, a lift, a ship. The light the cache keeps lies on places in the
// world, and a car at speed is somewhere else in every frame: its inside took over the light of whatever had been there before, or
// began anew, and flashed. So what moves carries a space of its own along, and its places lie still in it
// (docs/design/moving-light.md).
//
// Found from how the objects of the scene moved since the last frame, without the game's help: a car is often many entities.
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/core/Math.h"

namespace me::render {

class LiveCarriers {
public:
    static constexpr uint32_t kCount = 8;  // LIVE_CARRIERS in shaders/lib/me_live.slang: those that matter most at a time

    /// A turn and a place, without a scale: p -> rows * p + at.
    struct Pose {
        Vec3 rows[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        Vec3 at;
        Vec3 turn(Vec3 v) const { return {dot(rows[0], v), dot(rows[1], v), dot(rows[2], v)}; }
        Vec3 place(Vec3 p) const { return turn(p) + at; }
        Pose inverse() const;
        /// First b, then this one.
        Pose operator*(const Pose& b) const;
        /// Of an object of the scene (SceneInstance: roll, then pitch, then yaw).
        static Pose of(Vec3 at, float yaw, float pitch, float roll);
    };
    /// An object of the scene, in the space of the cache.
    struct Body {
        uint32_t entity = 0;
        Pose now, before;    // this frame, the last one
        Vec3 low, high;      // of its mesh, scaled, before it is turned
        float distance = 0;  // from the camera
    };
    struct Carrier {
        uint32_t id = 0;     // never the same for two of them; 0: there is none
        Pose pose, before;   // from its own space to the cache's: this frame, the last one
        Vec3 low, high;      // what is in it, in its space
        bool moves = false;  // in this frame
        bool young = false;  // its space was the world's a moment ago: what it began with is known there
    };

    /// Once a frame. bodies: what moved, and what carrierOf() knows.
    /// cut: nothing begins a space of its own, since a scene that was just put there does not drive.
    void update(std::span<const Body> bodies, float deltaTime, bool cut = false);
    /// 1 + the carrier an entity belongs to, 0: the world.
    uint32_t carrierOf(uint32_t entity) const {
        const auto it = members_.find(entity);
        return it == members_.end() ? 0 : it->second;
    }
    bool empty() const { return members_.empty(); }
    /// Another number whenever something came to belong to a carrier, or left it.
    uint32_t version() const { return version_; }
    const Carrier& operator[](uint32_t i) const { return carriers_[i].shown; }
    void clear();

private:
    struct State {
        Carrier shown;
        uint32_t leader = 0;     // entity: the largest one, whose pose the space follows
        Pose fromLeader;         // from the space to the leader's
        float worth = 0;         // how large it looks
        uint32_t still = 0, lost = 0, age = 0;  // frames: without moving, without any of its members, since it began
    };
    State carriers_[kCount];
    std::unordered_map<uint32_t, uint32_t> members_;  // entity -> 1 + carrier
    std::vector<uint32_t> free_;                      // bodies that belong to none
    uint32_t nextId_ = 1, version_ = 1;
};

}  // namespace me::render

#pragma once
// The ground for rays: what packages draw that is no model of an entity (terrains), as triangles near the camera. It comes
// through BakeGeometry.h, in square tiles, a few per frame, and every tile is asked for again now and then: a terrain that is
// edited or streamed in shows up within seconds.
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/core/Math.h"
#include "me/world/World.h"

namespace me::render {

struct LiveGroundPiece {
    uint64_t id = 0;  // never used again
    std::vector<MeshVertex> vertices;  // the ground's color in them
    std::vector<uint32_t> indices;
    WorldPosition origin;  // the vertices count from here
};

class LiveGround {
public:
    /// The world a view shows (kept while views of it ask for it).
    static std::shared_ptr<LiveGround> of(const World& world);

    // what the views with live light say: where they look from and how far
    void want(const WorldPosition& camera, float range) {
        camera_ = camera;
        range_ = range;
        wanted_ = true;
    }
    void forget() { tiles_.clear(); }  // another map
    /// Once per view, on the thread that owns the world.
    void update(const World& world);

    struct Tile {
        std::vector<std::shared_ptr<const LiveGroundPiece>> pieces;
        uint64_t updated = 0;
    };
    const std::map<std::pair<int64_t, int64_t>, Tile>& tiles() const { return tiles_; }

    static constexpr float kTile = 32.0f;  // m

private:
    void collect(const World& world, std::pair<int64_t, int64_t> key, Tile& tile);
    std::map<std::pair<int64_t, int64_t>, Tile> tiles_;
    WorldPosition camera_;
    float range_ = 0.0f;
    bool wanted_ = false;
    uint64_t tick_ = 0;
};

}  // namespace me::render

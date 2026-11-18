#pragma once
// Scenes for the navigation tests and the benchmark, made in code (no project, no files).
#include <cstdint>
#include <vector>

#include "me/navigation/NavMeshBuild.h"

namespace me::navtest {

// A floor 48 x 48 m at y = 0 with:
//   - a ramp up to a platform 3 m high on +X (reachable),
//   - stairs (0.2 m steps) up to a platform 2 m high on -X (reachable),
//   - a wall across -Z with a gap,
//   - a platform 10 m high on +Z that nothing leads to (an island).
struct BasicScene {
    nav::BakeInput input;
    Vec3 floor{0.0f, 0.0f, 0.0f};
    Vec3 rampTop{17.0f, 3.0f, 0.0f};
    Vec3 stairsTop{-15.0f, 2.0f, 0.0f};
    Vec3 island{0.0f, 10.0f, 17.0f};
    Vec3 behindWall{0.0f, 0.0f, -18.0f};
    Vec3 wallA{-6.0f, 0.0f, -10.0f}, wallB{-6.0f, 0.0f, -16.0f};  // a straight line through the wall
};
BasicScene basicScene();

// The same scene as boxes (center, full size, rotation): for worlds with Collider entities.
struct Box {
    Vec3 center, size;
    Quat rotation;
};
std::vector<Box> basicBoxes();

// The benchmark's open world: a height field size x size m (1 m samples, gentle hills) with `blocks`
// boxes (buildings, walls) placed by a fixed seed.
nav::BakeInput openWorld(float size, uint32_t blocks, uint32_t seed);

}  // namespace me::navtest

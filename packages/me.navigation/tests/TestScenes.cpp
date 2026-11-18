#include "TestScenes.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include "me/core/Math.h"

namespace me::navtest {

namespace {
void box(nav::BakeInput& in, Vec3 center, Vec3 size, Quat rotation = Quat{}) {
    nav::MeshSource m;
    nav::appendBox(m, center, size * 0.5f, rotation);
    nav::finishSource(m);
    in.bounds.add(m.bounds);
    in.meshes.push_back(std::move(m));
}
}  // namespace

std::vector<Box> basicBoxes() {
    std::vector<Box> out;
    auto add = [&](Vec3 center, Vec3 size, Quat rotation = Quat{}) { out.push_back({center, size, rotation}); };
    // the floor
    add({0.0f, -0.5f, 0.0f}, {48.0f, 1.0f, 48.0f});
    // ramp to a platform 3 m high: 10 m long (~17°), from x = 5 to x = 15
    const float rampAngle = std::atan2(3.0f, 10.0f);
    const float rampLength = std::sqrt(100.0f + 9.0f);
    add({10.0f, 1.5f - 0.15f, 0.0f}, {rampLength, 0.3f, 4.0f}, axisAngle({0.0f, 0.0f, 1.0f}, rampAngle));
    add({19.0f, 1.5f, 0.0f}, {8.0f, 3.0f, 8.0f});  // top at y = 3, x 15..23
    // stairs to a platform 2 m high: 10 steps of 0.2 m, 0.5 m deep, from x = -5 going -X
    for (int i = 0; i < 10; ++i) {
        const float h = 0.2f * static_cast<float>(i + 1);
        add({-5.25f - 0.5f * static_cast<float>(i), 0.5f * h, 0.0f}, {0.5f, h, 3.0f});
    }
    add({-14.0f, 1.0f, 0.0f}, {8.0f, 2.0f, 8.0f});  // top at y = 2, x -18..-10
    // a wall across -Z (z = -13) from x = -24 to x = 18, leaving a gap on +X
    add({-3.0f, 1.5f, -13.0f}, {42.0f, 3.0f, 0.5f});
    // the island: a platform 10 m high on pillars nobody can climb
    add({0.0f, 9.5f, 17.0f}, {8.0f, 1.0f, 8.0f});
    add({0.0f, 4.5f, 17.0f}, {1.0f, 9.0f, 1.0f});
    return out;
}

BasicScene basicScene() {
    BasicScene s;
    for (const Box& b : basicBoxes()) box(s.input, b.center, b.size, b.rotation);
    return s;
}

nav::BakeInput openWorld(float size, uint32_t blocks, uint32_t seed) {
    nav::BakeInput in;
    auto field = std::make_shared<HeightFieldCollision>();
    field->cellSize = 1.0f;
    field->samples = static_cast<uint32_t>(size) + 1;
    field->heights.resize(static_cast<size_t>(field->samples) * field->samples);
    for (uint32_t z = 0; z < field->samples; ++z)
        for (uint32_t x = 0; x < field->samples; ++x) {
            const float fx = static_cast<float>(x), fz = static_cast<float>(z);
            field->heights[static_cast<size_t>(z) * field->samples + x] =
                6.0f * std::sin(fx * 0.011f) * std::cos(fz * 0.013f) + 3.0f * std::sin(fx * 0.031f + fz * 0.017f) + 1.5f * std::cos(fz * 0.05f);
        }
    nav::HeightFieldSource hf;
    hf.origin = {-0.5f * size, 0.0f, -0.5f * size};
    hf.bounds.add(Vec3{hf.origin.x, -12.0f, hf.origin.z});
    hf.bounds.add(Vec3{hf.origin.x + size, 12.0f, hf.origin.z + size});
    hf.hash = 0xABCDEFull + seed;
    hf.field = field;
    in.bounds.add(hf.bounds);
    in.heightFields.push_back(hf);
    uint32_t s = seed ? seed : 1u;
    auto rnd = [&] {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s >> 8) / 16777216.0f;
    };
    auto heightAt = [&](float wx, float wz) {
        const auto x = static_cast<uint32_t>(std::clamp(wx - hf.origin.x, 0.0f, size));
        const auto z = static_cast<uint32_t>(std::clamp(wz - hf.origin.z, 0.0f, size));
        return field->heights[static_cast<size_t>(z) * field->samples + x];
    };
    for (uint32_t i = 0; i < blocks; ++i) {
        const float x = (rnd() - 0.5f) * (size - 40.0f), z = (rnd() - 0.5f) * (size - 40.0f);
        const float kind = rnd();
        Vec3 dims = kind < 0.6f ? Vec3{6.0f + 18.0f * rnd(), 4.0f + 10.0f * rnd(), 6.0f + 18.0f * rnd()}   // buildings
                                : Vec3{1.0f, 2.5f, 10.0f + 25.0f * rnd()};                                   // walls
        const float yaw = rnd() * 3.14159f;
        box(in, {x, heightAt(x, z) + 0.5f * dims.y - 1.0f, z}, dims, quatFromYawPitchRoll(yaw));
    }
    return in;
}

}  // namespace me::navtest

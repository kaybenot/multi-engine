#pragma once
// Where objects lie in the pages of a bake, and which point of an object every texel shows (docs/design/lightmaps.md).
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/lightmaps/LightmapFile.h"

namespace me::lightmaps {

/// A mesh with a second uv, and where it stands (relative to the origin of the bake).
struct BakeObject {
    uint64_t mesh = 0;           // the asset: how the game finds the object again
    const MeshData* data = nullptr;
    WorldPosition position;      // in the world
    Mat4 toBake = Mat4::identity();  // the mesh -> the bake's space
    float resolution = 1.0f;     // times the settings' texels per meter
};

struct LayoutSettings {
    float texelsPerMeter = 10.0f;
    uint32_t pageSize = 1024;  // a multiple of 16
};

/// Rectangles in a page: each at the lowest place along the edge of what lies there already (a skyline).
class PagePacker {
public:
    PagePacker(uint32_t width, uint32_t height) : width_(width), height_(height), line_{{0, 0, width}} {}
    /// False: no room for it.
    bool place(uint32_t w, uint32_t h, uint32_t& outX, uint32_t& outY);

private:
    struct Step {
        uint32_t x, y, width;
    };
    uint32_t width_, height_;
    std::vector<Step> line_;
};

struct Layout {
    std::vector<LightmapRect> rects;  // per object
    uint32_t pages = 0;
    std::vector<std::string> notes;   // objects that did not get what they asked for
};
/// How large every object is in texels, and its place. Objects near each other share pages. Any thread.
Layout layoutObjects(std::span<const BakeObject> objects, const LayoutSettings& settings);

/// What a texel of an object's rectangle shows.
struct Texel {
    static constexpr uint32_t kNone = UINT32_MAX;
    Vec3 position, normal;     // in the bake's space
    Vec3 face;                 // the triangle's own normal
    uint32_t chart = kNone;    // which connected piece of the unwrapped mesh; kNone: filtering never reads it
    float size = 0.0f;         // m from one texel to the next there
};
/// Width x height texels, row by row. A texel the surface only reaches by filtering takes the nearest point of it, so the
/// light at the edge of a piece is right. shift: the place in the texel that is looked at (-0.5..0.5, supersampling).
/// clashes: how many texels two pieces want.
std::vector<Texel> objectTexels(const BakeObject& object, uint32_t width, uint32_t height, float shiftX = 0.0f, float shiftY = 0.0f, uint32_t* clashes = nullptr);

/// Points where a smooth surface goes on in another piece of the uv: both sides must show the same light.
struct SeamPoint {
    uint32_t texel[2][4];  // on both sides: the four texels filtering reads ...
    float weight[2][4];    // ... and how much of each
};
std::vector<SeamPoint> objectSeams(const BakeObject& object, uint32_t width, uint32_t height);

}  // namespace me::lightmaps

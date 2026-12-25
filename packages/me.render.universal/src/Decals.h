#pragma once
// Decals of the renderer (docs/design/decals.md): which ones a view shows, their records for the shaders
// (shaders/lib/me_decals.slang), and the maps of their materials: every map made one size and one format, as layers of one
// texture array (shaders/decal.slang), so that a pixel under decals of many materials needs one texture. The array is made
// with the first decal and grows with the materials in sight. The patterns of lights live in it too. Built on PostProcess's descriptor layout, like Sky.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "ClusteredForward.h"
#include "PostProcess.h"
#include "me/render/SceneTypes.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

// What a decal's material says: one more record of the light list, which no cluster names (`m` in me_decals.slang).
struct GpuDecalMaterial {
    float baseColor[4];  // linear, a = opacity
    float maps[4];       // layers of the color, the surface and the emission map (-1: none)
    float surface[4];    // metallic, smoothness, normal strength
    float emission[4];   // rgb
    float unused[8];
};
static_assert(sizeof(GpuDecalMaterial) == sizeof(GpuLight));

class Decals {
public:
    /// A material as decals read it: the properties of Standard Lit by their names.
    struct Material {
        float baseColor[4] = {1, 1, 1, 1};
        float metallic = 0.0f, smoothness = 0.5f, normalStrength = 1.0f;
        float emission[3] = {0, 0, 0};
        uint64_t baseMap = 0, normalMap = 0, ormMap = 0, emissionMap = 0;
    };
    struct Picture {
        rhi::TextureView view = {};
        uint64_t serial = 0;  // another number when the image is another one (0: there is none)
        uint32_t width = 0, height = 0;
        bool loading = false;
        bool lightProfile = false;  // of an IES file
        bool changing = false;      // a render texture
    };
    struct Source {
        std::function<Material(uint64_t asset)> material;
        std::function<Picture(uint64_t asset)> picture;
    };

    bool init(rhi::Device& context, PostProcess* post, std::string* error);
    void shutdown();

    /// Picks the decals of a view and brings the maps of their materials into the array (positions in render space).
    void beginView(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, const Mat4& viewProj, uint32_t height, const QualityLevel& quality,
                   const Source& source);
    /// Patterns of lights (cookies, IES light profiles; docs/design/light-patterns.md) are layers of the same array: a browser's
    /// shader has no room for one more texture. Before the lights of a view are packed: the textures its lights cast.
    void beginPatterns(rhi::CommandList& cmd, uint32_t frameIndex, const SceneLighting& lighting, const QualityLevel& quality,
                       const std::function<Picture(uint64_t asset)>& picture);
    struct Pattern {
        int32_t layer = -1;    // none, or not there yet
        bool profile = false;  // around the lamp instead of in front of it
    };
    Pattern pattern(uint64_t asset) const;
    uint32_t resolution() const { return std::max(resolution_, 1u); }
    uint32_t mips() const { return static_cast<uint32_t>(std::bit_width(resolution())); }

    /// For ClusteredLights::build, the ones that cover others last. colorType[0] counts materials() from 0: whoever puts
    /// those into the light list adds where they start.
    const std::vector<GpuLight>& records() const { return records_; }
    const std::vector<GpuDecalMaterial>& materials() const { return materials_; }
    rhi::TextureView maps() const { return arrayView_ ? arrayView_ : placeholderView_; }

    struct Stats {
        uint32_t shown = 0, layers = 0, capacity = 0;
        uint64_t packed = 0;  // layers filled since the start
    };
    Stats stats() const;

private:
    static constexpr uint64_t kKeepFrames = 600;  // a material not seen for this long gives its layers back
    static constexpr uint32_t kMapsPerFrame = 12; // layers filled in a frame at most (a new decal shows when its maps are there)
    struct Entry {
        std::array<int32_t, 3> layers{-1, -1, -1};
        std::array<std::array<uint64_t, 2>, 3> made{};  // the serials a layer was made from
        uint64_t seen = 0;
        int32_t record = -1;  // in materials_, for the view of beginView()
        bool ready = false;
        bool profile = false;  // (a pattern)
    };
    void beginFrame(uint32_t frameIndex, const QualityLevel& quality);
    bool prepare(rhi::CommandList& cmd, uint32_t frameIndex, Entry& e, const Material& m, const Source& source);
    bool ensureArray(rhi::CommandList& cmd, uint32_t layers);
    void destroyArray();
    int32_t takeLayer(rhi::CommandList& cmd);
    void release(Entry& e);
    void fill(rhi::CommandList& cmd, uint32_t frameIndex, uint32_t layer, uint32_t kind, const Picture& a, const Picture& b);
    void dispatch(rhi::CommandList& cmd, uint32_t frameIndex, const char* kernel, const PostProcess::SetBindings& bindings, const float push[8], uint32_t size);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    bool ready_ = false;
    uint32_t resolution_ = 0, maxLayers_ = 2048;
    rhi::Texture array_ = {}, placeholder_ = {};
    rhi::TextureView arrayView_ = {}, placeholderView_ = {};
    std::vector<uint8_t> used_;  // per layer
    std::unordered_map<uint64_t, Entry> entries_;   // by material
    std::unordered_map<uint64_t, Entry> patterns_;  // by texture: its emission layer
    std::vector<GpuLight> records_;
    std::vector<GpuDecalMaterial> materials_;
    uint64_t frame_ = UINT64_MAX;
    uint32_t filledThisFrame_ = 0;
    uint64_t packed_ = 0;
    bool full_ = false, patternsFull_ = false;
};

}  // namespace me::render

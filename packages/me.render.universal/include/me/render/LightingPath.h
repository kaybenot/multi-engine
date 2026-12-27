#pragma once
// Lighting paths: who lights a view's opaque objects (docs/design/deferred-rendering.md). The Universal Render
// Pipeline lights every material while it draws it (clustered forward). A package can take that over for the
// materials it can handle: it registers a LightingPathType for a RenderPath (Project Settings > Rendering > Render
// path, RenderingSettings::renderPath) while it is loaded, and every SceneRenderer whose render path names that
// path creates one LightingPath of it. Without a registered type (the package is off or missing, or the device's
// tier is too low) the renderer stays clustered forward, which is also what every renderer does by default.
//
// Which items a lighting path gets: the opaque mesh items whose shader has a G-buffer stage (CompiledShader::
// gbufferSpirv: lit opaque shader graphs and the default material, shaders/lib/me_gbuffer.slang) and draws with the
// standard depth state, of the material types Standard and Leaves (gbufferEligible). The renderer puts them first among the opaque items. Everything else
// stays forward and is drawn after them, over the same color and depth: unlit graphs, custom depth states,
// transparent materials, renderer extensions (terrains, water), particles, the editor's grid.
//
// What a lighting path is called for, in every render():
//   acceptsView()      before the items are sorted: whether it lights this view, with everything it needs for that made
//                      (false: the whole view is forward)
//   recordGBuffer()    when the view has items for it: the passes that draw them (LightingPathFrame::drawGBuffer draws
//                      them with their shaders' G-buffer stage inside a raster pass whose color targets are
//                      gbufferFormats()) into the camera depth. When ambient occlusion, reflections, contact shadows or
//                      screen-space GI are on, this takes the place of the depth prepass for these items: the effects read
//                      the G-buffer's normals and depth. The prepass then only draws the forward items, before it.
//   recordLighting()   where the opaque pass would begin, after the screen-space effects: lights the G-buffer into the
//                      camera color. The renderer then draws the forward opaque items over it (color and depth loaded).
// The lighting reads what the forward path reads: the camera's frame set (set 0: light clusters, shadow maps,
// sky, clouds, screen-space effects; LightingPathFrame::reads declares them to the graph) and meShadeLit()
// (shaders/lib/me_lighting.slang), so a surface looks the same whichever path lights it.
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "me/assets/Material.h"
#include "me/render/LeanPipelines.h"
#include "me/render/RenderGraph.h"
#include "me/rendering/RenderingSettings.h"
#include "me/rhi/Rhi.h"

namespace me {
struct QualityLevel;
}

namespace me::render {

class SceneRenderer;
struct RenderStats;

/// What a lighting path gets to create its GPU objects.
struct LightingPathInit {
    rhi::Device* device = nullptr;
    rhi::ResourceSetLayout frameSetLayout = {};  ///< set 0 of every shader of the renderer (the camera's frame set)
    std::string shaderDirectory;                 ///< the compiled shaders ("<name>.<entry>" + rhi::shaderFileSuffix)
    LeanPipelines* lean = nullptr;               ///< which features the view being recorded lacks: smaller pipelines for it
};

/// What decides whether a lighting path can light a view (acceptsView).
struct LightingPathView {
    uint32_t samples = 1;         ///< MSAA samples of the camera targets (1 = off)
    bool orthographic = false;
    rhi::Format color = rhi::Format::Undefined;  ///< of the camera color
    const QualityLevel* quality = nullptr;
};

/// One view of render(): the same for recordGBuffer() and recordLighting(), but for the load ops.
struct LightingPathFrame {
    RenderGraph* graph = nullptr;
    uint32_t frameIndex = 0;
    uint32_t target = 0;                 ///< SceneRenderer::target(): what is kept per render target
    uint32_t width = 0, height = 0;      ///< of the camera targets (the render resolution)
    uint32_t samples = 1;                ///< MSAA samples of color, depth and normals (at most LightingPathView::samples)
    RGTexture color, depth;              ///< the camera targets (HDR color, D32 depth) the lit result goes into
    /// The G-buffer's target kGBufferNormals, made by the renderer: its screen-space effects read it like the prepass's normals.
    RGTexture normals;
    /// recordLighting(): the light records of the objects (shaders/lib/me_baselight.slang: meDecodeBaseLight, only when
    /// meSurfaceLightsDrawn()), with `samples` samples; none this frame: bind the 1 x 1 noSurfaceLights instead.
    RGTexture surfaceLights;
    rhi::TextureView noSurfaceLights = {};
    RGLoad normalsLoad = RGLoad::Clear;  ///< Load: the prepass drew the forward items' normals into it
    RGLoad colorLoad = RGLoad::Clear;    ///< Load: something was drawn into them already (renderer features)
    RGLoad depthLoad = RGLoad::Clear;    ///< Load: the forward items' prepass (or a feature) drew into it
    std::array<float, 4> clearColor{};   ///< the background where nothing is drawn (linear), with colorLoad Clear
    uint32_t items = 0;                  ///< how many items drawGBuffer() draws (> 0)
    uint32_t surfaceTypes = 0;           ///< the material types among them: bit 1 << SurfaceType (me/assets/Material.h)
    // The camera's descriptor set and frame data offset: filled later in render(), read when the passes run.
    const rhi::ResourceSet* frameSet = nullptr;
    const size_t* frameOffset = nullptr;
    /// Declares what the lighting samples through the frame set to a pass (shadow maps, sky, clouds, screen-space
    /// effects), so the graph orders the passes and transitions those textures.
    std::function<void(RGBuilder&)> reads;
    /// Draws the path's items with their G-buffer stage, inside a raster pass whose color targets are the
    /// path's gbufferFormats() in that order and whose depth is `depth` (depth test less-or-equal, depth write on).
    std::function<void(RGContext&)> drawGBuffer;
    /// Occlusion culling (only set for paths with splitsGBuffer()): drawGBuffer() drew what was
    /// visible in the last frame. Call this once, right after recording that pass and before anything reads the G-buffer.
    /// True: record a second G-buffer pass over the same targets (all loaded) that calls drawDisoccluded(); false: it is not needed.
    std::function<bool()> recordOcclusion;
    std::function<void(RGContext&)> drawDisoccluded;
    RenderStats* stats = nullptr;        ///< this render()'s counters (draw calls)
};

/// The shader warm-up (SceneRenderer::prewarmEngine, docs/design/pipeline-cache.md), inside an rhi::AsyncPipelines scope.
struct LightingPathPrewarm {
    rhi::Format color = rhi::Format::Undefined;  ///< the camera color
    uint32_t samples = 1;                        ///< MSAA samples of the current settings
    const QualityLevel* quality = nullptr;
};

/// Which of the G-buffer's targets holds the world-space normals (shaders/lib/me_gbuffer.slang).
inline constexpr size_t kGBufferNormals = 1;

class LightingPath {
public:
    virtual ~LightingPath() = default;
    virtual bool init(SceneRenderer& renderer, const LightingPathInit& in, std::string* error) = 0;
    virtual void shutdown() = 0;
    /// The color targets its G-buffer pass draws the items into (the G-buffer stages of the shaders write
    /// shaders/lib/me_gbuffer.slang's three targets). The renderer makes every shader's G-buffer pipeline for them.
    virtual std::span<const rhi::Format> gbufferFormats() const = 0;
    virtual bool acceptsView(const LightingPathView& /*view*/) { return true; }
    /// recordGBuffer() follows LightingPathFrame::recordOcclusion. Otherwise views it lights have no occlusion culling.
    virtual bool splitsGBuffer() const { return false; }
    virtual void recordGBuffer(const LightingPathFrame& frame) = 0;
    virtual void recordLighting(const LightingPathFrame& frame) = 0;
    virtual void prewarm(const LightingPathPrewarm& /*p*/) {}
    virtual void dropTarget(uint32_t /*target*/) {}  ///< a render target is gone: what was kept for it
};

struct LightingPathType {
    std::string id;                                         ///< the package: "me.render.deferred"
    RenderPath path = RenderPath::Deferred;                 ///< the render path it implements
    std::function<std::unique_ptr<LightingPath>()> create;
    /// The lowest renderer tier it runs on (docs/design/rhi.md); a lower device stays clustered forward.
    rhi::Tier tier = rhi::Tier::Compat;
};

class LightingPathRegistry {
public:
    static LightingPathRegistry& instance();
    void add(LightingPathType type);  ///< replaces a type with the same id
    void remove(std::string_view id);
    const LightingPathType* find(std::string_view id) const;
    /// The type that implements a render path on a device of this tier (nullptr: none, the renderer stays
    /// clustered forward). ClusteredForward is the renderer's own: always nullptr.
    const LightingPathType* forPath(RenderPath path, rhi::Tier tier) const;
    const std::vector<LightingPathType>& types() const { return types_; }
    /// Changes whenever the registry does (renderers then recreate their lighting path).
    uint64_t version() const { return version_; }

private:
    std::vector<LightingPathType> types_;
    uint64_t version_ = 1;
};

/// Whether opaque items drawn with this shader can go to a lighting path: it has a G-buffer stage, draws meshes
/// (not particles, not full screen), is opaque and keeps the standard depth state (written, tested less or
/// less-or-equal; other tests rely on the forward pass's order). Its cull mode and alpha clip do not matter. Only the
/// surface types Standard and Leaves (LightingPathFrame::surfaceTypes): a G-buffer has no room for what skin, clear coat
/// and cloth add, they are lit forward.
bool gbufferEligible(const CompiledShader& shader);
/// Whether SceneRenderer::recordSurfaces can draw it: the same, but of any surface type (what a type adds is left out).
bool surfacePictureEligible(const CompiledShader& shader);

}  // namespace me::render

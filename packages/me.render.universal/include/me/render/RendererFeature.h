#pragma once
// Renderer features: extra passes in the Universal Render Pipeline, from any package (C++) or
// from game code (C#: MultiEngine.Rendering.RendererFeature), switched on and configured in
// Project Settings > Rendering > Renderer Features.
//
// Every frame the pipeline builds a render graph (me/render/RenderGraph.h) in this order, and at
// each injection point runs the features placed there (in list order):
//
//   BeforeRendering
//   BeforeShadows       | Shadows        (cascades of the main light, local light atlas)
//   AfterShadows        | Sky, Clouds, Water waves, volumetric Fog (what the opaque pass reads)
//                       | Depth Prepass, GTAO, SSR (when a volume turns them on)
//   BeforeOpaque        | Opaque         (clears the camera targets unless a feature drew first)
//                       | Sky, Clouds, Water, Aerial Perspective, Fog / Underwater
//   AfterOpaque         | Grid           (editor)
//   BeforeTransparent   | Transparent    (back to front)
//   AfterTransparent
//   BeforePostProcessing | TAA, Depth Of Field, Motion Blur, post-processing
//   AfterPostProcessing
//   AfterRendering      | Final          (copies the camera color into the output if a feature replaced it)
//
// A feature describes what it does; the graph does the Vulkan work (barriers, temporary textures,
// culling of unused passes). Most features need only the RenderContext helpers:
//
//   class Tint final : public RendererFeature {
//       MaterialHandle material_ = 0;
//       void configure(const nlohmann::json& s) override { asset_ = s.value("material", uint64_t{0}); }
//       void record(RenderContext& ctx) override {
//           ctx.fullScreen("Tint", ctx.renderer().materialFor(asset_), ctx.cameraColor(), ctx.cameraColor());
//       }
//   };
//   RendererFeatureRegistry::instance().add({.id = "MyGame.Tint", .displayName = "Tint", ...,
//                                            .create = [] { return std::make_unique<Tint>(); }});
//
// and anything else can add its own passes to ctx.graph() with raw Vulkan (compute, custom
// pipelines): the renderer's pipeline layout, frame data and helpers are public.
//
// Performance: a feature costs its passes and nothing else - recording runs once per frame and
// camera, the graph is rebuilt every frame in microseconds, and passes whose output nobody reads
// are culled. C# features describe passes the same way (a few calls per frame), so they are as
// fast as C++ ones: the drawing itself always happens in C++.
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/render/RenderGraph.h"
#include "me/rhi/Rhi.h"

namespace me::render {

class SceneRenderer;
struct SceneView;
using MaterialHandle = uint32_t;
inline constexpr MaterialHandle kNoMaterial = UINT32_MAX;

enum class InjectionPoint : uint8_t {
    BeforeRendering,
    BeforeShadows,
    AfterShadows,
    BeforeOpaque,
    AfterOpaque,
    BeforeTransparent,
    AfterTransparent,
    BeforePostProcessing,
    AfterPostProcessing,
    AfterRendering,
};
inline constexpr int kInjectionPointCount = 10;
const char* injectionPointName(InjectionPoint point);   // "afterOpaque" (as saved)
const char* injectionPointLabel(InjectionPoint point);  // "After Opaque" (shown)
bool parseInjectionPoint(std::string_view name, InjectionPoint& out);

// Which objects DrawRenderers draws.
enum class RenderQueue : uint8_t { Opaque, Transparent, All };

struct DrawRenderersSettings {
    RenderQueue queue = RenderQueue::Opaque;
    uint32_t layerMask = 0xFFFFFFFFu;            // Model::layers bits (Inspector: Rendering Layers)
    MaterialHandle overrideMaterial = kNoMaterial;  // draw everything with this material instead of its own
    RGTexture color;                             // invalid: the camera color
    RGTexture depth;                             // invalid: the camera depth
    bool noDepth = false;                        // draw without a depth target
    RGLoad colorLoad = RGLoad::Load;
    RGLoad depthLoad = RGLoad::Load;
    std::array<float, 4> clearColor{0, 0, 0, 0};
    int depthTest = -1;   // -1: the material's; else a DepthTest value (Material.h)
    int depthWrite = -1;  // -1: the material's; 0 off, 1 on
    int cull = -1;        // -1: the material's; else a CullMode value
};

// The frame being built, as a feature sees it.
class RenderContext {
public:
    RenderGraph& graph() const { return *graph_; }
    SceneRenderer& renderer() const { return *renderer_; }
    const SceneView& view() const { return *view_; }
    InjectionPoint injectionPoint() const { return point_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t frameIndex() const { return frameIndex_; }
    // The feature's entry name (Project Settings): use it to name passes.
    const std::string& name() const { return *name_; }

    // The camera's targets. A feature may replace the color (e.g. post-processing that renders
    // into a new texture): the pipeline copies the last one into the camera's output at the end.
    RGTexture cameraColor() const;
    RGTexture cameraDepth() const;
    void setCameraColor(RGTexture color);
    // How a pass that draws into the camera targets must start: Clear the first time this frame,
    // then Load. Call when declaring the pass (it marks the target as started).
    RGLoad cameraColorLoad();
    RGLoad cameraDepthLoad();

    // A temporary texture for this frame (alive from its first to its last use).
    RGTexture createTexture(std::string_view name, uint32_t width, uint32_t height, rhi::Format format);
    RGTexture createTexture(std::string_view name, const RGTextureDesc& desc) { return graph_->createTexture(name, desc); }

    // Draws objects of the scene again (filtered by queue and rendering layers), optionally with
    // another material, into the given targets.
    void drawRenderers(std::string_view passName, const DrawRenderersSettings& settings);
    // A full-screen triangle with `material` (a Full Screen shader graph or a built-in effect)
    // into `destination`. The material reads `source` as its Blit Source and the camera depth as
    // Scene Depth. source == destination works (the source is copied first).
    void fullScreen(std::string_view passName, MaterialHandle material, RGTexture source, RGTexture destination);
    // Copies `source` into `destination` (scaled when the sizes differ).
    void blit(std::string_view passName, RGTexture source, RGTexture destination);

private:
    friend class SceneRenderer;
    RenderGraph* graph_ = nullptr;
    SceneRenderer* renderer_ = nullptr;
    const SceneView* view_ = nullptr;
    InjectionPoint point_ = InjectionPoint::BeforeRendering;
    uint32_t width_ = 0, height_ = 0, frameIndex_ = 0;
    const std::string* name_ = &kNoName;
    static inline const std::string kNoName = "Feature";
};

// What a feature draws, declared ahead for the shader warm-up (RendererFeature::prewarm;
// docs/design/pipeline-cache.md). The calls mirror RenderContext's, with formats in place of the frame's
// textures: they make the pipelines those calls will use, before the game starts.
class FeaturePrewarm {
public:
    SceneRenderer& renderer() const { return *renderer_; }
    InjectionPoint injectionPoint() const { return point_; }
    // The formats of the camera targets a feature sees (cameraColor(), cameraDepth()), at every injection point.
    rhi::Format cameraColorFormat() const;
    rhi::Format cameraDepthFormat() const;
    // RenderContext::drawRenderers with these settings (their color / depth textures are not read: the
    // camera's formats unless `color` / `depth` are given). With an override material: its pipeline;
    // else the variant of every material of the queue, those loaded now and those warmed up later.
    void drawRenderers(const DrawRenderersSettings& settings, rhi::Format color = rhi::Format::Undefined, rhi::Format depth = rhi::Format::Undefined);
    // RenderContext::fullScreen of `material` into a target of `destination` format (Undefined: the camera color).
    void fullScreen(MaterialHandle material, rhi::Format destination = rhi::Format::Undefined);

private:
    friend class SceneRenderer;
    SceneRenderer* renderer_ = nullptr;
    InjectionPoint point_ = InjectionPoint::BeforeRendering;
};

class RendererFeature {
public:
    virtual ~RendererFeature() = default;
    // The entry's settings (its fields in Project Settings), at creation and whenever they change.
    virtual void configure(const nlohmann::json& /*settings*/) {}
    // GPU resources of the feature (before the first record / when the renderer shuts down).
    virtual void create(SceneRenderer& /*renderer*/) {}
    virtual void destroy(SceneRenderer& /*renderer*/) {}
    // Once per frame and camera, at the feature's injection point: add passes to ctx.graph().
    virtual void record(RenderContext& ctx) = 0;
    // The shader warm-up (SceneRenderer::prewarmEngine, after create()): declare the pipelines record()
    // draws with (DrawRenderers with another depth test, cull or material, full-screen materials), so they
    // are compiled under the loading screen instead of in the first frame that shows the feature.
    // Raw pipelines of a feature's own are made here too (inside rhi::AsyncPipelines: in the background).
    virtual void prewarm(FeaturePrewarm& /*warm*/) {}
};

// A field of a feature type, shown by the editor (Project Settings > Rendering) and saved by name
// in the entry's settings.
struct FeatureField {
    enum class Kind : uint8_t { Float, Int, Bool, Color, Enum, Material, LayerMask, Text };
    std::string name;
    Kind kind = Kind::Float;
    nlohmann::json defaultValue;
    float min = 0.0f, max = 0.0f;       // Float / Int: a slider when max > min
    std::vector<std::string> options;   // Enum: names of 0, 1, 2, ...
    std::string tooltip;
};

struct FeatureType {
    std::string id;           // saved in projects: "FullScreenPass", "MyGame.Outline"
    std::string displayName;  // "Full Screen Pass"
    std::string description;
    InjectionPoint defaultInjection = InjectionPoint::AfterOpaque;
    std::vector<FeatureField> fields;
    std::function<std::unique_ptr<RendererFeature>()> create;
    std::string source;       // who registered it: a package id, or "C#"
    /// The lowest renderer tier it runs on (docs/design/rhi.md): Compat (every device) or Full
    /// (skipped on a Compat device, which says so). Declared by every type.
    rhi::Tier tier = rhi::Tier::Compat;
};

// Every feature type this process knows (built-in ones, packages', the game's C# classes).
class RendererFeatureRegistry {
public:
    static RendererFeatureRegistry& instance();
    void add(FeatureType type);  // replaces a type with the same id
    void remove(std::string_view id);
    void removeSource(std::string_view source);  // e.g. every C# type before the scripts reload
    const FeatureType* find(std::string_view id) const;
    const std::vector<FeatureType>& types() const { return types_; }
    // Changes whenever the registry does (renderers then recreate their features).
    uint64_t version() const { return version_; }

    // The settings of an entry with every field present (missing ones get the type's defaults).
    nlohmann::json withDefaults(const FeatureType& type, const nlohmann::json& settings) const;

private:
    std::vector<FeatureType> types_;
    uint64_t version_ = 1;
};

// The built-in full-screen effects (FullScreenPass "effect"), compiled with the engine.
enum class BuiltinEffect : uint8_t { Copy, Grayscale, Invert, Sepia, Vignette };

}  // namespace me::render

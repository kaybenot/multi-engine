#pragma once
// Renderer extensions: what other packages draw with the Universal Render Pipeline (terrains:
// me.terrain, water: me.water, the data of visual effects: me.vfx). The renderer knows none of
// them: a package registers an ExtensionType when it is loaded (and removes it when it is
// unloaded), and every SceneRenderer creates one RendererExtension of each type.
//
//   collect()          per view, from the world: what to draw (WorldView::collectLighting), kept in
//                      SceneLighting::extensions[id] (the extension's own type)
//   prepare()          per view, early in render(): uploads, culling; true = something to draw
//   record()           after the sky and fog: compute passes of its own (waves)
//   drawPrepass()      inside the camera's depth + normals prepass
//   drawOpaque()       inside the camera's opaque pass
//   drawShadows()      inside each cascade of the main light
//   recordAfterSky()   passes after the opaque objects and the sky (water surfaces)
//   cameraInside()     the camera is inside it (under water): aerial perspective and fog are skipped,
//                      recordCameraInside() draws instead
//
// Extensions are engine packages built with the renderer: they may use its private headers
// (packages/me.render.universal/src: PostProcess.h, Shadows.h, ...).
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/rhi/Rhi.h"

namespace me {
class World;
class ClientHost;
class WorldHost;
struct QualityLevel;
}  // namespace me

namespace me::render {

class SceneRenderer;
class PostProcess;
struct SceneView;
struct SceneLighting;
struct RenderStats;
struct ShadowCascade;

// What an extension gets to create its GPU objects.
struct ExtensionInit {
    rhi::Device* device = nullptr;
    PostProcess* post = nullptr;  // shared GPU helpers (shader modules, dummy resources); nullptr in tests without shaders
    rhi::ResourceSetLayout frameSetLayout = {};
};

// One view of render().
struct ExtensionFrame {
    RenderGraph* graph = nullptr;
    uint32_t frameIndex = 0;
    const SceneView* view = nullptr;
    const void* data = nullptr;  // what collect() stored for this extension (nullptr: nothing)
    Vec3 origin;                 // render space = world space - origin (positions in `data` are world space)
    Vec3 camera;                 // render space
    Mat4 viewProj;               // without jitter (culling)
    float lodScale = 1.0f;       // view resolution / field of view (1080 lines at 60 degrees = 1)
    uint32_t width = 0, height = 0;
    double time = 0.0;           // SceneView::time
    float farPlane = 1000.0f;
    const QualityLevel* quality = nullptr;
    bool reflections = false;    // screen-space reflections are on in this view
    const std::vector<ShadowCascade>* cascades = nullptr;  // main light cascades drawn this frame (or nullptr)
    // The camera's descriptor set and frame data offset: filled later in render(), read in passes.
    const rhi::ResourceSet* frameSet = nullptr;
    const size_t* frameOffset = nullptr;
    std::function<void(RGBuilder&)> reads;  // declares the shadow maps and the environment a pass samples
};

struct ExtensionDraw {
    rhi::ResourceSet frameSet = {};
    uint32_t frameOffset = 0;
    uint32_t materialOffset = 0;  // the default material's block (set 0 binding of the material)
};

/// What the shader warm-up asks an extension for (SceneRenderer::prewarmEngine, docs/design/pipeline-cache.md):
/// the pipelines it will need with these targets. Called inside an rhi::AsyncPipelines scope, so the
/// extension just calls its own (cached) pipeline getters and they compile on the pipeline threads.
struct ExtensionPrewarm {
    rhi::Format color = rhi::Format::Undefined;   // the camera's color while drawing
    rhi::Format depth = rhi::Format::Undefined;   // the camera's depth
    uint32_t samples = 1;                         // MSAA of the camera targets
    bool prepass = false;                         // the depth + normals prepass is drawn
    rhi::Format shadowFormat = rhi::Format::Undefined;  // Undefined: no shadows
    bool depthClamp = false;                      // shadow casters are clamped to the near plane
    const QualityLevel* quality = nullptr;
};

struct ExtensionShadowDraw {
    rhi::CommandList* cmd = nullptr;
    rhi::ResourceSet casterSet = {};
    uint32_t frameOffset = 0, materialOffset = 0;
    int cascade = 0;
    rhi::Format depthFormat = rhi::Format::Undefined;
    bool depthClamp = false;
};

class RendererExtension {
public:
    virtual ~RendererExtension() = default;
    virtual bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) = 0;
    virtual void shutdown() = 0;

    virtual bool prepare(const ExtensionFrame& /*frame*/) { return false; }
    virtual bool record(const ExtensionFrame& /*frame*/) { return true; }
    virtual void drawPrepass(RGContext& /*c*/, const ExtensionDraw& /*d*/) {}
    virtual void drawOpaque(RGContext& /*c*/, const ExtensionDraw& /*d*/) {}
    virtual void drawShadows(const ExtensionShadowDraw& /*d*/) {}
    virtual void recordAfterSky(RenderGraph& /*graph*/, RGTexture /*color*/, RGTexture /*depth*/) {}
    virtual bool cameraInside() const { return false; }
    virtual void recordCameraInside(RenderGraph& /*graph*/, RGTexture /*color*/, RGTexture /*depth*/) {}
    virtual void invalidateTexture(uint64_t /*asset*/) {}  // a texture changed (0: all of them)
    virtual void addStats(RenderStats& /*stats*/) const {}
    /// The shader warm-up: ask for every pipeline this extension draws with (see ExtensionPrewarm).
    /// An extension without it still works; its pipelines are then made by the warm-up render or,
    /// failing that, during gameplay (the coverage test reports them).
    virtual void prewarm(const ExtensionPrewarm& /*p*/) {}
};

struct ExtensionType {
    std::string id;  // the package: "me.terrain"
    int order = 0;   // lower runs first (prepare, draws)
    std::function<std::unique_ptr<RendererExtension>()> create;  // nullptr: data only (collect / services)
    // Fills `out` (the extension's own data, created on first use) from the world for one view.
    // `client`: the client world's host (interpolated transforms, the server's clock: me/runtime/WorldHost.h)
    // or nullptr. An extension needs nothing of the network to place what it draws.
    std::function<void(const World& world, const WorldHost* client, SceneLighting& lighting, std::shared_ptr<void>& out)> collect;
    // Functions of the package the renderer calls (a type the two agree on, e.g. vfx::RenderServices).
    std::shared_ptr<const void> services;
    /// The lowest renderer tier it runs on (docs/design/rhi.md): Compat (every device) or Full
    /// (skipped on a Compat device, which says so). Declared by every type.
    rhi::Tier tier = rhi::Tier::Compat;
};

class RendererExtensionRegistry {
public:
    static RendererExtensionRegistry& instance();
    void add(ExtensionType type);  // replaces a type with the same id
    void remove(std::string_view id);
    const ExtensionType* find(std::string_view id) const;
    const std::vector<ExtensionType>& types() const { return types_; }  // by order, then id
    // Changes whenever the registry does (renderers then recreate their extensions).
    uint64_t version() const { return version_; }

    // The services of a type (nullptr when the package is not loaded).
    template <class T>
    const T* services(std::string_view id) const {
        const ExtensionType* t = find(id);
        return t && t->services ? static_cast<const T*>(t->services.get()) : nullptr;
    }

private:
    std::vector<ExtensionType> types_;
    uint64_t version_ = 1;
};

}  // namespace me::render

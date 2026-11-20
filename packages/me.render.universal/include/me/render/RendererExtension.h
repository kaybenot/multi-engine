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

struct ExtensionShadowDraw {
    rhi::CommandList* cmd = nullptr;
    rhi::ResourceSet casterSet = {};
    uint32_t frameOffset = 0, materialOffset = 0;
    int cascade = 0;
    rhi::Format depthFormat = rhi::Format::Undefined;
    bool depthClamp = false;
};

/// A height map an extension gives global illumination (terrains, RendererExtension::giHeightfields):
/// the voxels of the scene under it are solid, so probes under the ground switch off and rays stop at it.
struct GiHeightfield {
    rhi::TextureView heights = {};  ///< R32F: height above `corner.y` (m), readable in compute shaders
    uint32_t resolution = 0;        ///< texels per side
    Vec3 corner;                    ///< world space (absolute): x, z of the map's corner, y of height 0
    float size = 0.0f;              ///< m per side
    float albedo[3] = {0.25f, 0.27f, 0.2f};  ///< linear: what bounced light off the terrain takes on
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
    /// Height maps for global illumination (terrains): what prepare() chose this frame. origin: render
    /// space -> world (GiHeightfield::corner is world space).
    virtual void giHeightfields(Vec3 /*origin*/, std::vector<GiHeightfield>& /*out*/) const {}
};

struct ExtensionType {
    std::string id;  // the package: "me.terrain"
    int order = 0;   // lower runs first (prepare, draws)
    std::function<std::unique_ptr<RendererExtension>()> create;  // nullptr: data only (collect / services)
    // Fills `out` (the extension's own data, created on first use) from the world for one view.
    // `client`: the client world's host (interpolated transforms, the server's clock) or nullptr.
    std::function<void(const World& world, const ClientHost* client, SceneLighting& lighting, std::shared_ptr<void>& out)> collect;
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

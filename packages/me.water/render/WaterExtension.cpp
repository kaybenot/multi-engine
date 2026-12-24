// The renderer extension "me.water": WaterSurface components drawn by the Universal Render Pipeline
// (Water). Registered while the package is loaded (WaterPackage.cpp).
#include "WaterRendering.h"

#include "WaterRenderer.h"
#include "me/render/RendererExtension.h"
#include "me/runtime/WorldHost.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::render {
namespace {

class WaterExtension final : public RendererExtension {
public:
    bool init(SceneRenderer&, const ExtensionInit& in, std::string* error) override {
        return water_.init(*in.device, in.post, in.frameSetLayout, error);
    }
    void shutdown() override { water_.shutdown(); }

    bool prepare(const ExtensionFrame& f) override {
        const auto* found = static_cast<const SceneWaters*>(f.data);
        return found && !found->waters.empty();
    }
    // the waves of this frame (compute), after the sky and the fog
    bool record(const ExtensionFrame& f) override {
        const auto* found = static_cast<const SceneWaters*>(f.data);
        local_.assign(found->waters.begin(), found->waters.end());  // world space -> render space
        for (SceneWater& w : local_) w.position = w.position - f.origin;
        Water::Inputs wi;
        wi.graph = f.graph;
        wi.frameIndex = f.frameIndex;
        wi.waters = &local_;
        wi.time = found->time >= 0.0 ? found->time : f.time;
        wi.quality = f.quality;
        wi.farPlane = f.farPlane;
        wi.reflections = f.reflections;
        wi.cameraPosition = f.camera;
        wi.origin = f.origin;
        wi.width = f.width;
        wi.height = f.height;
        wi.frameSet = f.frameSet;
        wi.frameOffset = f.frameOffset;
        wi.reads = f.reads;
        return water_.record(wi);
    }
    void recordAfterSky(RenderGraph& graph, RGTexture color, RGTexture depth) override { water_.recordSurfaces(graph, color, depth); }
    bool cameraInside() const override { return water_.cameraUnderwater(); }
    void prewarm(const ExtensionPrewarm& p) override {
        if (p.color != rhi::Format::Undefined) water_.prewarm(p.color, p.depth);
    }
    void recordCameraInside(RenderGraph& graph, RGTexture color, RGTexture depth) override { water_.recordUnderwater(graph, color, depth); }

private:
    Water water_;
    std::vector<SceneWater> local_;
};

void collect(const World& world, const WorldHost* client, SceneLighting&, std::shared_ptr<void>& out) {
    if (!out) out = std::make_shared<SceneWaters>();
    auto& found = *static_cast<SceneWaters*>(out.get());
    found.waters.clear();
    found.time = client ? client->hostTime() : -1.0;
    struct Components {  // resolved once per registry, not every frame (me/world/ComponentRegistry.h)
        Components() = default;
        explicit Components(const ComponentRegistry& r) : surface(r, kWaterSurfaceName), transform(r, kTransformName) {}
        ComponentHandle<WaterSurface> surface;
        ComponentHandle<Transform> transform;
    };
    const Components& components = resolvedComponents<Components>(world.registry());
    const ComponentId id = components.surface.id, transformId = components.transform.id;
    if (id == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(id)) {
        const auto* w = static_cast<const WaterSurface*>(world.get(id, e));
        SceneWater sw;
        sw.surface = *w;
        if (const auto* stored = transformId != kInvalidComponent ? static_cast<const Transform*>(world.get(transformId, e)) : nullptr) {
            Transform t = *stored;
            if (client) client->hostTransform(e, t);
            sw.position = t.position;
            sw.yaw = yawOf(t.rotation);
        }
        sw.entity = e;
        found.waters.push_back(sw);
    }
}

int g_registered = 0;

}  // namespace

void registerWaterRendering() {
    if (g_registered++) return;
    ExtensionType type;
    type.id = "me.water";
    type.order = 10;  // after the terrains (their shadows and depth are under the water)
    type.create = [] { return std::make_unique<WaterExtension>(); };
    type.collect = collect;
    type.tier = rhi::Tier::Compat;  // limited to low quality there (SceneRenderer::tierLimits)
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterWaterRendering() {
    if (g_registered == 0 || --g_registered) return;
    RendererExtensionRegistry::instance().remove("me.water");
}

}  // namespace me::render

// Renderer features written in C# (MultiEngine.Rendering.RendererFeature in the package's C#
// assembly MultiEngine.Rendering.Universal). The C# side registers its feature types here and
// gives the callbacks that create, configure and record them; while recording, it builds passes
// through the meRender* functions below, which wrap RenderContext. Nothing per draw call crosses
// into C#: a feature costs a few calls per frame.
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <memory>

#include <nlohmann/json.hpp>

#include "me/core/Export.h"
#include "me/core/Log.h"
#include "me/render/RendererFeature.h"
#include "me/render/SceneRenderer.h"

using namespace me;
using namespace me::render;

namespace {

struct ManagedFeatureCallbacks {
    int64_t (*create)(const char* type);  // 0 = failed
    void (*configure)(int64_t handle, const char* settingsJson);
    void (*setup)(int64_t handle, void* renderer);
    void (*record)(int64_t handle, void* context);
    void (*destroy)(int64_t handle);
    void (*prewarm)(int64_t handle, void* warm);  // FeaturePrewarm*
};

ManagedFeatureCallbacks& callbacks() {
    static ManagedFeatureCallbacks c{};
    return c;
}

constexpr const char* kManagedSource = "C#";

class ManagedRendererFeature final : public RendererFeature {
public:
    explicit ManagedRendererFeature(int64_t handle) : handle_(handle) {}
    ~ManagedRendererFeature() override { release(); }

    void configure(const nlohmann::json& settings) override {
        if (handle_ && callbacks().configure) callbacks().configure(handle_, settings.dump().c_str());
    }
    void create(SceneRenderer& renderer) override {
        if (handle_ && callbacks().setup) callbacks().setup(handle_, &renderer);
    }
    void destroy(SceneRenderer&) override { release(); }
    void record(RenderContext& ctx) override {
        if (handle_ && callbacks().record) callbacks().record(handle_, &ctx);
    }
    void prewarm(FeaturePrewarm& warm) override {
        if (handle_ && callbacks().prewarm) callbacks().prewarm(handle_, &warm);
    }

private:
    void release() {
        if (handle_ && callbacks().destroy) callbacks().destroy(handle_);
        handle_ = 0;
    }
    int64_t handle_ = 0;
};

RenderContext& ctxOf(void* c) { return *static_cast<RenderContext*>(c); }
FeaturePrewarm& warmOf(void* w) { return *static_cast<FeaturePrewarm*>(w); }
RGTexture texture(uint32_t id) { return RGTexture{id}; }

}  // namespace

// ---------------------------------------------------------------------------- registration

extern "C" ME_EXPORT void meRenderSetManagedCallbacks(const ManagedFeatureCallbacks* c) { callbacks() = c ? *c : ManagedFeatureCallbacks{}; }

// fieldsJson: [{"name", "kind" (FeatureField::Kind as a number), "default", "min", "max", "options": [], "tooltip"}]
extern "C" ME_EXPORT void meRenderRegisterManagedFeature(const char* id, const char* displayName, const char* description, int32_t injection,
                                                         const char* fieldsJson) {
    FeatureType t;
    t.id = id ? id : "";
    t.displayName = displayName ? displayName : t.id;
    t.description = description ? description : "";
    t.defaultInjection = static_cast<InjectionPoint>(std::clamp(injection, 0, kInjectionPointCount - 1));
    t.source = kManagedSource;
    t.tier = rhi::Tier::Compat;  // C# features draw materials and meshes: every device
    try {
        const nlohmann::json fields = nlohmann::json::parse(fieldsJson ? fieldsJson : "[]");
        for (const auto& f : fields) {
            FeatureField field;
            field.name = f.value("name", "");
            field.kind = static_cast<FeatureField::Kind>(f.value("kind", 0));
            field.defaultValue = f.contains("default") ? f["default"] : nlohmann::json();
            field.min = f.value("min", 0.0f);
            field.max = f.value("max", 0.0f);
            field.tooltip = f.value("tooltip", "");
            if (f.contains("options"))
                for (const auto& o : f["options"]) field.options.push_back(o.get<std::string>());
            t.fields.push_back(std::move(field));
        }
    } catch (const std::exception& e) {
        logError("renderer feature {}: bad field list: {}", t.id, e.what());
    }
    const std::string typeId = t.id;
    t.create = [typeId]() -> std::unique_ptr<RendererFeature> {
        if (!callbacks().create) return nullptr;
        const int64_t handle = callbacks().create(typeId.c_str());
        if (!handle) throw std::runtime_error("the C# class could not be created (see the console)");
        return std::make_unique<ManagedRendererFeature>(handle);
    };
    RendererFeatureRegistry::instance().add(std::move(t));
}

// Before the game's C# is unloaded (hot reload): renderers recreate their features afterwards.
extern "C" ME_EXPORT void meRenderUnregisterManagedFeatures() { RendererFeatureRegistry::instance().removeSource(kManagedSource); }

// ---------------------------------------------------------------------------- RenderContext

extern "C" ME_EXPORT void* meRenderContextRenderer(void* c) { return &ctxOf(c).renderer(); }
extern "C" ME_EXPORT uint32_t meRenderCameraColor(void* c) { return ctxOf(c).cameraColor().id; }
extern "C" ME_EXPORT uint32_t meRenderCameraDepth(void* c) { return ctxOf(c).cameraDepth().id; }
extern "C" ME_EXPORT void meRenderSetCameraColor(void* c, uint32_t t) { ctxOf(c).setCameraColor(texture(t)); }
extern "C" ME_EXPORT int32_t meRenderInjectionPoint(void* c) { return static_cast<int32_t>(ctxOf(c).injectionPoint()); }

// out: width, height of the camera targets; then of texture `t` (0 x 0 when invalid)
extern "C" ME_EXPORT void meRenderSize(void* c, uint32_t t, uint32_t* width, uint32_t* height) {
    RenderContext& ctx = ctxOf(c);
    if (t == RGTexture::kNone) {
        *width = ctx.width();
        *height = ctx.height();
        return;
    }
    const RGTextureDesc& d = ctx.graph().desc(texture(t));
    *width = d.width;
    *height = d.height;
}

extern "C" ME_EXPORT uint32_t meRenderCreateTexture(void* c, const char* name, uint32_t width, uint32_t height, int32_t format) {
    return ctxOf(c).createTexture(name ? name : "Texture", width, height, static_cast<rhi::Format>(format)).id;
}

// The camera this frame: view and projection (column-major, 16 floats each), position, time.
extern "C" ME_EXPORT void meRenderCamera(void* c, float* view16, float* projection16, float* position3, float* time2) {
    const SceneView& v = ctxOf(c).view();
    std::memcpy(view16, &v.view.m[0][0], sizeof(float) * 16);
    const Mat4 projection = v.depthProjection();  // what the camera depth is drawn with
    std::memcpy(projection16, &projection.m[0][0], sizeof(float) * 16);
    position3[0] = v.cameraPosition.x;
    position3[1] = v.cameraPosition.y;
    position3[2] = v.cameraPosition.z;
    time2[0] = v.time;
    time2[1] = v.deltaTime;
}

struct DrawRenderersNative {
    int32_t queue;
    uint32_t layerMask;
    uint32_t overrideMaterial;  // UINT32_MAX = none
    uint32_t color, depth;      // UINT32_MAX = the camera's
    int32_t noDepth;
    int32_t depthTest, depthWrite, cull;  // -1 = the material's
};

extern "C" ME_EXPORT void meRenderDrawRenderers(void* c, const char* pass, const DrawRenderersNative* n) {
    DrawRenderersSettings s;
    s.queue = static_cast<RenderQueue>(std::clamp(n->queue, 0, 2));
    s.layerMask = n->layerMask;
    s.overrideMaterial = n->overrideMaterial;
    s.color = texture(n->color);
    s.depth = texture(n->depth);
    s.noDepth = n->noDepth != 0;
    s.depthTest = n->depthTest;
    s.depthWrite = n->depthWrite;
    s.cull = n->cull;
    ctxOf(c).drawRenderers(pass ? pass : "Draw Renderers", s);
}

extern "C" ME_EXPORT void meRenderFullScreen(void* c, const char* pass, uint32_t material, uint32_t source, uint32_t destination) {
    ctxOf(c).fullScreen(pass ? pass : "Full Screen", material, texture(source), texture(destination));
}

extern "C" ME_EXPORT void meRenderBlit(void* c, const char* pass, uint32_t source, uint32_t destination) {
    ctxOf(c).blit(pass ? pass : "Blit", texture(source), texture(destination));
}

// groups of passes (RenderContext.Group in C#): the Frame Debugger's tree, the profiler's GPU track
extern "C" ME_EXPORT void meRenderBeginGroup(void* c, const char* name) { ctxOf(c).graph().beginGroup(name ? name : "Group"); }
extern "C" ME_EXPORT void meRenderEndGroup(void* c) { ctxOf(c).graph().endGroup(); }

// ---------------------------------------------------------------------------- FeaturePrewarm (RendererFeature.Prewarm in C#)

extern "C" ME_EXPORT void* meRenderPrewarmRenderer(void* w) { return &warmOf(w).renderer(); }
extern "C" ME_EXPORT int32_t meRenderPrewarmInjectionPoint(void* w) { return static_cast<int32_t>(warmOf(w).injectionPoint()); }

// n's color / depth textures are not read (there is no frame): colorFormat < 0 = the camera color's
extern "C" ME_EXPORT void meRenderPrewarmDrawRenderers(void* w, const DrawRenderersNative* n, int32_t colorFormat) {
    DrawRenderersSettings s;
    s.queue = static_cast<RenderQueue>(std::clamp(n->queue, 0, 2));
    s.layerMask = n->layerMask;
    s.overrideMaterial = n->overrideMaterial;
    s.noDepth = n->noDepth != 0;
    s.depthTest = n->depthTest;
    s.depthWrite = n->depthWrite;
    s.cull = n->cull;
    warmOf(w).drawRenderers(s, colorFormat < 0 ? rhi::Format::Undefined : static_cast<rhi::Format>(colorFormat));
}

extern "C" ME_EXPORT void meRenderPrewarmFullScreen(void* w, uint32_t material, int32_t destinationFormat) {
    warmOf(w).fullScreen(material, destinationFormat < 0 ? rhi::Format::Undefined : static_cast<rhi::Format>(destinationFormat));
}

// ---------------------------------------------------------------------------- materials (renderer = SceneRenderer*)

extern "C" ME_EXPORT uint32_t meRenderMaterialCreate(void* renderer, uint64_t asset) {
    return static_cast<SceneRenderer*>(renderer)->createMaterialFrom(asset);
}
extern "C" ME_EXPORT uint32_t meRenderBuiltinEffect(void* renderer, int32_t effect) {
    SceneRenderer& r = *static_cast<SceneRenderer*>(renderer);
    return r.createMaterial(r.builtinEffectShader(static_cast<BuiltinEffect>(std::clamp(effect, 0, 4))), MaterialFile{});
}
extern "C" ME_EXPORT void meRenderMaterialSet(void* renderer, uint32_t material, const char* reference, float x, float y, float z, float w) {
    static_cast<SceneRenderer*>(renderer)->setMaterialValue(material, reference ? reference : "", {x, y, z, w});
}
extern "C" ME_EXPORT void meRenderMaterialDestroy(void* renderer, uint32_t material) {
    if (material) static_cast<SceneRenderer*>(renderer)->destroyMaterial(material);
}
extern "C" ME_EXPORT int32_t meRenderMaterialIsFullScreen(void* renderer, uint32_t material) {
    return static_cast<SceneRenderer*>(renderer)->isFullScreen(material) ? 1 : 0;
}

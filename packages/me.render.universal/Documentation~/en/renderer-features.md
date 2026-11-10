# Writing renderer features

A renderer feature adds passes to the frame at one injection point. It does not draw anything itself while recording: it **describes** passes, and the render graph executes them later in C++. That is why features are cheap and why C# features are as fast as C++ ones.

## In C#

A feature is a class deriving from [RendererFeature](api:MultiEngine.Rendering.RendererFeature), usually in `Scripts/Client` (features run where there is rendering: game clients and the editor). The class is found automatically after a script build; the [RendererFeature](api:MultiEngine.Rendering.RendererFeatureAttribute) attribute gives it a name, a default injection point and a description.

| Member | Called |
|---|---|
| `Create(Renderer)` | once, before the first frame: create materials |
| `Record(RenderContext)` | every frame and camera, at the feature's injection point |
| `OnSettingsChanged()` | after the fields changed in Project Settings |
| `Destroy()` | when the instance goes away; materials it created are freed anyway |

**Settings.** Public fields are the feature's settings, shown and saved in Project Settings: `float` (with [Range](api:MultiEngine.Rendering.RangeAttribute) a slider), `int`, `bool`, enums, `Vector4` with [Color](api:MultiEngine.Rendering.ColorAttribute), `AssetRef` (a material), `uint` with [LayerMask](api:MultiEngine.Rendering.LayerMaskAttribute) (rendering layers) and `string`. [Tooltip](api:MultiEngine.Rendering.TooltipAttribute) adds help text.

**What [RenderContext](api:MultiEngine.Rendering.RenderContext) offers:**

| Call | Adds |
|---|---|
| `FullScreen(name, material, source, destination)` | a full-screen triangle with a material that reads `source` as Blit Source; source and destination may be the same texture |
| `DrawRenderers(name, settings)` | the scene's objects again, filtered by queue and rendering layers, with optional override material, depth test, depth write and culling, into any targets |
| `Blit(name, source, destination)` | a copy (scaled when sizes differ) |
| `CreateTexture(name, w, h, format)` | a temporary texture for this frame |
| `SetCameraColor(texture)` | makes another texture the camera image (the rest of the frame and the screen use it) |
| `CameraColor`, `CameraDepth`, `Width`, `Height`, `GetCamera(...)` | the frame's targets and camera |

Materials come from the [Renderer](api:MultiEngine.Rendering.Renderer): `CreateEffect(BuiltinEffect.X)` or `CreateMaterial(asset)` for a `.mat` / `.shadergraph` (Full Screen graphs for `FullScreen`, any graph as an override material). [Material.SetFloat / SetVector / SetColor](api:MultiEngine.Rendering.Material) set its properties by reference name.

**Chaining passes** through a temporary texture:

```csharp
public override void Record(RenderContext ctx)
{
    var toned = ctx.CreateTexture(Name + " Sepia", ctx.Width, ctx.Height);
    ctx.FullScreen(Name + " Sepia", _sepia!, ctx.CameraColor, toned);
    ctx.FullScreen(Name + " Vignette", _vignette!, toned, ctx.CameraColor);
}
```

**Drawing objects again** - objects on rendering layer 1 visible through walls:

```csharp
public override void Record(RenderContext ctx)
{
    ctx.DrawRenderers(Name, new DrawRenderersSettings(RenderQueue.Opaque)
    {
        LayerMask = 1u << 1,
        OverrideMaterial = _xray,          // e.g. a flat, bright shader graph; null = their own materials
        DepthTest = DepthTest.Greater,     // only where something nearer is already drawn
        DepthWrite = false,
    });
}
```

Errors: an exception in `Record` switches the feature off until it is created again (its settings change, or the scripts are rebuilt) and is reported in the console - the rest of the frame still renders.

## In C++

A native package registers a feature type in `RendererFeatureRegistry` (`me/render/RendererFeature.h`) and implements `me::render::RendererFeature`. The C++ API has everything the C# one has, plus the graph itself (`ctx.graph()`) for compute passes, custom pipelines or anything else the [render graph](package:me.graphics) can express.

```cpp
#include "me/packages/Package.h"
#include "me/render/RendererFeature.h"
#include "me/render/SceneRenderer.h"
using namespace me::render;

class TintFeature final : public RendererFeature {
    uint64_t asset_ = 0;
    void configure(const nlohmann::json& s) override { asset_ = s.value("material", uint64_t{0}); }
    void record(RenderContext& ctx) override {
        MaterialHandle m = ctx.renderer().materialFor(asset_);  // a Full Screen shader graph
        ctx.fullScreen(ctx.name(), m, ctx.cameraColor(), ctx.cameraColor());
    }
};

class TintPackage final : public me::Package {
public:
    TintPackage() {
        RendererFeatureRegistry::instance().add({
            .id = "MyStudio.Tint", .displayName = "Tint", .description = "A Full Screen graph over the image.",
            .defaultInjection = InjectionPoint::BeforePostProcessing,
            .fields = {{"material", FeatureField::Kind::Material, uint64_t{0}, 0, 0, {}, "A Full Screen shader graph."}},
            .create = [] { return std::make_unique<TintFeature>(); },
            .source = "com.mystudio.tint"});
    }
    ~TintPackage() override { RendererFeatureRegistry::instance().removeSource("com.mystudio.tint"); }
};
```

The package depends on `me.render.universal` in its `package.json` and is built against the SDK like any native package (`me_add_package(... RUNTIME_FACTORY createTintPackage)`).

## Performance

- A feature costs its passes and nothing more. Recording runs once per frame and camera; building and compiling the graph takes microseconds for dozens of passes.
- **C# is not slower here.** `Record` makes a few calls that describe passes (a few microseconds per frame); the drawing - pipeline binding, descriptor sets, draw calls, barriers - always happens in C++. A C# post-processing effect and the same effect in C++ produce the same GPU work. Unity's URP works the same way.
- What does cost GPU time is the work itself: every full-screen pass reads and writes the whole image, and `DrawRenderers` draws the selected objects again. The Frame Debugger shows each pass's GPU time.
- Temporary textures are pooled: the same size and format next frame gets the same image, and textures whose lifetimes don't overlap share memory.
- Passes nobody reads are culled: a feature that renders into a texture no one uses costs nothing on the GPU.

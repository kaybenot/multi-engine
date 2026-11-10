# Universal Render Pipeline

The engine's default render pipeline, used by game clients and the editor:

- **clustered forward lighting**: thousands of point, spot and area lights, each pixel shaded only by the lights of its cluster;
- **shadows**: cascaded shadow maps for the sun, an atlas for local lights, hardware PCF or PCSS soft shadows, caching of static shadows;
- **materials and shader graphs** ([Shader Graph](package:me.shadergraph)), instanced drawing, transparent objects sorted back to front;
- **GPU skinning**: skinned models posed by the [Animation](package:me.animation) package are deformed once per frame by the *Skinning* compute pass; shadows and renderer features draw the result like any mesh;
- a **render graph** ([Graphics](package:me.graphics)) built every frame, and **renderer features** that add passes to it.

## The frame and its injection points

Every frame the pipeline describes its passes to a render graph. Between them are **injection points** where renderer features add their own passes:

```text
BeforeRendering
BeforeShadows        | Shadows      (cascades of the sun, atlas of local lights)
AfterShadows
BeforeOpaque         | Opaque       (clears the camera targets unless a feature drew first)
AfterOpaque          | Grid         (editor only)
BeforeTransparent    | Transparent  (back to front)
AfterTransparent
BeforePostProcessing
AfterPostProcessing
AfterRendering       | Final        (copies the camera image to the screen if a feature replaced it)
```

The graph then does the Vulkan work: barriers, temporary textures (sharing memory when their lifetimes don't overlap) and culling of passes whose output nobody uses. Window → Analysis → Frame Debugger shows the result: every pass, its textures and GPU time.

## Renderer features

Project Settings → Rendering → **Renderer Features** is the pipeline's list of extra passes, like URP's Renderer Features in Unity: add a feature, place it at an injection point, set its fields, reorder or switch it off. Two are built in:

| Feature | Does |
|---|---|
| **Full Screen Pass** | draws a material over the whole image: a built-in effect (Grayscale, Invert, Sepia, Vignette) or a Shader Graph of the *Full Screen* type, which reads the image so far (*Blit Source*) and the depth (*Scene Depth*) |
| **Render Objects** | draws objects of a queue and rendering layers again, optionally with another material and depth test: outlines, objects seen through walls, a layer always on top |

Your own features are C# classes in the game's scripts (or C++ in a package). They appear in the same list.

## Usage example

A post-processing effect in C#, without C++ or shaders - `Scripts/Client/DamageFlash.cs`:

```csharp
using MultiEngine.Rendering;

[RendererFeature("Damage Flash", InjectionPoint.BeforePostProcessing, Description = "Tints the screen when hurt.")]
public sealed class DamageFlash : RendererFeature
{
    [Range(0, 1)] public float Strength = 0.5f;   // public fields = settings in Project Settings

    Material? _effect;

    protected override void Create(Renderer renderer) => _effect = renderer.CreateEffect(BuiltinEffect.Sepia);

    public override void Record(RenderContext ctx)
    {
        _effect!.SetFloat("_Intensity", Strength);
        ctx.FullScreen("Damage Flash", _effect, ctx.CameraColor, ctx.CameraColor);
    }
}
```

Build the scripts, then Project Settings → Rendering → Renderer Features → **Add Renderer Feature** → *Damage Flash*. For your own look, make a Full Screen shader graph (Project → Create → Full Screen Shader Graph) and use `renderer.CreateMaterial(asset)` instead of a built-in effect.

The **Renderer Features (C#)** sample has three complete features: one pass, two passes chained through a temporary texture, and drawing chosen objects again through walls. [Writing renderer features](renderer-features.md) explains the whole API, the C++ side and the performance.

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
BeforePostProcessing | Exposure, Bloom, Color Grading LUT, Uber Post (HDR -> the screen)
AfterPostProcessing
AfterRendering       | Encode sRGB  (when features ran after post-processing)
```

The graph then does the Vulkan work: barriers, temporary textures (sharing memory when their lifetimes don't overlap) and culling of passes whose output nobody uses. Window → Analysis → Frame Debugger shows the result: every pass, its textures and GPU time.

## HDR and post-processing

The scene is drawn into a **half-float, linear, pre-exposed** camera color: every light is multiplied by the exposure the frame is expected to have, so the sun's 100000 lux fit in 16-bit floats and precision is where the image is. **Post-processing** then runs as a few passes of the render graph, between the *BeforePostProcessing* and *AfterPostProcessing* injection points:

| Pass | What it does |
|---|---|
| Exposure Histogram, Exposure | Automatic exposure: a histogram of the image's EV100 (center weighted or average), the average between two percentiles, eased towards from the last frame. Read back by the CPU a couple of frames later for the next frames' pre-exposure. Fixed modes skip the histogram. |
| Bloom Prefilter / Down / Up | A chain of textures from half (or quarter) resolution down to a few pixels and back up: soft threshold, 13-tap filtering, tent upsampling. |
| Color Grading LUT | White balance, contrast, lift / gamma / gain, shadows / midtones / highlights, split toning, hue and saturation and the tonemapper, baked into a lookup table (16³, 32³ or 64³, in ARRI LogC). Only when a value changed. |
| Uber Post | One full-screen pass: lens distortion, chromatic aberration, exposure, bloom and lens dirt, vignette, the LUT, film grain, sRGB encoding with dithering. |

What they do comes from the camera's **volumes** ([Volumes](package:me.rendering/volumes.md)); what they may cost from the **quality level** (Project Settings → Quality). Without volumes the image is neutral: a fixed exposure that shows the default sun as before, no tonemapping.

Renderer features before post-processing see the HDR image (values above 1, pre-exposed); after it, the graded image, linear 0..1. In shaders, `meFrame.exposure.x` is the pre-exposure and `meExposed(nits)` turns a physical luminance into the image's scale; emission and unlit colors are not exposed (an emission of 1 shows as white at any exposure).

## Anti-aliasing and render scale

Chosen per quality level (Project Settings → Quality → Anti-aliasing):

- **TAA** (temporal): every frame the projection moves by a sub-pixel offset (Halton sequence); motion vectors come from the depth (camera) and from a small pass that draws only the entities that moved since the last frame (`DrawItem::entity`). The resolve blends the frame with the reprojected history (Catmull-Rom fetch, variance clipping in YCoCg, depth-dilated motion, anti-flicker weighting, optional sharpening). With a **render scale** below 1 the scene is drawn smaller and TAA reconstructs the full resolution (temporal upscaling). The motion vectors are in the graph as `MotionVectors` for features (motion blur, your own effects).
- **SMAA** (morphological, orthogonal patterns) and **FXAA**: after tonemapping, no history: no ghosting, a little more shimmer.
- **None**.

Renderers that are never given a quality level (thumbnails, previews) use no temporal AA.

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

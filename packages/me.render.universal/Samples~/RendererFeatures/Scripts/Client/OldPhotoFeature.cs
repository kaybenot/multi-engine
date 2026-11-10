using MultiEngine.Rendering;

namespace Samples.RendererFeatures;

// Old Photo - a post-processing renderer feature in C# (sample of package me.render.universal).
//
// After importing: Project Settings > Rendering > Renderer Features > Add Renderer Feature >
// "Old Photo (sample)". Its public fields become the settings shown there.
//
// Two full-screen passes chained through a temporary texture: sepia into "Old Photo Sepia", then a
// vignette from it back into the camera image. The render graph creates the texture, inserts the
// barriers and reuses the memory for other textures later in the frame.
[RendererFeature("Old Photo (sample)", InjectionPoint.BeforePostProcessing, Description = "Sepia tone and dark corners: two passes chained through a temporary texture.")]
public sealed class OldPhotoFeature : RendererFeature
{
    [Range(0, 1), Tooltip("How much of the sepia tone is applied.")]
    public float Sepia = 0.8f;
    [Range(0, 1), Tooltip("How dark the corners get.")]
    public float Vignette = 0.6f;

    Material? _sepia, _vignette;

    protected override void Create(Renderer renderer)
    {
        // built-in effects; a Full Screen shader graph works the same: renderer.CreateMaterial(asset)
        _sepia = renderer.CreateEffect(BuiltinEffect.Sepia);
        _vignette = renderer.CreateEffect(BuiltinEffect.Vignette);
    }

    public override void Record(RenderContext ctx)
    {
        _sepia!.SetFloat("_Intensity", Sepia);
        _vignette!.SetFloat("_Intensity", Vignette);
        var toned = ctx.CreateTexture(Name + " Sepia", ctx.Width, ctx.Height);
        ctx.FullScreen(Name + " Sepia", _sepia, ctx.CameraColor, toned);
        ctx.FullScreen(Name + " Vignette", _vignette, toned, ctx.CameraColor);
    }
}

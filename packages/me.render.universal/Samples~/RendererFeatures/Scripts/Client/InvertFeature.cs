using MultiEngine.Rendering;

namespace Samples.RendererFeatures;

// Invert - the smallest renderer feature: one full-screen pass reading and writing the camera
// image (sample of package me.render.universal).
[RendererFeature("Invert (sample)", InjectionPoint.AfterPostProcessing, Description = "Negative image.")]
public sealed class InvertFeature : RendererFeature
{
    [Range(0, 1)] public float Strength = 1f;

    Material? _effect;

    protected override void Create(Renderer renderer) => _effect = renderer.CreateEffect(BuiltinEffect.Invert);

    public override void Record(RenderContext ctx)
    {
        _effect!.SetFloat("_Intensity", Strength);
        ctx.FullScreen(Name, _effect, ctx.CameraColor, ctx.CameraColor);
    }
}

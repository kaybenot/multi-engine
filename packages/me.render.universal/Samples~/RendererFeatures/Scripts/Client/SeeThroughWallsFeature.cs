using MultiEngine;
using MultiEngine.Rendering;
using TooltipAttribute = MultiEngine.Rendering.TooltipAttribute;  // MultiEngine has an inspector Tooltip too

namespace Samples.RendererFeatures;

// See Through Walls - draws chosen objects again where something hides them (sample of package
// me.render.universal), like the "Render Objects" feature but written in C#.
//
// After importing: put the objects on rendering layer 1 (Inspector > Model > Rendering Layers),
// then Project Settings > Rendering > Renderer Features > Add Renderer Feature > "See Through
// Walls (sample)". Optionally pick a material (e.g. a flat, bright shader graph) for the hidden parts.
[RendererFeature("See Through Walls (sample)", InjectionPoint.AfterOpaque, Description = "Draws objects of the chosen layers where they are hidden behind others.")]
public sealed class SeeThroughWallsFeature : RendererFeature
{
    [LayerMask, Tooltip("Which objects (Inspector > Model > Rendering Layers). The default, 2, is layer 1.")]
    public uint Layers = 2;
    [Tooltip("Material of the hidden parts; empty: the objects' own materials.")]
    public AssetRef HiddenMaterial;

    Material? _material;
    bool _materialChanged = true;

    // the material is (re)created in Record, after a setting changed
    protected override void OnSettingsChanged() => _materialChanged = true;

    public override void Record(RenderContext ctx)
    {
        if (_materialChanged)
        {
            _material?.Destroy();
            _material = HiddenMaterial.IsValid ? ctx.Renderer.CreateMaterial(HiddenMaterial) : null;
            _materialChanged = false;
        }
        var settings = new DrawRenderersSettings(RenderQueue.Opaque)
        {
            LayerMask = Layers,
            OverrideMaterial = _material,
            DepthTest = DepthTest.Greater,  // only where something nearer is already drawn
            DepthWrite = false,
        };
        ctx.DrawRenderers(Name, settings);
    }
}

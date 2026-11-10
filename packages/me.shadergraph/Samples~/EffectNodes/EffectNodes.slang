// Effect Nodes - the sample of package me.shadergraph: a node library.
//
// Every function marked "@node Category/Name" in a .slang file under Assets shows up in the Shader
// Graph node menu under Custom/<Category>. Parameters are the node's inputs ("/*= value*/" is the
// default shown on the node); "out" parameters and the return value ("Out") are its outputs.
//
// Try it: in the Project panel Create > Full Screen Shader Graph, then Blit Source -> Posterize -> Scanlines (Color)
// -> Base Color. Save, and use the graph as the material of a Full Screen Pass in Project
// Settings > Rendering > Renderer Features: a retro screen effect without writing any C++.
#include "me_nodes.slang"

// @node Retro/Posterize: Reduces each color channel to a few levels.
float3 Posterize(float3 Color, float Levels /*= 6*/)
{
    float l = max(Levels, 2.0);
    return floor(saturate(Color) * l) / (l - 1.0);
}

// @node Retro/Scanlines: Darkens every other row of pixels, like an old monitor.
float3 Scanlines(float3 Color, float2 UV, float Lines /*= 240*/, float Strength /*= 0.35*/)
{
    float wave = 0.5 + 0.5 * sin(UV.y * Lines * 2.0 * ME_PI);
    return Color * (1.0 - Strength * wave);
}

// @node Retro/Pixelate UV: Snaps UV to a grid of big pixels (feed it into a texture sample).
float2 PixelateUV(float2 UV, float2 Cells /*= float2(160, 90)*/)
{
    float2 c = max(Cells, float2(1, 1));
    return (floor(UV * c) + 0.5) / c;
}

// @node Masks/Vignette: 1 in the middle of the screen, falling to 0 in the corners.
float VignetteMask(float2 UV, float Radius /*= 0.75*/, float Softness /*= 0.45*/)
{
    float d = length(UV - 0.5) * 1.41421356;
    return 1.0 - smoothstep(Radius - Softness, Radius, d);
}

// @node Masks/Rim: Bright where the surface turns away from the camera (outline glow on lit graphs).
float Rim(float3 NormalWS, float3 ViewDirWS, float Power /*= 3*/)
{
    return pow(1.0 - saturate(dot(normalize(NormalWS), normalize(ViewDirWS))), Power);
}

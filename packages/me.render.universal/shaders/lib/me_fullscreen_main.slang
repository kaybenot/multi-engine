// Multi Engine shader library: the entry points around a shader graph with the Full Screen
// material type (renderer features). The including file defines sgSurface() like any graph
// (me_graph_main.slang); here it runs once per pixel of the target:
//   UV            0..1 on screen, (0,0) = top left
//   Position      world position of what the camera depth shows under the pixel
//   Screen Pos.   0..1 from the bottom left (like other graphs)
// The output is Base Color (+ Emission), linear; with "Blend" output, mixed by Alpha.
#pragma once
#include "me_fullscreen.slang"

#ifndef ME_TRANSPARENT
#define ME_TRANSPARENT 0
#endif

[shader("vertex")]
MEFullscreenVaryings vsMain(uint vertexId : SV_VulkanVertexID) { return vsFullscreen(vertexId); }

[shader("fragment")]
float4 psMain(MEFullscreenVaryings v) : SV_Target
{
    float depth = meSampleSceneDepth(v.uv);
    float3 positionWS = meWorldPositionFromDepth(v.uv, depth);

    MEGraphInput g;
    g.instance.position = float3(0, 0, 0);
    g.instance.yaw = 0;
    g.instance.scale = float3(1, 1, 1);
    g.instance.pitch = 0;
    g.instance.tint = float4(1, 1, 1, 1);
    g.instance.roll = 0;
    g.instance.highlight = 0;
    g.instance.light = 0;
    g.positionOS = positionWS;
    g.positionWS = positionWS;
    g.normalOS = float3(0, 1, 0);
    g.normalWS = float3(0, 1, 0);
    g.tangentOS = float3(1, 0, 0);
    g.tangentWS = float3(1, 0, 0);
    g.bitangentOS = float3(0, 0, 1);
    g.bitangentWS = float3(0, 0, 1);
    g.bindPositionOS = positionWS;
    g.bindNormalOS = float3(0, 1, 0);
    g.viewVectorWS = meFrame.cameraPos.xyz - positionWS;
    g.viewDirWS = normalize(g.viewVectorWS + float3(0, 1e-6, 0));
    g.uv0 = float4(v.uv, 0, 0);
    g.lightUv = float2(0, 0);
    g.vertexColor = float4(1, 1, 1, 1);
    g.color = float4(1, 1, 1, 1);
    g.clipPos = float4(v.uv * 2.0 - 1.0, depth, 1);
    g.screenPos = float4(v.uv.x, 1.0 - v.uv.y, depth, 1);
    g.pixelPos = float4(v.position.xy, depth, 1);
    g.frontFace = true;
    g.instanceId = 0;
    g.vertexId = 0;

    SGSurface s = sgSurface(g);
#if ME_TRANSPARENT
    float alpha = saturate(s.alpha);
#else
    float alpha = 1.0;
#endif
    return meOutput(s.baseColor + s.emission, alpha);
}

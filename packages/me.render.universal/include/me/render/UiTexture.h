#pragma once
// UI drawn into render textures (package me.ui: UiDocument::targetTexture): in-game screens, terminals, control
// panels that any material shows. The UI package lays a document out and draws it with ImGui's draw lists like every
// other document, then hands the triangles to the renderer as a UiTextureDraw (no ImGui types here):
//
//   UiTextureDraw draw;
//   draw.renderTexture = assetId;                // a .rendertexture (GpuResources::renderTextureSize)
//   draw.vertices = ...; draw.indices = ...;     // pixels of the texture, from its top-left corner
//   draw.commands.push_back({first, count, {x0, y0, x1, y1}, view, -1});   // a texture view, or an image of `images`
//   renderer.queueUiTexture(std::move(draw));    // while the frame's UI is built
//   ...
//   renderer.drawUiTextures(cmd, frameIndex);    // render::ClientFrame::renderGameView, before every camera
//
// Each queued draw is rasterized into an RGBA8 picture of the texture's size (alpha blended over a clear color, like the
// UI over the screen: the same bytes), then copied into the render texture, as cameras do (docs/design/render-targets.md):
// materials sample linear colors and a screen never samples itself. Design: docs/design/game-ui-stage3.md.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "me/rhi/Rhi.h"

namespace me::render {

// The layout of ImGui's ImDrawVert: position (texture pixels), UV, color (RGBA8, R in the lowest byte).
struct UiVertex {
    float x = 0.0f, y = 0.0f;
    float u = 0.0f, v = 0.0f;
    uint32_t color = 0xFFFFFFFFu;
};
static_assert(sizeof(UiVertex) == 20);

// Pixels the CPU has (ImGui's font atlas): uploaded once and again when `changed`, kept by `key` between frames.
struct UiImage {
    uint64_t key = 0;
    uint32_t width = 0, height = 0;
    uint32_t bytesPerPixel = 4;      // 4: RGBA8; 1: alpha only (white with that alpha)
    const uint8_t* pixels = nullptr; // read while drawUiTextures() records (it copies them)
    bool changed = false;
};

struct UiDrawCommand {
    uint32_t firstIndex = 0, indexCount = 0;
    float clip[4] = {0, 0, 0, 0};  // x0, y0, x1, y1 in texture pixels: nothing is drawn outside
    rhi::TextureView texture;      // sampled (SHADER_READ_ONLY); none: `image`, or white
    int32_t image = -1;            // into UiTextureDraw::images
};

struct UiTextureDraw {
    uint64_t renderTexture = 0;
    std::vector<UiVertex> vertices;
    std::vector<uint32_t> indices;  // into vertices
    std::vector<UiDrawCommand> commands;
    std::vector<UiImage> images;
    float clear[4] = {0, 0, 0, 0};  // sRGB-encoded, straight alpha
    std::string label = "UI";       // in the Frame Debugger and the profiler's GPU track (the document's name)
};

// ---- layers: parts of a UI drawn on their own and put into it as a picture (soft-edged and image masks)
//
// A UI (over the screen or in a render texture) queues a masked part while it is built and gets back the texture and
// UVs to draw in its place, one quad on the same pixels:
//
//   UiLayer layer;
//   if (renderer.queueUiLayer(std::move(draw), ImGui::GetFrameCount(), layer))
//       list->AddImage(ImTextureID(layer.texture), topLeft, bottomRight, {layer.uv[0], layer.uv[1]}, {layer.uv[2], layer.uv[3]});
//
// drawUiTextures() draws the layers before everything that samples them, several of a frame in one picture (a page). A
// layer may show other layers queued before it (masks inside masks).

enum class UiMaskKind : uint8_t { Rounded, Ellipse, Polygon, Image };

struct UiMask {
    UiMaskKind kind = UiMaskKind::Rounded;
    float rect[4] = {0, 0, 0, 0};    // the masked element: x, y, width, height
    float radius = 0.0f;             // Rounded: of its corners
    float feather = 0.0f;            // width of the soft edge, inwards from the shape's outline (at least one pixel)
    std::vector<std::array<float, 2>> points;  // Polygon: its corners
    uint64_t image = 0;              // Image: a texture asset (or render texture)
    float imageUv[4] = {0, 0, 1, 1}; // Image: its UV at the element's top left and bottom right corners
    bool luminance = false;          // Image: its brightness (times its alpha) instead of its alpha
    bool invert = false;             // Image: shows where the image is not
};

struct UiLayerDraw {
    UiTextureDraw content;           // renderTexture and clear are not used
    uint32_t width = 0, height = 0;  // pixels; the content's vertices, clip rects and the mask are in them from the top left
    UiMask mask;
};

struct UiLayer {
    uint64_t texture = 0;            // an ImTextureID (uiAddTexture)
    float uv[4] = {0, 0, 1, 1};      // top left, bottom right
};

}  // namespace me::render

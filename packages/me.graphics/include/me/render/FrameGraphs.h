#pragma once
// Graphs of the last frames over a client's view (me/core/FrameReport.h): one bar per frame, split into where its time
// went on the CPU and on the GPU, and how far the movement in each picture was from the time that passed. The game client
// shows them with F3 (pressed twice), the editor's Game view with Play Settings > Frame time graphs.
#include <imgui.h>

#include <string_view>

namespace me::render {

/// Draws the panel with its lower left corner there. `size`: the height of its text (0: ImGui's font size).
void drawFrameGraphs(ImDrawList* draw, ImVec2 bottomLeft, float size = 0.0f);

/// Draws what each stage and effect of the picture takes on the graphics card (GpuCosts.h), with the panel's lower right
/// corner there and at most `height` high: the smallest effects are left out when they do not fit. `view`: the render
/// graph's label whose stages are listed one by one ("Game"); the other pictures of the frame get a line each.
void drawGpuCosts(ImDrawList* draw, ImVec2 bottomRight, float height, std::string_view view, float size = 0.0f);

}  // namespace me::render

#pragma once
// Graphs of the last frames over a client's view (me/core/FrameReport.h): one bar per frame, split into where its time
// went on the CPU and on the GPU, and how far the movement in each picture was from the time that passed. The game client
// shows them with F3 (pressed twice), the editor's Game view with Play Settings > Frame time graphs.
#include <imgui.h>

namespace me::render {

/// Draws the panel with its lower left corner there. `size`: the height of its text (0: ImGui's font size).
void drawFrameGraphs(ImDrawList* draw, ImVec2 bottomLeft, float size = 0.0f);

}  // namespace me::render

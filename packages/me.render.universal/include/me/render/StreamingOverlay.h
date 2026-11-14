#pragma once
// Debug overlay of a streaming map (an open world) over a client's view: which cells are loaded at
// which level around the camera, how much memory they take, how long loading takes. The game client
// shows it with F3, the editor's Game view with Play Settings > Streaming overlay. Header-only: it
// needs ImGui, which the client and the editor have.
#include <algorithm>
#include <format>

#include <imgui.h>

#include "me/maps/CellStreamer.h"

namespace me::render {

inline void drawStreamingOverlay(ImDrawList* draw, ImVec2 topRight, const CellStreamer& streamer, Vec3 center) {
    const CellStreamer::Stats& s = streamer.stats();
    const std::string lines[] = {
        std::format("cells: {} full, {} reduced, {} HLOD  |  {} loading", s.full, s.reduced, s.hlod, s.pending),
        std::format("{} entities  |  {:.1f} MB  |  load {:.1f} ms (avg {:.1f})", s.entities, static_cast<double>(s.bytes) / (1024.0 * 1024.0),
                    s.lastLoadMs, s.averageLoadMs),
    };
    float width = 0.0f;
    for (const std::string& l : lines) width = std::max(width, ImGui::CalcTextSize(l.c_str()).x);
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const float cell = 6.0f;
    const int radius = 10;  // cells shown around the camera's cell
    const float mapSide = cell * static_cast<float>(radius * 2 + 1);
    width = std::max(width, mapSide);
    const ImVec2 origin(topRight.x - width - 16.0f, topRight.y + 8.0f);
    draw->AddRectFilled(ImVec2(origin.x - 6, origin.y - 4), ImVec2(origin.x + width + 6, origin.y + line * 2 + mapSide + 10), IM_COL32(0, 0, 0, 150), 4.0f);
    for (int i = 0; i < 2; ++i) draw->AddText(ImVec2(origin.x, origin.y + line * static_cast<float>(i)), IM_COL32(230, 230, 230, 255), lines[i].c_str());
    // the cells around the camera, +z up: full green, reduced yellow, HLOD blue, loading outlined
    const CellCoord here = cellOf(center, streamer.cellSize());
    const ImVec2 map(origin.x, origin.y + line * 2 + 4);
    streamer.forEachCell([&](CellCoord c, CellLevel level, bool pending) {
        const int dx = c.x - here.x, dz = c.z - here.z;
        if (dx < -radius || dx > radius || dz < -radius || dz > radius) return;
        const ImVec2 a(map.x + static_cast<float>(dx + radius) * cell, map.y + static_cast<float>(radius - dz) * cell);
        const ImVec2 b(a.x + cell - 1, a.y + cell - 1);
        const ImU32 color = level == CellLevel::Full      ? IM_COL32(90, 210, 120, 255)
                            : level == CellLevel::Reduced ? IM_COL32(220, 200, 80, 255)
                            : level == CellLevel::Hlod    ? IM_COL32(90, 140, 230, 255)
                                                          : IM_COL32(70, 70, 70, 200);
        draw->AddRectFilled(a, b, color);
        if (pending) draw->AddRect(a, b, IM_COL32(255, 255, 255, 255));
    });
    const ImVec2 me(map.x + static_cast<float>(radius) * cell + cell * 0.5f, map.y + static_cast<float>(radius) * cell + cell * 0.5f);
    draw->AddCircleFilled(me, 2.0f, IM_COL32(255, 80, 80, 255));
}

}  // namespace me::render

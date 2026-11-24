#pragma once
// Drawing charts (UiChart.h) with ImGui's draw lists: the Chart element, DebugHud graphs and the
// editor's previews share it.
#include <imgui.h>

#include "me/ui/UiChart.h"

namespace me::ui {

struct ChartStyle {
    ImFont* font = nullptr;        // null: ImGui's current font
    float fontSize = 14.0f;        // screen units
    float scale = 1.0f;            // screen units per chart unit (line widths, paddings)
    ImU32 background = 0;          // 0: none
    float radius = 0.0f;
    ImU32 grid = IM_COL32(255, 255, 255, 34);
    ImU32 text = IM_COL32(200, 206, 216, 255);
    ImU32 palette[6] = {IM_COL32(74, 144, 226, 255), IM_COL32(245, 166, 35, 255), IM_COL32(126, 211, 33, 255),
                        IM_COL32(208, 2, 27, 255),   IM_COL32(144, 19, 254, 255), IM_COL32(80, 227, 194, 255)};
    ImU32 good = IM_COL32(82, 196, 26, 255);   // under the first threshold
    ImU32 warn = IM_COL32(250, 173, 20, 255);  // over the first
    ImU32 bad = IM_COL32(245, 34, 45, 255);    // over the last (of two or more)
    ImU32 seriesColors[8] = {};                // per series: 0 = the palette
    ImU32 thresholdColors[8] = {};             // per threshold: 0 = good / warn / bad by position
    float opacity = 1.0f;
};

// Draws a chart into the screen rectangle min..max. `hover`: the pointer (screen), or null.
void drawChart(ImDrawList* draw, ImVec2 min, ImVec2 max, const ChartDesc& desc, const ChartData& data, const ChartStyle& style,
               const ImVec2* hover = nullptr);


}  // namespace me::ui

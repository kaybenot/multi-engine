#pragma once
// Drawing a TextLayout (UiRichText.h) with ImGui's draw lists: runs in their fonts, sizes and colors, faux bold
// and italic, underlines, strikes and inline icons. Used by UiRender for rich text and multi-line text fields.
#include <functional>

#include <imgui.h>

#include "me/ui/UiRichText.h"

namespace me::ui {

struct TextDrawStyle {
    ImVec2 origin;           // screen position of the layout's top left corner
    float scale = 1.0f;      // screen units per layout unit
    ImU32 color = IM_COL32_WHITE;  // runs without a color of their own
    float opacity = 1.0f;    // multiplies every color (also the runs' own)
    ImU32 linkColor = IM_COL32(74, 144, 226, 255);
    int hoveredLink = -1;    // drawn brighter
    ImVec4 clip{-1e9f, -1e9f, 1e9f, 1e9f};  // runs outside are skipped
    std::function<ImFont*(AssetId)> font;   // null: ImGui's default font
    std::function<ImTextureID(AssetId)> texture;  // icons; null / no texture: a box in the text color
};

void drawTextLayout(ImDrawList* draw, const TextLayout& layout, const TextDrawStyle& style);

}  // namespace me::ui

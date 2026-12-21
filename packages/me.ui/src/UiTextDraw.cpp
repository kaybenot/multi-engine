#include "me/ui/UiTextDraw.h"

#include <algorithm>
#include <cmath>

namespace me::ui {

namespace {

constexpr float kItalicSlant = 0.2f;     // x moves this much per unit of height above the baseline
constexpr float kFauxBoldOffset = 0.04f; // of the font size (UiRichText.cpp counts the same in widths)

ImU32 withOpacity(ImU32 c, float opacity) {
    const float a = static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(opacity, 0.0f, 1.0f);
    return (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(std::lround(a)) << IM_COL32_A_SHIFT);
}

ImU32 toU32(const Color& c) {
    auto b = [](float v) { return static_cast<ImU32>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return IM_COL32(b(c.r), b(c.g), b(c.b), b(c.a));
}

ImU32 brighter(ImU32 c) {
    auto ch = [&](int shift) {
        const float v = static_cast<float>((c >> shift) & 0xFF);
        return static_cast<ImU32>(std::lround(v + (255.0f - v) * 0.35f));
    };
    return IM_COL32(ch(IM_COL32_R_SHIFT), ch(IM_COL32_G_SHIFT), ch(IM_COL32_B_SHIFT), (c >> IM_COL32_A_SHIFT) & 0xFF);
}

}  // namespace

void drawTextLayout(ImDrawList* draw, const TextLayout& layout, const TextDrawStyle& st) {
    if (!draw) return;
    const float k = st.scale;
    const char* text = layout.text.data();
    for (const TextLine& line : layout.lines) {
        const float top = st.origin.y + line.y * k, bottom = st.origin.y + (line.y + line.height) * k;
        if (bottom < st.clip.y || top > st.clip.w) continue;
        const float baseline = st.origin.y + line.baseline * k;
        for (uint32_t i = line.firstRun; i < line.firstRun + line.runCount; ++i) {
            const TextRun& r = layout.runs[i];
            const float x0 = st.origin.x + r.x * k, x1 = st.origin.x + (r.x + r.width) * k;
            if (x1 < st.clip.x || x0 > st.clip.z) continue;
            ImU32 color = r.link >= 0 ? st.linkColor : r.hasColor ? toU32(r.color) : st.color;
            if (r.link >= 0 && r.hasColor) color = toU32(r.color);
            if (r.link >= 0 && r.link == st.hoveredLink) color = brighter(color);
            color = withOpacity(color, st.opacity);
            const float size = r.size * k;
            ImFont* font = st.font ? st.font(r.font) : nullptr;
            if (!font) font = ImGui::GetFont();
            // the top of the glyphs: the font's ascent above the baseline (a line is as high as the font size)
            const ImFontBaked* baked = font ? font->GetFontBaked(font->LegacySize) : nullptr;
            const float ascent = baked && font->LegacySize > 0 ? baked->Ascent / font->LegacySize * size : size * 0.8f;
            if (r.icon) {  // from the text's bottom up, like UiRichText lays it out
                const float descent = size - ascent;
                const ImVec2 b(std::round(x0), std::round(baseline + descent - r.iconSize.y * k));
                const ImVec2 e(b.x + r.iconSize.x * k, b.y + r.iconSize.y * k);
                const ImTextureID tex = st.texture ? st.texture(r.icon) : ImTextureID{};
                if (tex != ImTextureID{}) draw->AddImage(ImTextureRef(tex), b, e, ImVec2(0, 0), ImVec2(1, 1), withOpacity(IM_COL32_WHITE, st.opacity));
                else draw->AddRect(b, e, color, 2.0f * k);  // the texture is not there (yet)
                continue;
            }
            if (!font) continue;
            const ImVec2 at(std::round(x0), std::round(baseline - ascent));
            const char* b = text + r.begin;
            const char* e = text + r.end;
            const int firstVertex = draw->VtxBuffer.Size;
            draw->AddText(font, size, at, color, b, e, 0.0f, &st.clip);
            if (r.flags & kRunFauxBold) draw->AddText(font, size, ImVec2(at.x + std::max(1.0f, r.size * kFauxBoldOffset * k), at.y), color, b, e, 0.0f, &st.clip);
            if (r.flags & kRunFauxItalic)  // slant what was just added around the baseline
                for (int v = firstVertex; v < draw->VtxBuffer.Size; ++v) draw->VtxBuffer[v].pos.x += (baseline - draw->VtxBuffer[v].pos.y) * kItalicSlant;
            const float thick = std::max(1.0f, size * 0.06f);
            if ((r.flags & kRunUnderline) || r.link >= 0) {
                const float y = std::round(baseline + std::max(1.0f, size * 0.1f));
                draw->AddLine(ImVec2(x0, y), ImVec2(x1, y), color, thick);
            }
            if (r.flags & kRunStrike) {
                const float y = std::round(baseline - ascent * 0.35f);
                draw->AddLine(ImVec2(x0, y), ImVec2(x1, y), color, thick);
            }
        }
    }
}

}  // namespace me::ui

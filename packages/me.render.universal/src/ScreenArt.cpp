#include "ScreenArt.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numbers>

#include "me/render/AppWindow.h"
#include "me/render/SceneRenderer.h"

namespace me::render {

namespace {

struct Picture {
    ImTextureID texture{};
    float width = 0.0f, height = 0.0f;
    float seen = 0.0f;  // 0..1: it fades in when it was still loading as the screen came up
};

// Textures as the UI draws them. A few at most (the game's logo and background), kept while the window lives.
class Pictures {
public:
    static Pictures& instance() {
        static Pictures pictures;
        return pictures;
    }
    Picture get(SceneRenderer* renderer, uint64_t id) {
        if (!renderer || !id) return {};
        uint32_t w = 0, h = 0;
        const rhi::TextureView view = renderer->textureView(id, &w, &h);
        if (!view || w == 0 || h == 0) return {};
        Entry& e = entries_[{renderer, id}];
        const double now = ImGui::GetTime();
        const int frame = ImGui::GetFrameCount();
        if (const uint64_t serial = renderer->textureSerial(id); e.serial != serial || !e.texture) {
            if (e.texture) uiRemoveTexture(e.texture);
            e = {serial, uiAddTexture(view), now, frame};
        }
        // not drawn in the last frame: another screen, it fades in again (frames, not seconds: those of a loading game are long)
        if (frame > e.frame + 1) e.since = now;
        e.frame = frame;
        return {static_cast<ImTextureID>(e.texture), static_cast<float>(w), static_cast<float>(h), smoothStep(static_cast<float>((now - e.since) / kFade))};
    }

private:
    static constexpr double kFade = 0.4;
    struct Entry {
        uint64_t serial = 0;
        uint64_t texture = 0;
        double since = 0.0;
        int frame = 0;  // the last one that drew it
    };
    std::map<std::pair<const SceneRenderer*, uint64_t>, Entry> entries_;
};

uint32_t mix(uint32_t from, uint32_t to, float t) {
    uint32_t out = 0;
    for (const int shift : {0, 8, 16}) {
        const float a = static_cast<float>((from >> shift) & 0xFF), b = static_cast<float>((to >> shift) & 0xFF);
        out |= static_cast<uint32_t>(std::lround(a + (b - a) * std::clamp(t, 0.0f, 1.0f))) << shift;
    }
    return out;
}

// A round light: rings of triangles whose brightness falls as a bell does, without an edge to see.
void drawGlow(ImDrawList* draw, ImVec2 center, ImVec2 radius, uint32_t color, float strength) {
    constexpr int kRings = 10, kSides = 48;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    draw->PrimReserve(kSides * 3 + (kRings - 1) * kSides * 6, 1 + kRings * kSides);
    const auto base = static_cast<ImDrawIdx>(draw->_VtxCurrentIdx);
    draw->PrimWriteVtx(center, uv, screenColor(color, strength));
    for (int ring = 1; ring <= kRings; ++ring) {
        const float r = static_cast<float>(ring) / kRings, fall = (1.0f - r * r) * (1.0f - r * r);
        for (int side = 0; side < kSides; ++side) {
            const float angle = 2.0f * std::numbers::pi_v<float> * static_cast<float>(side) / kSides;
            draw->PrimWriteVtx(ImVec2(center.x + std::cos(angle) * radius.x * r, center.y + std::sin(angle) * radius.y * r), uv, screenColor(color, strength * fall));
        }
    }
    const auto at = [&](int ring, int side) { return static_cast<ImDrawIdx>(base + 1 + (ring - 1) * kSides + side % kSides); };
    for (int side = 0; side < kSides; ++side)
        for (const ImDrawIdx i : {base, at(1, side), at(1, side + 1)}) draw->PrimWriteIdx(i);
    for (int ring = 1; ring < kRings; ++ring)
        for (int side = 0; side < kSides; ++side)
            for (const ImDrawIdx i : {at(ring, side), at(ring + 1, side), at(ring + 1, side + 1), at(ring, side), at(ring + 1, side + 1), at(ring, side + 1)}) draw->PrimWriteIdx(i);
}

}  // namespace

float smoothStep(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

ImU32 screenColor(uint32_t rgb, float alpha) {
    return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, static_cast<int>(std::lround(255.0f * std::clamp(alpha, 0.0f, 1.0f))));
}

bool lightBackground(const ScreenLook& look) {
    const auto part = [&](int shift) { return static_cast<float>((look.backgroundColor >> shift) & 0xFF) / 255.0f; };
    return 0.299f * part(16) + 0.587f * part(8) + 0.114f * part(0) > 0.55f;
}

void fadeDrawn(ImDrawList& draw, int first, float alpha) {
    if (alpha >= 1.0f) return;
    for (int i = first; i < draw.VtxBuffer.Size; ++i) {
        ImU32& color = draw.VtxBuffer[i].col;
        const auto a = static_cast<float>((color >> IM_COL32_A_SHIFT) & 0xFFu);
        color = (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(std::lround(a * std::clamp(alpha, 0.0f, 1.0f))) << IM_COL32_A_SHIFT);
    }
}

PictureState pictureState(SceneRenderer* renderer, uint64_t texture) {
    if (!renderer || !texture) return PictureState::None;
    if (renderer->textureView(texture)) return PictureState::Ready;
    return renderer->textureLoading(texture) ? PictureState::Loading : PictureState::None;
}

void drawScreenBackground(const ScreenArea& a, const ScreenLook& look, double time, bool scrimAbove) {
    const ImVec2 min(a.x, a.y), max(a.x + a.width, a.y + a.height);
    a.draw->AddRectFilled(min, max, screenColor(look.backgroundColor, 1.0f));
    const Picture picture = Pictures::instance().get(a.renderer, look.background);
    if (picture.width > 0.0f) {
        // covers the area, what stands out is cut off; the drift slows down and never ends in a jump
        const float closer = look.backgroundDrift ? 1.0f + 0.08f * (1.0f - std::exp(-static_cast<float>(time) / 14.0f)) : 1.0f;
        const float scale = std::max(a.width / picture.width, a.height / picture.height) * closer;
        const float u = a.width / (picture.width * scale) * 0.5f, v = a.height / (picture.height * scale) * 0.5f;
        a.draw->AddImage(ImTextureRef(picture.texture), min, max, ImVec2(0.5f - u, 0.5f - v), ImVec2(0.5f + u, 0.5f + v), IM_COL32(255, 255, 255, std::lround(255.0f * picture.seen)));
        // the color comes up from the edge where the bar and the small logo are: they can be read on every picture
        const ImU32 full = screenColor(look.backgroundColor, 0.85f * picture.seen), none = screenColor(look.backgroundColor, 0.0f);
        a.draw->AddRectFilledMultiColor(ImVec2(min.x, max.y - a.height * 0.4f), max, none, none, full, full);
        if (scrimAbove) a.draw->AddRectFilledMultiColor(min, ImVec2(max.x, min.y + a.height * 0.3f), full, full, none, none);
    } else if (look.glow > 0.0f) {
        const float breath = 0.9f + 0.1f * std::sin(static_cast<float>(time) * 1.3f);
        a.draw->PushClipRect(min, max, true);
        drawGlow(a.draw, ImVec2(a.x + a.width * 0.5f, a.y + a.height * 0.46f), ImVec2(a.width * 0.55f, a.height * 0.75f), look.accentColor, 0.32f * look.glow * breath);
        a.draw->PopClipRect();
    }
}

void drawScreenPicture(const ScreenArea& a, const ScreenLook& look, double time, float cy) {
    const Picture picture = Pictures::instance().get(a.renderer, look.picture);
    if (picture.width <= 0.0f) return;
    const float t = static_cast<float>(time), in = smoothStep(t / 0.8f);
    float scale = std::min(a.width * look.pictureSize / picture.width, a.height * look.pictureSize / picture.height), lift = 0.0f;
    switch (look.motion) {
        case ScreenMotion::Still: break;
        case ScreenMotion::Zoom: scale *= 0.92f + 0.05f * in + 0.03f * (1.0f - std::exp(-t / 6.0f)); break;
        case ScreenMotion::Rise: lift = (1.0f - in) * a.height * 0.05f; break;
        case ScreenMotion::Breathe: scale *= 1.0f + 0.015f * std::sin(t * 2.0f); break;
    }
    const float w = picture.width * scale * 0.5f, h = picture.height * scale * 0.5f, x = a.x + a.width * 0.5f, y = a.y + a.height * cy + lift;
    a.draw->AddImage(ImTextureRef(picture.texture), ImVec2(x - w, y - h), ImVec2(x + w, y + h), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, std::lround(255.0f * picture.seen)));
}

void drawScreenBar(const ScreenArea& a, const ScreenLook& look, const ScreenBar& bar) {
    const ScreenBarLook& b = look.bar;
    const ScreenTextLook& t = look.text;
    const uint32_t ink = lightBackground(look) ? 0x12151c : 0xffffff, fill = b.ownColors ? b.color : look.accentColor;
    const float unit = a.height / 900.0f, cx = a.x + a.width * 0.5f;  // sizes are those of a screen 900 high
    const bool edge = b.kind == ScreenProgress::Edge;
    const float progress = std::clamp(bar.progress, 0.0f, 1.0f), thickness = b.kind == ScreenProgress::Off ? 0.0f : std::max(b.thickness * unit, a.preview ? 1.0f : 1.5f);
    const float y = a.y + a.height * b.y;  // the upper edge of the bar: its captions keep their place when it moves to the edge
    if (b.kind != ScreenProgress::Off) {
        const float w = edge ? a.width : std::max(a.width * b.width, thickness), round = edge ? 0.0f : thickness * 0.5f * b.rounding;
        const ImVec2 from(cx - w * 0.5f, edge ? a.y + a.height - thickness : y), to(cx + w * 0.5f, from.y + thickness);
        a.draw->AddRectFilled(from, to, b.ownColors ? screenColor(b.trackColor, 1.0f) : screenColor(ink, 0.13f), round);
        if (progress > 0.0f) a.draw->AddRectFilled(from, ImVec2(from.x + std::max(w * progress, std::min(thickness, w)), to.y), screenColor(fill, 1.0f), round);
        if (bar.busy) {
            const float at = static_cast<float>(std::fmod(bar.time * 0.6, 1.0)) * w * 1.25f - w * 0.25f, left = std::max(at, 0.0f), right = std::min(at + w * 0.25f, w);
            const ImU32 bright = screenColor(mix(fill, ink, 0.45f), 0.8f), none = screenColor(fill, 0.0f);
            const float middle = std::clamp(at + w * 0.125f, left, right);
            a.draw->AddRectFilledMultiColor(ImVec2(from.x + left, from.y), ImVec2(from.x + middle, to.y), none, bright, bright, none);
            a.draw->AddRectFilledMultiColor(ImVec2(from.x + middle, from.y), ImVec2(from.x + right, to.y), bright, none, none, bright);
        }
    }
    ImFont* font = bar.font ? bar.font : ImGui::GetFont();
    const float size = std::max(t.size * unit, a.preview ? 5.0f : std::min(t.size, 13.0f)), wrap = a.width * 0.9f;  // (a small window: still to be read)
    // strength: how far from the background's color; above: the text ends at `top` instead of beginning there
    const auto text = [&](const std::string& s, float top, float strength, bool above) {
        if (s.empty()) return;
        const ImVec2 box = font->CalcTextSizeA(size, wrap, wrap, s.c_str());
        a.draw->AddText(font, size, ImVec2(std::floor(cx - box.x * 0.5f), std::floor(above ? top - box.y : top)),
                        screenColor(mix(look.backgroundColor, t.ownColor ? t.color : ink, t.ownColor ? std::min(strength + 0.32f, 1.0f) : strength), 1.0f), s.c_str(), nullptr, wrap);
    };
    std::string step = t.steps ? bar.step : std::string();
    if (t.percent && !bar.busy) step += std::format("{}{:.0f}%", step.empty() ? "" : "  ", std::floor(progress * 100.0f));
    text(step, y - size * 0.6f, 0.68f, true);
    if (t.firstLaunch) text(bar.note, y + (edge ? 0.0f : thickness) + size * 0.8f, 0.5f, false);
}

}  // namespace me::render

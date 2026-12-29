#include "me/render/LoadingPicture.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>

#include <imgui.h>

#include "me/packages/Package.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace me::render {

bool systemPolish() {
#ifdef _WIN32
    static const bool polish = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_POLISH;
#else
    static const bool polish = [] {
        for (const char* var : {"LC_ALL", "LC_MESSAGES", "LANG"})
            if (const char* v = std::getenv(var); v && *v) return std::strncmp(v, "pl", 2) == 0;
        return false;
    }();
#endif
    return polish;
}

std::string loadingStepText(const std::string& step) {
    static constexpr struct {
        const char *english, *polish;
    } kSteps[] = {{"Map files", "Pliki mapy"},   {"Map", "Mapa"},       {"Models", "Modele"}, {"World", "Świat"},
                  {"Shaders", "Shadery"},        {"Preparing shaders", "Przygotowywanie shaderów"}, {"Loading", "Wczytywanie"}};
    if (systemPolish())
        for (const auto& s : kSteps)
            if (step == s.english) return s.polish;
    return step;
}

std::string firstLaunchNote() {
    return systemPolish() ? "Tylko przy pierwszym uruchomieniu (oraz po zmianie karty graficznej lub sterownika)."
                          : "Only at the first launch (and after a new graphics card or driver).";
}

std::string loadingStepText(const PackageSet* packages, const std::string& step) {
    std::string out = loadingStepText(step);
    if (packages)
        packages->each<LoadingScreenHooks>([&](LoadingScreenHooks& hooks) {
            if (std::string text; !out.empty() && out[0] == '@' && hooks.loadingText(out, text)) out = std::move(text);
        });
    return out;
}

namespace {

ImU32 faded(ImU32 color, float alpha) {
    const uint32_t a = (color >> IM_COL32_A_SHIFT) & 0xFFu;
    return (color & ~IM_COL32_A_MASK) | (static_cast<uint32_t>(std::lround(static_cast<float>(a) * std::clamp(alpha, 0.0f, 1.0f))) << IM_COL32_A_SHIFT);
}

// A dark picture with a line of text and a bar.
void drawPlain(const LoadingPicture& p) {
    const LoadingScreen& s = *p.screen;
    const float alpha = s.alpha();
    ImDrawList* draw = p.draw;
    draw->AddRectFilled(ImVec2(p.x, p.y), ImVec2(p.x + p.width, p.y + p.height), faded(IM_COL32(8, 10, 14, 255), alpha));
    auto text = [&](const std::string& t, float cx, float y, ImU32 color) {
        if (t.empty()) return;
        const ImVec2 size = ImGui::CalcTextSize(t.c_str());
        draw->AddText(ImVec2(std::floor(cx - size.x * 0.5f), std::floor(y)), faded(color, alpha), t.c_str());
    };
    const float cx = p.x + p.width * 0.5f, cy = p.y + p.height * 0.5f, line = ImGui::GetTextLineHeight();
    text(p.step.empty() ? loadingStepText("Loading") : p.step, cx, cy - line * 2.4f, IM_COL32(230, 230, 230, 255));
    const float w = std::min(p.width * 0.5f, 520.0f), h = 8.0f;
    const ImVec2 from(cx - w * 0.5f, cy - h * 0.5f), to(cx + w * 0.5f, cy + h * 0.5f);
    draw->AddRectFilled(from, to, faded(IM_COL32(40, 44, 52, 255), alpha), h * 0.5f);
    const ImU32 blue = faded(IM_COL32(110, 170, 255, 255), alpha);
    if (s.progress() > 0.0f) draw->AddRectFilled(from, ImVec2(from.x + std::max(w * s.progress(), h), to.y), blue, h * 0.5f);
    if (s.busy()) {  // nobody knows how long: a light that runs along the bar
        const float at = static_cast<float>(std::fmod(s.time() * 0.6, 1.0)) * (w + w * 0.2f) - w * 0.2f;
        draw->AddRectFilled(ImVec2(from.x + std::max(at, 0.0f), from.y), ImVec2(from.x + std::min(at + w * 0.2f, w), to.y),
                            faded(IM_COL32(110, 170, 255, 120), alpha), h * 0.5f);
    } else {
        text(std::format("{:.0f}%", std::floor(s.progress() * 100.0f)), cx, cy + line, IM_COL32(170, 170, 170, 255));
    }
    text(p.note, cx, cy + line * 3.0f, IM_COL32(130, 130, 130, 255));
}

}  // namespace

void drawLoadingPicture(const PackageSet* packages, LoadingPicture picture) {
    if (!picture.screen || !picture.draw || !picture.screen->settings().builtIn || !picture.screen->shown()) return;
    if (picture.width < 1.0f || picture.height < 1.0f) return;
    bool drawn = false;
    picture.step = loadingStepText(packages, picture.screen->step());
    if (packages && picture.screen->document() != 0)
        packages->each<LoadingScreenHooks>([&](LoadingScreenHooks& hooks) { drawn = drawn || hooks.drawLoadingScreen(picture); });
    if (!drawn) drawPlain(picture);
}

}  // namespace me::render

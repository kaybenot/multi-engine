#include "me/render/LoadingPicture.h"

#include <cstdlib>
#include <cstring>

#include <imgui.h>

#include "ScreenArt.h"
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

// The engine's own picture: the game's look (Project Settings > Player > Look), what loads now and a bar.
void drawPlain(const LoadingPicture& p) {
    const LoadingScreen& s = *p.screen;
    const ScreenLook& look = s.settings().look;
    const ScreenArea area{p.draw, p.x, p.y, p.width, p.height, p.renderer, p.preview};
    const int first = p.draw->VtxBuffer.Size;
    drawScreenBackground(area, look, s.upFor());
    const int content = p.draw->VtxBuffer.Size;
    const bool picture = pictureState(p.renderer, look.picture) != PictureState::None;
    if (picture) drawScreenPicture(area, look, s.upFor(), 0.46f);
    ScreenBar bar{p.step.empty() ? loadingStepText("Loading") : p.step, p.note, s.easedProgress(), s.busy(), s.time()};
    if (!picture && look.background == 0) bar.y = 0.5f;
    drawScreenBar(area, look, bar);
    // a change of map covers the old picture at once: what is written on the screen still comes up softly
    fadeDrawn(*p.draw, content, smoothStep(static_cast<float>(s.upFor()) / 0.3f));
    fadeDrawn(*p.draw, first, smoothStep(s.alpha()));
}

}  // namespace

void drawLoadingPicture(const PackageSet* packages, LoadingPicture picture) {
    if (!picture.screen || !picture.draw || !picture.screen->settings().builtIn || !picture.screen->shown()) return;
    if (picture.width < 1.0f || picture.height < 1.0f) return;
    bool drawn = false;
    picture.step = loadingStepText(packages, picture.screen->step());
    if (picture.document == 0) picture.document = picture.screen->document();
    if (packages && picture.document != 0)
        packages->each<LoadingScreenHooks>([&](LoadingScreenHooks& hooks) { drawn = drawn || hooks.drawLoadingScreen(picture); });
    if (!drawn) drawPlain(picture);
}

}  // namespace me::render

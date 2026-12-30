#include "me/render/LoadingPicture.h"

#include <cstdlib>
#include <cstring>
#include <utility>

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

namespace {

std::string translated(const PackageSet* packages, std::string text) {
    if (packages)
        packages->each<LoadingScreenHooks>([&](LoadingScreenHooks& hooks) {
            if (std::string out; !text.empty() && text[0] == '@' && hooks.loadingText(text, out)) text = std::move(out);
        });
    return text;
}

}  // namespace

std::string loadingStepText(const PackageSet* packages, const std::string& step, const ScreenTextLook& look) {
    const ScreenCaptions& own = look.captions;
    const std::pair<const char*, const std::string*> names[] = {{"Map files", &own.files}, {"Map", &own.map},         {"Models", &own.models},
                                                                {"World", &own.world},     {"Shaders", &own.shaders}, {"Preparing shaders", &own.shaders},
                                                                {"Loading", &own.loading}};
    for (const auto& [name, text] : names)
        if (step == name && !text->empty()) return translated(packages, *text);
    return translated(packages, loadingStepText(step));
}

std::string loadingNoteText(const PackageSet* packages, const std::string& note, const ScreenTextLook& look) {
    return note.empty() || look.captions.firstLaunch.empty() ? note : translated(packages, look.captions.firstLaunch);
}

ImFont* captionFont(const PackageSet* packages, const ScreenTextLook& look) {
    ImFont* font = nullptr;
    if (packages && look.font != 0)
        packages->each<LoadingScreenHooks>([&](LoadingScreenHooks& hooks) { font = font ? font : hooks.loadingFont(look.font); });
    return font;
}

namespace {

// The engine's own picture: the game's look (Project Settings > Player > Look), what loads now and a bar.
void drawPlain(const PackageSet* packages, const LoadingPicture& p) {
    const LoadingScreen& s = *p.screen;
    const ScreenLook& look = s.settings().look;
    const ScreenArea area{p.draw, p.x, p.y, p.width, p.height, p.renderer, p.preview};
    const int first = p.draw->VtxBuffer.Size;
    drawScreenBackground(area, look, s.upFor());
    const int content = p.draw->VtxBuffer.Size;
    if (pictureState(p.renderer, look.picture) != PictureState::None) drawScreenPicture(area, look, s.upFor(), 0.46f);
    const ScreenBar bar{p.step.empty() ? loadingStepText(packages, "Loading", look.text) : p.step, p.note, s.easedProgress(), s.busy(), s.time(), captionFont(packages, look.text)};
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
    const ScreenTextLook& text = picture.screen->settings().look.text;
    picture.step = loadingStepText(packages, picture.screen->step(), text);
    picture.note = loadingNoteText(packages, picture.note, text);
    if (picture.document == 0) picture.document = picture.screen->document();
    if (packages && picture.document != 0)
        packages->each<LoadingScreenHooks>([&](LoadingScreenHooks& hooks) { drawn = drawn || hooks.drawLoadingScreen(picture); });
    if (!drawn) drawPlain(packages, picture);
}

}  // namespace me::render

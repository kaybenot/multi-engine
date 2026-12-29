#include "me/render/StartScreen.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <imgui.h>

#include "me/render/LoadingPicture.h"
#include "me/runtime/LoadingScreen.h"

namespace me::render {

namespace {

#include "EngineLogo.inl"

constexpr uint32_t kBackground = 0x0b0e14;
constexpr float kLogoIn = 0.35f;   // s the logo takes to come up
constexpr float kLogoOut = 0.2f;   // ... to go
constexpr float kFadeOut = 0.25f;  // ... and then the background

ImU32 mixed(uint32_t from, uint32_t to, float t, float alpha) {
    const auto channel = [&](int shift) {
        const float a = static_cast<float>((from >> shift) & 0xFF), b = static_cast<float>((to >> shift) & 0xFF);
        return static_cast<int>(std::lround(a + (b - a) * std::clamp(t, 0.0f, 1.0f)));
    };
    return IM_COL32(channel(16), channel(8), channel(0), static_cast<int>(std::lround(255.0f * std::clamp(alpha, 0.0f, 1.0f))));
}

float smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

}  // namespace

void drawEngineLogo(ImDrawList* draw, float cx, float cy, float width, float height, uint32_t background, float ink, float alpha) {
    if (!draw || width <= 0.0f || height <= 0.0f) return;
    const float scale = std::min(width / kLogoWidth, height / kLogoHeight);
    const float x = cx - kLogoWidth * scale * 0.5f, y = cy - kLogoHeight * scale * 0.5f;
    std::vector<ImVec2> points;
    const float(*at)[2] = kLogoPoints;
    for (const LogoShape& shape : kLogoShapes) {
        points.clear();
        for (int i = 0; i < shape.points; ++i, ++at) points.push_back(ImVec2(x + (*at)[0] * scale, y + (*at)[1] * scale));
        draw->AddConcavePolyFilled(points.data(), shape.points, mixed(background, shape.hole ? background : shape.color, ink, alpha));
    }
}

void StartScreen::begin(const StartScreenSettings& settings, LoadingScreen& screen) {
    end();
    if (!settings.engineLogo) return;
    phase_ = Phase::Up;
    screen_ = &screen;
    seconds_ = std::max(settings.seconds, 1.0f);
    seen_ = left_ = 0.0f;
    drawn_ = revealsLoading_ = false;
    hold_ = screen.hold(LoadingScreen::Owner::Engine);
    screen.setProgress(hold_, 0.0f);
}

void StartScreen::end() {
    if (screen_ && hold_ != 0) screen_->release(hold_);
    screen_ = nullptr;
    hold_ = 0;
    phase_ = Phase::Off;
}

void StartScreen::update(float dt) {
    if (phase_ == Phase::Up) {
        // (what comes before the first picture, and the long first frame itself, nobody has seen)
        if (drawn_) seen_ += dt;
        if (hold_ != 0) {
            screen_->setProgress(hold_, seen_ / seconds_);
            if (seen_ < seconds_) return;
            screen_->release(hold_);
            hold_ = 0;
            return;  // the loading screen sees in its next update whether anything is left to wait for
        }
        if (screen_->covers()) {
            // Something still loads: the game's own picture for it, if it has one. The last look at the surroundings of the
            // camera takes a few frames: not worth another picture.
            const bool own = screen_->document() != 0 || !screen_->settings().builtIn;
            const bool waits = screen_->heldBy(LoadingScreen::Owner::Engine) || screen_->heldBy(LoadingScreen::Owner::Game) ||
                               screen_->heldBy(LoadingScreen::Owner::Server);
            if (!own || !waits) return;
            revealsLoading_ = true;
        }
        phase_ = Phase::Leaving;
        left_ = 0.0f;
    } else if (phase_ == Phase::Leaving) {
        left_ += dt;
        if (left_ >= kLogoOut + kFadeOut) end();
    }
}

void StartScreen::draw(const Picture& p) {
    if (phase_ == Phase::Off || !p.draw || p.width < 1.0f || p.height < 1.0f) return;
    drawn_ = true;
    const bool leaving = phase_ == Phase::Leaving;
    const float ink = leaving ? 1.0f - smooth(left_ / kLogoOut) : smooth(seen_ / kLogoIn);
    const float alpha = leaving ? 1.0f - smooth((left_ - kLogoOut) / kFadeOut) : 1.0f;
    p.draw->AddRectFilled(ImVec2(p.x, p.y), ImVec2(p.x + p.width, p.y + p.height), mixed(kBackground, kBackground, 0.0f, alpha));
    if (ink > 0.0f) drawEngineLogo(p.draw, p.x + p.width * 0.5f, p.y + p.height * 0.46f, p.width * 0.42f, p.height * 0.24f, kBackground, ink, alpha);

    // what loads meanwhile: a map, the shaders of the first launch
    const std::string step = leaving ? std::string() : loadingStepText(p.packages, screen_->step());
    if (step.empty() || ink <= 0.0f) return;
    const float line = ImGui::GetTextLineHeight(), cx = p.x + p.width * 0.5f, y = p.y + p.height * 0.82f;
    const auto text = [&](const std::string& t, float top, uint32_t color) {
        if (t.empty()) return;
        const ImVec2 size = ImGui::CalcTextSize(t.c_str());
        p.draw->AddText(ImVec2(std::floor(cx - size.x * 0.5f), std::floor(top)), mixed(kBackground, color, ink, alpha), t.c_str());
    };
    const float w = std::min(p.width * 0.3f, 360.0f), h = 4.0f;
    const ImVec2 from(cx - w * 0.5f, y), to(cx + w * 0.5f, y + h);
    p.draw->AddRectFilled(from, to, mixed(kBackground, 0x262b35, ink, alpha), h * 0.5f);
    const float progress = std::clamp(screen_->progress(), 0.0f, 1.0f);
    if (progress > 0.0f) p.draw->AddRectFilled(from, ImVec2(from.x + std::max(w * progress, h), to.y), mixed(kBackground, 0x2f6fed, ink, alpha), h * 0.5f);
    if (screen_->busy()) {  // nobody knows how long: a light that runs along the bar
        const float at = static_cast<float>(std::fmod(screen_->time() * 0.6, 1.0)) * w * 1.2f - w * 0.2f;
        p.draw->AddRectFilled(ImVec2(from.x + std::max(at, 0.0f), from.y), ImVec2(from.x + std::min(at + w * 0.2f, w), to.y),
                              mixed(kBackground, 0x6ea0ff, ink, alpha), h * 0.5f);
    }
    text(step, y - line * 1.7f, 0x9aa4b2);
    text(p.note, y + line * 1.0f, 0x6f7885);
}

}  // namespace me::render

#include "me/render/StartScreen.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <imgui.h>

#include "ScreenArt.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/render/LoadingPicture.h"
#include "me/runtime/LoadingScreen.h"

namespace me::render {

namespace {

#include "EngineLogo.inl"

constexpr float kLongestWait = 3.0f;  // s for the game's picture; the disk is slow, not the picture large
constexpr float kLogoRatio = kLogoWidth / kLogoHeight;

// One shape with smooth edges: its triangles half a pixel smaller, and a rim around it that fades to nothing. (ImGui fills no
// shapes with holes.) points: in pixels.
void fillShape(ImDrawList* draw, const LogoShape& shape, const std::vector<ImVec2>& points, const uint8_t (*triangles)[3], ImU32 color) {
    const int count = shape.outline + shape.hole;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    const ImU32 clear = color & ~IM_COL32_A_MASK;
    draw->PrimReserve(shape.triangles * 3 + count * 6, count * 2);
    const auto base = static_cast<ImDrawIdx>(draw->_VtxCurrentIdx);
    const auto ring = [&](int from, int size) {
        const auto direction = [&](int i) {  // of the side after point i
            const ImVec2 a = points[static_cast<size_t>(from + i % size)], b = points[static_cast<size_t>(from + (i + 1) % size)];
            const float x = b.x - a.x, y = b.y - a.y, length = std::max(std::sqrt(x * x + y * y), 1e-6f);
            return ImVec2(x / length, y / length);
        };
        for (int i = 0; i < size; ++i) {
            const ImVec2 before = direction(i + size - 1), after = direction(i), p = points[static_cast<size_t>(from + i)];
            // outward: to the left of the way round (clockwise with y down; the hole goes the other way)
            float nx = (before.y + after.y) * 0.5f, ny = -(before.x + after.x) * 0.5f;
            const float grow = 0.5f / std::max(nx * nx + ny * ny, 0.1f);
            nx *= grow, ny *= grow;
            draw->PrimWriteVtx(ImVec2(p.x - nx, p.y - ny), uv, color);
            draw->PrimWriteVtx(ImVec2(p.x + nx, p.y + ny), uv, clear);
        }
    };
    ring(0, shape.outline);
    if (shape.hole > 0) ring(shape.outline, shape.hole);
    const auto index = [&](int point, int outside) { draw->PrimWriteIdx(static_cast<ImDrawIdx>(base + point * 2 + outside)); };
    for (int t = 0; t < shape.triangles; ++t)
        for (const uint8_t corner : triangles[t]) index(corner, 0);
    const auto rim = [&](int from, int size) {
        for (int i = 0; i < size; ++i) {
            const int a = from + i, b = from + (i + 1) % size;
            index(a, 0), index(b, 0), index(b, 1), index(a, 0), index(b, 1), index(a, 1);
        }
    };
    rim(0, shape.outline);
    if (shape.hole > 0) rim(shape.outline, shape.hole);
}

}  // namespace

void drawEngineLogo(ImDrawList* draw, float cx, float cy, float width, float height, LogoInk ink, float alpha, float age) {
    if (!draw || width <= 0.0f || height <= 0.0f || alpha <= 0.0f) return;
    const float scale = std::min(width / kLogoWidth, height / kLogoHeight);
    const float x = cx - kLogoWidth * scale * 0.5f, y = cy - kLogoHeight * scale * 0.5f;
    std::vector<ImVec2> points;
    const float(*at)[2] = kLogoPoints;
    const uint8_t(*triangles)[3] = kLogoTriangles;
    for (const LogoShape& shape : kLogoShapes) {
        const int count = shape.outline + shape.hole;
        float left = kLogoWidth, bottom = 0.0f;
        for (int i = 0; i < count; ++i) left = std::min(left, at[i][0]), bottom = std::max(bottom, at[i][1]);
        // the mark, its diamond falls into place; the name letter by letter; "Made with" at the end
        const bool mark = left < 80.0f, diamond = mark && shape.onDark != 0xffffff, line = !mark && bottom < 30.0f;
        const float start = diamond ? 0.12f : mark ? 0.0f : line ? 0.5f : 0.2f + 0.3f * (left - 80.0f) / (kLogoWidth - 80.0f);
        const float in = age >= kLogoArrives ? 1.0f : std::clamp((age - start) / 0.3f, 0.0f, 1.0f), rest = (1.0f - in) * (1.0f - in) * (1.0f - in);
        const float drop = (diamond ? -22.0f : line ? 0.0f : 7.0f) * rest;
        if (in > 0.0f) {
            points.clear();
            for (int i = 0; i < count; ++i) points.push_back(ImVec2(x + at[i][0] * scale, y + (at[i][1] + drop) * scale));
            fillShape(draw, shape, points, triangles, screenColor(ink == LogoInk::OnLight ? shape.onLight : shape.onDark, alpha * smoothStep(in)));
        }
        at += count;
        triangles += shape.triangles;
    }
}

void StartScreen::begin(const StartScreenSettings& settings, LoadingScreen& screen) {
    end();
    if (!settings.engineLogo) return;
    *this = StartScreen();
    settings_ = settings;
    phase_ = Phase::Up;
    middle_ = settings.document ? Middle::Document : screen.settings().look.picture ? Middle::Picture : Middle::Logo;
    screen_ = &screen;
    hold_ = screen.hold(LoadingScreen::Owner::Engine);
    screen.setProgress(hold_, 0.0f);
}

void StartScreen::end() {
    if (screen_ && hold_ != 0) screen_->release(hold_);
    screen_ = nullptr;
    hold_ = 0;
    phase_ = Phase::Off;
}

// The whole logo is seen for a second at least, whatever the settings say: the license asks for it.
float StartScreen::leastSeconds() const {
    return std::max(settings_.seconds, 1.0f + (middle_ == Middle::Logo ? kLogoArrives : settings_.fadeIn));
}

void StartScreen::update(float dt) {
    dt_ = dt;
    if (phase_ == Phase::Up) {
        // (what comes before the first picture, and the long first frame itself, nobody has seen)
        if (drawn_) seen_ += dt;
        else if (opened_) waited_ += dt;
        if (hold_ != 0) {
            const float least = leastSeconds();
            screen_->setProgress(hold_, seen_ / least);
            if (seen_ < least) return;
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
        if (left_ >= settings_.fadeOut) end();
    }
}

bool StartScreen::middleReady(const Picture& p) {
    if (middle_ != Middle::Picture || drawn_) return true;
    const PictureState state = pictureState(p.renderer, screen_->settings().look.picture);
    if (state == PictureState::Ready) return true;
    if (state == PictureState::Loading && waited_ < kLongestWait) return false;
    logWarn("start screen: the game's picture (Project Settings > Player > Look) {}: the engine's logo is shown", state == PictureState::Loading ? "takes too long" : "is missing");
    middle_ = Middle::Logo;
    return true;
}

void StartScreen::draw(const Picture& p) {
    if (phase_ == Phase::Off || !p.draw || p.width < 1.0f || p.height < 1.0f) return;
    const ScreenLook& look = screen_->settings().look;
    const bool leaving = phase_ == Phase::Leaving;
    // what is written goes first, then the background
    const float gone = leaving ? left_ / std::max(settings_.fadeOut, 1e-3f) : 0.0f;
    const float behind = 1.0f - smoothStep((gone - 0.3f) / 0.7f), content = 1.0f - smoothStep(gone / 0.7f);
    const bool ready = middleReady(p);
    const float in = settings_.fadeIn > 0.0f ? smoothStep(seen_ / settings_.fadeIn) : 1.0f, opens = settings_.fadeIn > 0.0f ? smoothStep((waited_ + seen_) / settings_.fadeIn) : 1.0f;
    const bool top = settings_.corner == ScreenCorner::TopLeft || settings_.corner == ScreenCorner::TopRight;
    const ScreenArea area{p.draw, p.x, p.y, p.width, p.height, p.renderer, p.preview};
    const double time = waited_ + seen_ + left_;

    // the window opens black
    if (opens < 1.0f) p.draw->AddRectFilled(ImVec2(p.x, p.y), ImVec2(p.x + p.width, p.y + p.height), IM_COL32(0, 0, 0, 255));
    int first = p.draw->VtxBuffer.Size;
    bool document = false;
    if (middle_ == Middle::Document) {
        // the game's document is the whole picture. When it is its loading screen too, that one goes on below as it leaves
        if (revealsLoading_ && settings_.document == screen_->document()) {
            document = true;
        } else {
            drawScreenBackground(area, look, time, top);
            LoadingPicture picture;
            picture.screen = screen_;
            picture.document = settings_.document;
            picture.step = loadingStepText(p.packages, screen_->step(), look.text);
            picture.note = loadingNoteText(p.packages, p.note, look.text);
            picture.draw = p.draw;
            picture.x = p.x, picture.y = p.y, picture.width = p.width, picture.height = p.height;
            picture.renderer = p.renderer;
            picture.dt = dt_;
            picture.place = settings_.document == screen_->document() ? 0 : p.place;
            if (p.packages) p.packages->each<LoadingScreenHooks>([&](LoadingScreenHooks& hooks) { document = document || hooks.drawLoadingScreen(picture); });
            if (!document) {
                logWarn("start screen: the game's UI document (Project Settings > Player > Start screen) cannot be shown: the engine's logo is");
                middle_ = look.picture ? Middle::Picture : Middle::Logo;
                return;  // the next frame draws that
            }
        }
    } else {
        drawScreenBackground(area, look, time, top);
    }
    fadeDrawn(*p.draw, first, behind * opens);
    opened_ = true;
    if (!ready) return;
    drawn_ = true;

    first = p.draw->VtxBuffer.Size;
    const LogoInk ink = lightBackground(look) ? LogoInk::OnLight : LogoInk::OnDark;
    if (middle_ == Middle::Logo) {
        drawEngineLogo(p.draw, p.x + p.width * 0.5f, p.y + p.height * 0.46f, p.width * 0.42f, p.height * 0.24f, ink, 1.0f, seen_);
    } else {
        if (middle_ == Middle::Picture) drawScreenPicture(area, look, seen_ + left_, 0.46f);
        // never too small to read, in a corner with the same room on both sides
        const float width = std::clamp(p.width * settings_.logoSize, p.preview ? 1.0f : std::min(120.0f, p.width * 0.4f), p.width), height = width / kLogoRatio;
        const float margin = std::min(p.width, p.height) * 0.035f;
        const bool left = settings_.corner == ScreenCorner::BottomLeft || settings_.corner == ScreenCorner::TopLeft;
        drawEngineLogo(p.draw, left ? p.x + margin + width * 0.5f : p.x + p.width - margin - width * 0.5f,
                       top ? p.y + margin + height * 0.5f : p.y + p.height - margin - height * 0.5f, width, height, ink, 1.0f);
        fadeDrawn(*p.draw, first, in);
    }
    fadeDrawn(*p.draw, first, content);

    // what loads meanwhile: a map, the shaders of the first launch. The game's document shows that itself
    if (middle_ == Middle::Document) return;
    const std::string step = leaving ? std::string() : loadingStepText(p.packages, screen_->step(), look.text);
    bar_ = std::clamp(bar_ + (step.empty() ? -dt_ : dt_) / 0.3f, 0.0f, 1.0f);
    if (!step.empty()) step_ = step;
    if (bar_ <= 0.0f || step_.empty()) return;
    first = p.draw->VtxBuffer.Size;
    drawScreenBar(area, look, {step_, loadingNoteText(p.packages, p.note, look.text), screen_->easedProgress(), screen_->busy() && !step.empty(), screen_->time(),
                                 captionFont(p.packages, look.text)});
    fadeDrawn(*p.draw, first, smoothStep(bar_) * content);
}

}  // namespace me::render

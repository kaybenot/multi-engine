#include "ScreenPreview.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <utility>

#include <imgui.h>

#include "me/core/Json.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/packages/Package.h"
#include "me/render/LoadingPicture.h"

namespace me::editor {

namespace {
constexpr float kLoads = 4.0f;  // s of the played loading
constexpr float kPause = 1.5f;  // s of the "game" before it starts over
}  // namespace

void ScreenPreview::restart(const PlayerSettings& settings) {
    start_.end();
    screen_ = LoadingScreen();
    screen_.setSettings(settings.loadingScreen);
    screen_.present();
    time_ = 0.0f;
    if (loading_) hold_ = screen_.hold(LoadingScreen::Owner::Game, "Models");
    else {
        start_.begin(settings.startScreen, screen_);
        hold_ = 0;
    }
}

void ScreenPreview::play(const PlayerSettings& settings, float dt) {
    // the start screen: loading begins a moment later, as in a game, where nothing is known about it at first
    const float begins = loading_ ? 0.0f : 0.5f;
    const float before = std::exchange(time_, time_ + dt);
    if (!loading_ && before < begins && time_ >= begins) hold_ = screen_.hold(LoadingScreen::Owner::Game, "Models");
    if (hold_ != 0) {
        const float done = (time_ - begins) / kLoads;
        screen_.setProgress(hold_, std::clamp(done * 1.1f, 0.0f, 1.0f));
        if (done > 0.6f) screen_.setText(hold_, "Shaders");
        if (done >= 1.0f) {
            screen_.release(hold_);
            hold_ = 0;
        }
    }
    start_.update(dt);
    screen_.update(dt);
    screen_.present();
    screen_.viewWaits(0);
    const bool over = hold_ == 0 && !start_.shown() && !screen_.shown() && time_ > begins;
    if (!over) quiet_ = 0.0f;
    else if ((quiet_ += dt) > kPause) restart(settings);
}

void ScreenPreview::draw(const PlayerSettings& settings, float width, const PackageSet& packages, render::SceneRenderer& renderer) {
    // the tabs: which of the two
    if (ImGui::RadioButton(tr("Start screen"), !loading_) && loading_) loading_ = false, shown_ = 0;
    ImGui::SameLine();
    if (ImGui::RadioButton(tr("Loading screen"), loading_) && !loading_) loading_ = true, shown_ = 0;
    ImGui::SameLine();
    if (ui::button(tr("Play again"))) shown_ = 0;

    ProjectSettings all;
    all.player = settings;
    const nlohmann::json player = all.toJson().at("Player");
    const size_t now = std::hash<std::string>()(player.at("startScreen").dump() + player.at("loadingScreen").dump()) | 1u;
    if (now != shown_) {
        shown_ = now;
        restart(settings);
    } else {
        play(settings, std::min(ImGui::GetIO().DeltaTime, 0.1f));
    }

    const ImVec2 size(std::round(width), std::round(width * 9.0f / 16.0f)), at = ImGui::GetCursorScreenPos(), end(at.x + size.x, at.y + size.y);
    ImGui::Dummy(size);
    if (!ImGui::IsItemVisible()) return;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(at, end, true);
    // where the game is
    draw->AddRectFilled(at, end, ImGui::GetColorU32(ImGuiCol_FrameBg));
    const char* game = tr("the game");
    const ImVec2 text = ImGui::CalcTextSize(game);
    draw->AddText(ImVec2(at.x + (size.x - text.x) * 0.5f, at.y + (size.y - text.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), game);

    constexpr int kPlace = -2;  // (the game's documents in play mode keep their own state)
    if (!start_.covers()) {
        render::LoadingPicture picture;
        picture.screen = &screen_;
        picture.draw = draw;
        picture.x = at.x, picture.y = at.y, picture.width = size.x, picture.height = size.y;
        picture.renderer = &renderer;
        picture.dt = ImGui::GetIO().DeltaTime;
        picture.place = kPlace;
        picture.preview = true;
        render::drawLoadingPicture(&packages, picture);
    }
    if (start_.shown()) start_.draw({draw, at.x, at.y, size.x, size.y, &packages, render::firstLaunchNote(), &renderer, kPlace - 1, true});
    screen_.drawn();
    draw->PopClipRect();
}

}  // namespace me::editor

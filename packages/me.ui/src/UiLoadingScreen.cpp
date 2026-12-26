#include "UiLoadingScreen.h"

#include <algorithm>
#include <cmath>
#include <string>

#include <imgui.h>

#include "me/render/ViewOverlay.h"
#include "me/runtime/LoadingScreen.h"
#include "me/ui/UiComponents.h"
#include "me/ui/UiExpression.h"
#include "me/ui/UiRender.h"
#include "me/ui/UiSystem.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::ui {

UiLoadingScreens::UiLoadingScreens() = default;
UiLoadingScreens::~UiLoadingScreens() = default;

void UiLoadingScreens::clear() {
    places_.clear();
    registry_.reset();
}

UiLoadingScreens::Place& UiLoadingScreens::place(int32_t index, AssetId document) {
    if (!registry_) {
        registry_ = std::make_unique<ComponentRegistry>();
        registerBuiltins(*registry_);
        registerUiComponents(*registry_);
        registry_->finalize();
    }
    const auto at = static_cast<size_t>(std::max(index, 0));
    if (places_.size() <= at) places_.resize(at + 1);
    Place& p = places_[at];
    if (!p.world) {
        p.world = std::make_unique<World>(*registry_);
        p.ui = std::make_unique<UiWorld>(*p.world, nullptr, false);
        p.entity = p.world->create();
        p.world->add<UiDocument>(p.entity);
    }
    if (p.document != document) {
        p.document = document;
        p.world->get<UiDocument>(p.entity)->document = document;
        p.ui->sync();
    }
    return p;
}

void UiLoadingScreens::prepare(AssetId document) {
    if (document == 0) return;
    for (const Place& p : places_)
        if (p.document == document) return;
    place(0, document);
}

bool UiLoadingScreens::draw(const render::LoadingPicture& picture) {
    const LoadingScreen& screen = *picture.screen;
    Place& p = place(picture.place, screen.document());
    p.ui->sync();
    UiInstance* ui = p.ui->instance(p.entity);
    if (!ui || !ui->loaded()) return false;

    auto set = [&](const std::string& name, Value value) { ui->setVar(name, std::move(value)); };
    for (const auto& [name, v] : screen.vars()) set(name, v.kind == LoadingVar::Kind::Text ? Value::str(v.text) : Value::num(v.number));
    set("progress", Value::num(screen.progress()));
    set("busy", Value::num(screen.busy() ? 1.0 : 0.0));
    set("step", Value::str(picture.step));
    set("map", Value::str(screen.map()));

    render::ViewOverlay view;
    view.draw = picture.draw;
    view.x = picture.x, view.y = picture.y;
    view.width = picture.width, view.height = picture.height;
    view.renderer = picture.renderer;
    view.dt = picture.dt;
    const int first = picture.draw->VtxBuffer.Size;
    drawWorld(*p.ui, view);
    // the whole picture fades, whatever is in it
    if (const float alpha = std::clamp(screen.alpha(), 0.0f, 1.0f); alpha < 1.0f)
        for (int i = first; i < picture.draw->VtxBuffer.Size; ++i) {
            ImU32& color = picture.draw->VtxBuffer[i].col;
            const auto a = static_cast<float>((color >> IM_COL32_A_SHIFT) & 0xFFu);
            color = (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(std::lround(a * alpha)) << IM_COL32_A_SHIFT);
        }
    return true;
}

}  // namespace me::ui

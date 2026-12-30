// Package me.ui: the UiDocument component, a UiSystem in every client world (input before game
// code, bindings / reactions after it) and the drawing of documents over the game client's window
// and the editor's Game view (render::ViewOverlayHooks). In the editor's edit mode the edited
// scene's documents are previewed (no input, no events).
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include "UiLoadingScreen.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/render/LoadingPicture.h"
#include "me/render/ViewOverlay.h"
#include "me/replication/ClientHost.h"
#include "me/ui/UiComponents.h"
#include "me/ui/UiLocalization.h"
#include "me/ui/UiRender.h"
#include "me/ui/UiSystem.h"

namespace me {

namespace ui {
void registerUiAutomation();  // UiAutomation.cpp: ui_status / ui_interact of a game client with --automation
void unregisterUiAutomation();
}  // namespace ui

namespace {

class UiPackage final : public Package, public NetcodeHooks, public render::ViewOverlayHooks, public render::LoadingScreenHooks {
public:
    UiPackage() {
        ui::UiAssets::registerLoaders();
        ui::registerUiAutomation();
    }
    ~UiPackage() override {
        ui::unregisterUiAutomation();
        previews_.clear();
        loading_.clear();
        ui::UiAssets::unregisterLoaders();  // (also forgets what was loaded)
    }

    void registerComponents(ComponentRegistry& registry) override { registerUiComponents(registry); }

    void onClientCreated(ClientHost& client) override { client.addSystem(std::make_unique<ui::UiSystem>(client)); }

    void drawViewOverlay(const render::ViewOverlay& view) override {
        if (!view.world || !view.draw) return;
        ui::UiWorld* world = nullptr;
        if (view.client) {
            if (auto* system = view.client->findSystem<ui::UiSystem>()) world = &system->ui();
        } else {
            auto& preview = previews_[view.world];
            if (!preview) preview = std::make_unique<ui::UiWorld>(*view.world, nullptr, false);
            world = preview.get();
        }
        if (world) ui::drawWorld(*world, view);
    }

    bool drawLoadingScreen(const render::LoadingPicture& picture) override { return loading_.draw(picture); }
    void prepareLoadingScreen(uint64_t document) override { loading_.prepare(document); }
    bool loadingText(const std::string& text, std::string& out) override {
        std::string_view key;
        if (!ui::isLocalizationKey(text, &key)) return false;
        ui::refreshLocalization();  // no UiSystem has read the string tables yet while a game starts
        const std::string* found = ui::Localization::instance().find(key);
        if (found) out = *found;
        return found != nullptr;
    }
    ImFont* loadingFont(uint64_t font) override { return ui::ImGuiResources::instance().font(font); }

private:
    ui::UiLoadingScreens loading_;
    std::unordered_map<World*, std::unique_ptr<ui::UiWorld>> previews_;  // the editor's edited scenes
};

}  // namespace

std::unique_ptr<Package> createUiPackage() { return std::make_unique<UiPackage>(); }

}  // namespace me

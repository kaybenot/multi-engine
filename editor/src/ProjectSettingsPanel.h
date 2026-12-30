#pragma once
// The Project Settings window (ProjectSettingsWindow.cpp; Rendering's renderer features are in RendererFeaturesUi.cpp, its
// shader warm-up in ShaderWarmupUi.cpp): the settings of the game, ProjectSettings/*.json. The engine's pages, those of the
// enabled packages and of C# (ProjectSettingsPage). The undo history is shared ("projectSettings"): the maps and the input
// actions are part of it.
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "PanelContext.h"
#include "ScreenPreview.h"
#include "me/editor/Undo.h"
#include "me/render/GameWarmup.h"
#include "me/rendering/RenderingSettings.h"
#include "me/runtime/ProjectSettings.h"

namespace me::editor {

class AssetPicker;
class MapsPanel;

class ProjectSettingsPanel final : public Panel {
public:
    ProjectSettingsPanel(PanelContext& context, MapsPanel& maps, AssetPicker& assets) : Panel(context), maps_(maps), assets_(assets) {}
    struct ManagedPage {  // of C# editor code (ProjectSettingsPage)
        std::string name;     // in the list of pages
        std::string section;  // ProjectSettings/<section>.json
        std::string package;  // whose page it is: its texts are translated with the package's; empty: the game's own
    };
    struct Host {
        std::function<void()> reloadPackages;    // which packages may load C++ changed
        std::function<void()> gameTypeChanged;   // Player > Game type: play settings that fit it, AGENTS.md
        std::function<void()> startModeChanged;  // AGENTS.md names it too
        std::function<const std::vector<ManagedPage>&()> managedPages;
        std::function<bool(const std::string& page, ProjectSettings& settings)> drawManagedPage;  // true: it changed its section
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;
    void show(const std::string& page);  // opens the window there ("Player", "Maps", ...)
    SnapshotUndo& undo() { return undo_; }

    // "Warm up now" / "Simulate first launch" of Shader Warmup (outside Play): runs in updateWarmup(), once a frame.
    void updateWarmup();
    render::GameWarmup* warmup() { return warmup_.get(); }
    const render::GameWarmup* warmup() const { return warmup_.get(); }  // null: not running

private:
    nlohmann::json state();
    void restore(const nlohmann::json& state);
    bool drawRendererFeatures(std::vector<RendererFeatureEntry>& list);  // Rendering
    bool drawShaderWarmup(ShaderWarmupSettings& s);                      // Rendering > Shader Warmup
    bool materialField(const char* label, uint64_t& assetId);            // a .mat / .shadergraph picker
    bool drawIcon(uint64_t& icon);                                       // Player > Icon
    bool drawLoadingScreen(LoadingScreenSettings& s);                    // Player > Loading screen
    bool drawStartScreen(StartScreenSettings& s, const ScreenLook& look);  // Player > Start screen
    bool drawScreenBar(ScreenLook& s);                                   // ... its bar and captions
    bool drawScreenLook(ScreenLook& s);                                  // Player > Look of the start and loading screens

    MapsPanel& maps_;  // the Maps page
    AssetPicker& assets_;
    Host host_;
    std::string page_ = "Player";
    std::string materialFilter_;  // of the open picker
    bool dirty_ = false;  // changed, not written yet (the mouse is still down)
    std::unique_ptr<render::GameWarmup> warmup_;
    std::chrono::steady_clock::time_point warmupStart_{};
    ScreenPreview screenPreview_;
    SnapshotUndo undo_{"Project Settings", [this] { return state(); }, [this](const nlohmann::json& s) { restore(s); }};
};

}  // namespace me::editor

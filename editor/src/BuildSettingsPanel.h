#pragma once
// The Build Settings window (BuildAndRun.cpp): the platform and its tools, building the game, and starting the built
// server and clients on this computer. The build itself is EditorApp's (startGameBuild), its state BuildService's.
#include <functional>
#include <string>

#include <nlohmann/json.hpp>

#include "PanelContext.h"
#include "me/editor/Undo.h"

namespace me::editor {

class BuildSettingsPanel final : public Panel {
public:
    using Panel::Panel;
    struct Host {
        std::function<void(bool runAfter)> buildGame;
        std::function<void()> runServer;
        std::function<void()> runWebGame;
        std::function<void(const std::string& graphics)> runClient;  // the client's graphics as command-line flags
    };
    void setHost(Host host) { host_ = std::move(host); }
    void draw() override;
    SnapshotUndo& undo() { return undo_; }

private:
    nlohmann::json state() const;
    void restore(const nlohmann::json& state);

    Host host_;
    SnapshotUndo undo_{"Build Settings", [this] { return state(); }, [this](const nlohmann::json& s) { restore(s); }};
};

}  // namespace me::editor

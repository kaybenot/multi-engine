#pragma once
// The AI Assistants (MCP) window (McpWindow.cpp) and the editor's MCP server it is about: how assistants connect, who is
// connected, which tools they may use and what they did. The options are the user's preferences.
#include <functional>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

#include "PanelContext.h"

namespace me::editor::mcp {
class McpServer;
}

namespace me::editor {

class EditorToolRegistry;

// The MCP options in the editor settings (enabled, port, readOnly, disabledTools, the background's frame rates and
// when it closes itself).
nlohmann::json& mcpSettings(EditorSettings& settings);

class AiAssistantsPanel final : public Panel {
public:
    AiAssistantsPanel(PanelContext& context, EditorToolRegistry& tools);
    ~AiAssistantsPanel() override;
    struct Host {
        std::function<void()> hideWindow;      // the background's editor: its window goes again
        std::function<void()> refreshAiFiles;  // AGENTS.md was written: its generated part
        std::string buildConfig;               // "Debug" or "Release" (EditorApp::buildConfig)
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;

    void startServer();  // (re)starts with the settings (or stops when switched off)
    void stopServer();
    void applyOptions();     // read-only mode, switched-off tools
    void updateDiscovery();  // the project, mode, ... in the discovery files (project opened / closed)
    mcp::McpServer* server() { return server_.get(); }  // null before the first startServer()

private:
    nlohmann::json discoveryInfo() const;

    EditorToolRegistry& tools_;
    Host host_;
    std::unique_ptr<mcp::McpServer> server_;
    std::string error_;  // why the server did not start
};

}  // namespace me::editor

#pragma once
// Operations a game client offers to tools when it was started with --automation (the editor's build_client_* tools for
// AI assistants, docs/design/agent-mode.md). The client itself answers status, input, pointer and screenshot; packages
// add what only they know when they are loaded (me.ui: "ui_status", "ui_interact"). A registered operation is just an
// entry in a table: nothing runs unless a client with --automation is asked for it, on its main thread between frames.
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me {

class ClientHost;

// The client may be null (not connected yet). Errors: throw std::runtime_error("what is wrong").
using ClientAutomationHandler = std::function<nlohmann::json(ClientHost* client, const nlohmann::json& args)>;

void registerClientAutomation(const std::string& op, ClientAutomationHandler handler);
void unregisterClientAutomation(const std::string& op);
// The handler of `op` (empty when there is none).
ClientAutomationHandler findClientAutomation(const std::string& op);
std::vector<std::string> clientAutomationOps();

}  // namespace me

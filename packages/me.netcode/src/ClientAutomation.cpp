#include "me/replication/ClientAutomation.h"

#include <map>
#include <mutex>

namespace me {

namespace {
std::mutex g_mutex;
std::map<std::string, ClientAutomationHandler>& table() {
    static std::map<std::string, ClientAutomationHandler> handlers;
    return handlers;
}
}  // namespace

void registerClientAutomation(const std::string& op, ClientAutomationHandler handler) {
    std::lock_guard lock(g_mutex);
    table()[op] = std::move(handler);
}

void unregisterClientAutomation(const std::string& op) {
    std::lock_guard lock(g_mutex);
    table().erase(op);
}

ClientAutomationHandler findClientAutomation(const std::string& op) {
    std::lock_guard lock(g_mutex);
    auto it = table().find(op);
    return it == table().end() ? ClientAutomationHandler{} : it->second;
}

std::vector<std::string> clientAutomationOps() {
    std::lock_guard lock(g_mutex);
    std::vector<std::string> out;
    for (const auto& [op, handler] : table()) out.push_back(op);
    return out;
}

}  // namespace me

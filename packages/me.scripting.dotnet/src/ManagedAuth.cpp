// The C# side of authentication (package me.auth) behind the netcode's interfaces
// (me/replication/Auth.h): an IServerAuthenticator for servers and an ICredentialSource for
// clients. Everything goes through ManagedModule::packageRequest("me.auth", json); C# answers at
// once and sends a server's verdict later, from any thread, through NativeApi::processAuthComplete.
#include "ManagedAuth.h"

#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "me/core/Log.h"
#include "me/replication/ClientHost.h"
#include "me/replication/ServerHost.h"
#include "me/scripting/ManagedModule.h"

namespace me::managed_auth {
namespace {

using nlohmann::json;
constexpr const char* kPackage = "me.auth";

// ---------------------------------------------------------------- base64 (credentials and tickets in JSON)

constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string encode(const uint8_t* data, size_t size) {
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t n = (uint32_t{data[i]} << 16) | (i + 1 < size ? uint32_t{data[i + 1]} << 8 : 0) | (i + 2 < size ? data[i + 2] : 0);
        out += kAlphabet[(n >> 18) & 63];
        out += kAlphabet[(n >> 12) & 63];
        out += i + 1 < size ? kAlphabet[(n >> 6) & 63] : '=';
        out += i + 2 < size ? kAlphabet[n & 63] : '=';
    }
    return out;
}

std::vector<uint8_t> decode(std::string_view text) {
    std::vector<uint8_t> out;
    uint32_t buffer = 0;
    int bits = 0;
    for (char c : text) {
        int v = -1;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else continue;  // '=' and whitespace
        buffer = (buffer << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

std::string pointerText(const void* p) { return std::to_string(reinterpret_cast<uintptr_t>(p)); }

std::string text(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// Asks C#; a broken answer becomes {"ok":false}.
json request(const ManagedModule& module, const json& body) {
    const std::string answer = module.packageRequest(kPackage, body.dump());
    json j = json::parse(answer, nullptr, false);
    return j.is_object() ? j : json{{"ok", false}, {"error", "a broken answer from C#"}};
}

PlayerAccount readAccount(const json& j) {
    PlayerAccount a;
    if (!j.is_object()) return a;
    a.accountId = text(j, "accountId");
    a.displayName = text(j, "displayName");
    a.provider = text(j, "provider");
    auto claims = j.find("claims");
    a.claimsJson = claims != j.end() && claims->is_object() ? claims->dump() : "{}";
    return a;
}

json accountJson(const PlayerAccount& a) {
    json claims = json::parse(a.claimsJson.empty() ? "{}" : a.claimsJson, nullptr, false);
    return {{"accountId", a.accountId}, {"displayName", a.displayName}, {"provider", a.provider},
            {"claims", claims.is_object() ? claims : json::object()}};
}

// The servers C# may send verdicts to (by their process pointer: what C# knows them by).
std::mutex g_mutex;
std::unordered_map<const void*, ServerHost*> g_servers;

// ---------------------------------------------------------------- server

class ManagedAuthenticator final : public IServerAuthenticator {
public:
    ManagedAuthenticator(const ManagedModule& module, ServerHost& server)
        : module_(module), server_(server), process_(pointerText(static_cast<IInstanceHost*>(&server))) {
        std::lock_guard lock(g_mutex);
        g_servers[static_cast<IInstanceHost*>(&server)] = &server;
    }
    ~ManagedAuthenticator() override {
        {
            std::lock_guard lock(g_mutex);  // from now on verdicts for this server are dropped
            g_servers.erase(static_cast<IInstanceHost*>(&server_));
        }
        request(module_, {{"op", "server.stop"}, {"process", process_}});
    }

    void begin(const AuthRequest& r) override {
        const json answer = request(module_, {{"op", "server.begin"},
                                              {"process", process_},
                                              {"client", r.client},
                                              {"provider", r.provider},
                                              {"credential", encode(r.credential.data(), r.credential.size())}});
        if (answer.value("ok", false)) return;  // the verdict comes later (processAuthComplete)
        AuthDecision no;
        no.code = reject::kAuthUnavailable;
        no.reason = answer.value("error", std::string("the server cannot verify players"));
        server_.completeAuth(r.client, std::move(no));
    }
    void cancel(ClientId client) override { request(module_, {{"op", "server.cancel"}, {"process", process_}, {"client", client}}); }
    void ended(ClientId client) override { request(module_, {{"op", "server.ended"}, {"process", process_}, {"client", client}}); }
    std::string adminCommand(const std::string& command) override {
        json parsed = json::parse(command, nullptr, false);
        if (!parsed.is_object()) return {};
        const json answer = request(module_, {{"op", "server.admin"}, {"process", process_}, {"command", parsed}});
        if (answer.value("handled", true) == false) return {};
        return answer.dump();
    }

private:
    const ManagedModule& module_;
    ServerHost& server_;
    std::string process_;
};

// ---------------------------------------------------------------- client

class ManagedCredentialSource final : public ICredentialSource {
public:
    ManagedCredentialSource(const ManagedModule& module, int clientIndex) : module_(module), client_(clientIndex) {}
    ~ManagedCredentialSource() override { request(module_, {{"op", "client.stop"}, {"client", client_}}); }

    State poll(std::string& provider, std::vector<uint8_t>& credential) override {
        const json answer = request(module_, {{"op", "client.poll"}, {"client", client_}});
        const std::string state = text(answer, "state");
        if (state == "ready") {
            provider = text(answer, "provider");
            credential = decode(text(answer, "credential"));
            return State::Ready;
        }
        if (state == "none") return State::None;
        if (state == "needsUser") return State::NeedsUser;
        if (!answer.value("ok", true)) {
            if (!warned_) logError("sign-in: {}", answer.value("error", std::string("C# did not answer")));
            warned_ = true;
            return State::NeedsUser;
        }
        return State::Pending;
    }
    void welcomed(const PlayerAccount& account, std::span<const uint8_t> ticket) override {
        request(module_, {{"op", "client.welcomed"}, {"client", client_}, {"account", accountJson(account)}, {"ticket", encode(ticket.data(), ticket.size())}});
    }
    void rejected(std::string_view code, std::string_view reason, std::string_view details) override {
        request(module_, {{"op", "client.rejected"},
                          {"client", client_},
                          {"code", std::string(code)},
                          {"reason", std::string(reason)},
                          {"details", std::string(details)}});
    }

private:
    const ManagedModule& module_;
    int client_;
    bool warned_ = false;
};

}  // namespace

std::unique_ptr<IServerAuthenticator> createAuthenticator(const ManagedModule& module, ServerHost& server) {
    const json answer = request(module, {{"op", "server.start"}, {"process", pointerText(static_cast<IInstanceHost*>(&server))}});
    if (!answer.value("ok", false)) return nullptr;  // no me.auth in this project: everyone plays, without accounts
    return std::make_unique<ManagedAuthenticator>(module, server);
}

std::unique_ptr<ICredentialSource> createCredentialSource(const ManagedModule& module, int clientIndex) {
    const json answer = request(module, {{"op", "client.start"}, {"client", clientIndex}});
    if (!answer.value("ok", false)) return nullptr;
    return std::make_unique<ManagedCredentialSource>(module, clientIndex);
}

int32_t complete(void* process, ClientId client, const char* decisionJson) {
    const json j = json::parse(decisionJson ? decisionJson : "", nullptr, false);
    if (!j.is_object()) return 0;
    AuthDecision d;
    d.accepted = j.value("accepted", false);
    if (auto a = j.find("account"); a != j.end()) d.account = readAccount(*a);
    d.sessionTicket = decode(text(j, "sessionTicket"));
    d.code = text(j, "code");
    d.reason = text(j, "reason");
    if (auto details = j.find("details"); details != j.end() && !details->is_null())
        d.details = details->is_string() ? details->get<std::string>() : details->dump();
    if (d.accepted && d.account.accountId.empty()) {
        d.accepted = false;
        d.code = reject::kAuthFailed;
        d.reason = "the provider gave no account id";
    }
    std::lock_guard lock(g_mutex);
    auto it = g_servers.find(process);
    if (it == g_servers.end()) return 0;
    it->second->completeAuth(client, std::move(d));
    return 1;
}

uint32_t writeAccount(const PlayerAccount* account, char* buffer, uint32_t capacity) {
    if (!account || account->accountId.empty()) return 0;
    const std::string text = accountJson(*account).dump();
    if (buffer && capacity) std::memcpy(buffer, text.data(), std::min<size_t>(capacity, text.size()));
    return static_cast<uint32_t>(text.size());
}

}  // namespace me::managed_auth

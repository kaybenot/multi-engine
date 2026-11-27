// Editor part of package me.auth: Project Settings > Auth (ProjectSettings/Auth.json), what the C#
// side reads (packages/me.auth/Managed/AuthConfig.cs):
//
//   who may play in play mode and on game servers (providers per profile, dev / guest in builds),
//   what the client tries silently, the dev accounts, session tickets, admission rules, and each
//   provider's own settings (JSON, with ${NAME} checked against this machine's environment).
//
// Players and their accounts, kicks and bans while running are in Window > Server > Instances
// (and the MCP tools list_sessions, ban_account, unban_account, list_bans).
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/runtime/ProjectSettings.h"

namespace me::editor {
namespace {

using nlohmann::json;
constexpr const char* kPage = "Auth";

struct TextBuffer {
    std::vector<char> data = std::vector<char>(256, '\0');
    std::string str() const { return std::string(data.data()); }
    void set(const std::string& s) {
        data.assign(s.begin(), s.end());
        data.resize(std::max<size_t>(s.size() + 4096, 256), '\0');
    }
    bool multiline(const char* label, ImVec2 size) {
        if (std::strlen(data.data()) + 1024 > data.size()) data.resize(data.size() * 2, '\0');
        return ImGui::InputTextMultiline(label, data.data(), data.size(), size);
    }
    bool input(const char* label) {
        if (std::strlen(data.data()) + 256 > data.size()) data.resize(data.size() * 2, '\0');
        return ImGui::InputText(label, data.data(), data.size());
    }
};

std::vector<std::string> strings(const json& j) {
    std::vector<std::string> out;
    if (j.is_array())
        for (const json& v : j)
            if (v.is_string() && !v.get<std::string>().empty()) out.push_back(v.get<std::string>());
    return out;
}

std::string lines(const std::vector<std::string>& list, const char* separator) {
    std::string out;
    for (const std::string& s : list) out += (out.empty() ? "" : separator) + s;
    return out;
}

std::vector<std::string> split(const std::string& text, const std::string& separators) {
    std::vector<std::string> out;
    std::string current;
    for (char c : text + separators[0]) {
        if (separators.find(c) != std::string::npos) {
            const size_t a = current.find_first_not_of(" \t\r"), b = current.find_last_not_of(" \t\r");
            if (a != std::string::npos) out.push_back(current.substr(a, b - a + 1));
            current.clear();
        } else {
            current += c;
        }
    }
    return out;
}

// ${NAME} in a text whose variable is not set on this machine (the server's may differ).
std::vector<std::string> missingVariables(const std::string& text) {
    static const std::regex variable(R"(\$\{([A-Za-z_][A-Za-z0-9_]*)\})");
    std::set<std::string> missing;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), variable); it != std::sregex_iterator(); ++it) {
        const std::string name = (*it)[1].str();
        if (!std::getenv(name.c_str())) missing.insert(name);
    }
    return {missing.begin(), missing.end()};
}

class AuthEditor final : public EditorPackage {
public:
    void onProjectSettingsChanged() override { providersLoaded_ = false; }

    std::vector<std::string> settingsPages() const override { return {kPage}; }

    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override {
        if (page != kPage) return false;
        json& s = settings.section("Auth");
        if (!s.is_object()) s = json::object();
        if (!providersLoaded_) loadProviders();
        bool changed = false;

        ImGui::TextWrapped("%s", tr("Who players are: the server verifies every player when they connect, and game code gets player.Account "
                                    "(a stable AccountId, a name, the provider). Several providers can work at once. Play mode signs every test "
                                    "client in with a dev account; game builds need a real provider."));
        if (!loadError_.empty()) ui::hint(loadError_.c_str());

        ImGui::SeparatorText(tr("Game"));
        changed |= textField(s, "gameId", tr("Game id"), gameId_, gameIdTyping_);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("What tokens and tickets must be issued for (their audience). Empty: the product name as a slug."));

        changed |= providerChecks(s, "editor", tr("Play mode (editor)"), true);
        changed |= providerChecks(s, "build", tr("Game build (dedicated server)"), false);
        {
            ImGui::PushID("build-insecure");
            json& build = s["build"];
            if (!build.is_object()) build = json::object();
            bool allowDev = build.value("allowDev", false), allowGuest = build.value("allowGuest", false);
            if (ImGui::Checkbox(tr("Allow dev accounts in builds"), &allowDev)) {
                build["allowDev"] = allowDev;
                changed = true;
            }
            ImGui::SameLine();
            if (ImGui::Checkbox(tr("Allow guests in builds"), &allowGuest)) {
                build["allowGuest"] = allowGuest;
                changed = true;
            }
            if (allowDev || allowGuest)
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Anyone can claim any dev or guest account: only for tests and LAN games."));
            ui::hint(tr("The server's command line overrides this profile: --auth-providers steam,ticket, --allow-dev, --allow-guest "
                        "(or the environment variable ME_AUTH_PROVIDERS)."));
            ImGui::PopID();
        }

        ImGui::SeparatorText(tr("Client"));
        {
            json& client = s["client"];
            if (!client.is_object()) client = json::object();
            changed |= listField(client, "providers", tr("Tried silently, in order"), clientProviders_, clientTyping_, ", ");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Providers the client signs in with without asking (a session ticket, Steam, a stored refresh token), "
                                           "comma-separated. Empty: session, then the server's. When none works, the game shows its login screen."));
        }

        ImGui::SeparatorText(tr("Dev accounts (play mode)"));
        {
            json& dev = s["dev"];
            if (!dev.is_object()) dev = json::object();
            changed |= linesField(dev, "accounts", "##devaccounts", devAccounts_, devTyping_, 70.0f);
            ui::hint(tr("One name per line: test client 1 is the first (account dev:1). Empty: Player 1, Player 2, ..."));
        }

        ImGui::SeparatorText(tr("Session tickets"));
        {
            json& session = s["session"];
            if (!session.is_object()) session = json::object();
            float lifetime = session.value("lifetime", 600.0f) / 60.0f;
            if (ui::sliderFloat(tr("Reconnect within"), &lifetime, 1.0f, 120.0f, "%.0f min", 0.2f, 10080.0f, 1.0f)) {
                session["lifetime"] = lifetime * 60.0f;
                changed = true;
            }
            changed |= textField(session, "key", tr("Key"), sessionKey_, sessionKeyTyping_);
            ui::hint(tr("Servers that share players (several processes, regions) share a key: write ${NAME} and set the variable on the "
                        "servers. Empty: every server process makes its own. Never in client builds."));
        }

        ImGui::SeparatorText(tr("Who may join"));
        {
            json& admission = s["admission"];
            if (!admission.is_object()) admission = json::object();
            changed |= linesField(admission, "whitelist", tr("Whitelist"), whitelist_, whitelistTyping_, 50.0f);
            ui::hint(tr("Account ids, one per line (steam:7656..., me:..., dev:1). Empty: everyone (bans still apply)."));
            int maxAccounts = admission.value("maxAccounts", 0);
            if (ui::sliderInt(tr("Max players"), &maxAccounts, 0, 1000, maxAccounts == 0 ? tr("no limit") : "%d", 0, 1000000)) {
                admission["maxAccounts"] = maxAccounts;
                changed = true;
            }
            const char* ids[] = {"kick-old", "reject-new", "allow"};
            const char* labels[] = {tr("Kick the old connection"), tr("Refuse the new one"), tr("Allow both")};
            const std::string current = admission.value("duplicateLogin", std::string("kick-old"));
            int index = static_cast<int>(std::find(std::begin(ids), std::end(ids), current) - std::begin(ids));
            if (index > 2) index = 0;
            if (ImGui::Combo(tr("Same account twice"), &index, labels, 3)) {
                admission["duplicateLogin"] = ids[index];
                changed = true;
            }
        }

        ImGui::SeparatorText(tr("Providers"));
        changed |= providerSettings(s);
        return changed;
    }

private:
    struct ProviderInfo {
        std::string id;
        bool insecure = false;
        std::vector<std::string> serverOnly;
        std::string assembly;
    };

    void loadProviders() {
        providersLoaded_ = true;
        providers_.clear();
        loadError_.clear();
        const json answer = json::parse(context_->packageRequest("me.auth", R"({"op":"editor.providers"})"), nullptr, false);
        if (!answer.is_object() || !answer.value("ok", false)) {
            loadError_ = tr("The providers are not known yet: build the scripts (or restart the editor after enabling the package).");
            return;
        }
        for (const json& p : answer.value("providers", json::array()))
            providers_.push_back({p.value("id", std::string()), p.value("insecure", false), strings(p.value("serverOnly", json::array())),
                                  p.value("assembly", std::string())});
    }

    bool providerChecks(json& s, const char* profile, const char* title, bool playMode) {
        ImGui::PushID(profile);
        ImGui::SeparatorText(title);
        json& p = s[profile];
        if (!p.is_object()) p = json::object();
        std::vector<std::string> chosen = p.contains("providers") ? strings(p["providers"]) : (playMode ? std::vector<std::string>{"dev"} : std::vector<std::string>{});
        bool changed = false;
        int column = 0;
        for (const ProviderInfo& info : providers_) {
            bool on = std::find(chosen.begin(), chosen.end(), info.id) != chosen.end();
            if (column++ % 4 != 0) ImGui::SameLine(0.0f, 18.0f);
            if (ImGui::Checkbox(info.id.c_str(), &on)) {
                if (on) chosen.push_back(info.id);
                else chosen.erase(std::remove(chosen.begin(), chosen.end(), info.id), chosen.end());
                p["providers"] = chosen;
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s%s", info.assembly.c_str(), info.insecure ? tr("\nAnyone can claim any account of it.") : "");
        }
        for (const std::string& id : chosen)
            if (std::none_of(providers_.begin(), providers_.end(), [&](const ProviderInfo& i) { return i.id == id; }) && !providers_.empty())
                ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", trf("{}: no such provider: enable its package (me.auth.{})", id, id).c_str());
        if (chosen.empty())
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s",
                               playMode ? tr("Nobody can join play mode.") : tr("Nobody can join a game server: pick a provider."));
        ImGui::PopID();
        return changed;
    }

    bool providerSettings(json& s) {
        json& all = s["providers"];
        if (!all.is_object()) all = json::object();
        std::vector<std::string> ids;
        for (const ProviderInfo& p : providers_)
            if (p.id != "dev") ids.push_back(p.id);
        for (const auto& [id, value] : all.items())
            if (std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
        bool changed = false;
        for (const std::string& id : ids) {
            ImGui::PushID(id.c_str());
            json& settings = all[id];
            if (!settings.is_object()) settings = json::object();
            const auto info = std::find_if(providers_.begin(), providers_.end(), [&](const ProviderInfo& p) { return p.id == id; });
            if (ImGui::CollapsingHeader(id.c_str())) {
                Editing& e = editing_[id];
                const std::string text = settings.empty() ? "{\n}" : settings.dump(2);
                if (!e.typing && e.buffer.str() != text && e.valid) e.buffer.set(text);
                if (e.buffer.multiline("##json", ImVec2(-1.0f, ImGui::GetTextLineHeight() * 9))) {
                    json parsed = json::parse(e.buffer.str(), nullptr, false);
                    e.valid = parsed.is_object();
                    if (e.valid) {
                        settings = std::move(parsed);
                        changed = true;
                    }
                }
                e.typing = ImGui::IsItemActive();
                if (!e.valid) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("Not valid JSON (an object): not saved."));
                if (info != providers_.end() && !info->serverOnly.empty())
                    ui::hint(trf("Server only (left out of client builds): {}", lines(info->serverOnly, ", ")).c_str());
                if (const auto missing = missingVariables(settings.dump()); !missing.empty())
                    ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s",
                                       trf("Not set on this machine: {} (fine if the server has them)", lines(missing, ", ")).c_str());
                ui::hint(tr("See the package's page in Help > Documentation for its settings. ${NAME} is the environment variable NAME."));
                if (id == "ticket") changed |= ticketKeys(settings);
            }
            ImGui::PopID();
        }
        return changed;
    }

    // The engine's own accounts: a key pair for the account service.
    bool ticketKeys(json& settings) {
        bool changed = false;
        if (ui::button(tr("Generate a key pair..."))) {
            const json answer = json::parse(context_->packageRequest("me.auth", R"({"op":"editor.generateKeys"})"), nullptr, false);
            if (answer.is_object() && answer.value("ok", false)) {
                settings["publicKey"] = answer.value("publicKey", std::string());
                privateKey_.set(answer.value("privateKey", std::string()));
                showPrivateKey_ = true;
                changed = true;
            }
        }
        if (showPrivateKey_) {
            ImGui::TextWrapped("%s", tr("The public key is in publicKey above. The private key below goes to the account service only "
                                        "(its environment variable ACCOUNTS_SIGNING_KEY): copy it now, it is not saved anywhere."));
            privateKey_.multiline("##private", ImVec2(-1.0f, ImGui::GetTextLineHeight() * 6));
            if (ui::button(tr("Copy the private key"))) ImGui::SetClipboardText(privateKey_.str().c_str());
            ImGui::SameLine();
            if (ui::button(tr("Done"))) {
                privateKey_.set("");
                showPrivateKey_ = false;
            }
        }
        return changed;
    }

    // ---- fields that keep what is being typed while the settings file is rewritten

    bool textField(json& parent, const char* key, const char* label, TextBuffer& buffer, bool& typing) {
        const std::string current = parent.value(key, std::string());
        if (!typing && buffer.str() != current) buffer.set(current);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
        bool changed = false;
        if (buffer.input(label)) {
            const std::string value = buffer.str();
            if (value.empty()) parent.erase(key);
            else parent[key] = value;
            changed = true;
        }
        typing = ImGui::IsItemActive();
        return changed;
    }

    bool listField(json& parent, const char* key, const char* label, TextBuffer& buffer, bool& typing, const char* separator) {
        const std::string current = lines(strings(parent.value(key, json::array())), separator);
        if (!typing && buffer.str() != current) buffer.set(current);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
        bool changed = false;
        if (buffer.input(label)) {
            const auto list = split(buffer.str(), ",\n");
            if (list.empty()) parent.erase(key);
            else parent[key] = list;
            changed = true;
        }
        typing = ImGui::IsItemActive();
        return changed;
    }

    bool linesField(json& parent, const char* key, const char* label, TextBuffer& buffer, bool& typing, float height) {
        const std::string current = lines(strings(parent.value(key, json::array())), "\n");
        if (!typing && buffer.str() != current) buffer.set(current);
        bool changed = false;
        if (buffer.multiline(label, ImVec2(ImGui::GetContentRegionAvail().x * 0.6f, height))) {
            const auto list = split(buffer.str(), "\n");
            if (list.empty()) parent.erase(key);
            else parent[key] = list;
            changed = true;
        }
        typing = ImGui::IsItemActive();
        return changed;
    }

    struct Editing {
        TextBuffer buffer;
        bool typing = false;
        bool valid = true;
    };

    bool providersLoaded_ = false;
    std::string loadError_;
    std::vector<ProviderInfo> providers_;
    std::map<std::string, Editing> editing_;
    TextBuffer gameId_, clientProviders_, devAccounts_, sessionKey_, whitelist_, privateKey_;
    bool gameIdTyping_ = false, clientTyping_ = false, devTyping_ = false, sessionKeyTyping_ = false, whitelistTyping_ = false;
    bool showPrivateKey_ = false;
};

}  // namespace

std::unique_ptr<EditorPackage> createAuthEditor() { return std::make_unique<AuthEditor>(); }

}  // namespace me::editor

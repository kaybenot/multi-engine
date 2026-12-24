// Editor part of package me.interactions: Project Settings > Interactions (the types, their policies and limits, the
// kinds of projectiles), the Interaction Debugger (InteractionDebugger.cpp) and the interaction_log tool.
#include <algorithm>
#include <cstring>
#include <memory>

#include <nlohmann/json.hpp>

#include "InteractionDebugger.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/interactions/Interactions.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/world/Builtins.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/PlaySession.h"
#include "me/runtime/ProjectSettings.h"

extern "C" uint32_t meInteractionsLog(void* host, uint32_t count, char* buffer, uint32_t capacity);

namespace me::editor {

using nlohmann::json;
using namespace me::interactions;

namespace {

bool nameList(const char* id, std::vector<std::string>& names, const char* add) {
    bool changed = false;
    for (size_t i = 0; i < names.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        char name[64] = {};
        std::snprintf(name, sizeof(name), "%s", names[i].c_str());
        ImGui::SetNextItemWidth(220);
        if (ImGui::InputText(id, name, sizeof(name))) names[i] = name, changed = true;
        ImGui::SameLine();
        ImGui::TextDisabled("%zu", i);
        ImGui::SameLine();
        if (ui::smallButton("x")) {
            names.erase(names.begin() + static_cast<long>(i));
            ImGui::PopID();
            return true;
        }
        ImGui::PopID();
    }
    if (ui::smallButton(add)) {
        names.push_back("Type" + std::to_string(names.size()));
        changed = true;
    }
    return changed;
}

class InteractionsEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        debugger_ = std::make_unique<InteractionDebugger>(context);
    }
    void update(float) override {
        if (debugger_) debugger_->record();
    }
    void windows(std::vector<WindowEntry>& out) const override {
        out.push_back({"InteractionDebugger", tr("Network"), tr("Interaction Debugger")});
    }
    void drawWindows() override {
        bool& open = context_->windowOpen("InteractionDebugger");
        if (open && debugger_) debugger_->drawWindow(open);
    }

    // ---------------------------------------------------------------- overlays (Gizmos menu)
    void drawMenu(Menu menu) override {
        if (menu != Menu::Gizmos) return;
        bool groups = pref("showGroups"), recent = pref("showInteractions");
        if (ImGui::MenuItem(tr("Show high-fidelity groups"), nullptr, &groups)) setPref("showGroups", groups);
        if (ImGui::MenuItem(tr("Show recent interactions"), nullptr, &recent)) setPref("showInteractions", recent);
    }

    // In play mode, on the world the Scene view shows: the groups (server: their members and the history of the last
    // half second; a client: the groups as it shows them, Engaged / Observing and their delay D), and the interactions
    // of the last two seconds (server: the parties where they were at the contact on the history, by outcome).
    void drawSceneOverlay(const SceneOverlay& view) override {
        if (!view.playing || !view.world) return;
        PlaySession* session = context_->playSession();
        if (!session) return;
        const bool groups = pref("showGroups"), recent = pref("showInteractions");
        if (!groups && !recent) return;
        auto positionOf = [&](EntityId e, Vec3& out) {
            const auto* t = view.world->get<Transform>(e);
            if (t) out = t->position;
            return t != nullptr;
        };
        auto label = [&](Vec3 p, ImU32 color, const std::string& text) {
            ImVec2 at;
            if (view.project(p + Vec3{0, 2.2f, 0}, at)) view.draw->AddText(at, color, text.c_str());
        };
        for (const auto& instance : session->server().instances()) {
            if (&instance->world() != view.world) continue;
            const NetTime now = instance->netNow();
            const StateHistory& history = instance->history();
            if (groups && instance->groups())
                for (const NetGroup& g : instance->groups()->groups()) {
                    const ImU32 color = groupColor(g.id);
                    Vec3 first, prev;
                    bool any = false;
                    for (EntityId e : g.members) {
                        Vec3 p;
                        if (!positionOf(e, p)) continue;
                        if (any) view.line(prev, p, color, 1.0f);
                        else first = p;
                        prev = p;
                        any = true;
                        // its recorded states of the last half second
                        HistoryState a, b;
                        for (NetTime t = now - 500 * kNetMillisecond; t + 50 * kNetMillisecond <= now; t += 50 * kNetMillisecond)
                            if (history.tryGet(e, t, HistoryAxis::Server, a) && history.tryGet(e, t + 50 * kNetMillisecond, HistoryAxis::Server, b))
                                view.line(a.position, b.position, (color & 0x00FFFFFFu) | 0x70000000u, 2.0f);
                    }
                    if (any) label(first, color, "G" + std::to_string(g.id) + " (" + std::to_string(g.members.size()) + ")");
                }
            if (recent)
                if (const InteractionsServer* judge = InteractionsServer::of(*instance)) {
                    const auto& log = judge->log();
                    for (const LogEntry& e : log) {  // a ring: every entry, the last two seconds
                        if (e.context.id == 0 || now - e.resolvedAt > 2 * kNetSecond) continue;
                        HistoryState s, t;
                        Vec3 a, b;
                        const bool hasA = history.tryGet(e.context.source, e.context.contact, HistoryAxis::Server, s) ? (a = s.position, true) : positionOf(e.context.source, a);
                        const bool hasB = history.tryGet(e.context.target, e.context.contact, HistoryAxis::Server, t) ? (b = t.position, true) : positionOf(e.context.target, b);
                        if (!hasA || !hasB) continue;
                        const ImU32 color = groupColor(e.result.outcome * 7919u + 3u);
                        const Vec3 up{0, 1.0f, 0};
                        view.line(a + up, b + up, color, 2.5f);
                        label(b, color, "#" + std::to_string(e.context.id) + " -> " + std::to_string(e.result.outcome));
                    }
                }
            return;
        }
        if (!groups) return;
        for (int i = 0; i < session->clientCount(); ++i) {
            ClientHost& client = session->client(i);
            if (&client.world() != view.world) continue;
            for (const ClientGroup& g : client.groupViews().groups()) {
                const bool engaged = g.tier == ViewTier::Engaged;
                const ImU32 color = ui::overlayColor(engaged ? ui::Hue::Orange : ui::Hue::Blue, 0.9f);
                Vec3 first, prev;
                bool any = false;
                for (EntityId e : g.members) {
                    Vec3 p;
                    if (!positionOf(e, p)) continue;
                    if (any) view.line(prev, p, color, 1.0f);
                    else first = p;
                    prev = p;
                    any = true;
                }
                char text[96];
                std::snprintf(text, sizeof(text), "G%u %s D=%.0f ms", g.id, engaged ? "Engaged" : "Observing",
                              static_cast<double>(client.groupViews().groupDelay(g.id)) * 1e-3);
                if (any) label(first, color, text);
            }
        }
    }

    std::vector<std::string> settingsPages() const override { return {"Interactions"}; }
    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override {
        if (page != "Interactions") return false;
        InteractionsSettings s = settings.get<InteractionsSettings>();
        bool changed = false;
        ImGui::TextWrapped("%s", tr("Types of interactions between entities and how they are judged. TargetView: as the target saw it (its "
                                    "delay of the group, its inputs up to that moment); SourceView: as the source saw it (aiming); ServerTime: "
                                    "on the server's time (AI, the environment). C#: InteractionTypes.<Name>, resolvers: [InteractionResolver]."));
        static const char* policies[] = {"TargetView", "SourceView", "ServerTime"};
        for (size_t i = 0; i < s.types.size(); ++i) {
            InteractionType& t = s.types[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::SeparatorText(t.name.empty() ? tr("(unnamed)") : t.name.c_str());
            char name[64] = {};
            std::snprintf(name, sizeof(name), "%s", t.name.c_str());
            if (ImGui::InputText(tr("Name"), name, sizeof(name))) t.name = name, changed = true;
            int policy = static_cast<int>(t.policy);
            if (ImGui::Combo(tr("Judged"), &policy, policies, 3)) t.policy = static_cast<JudgePolicy>(policy), changed = true;
            changed |= ui::sliderFloat(tr("Compensation limit"), &t.compensationMs, 0.0f, 500.0f, "%.0f ms", 0.0f, 2000.0f, 1.0f);
            ui::hint(tr("How late the judge's inputs may come after it saw the contact; then it is resolved without the missing ones."));
            changed |= ImGui::DragInt(tr("Priority"), &t.priority);
            changed |= ui::sliderFloat(tr("Input window"), &t.inputWindowMs, 0.0f, 1000.0f, "%.0f ms", 0.0f, 2000.0f, 1.0f);
            ui::hint(tr("The judge's inputs the resolver gets: from this long before the moment it saw the contact."));
            // asked first: the page saves at once, and the game's code uses the type by its name
            if (ui::smallButton(tr("Remove type..."))) ImGui::OpenPopup("##remove");
            bool removed = false;
            if (ImGui::BeginPopup("##remove")) {
                ImGui::TextUnformatted(trf("Remove the interaction type \"{}\"?", t.name.empty() ? tr("(unnamed)") : t.name.c_str()).c_str());
                if (ui::button(tr("Remove"))) {
                    removed = true;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ui::button(tr("Cancel"))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            if (removed) {
                s.types.erase(s.types.begin() + static_cast<long>(i));
                changed = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (ui::button(tr("+ interaction type"))) {
            s.types.push_back({"Type" + std::to_string(s.types.size())});
            changed = true;
        }
        ImGui::SeparatorText(tr("Projectile types"));
        ui::hint(tr("Kinds of projectiles (package me.projectiles): ProjectileTypes.<Name>."));
        changed |= nameList("##projectile", s.projectileTypes, tr("+ projectile type"));
        if (changed) settings.set(s);
        return changed;
    }

    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "interaction_log",
            .title = "The newest interactions and why they ended so",
            .description =
                "In play mode (package me.interactions): the newest resolved interactions of a map instance, newest first: type, policy, "
                "source, target, the moment of contact, the judge (player) and when it saw the contact (its view delay), whether its inputs "
                "were complete, the outcome and the game's reason code, how long the server waited.",
            .input = ToolSchema().integer("count", "How many (default 20)").integer("instance", "The map instance's id (default: the first)"),
            .readOnly = true,
            .handler = [this](const ToolArgs& args, ToolCall&) {
                PlaySession* session = context_->playSession();
                if (!session) return ToolResult::error("not playing: start play mode first");
                MapInstance* instance = session->server().defaultInstance();
                if (args.has("instance"))
                    for (const auto& i : session->server().instances())
                        if (i->id() == static_cast<MapInstanceId>(args.integer("instance"))) instance = i.get();
                if (!instance) return ToolResult::error("no such map instance");
                std::string buffer(256 * 1024, '\0');
                const uint32_t n = meInteractionsLog(instance, static_cast<uint32_t>(args.integer("count", 20)), buffer.data(),
                                                     static_cast<uint32_t>(buffer.size()));
                if (n == 0 || n > buffer.size()) return ToolResult::error("the log is too big; ask for fewer");
                buffer.resize(n - 1);
                return ToolResult::json({{"instance", instance->name()}, {"interactions", json::parse(buffer)}});
            },
        });
    }

private:
    static ImU32 groupColor(uint32_t id) {
        const uint32_t h = id * 2654435761u;
        return ui::overlaySeriesColor(static_cast<int>(h >> 16), 0.9f);  // told apart, over the scene
    }
    bool pref(const char* key) const {
        const auto& s = context_->packageSettings("me.interactions");
        return s.is_object() ? s.value(key, true) : true;
    }
    void setPref(const char* key, bool value) {
        context_->packageSettings("me.interactions")[key] = value;
        context_->saveEditorSettings();
    }
    std::unique_ptr<InteractionDebugger> debugger_;
};

}  // namespace

std::unique_ptr<EditorPackage> createInteractionsEditor() { return std::make_unique<InteractionsEditor>(); }

}  // namespace me::editor

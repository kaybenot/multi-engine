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
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/interactions/Interactions.h"
#include "me/replication/MapInstance.h"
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
        if (ImGui::SmallButton("x")) {
            names.erase(names.begin() + static_cast<long>(i));
            ImGui::PopID();
            return true;
        }
        ImGui::PopID();
    }
    if (ImGui::SmallButton(add)) {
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
            if (ImGui::SmallButton(tr("Remove type"))) {
                s.types.erase(s.types.begin() + static_cast<long>(i));
                changed = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (ImGui::Button(tr("+ interaction type"))) {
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
    std::unique_ptr<InteractionDebugger> debugger_;
};

}  // namespace

std::unique_ptr<EditorPackage> createInteractionsEditor() { return std::make_unique<InteractionsEditor>(); }

}  // namespace me::editor

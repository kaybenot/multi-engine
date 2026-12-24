// Project Settings > Rendering > Renderer Features: the list of features the Universal Render
// Pipeline runs (me/render/RendererFeature.h). Fields are drawn from each type's description, so
// features of packages and C# features get an editor without any UI code of their own.
#include <algorithm>
#include <cstring>

#include <imgui.h>

#include "MapService.h"
#include "PlayService.h"
#include "ProjectSettingsPanel.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/Widgets.h"
#include "me/render/RendererFeature.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

namespace {

using render::FeatureField;
using render::FeatureType;
using render::RendererFeatureRegistry;

std::string lowerCase(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

bool ProjectSettingsPanel::materialField(const char* label, uint64_t& id) {
    bool changed = false;
    ImGui::PushID(label);
    const AssetInfo* current = id ? context_.editor.assets().find(id) : nullptr;
    const std::string text = current ? current->path.filename().string() : id ? std::string(tr("(missing)")) : std::string(tr("(none)"));
    if (ui::button(text.c_str(), ui::Icon::None, nullptr, false, ImGui::CalcItemWidth())) {
        materialFilter_.clear();
        ImGui::OpenPopup("pick");
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) {
            const AssetId dropped = *static_cast<const AssetId*>(p->Data);
            const AssetInfo* info = context_.editor.assets().find(dropped);
            if (info && (info->type == AssetType::Material || info->type == AssetType::ShaderGraph)) id = dropped, changed = true;
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(label);
    if (ImGui::BeginPopup("pick")) {
        char buf[64];
        std::strncpy(buf, materialFilter_.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::InputTextWithHint("##f", tr("search"), buf, sizeof(buf))) materialFilter_ = buf;
        if (ImGui::Selectable(tr("(none)"))) id = 0, changed = true;
        std::vector<const AssetInfo*> list = context_.editor.assets().all();
        std::sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
        const std::string filter = lowerCase(materialFilter_);
        ImGui::BeginChild("list", ImVec2(420, 260));
        for (const AssetInfo* info : list) {
            if (info->type != AssetType::Material && info->type != AssetType::ShaderGraph) continue;
            if (!filter.empty() && lowerCase(info->relative).find(filter) == std::string::npos) continue;
            if (ImGui::Selectable(info->relative.c_str(), info->id == id)) {
                id = info->id;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

bool ProjectSettingsPanel::drawRendererFeatures(std::vector<RendererFeatureEntry>& list) {
    bool changed = false;
    RendererFeatureRegistry& registry = RendererFeatureRegistry::instance();
    ImGui::SeparatorText(tr("Renderer Features"));
    ImGui::TextWrapped("%s", tr("Extra passes of the render pipeline: post-processing, outlines, objects seen through walls, your own effects. "
                                "They run at their injection point in list order. Packages and C# scripts (classes deriving from "
                                "MultiEngine.Rendering.RendererFeature) add more types."));
    int removeAt = -1, moveUp = -1, moveDown = -1;
    for (size_t i = 0; i < list.size(); ++i) {
        RendererFeatureEntry& e = list[i];
        ImGui::PushID(static_cast<int>(i));
        const FeatureType* type = registry.find(e.type);
        changed |= ImGui::Checkbox("##on", &e.enabled);
        ImGui::SetItemTooltip("%s", tr("On / off"));
        ImGui::SameLine();
        const std::string header = (e.name.empty() ? e.type : e.name) + "  (" + (type ? type->displayName : e.type) + ")###feature";
        const bool open = ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_AllowOverlap);
        ImGui::SameLine(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - 80);
        if (ui::smallButton("^") && i > 0) moveUp = static_cast<int>(i);
        ImGui::SameLine();
        if (ui::smallButton("v") && i + 1 < list.size()) moveDown = static_cast<int>(i);
        ImGui::SameLine();
        if (ui::smallButton("x")) removeAt = static_cast<int>(i);
        if (open) {
            ImGui::Indent();
            if (!type) {
                ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s",
                                   trf("Unknown type '{}': its package is off or its C# class is missing (build the scripts).", e.type).c_str());
            } else if (!type->description.empty()) {
                ImGui::TextDisabled("%s", tr(type->description.c_str()));
            }
            char name[128];
            std::strncpy(name, e.name.c_str(), sizeof(name) - 1);
            name[sizeof(name) - 1] = 0;
            if (ImGui::InputText(tr("Name"), name, sizeof(name))) e.name = name, changed = true;
            // injection point
            render::InjectionPoint point = type ? type->defaultInjection : render::InjectionPoint::AfterOpaque;
            if (!e.injection.empty()) render::parseInjectionPoint(e.injection, point);
            if (ImGui::BeginCombo(tr("Injection point"), tr(render::injectionPointLabel(point)))) {
                for (int p = 0; p < render::kInjectionPointCount; ++p) {
                    const auto ip = static_cast<render::InjectionPoint>(p);
                    if (ImGui::Selectable(tr(render::injectionPointLabel(ip)), ip == point)) {
                        e.injection = render::injectionPointName(ip);
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("%s", tr("When in the frame the feature runs (after the opaque objects, before post-processing, ...)."));
            if (type) {
                nlohmann::json values = registry.withDefaults(*type, e.settings);
                bool fieldChanged = false;
                for (const FeatureField& f : type->fields) {
                    ImGui::PushID(f.name.c_str());
                    nlohmann::json& v = values[f.name];
                    const char* label = f.name.c_str();
                    switch (f.kind) {
                        case FeatureField::Kind::Float: {
                            float x = v.is_number() ? v.get<float>() : 0.0f;
                            if (f.max > f.min ? ui::sliderFloat(label, &x, f.min, f.max) : ui::dragFloat(label, &x, 0.01f)) v = x, fieldChanged = true;
                            break;
                        }
                        case FeatureField::Kind::Int: {
                            int x = v.is_number() ? v.get<int>() : 0;
                            if (f.max > f.min ? ui::sliderInt(label, &x, static_cast<int>(f.min), static_cast<int>(f.max)) : ImGui::DragInt(label, &x))
                                v = x, fieldChanged = true;
                            break;
                        }
                        case FeatureField::Kind::Bool: {
                            bool x = v.is_boolean() ? v.get<bool>() : false;
                            if (ImGui::Checkbox(label, &x)) v = x, fieldChanged = true;
                            break;
                        }
                        case FeatureField::Kind::Color: {
                            float c[4] = {1, 1, 1, 1};
                            if (v.is_array())
                                for (size_t k = 0; k < 4 && k < v.size(); ++k) c[k] = v[k].is_number() ? v[k].get<float>() : c[k];
                            if (ImGui::ColorEdit4(label, c)) v = nlohmann::json::array({c[0], c[1], c[2], c[3]}), fieldChanged = true;
                            break;
                        }
                        case FeatureField::Kind::Enum: {
                            int x = v.is_number() ? v.get<int>() : 0;
                            const char* preview = x >= 0 && x < static_cast<int>(f.options.size()) ? f.options[static_cast<size_t>(x)].c_str() : "?";
                            if (ImGui::BeginCombo(label, tr(preview))) {
                                for (size_t k = 0; k < f.options.size(); ++k)
                                    if (ImGui::Selectable(tr(f.options[k].c_str()), static_cast<int>(k) == x)) v = static_cast<int>(k), fieldChanged = true;
                                ImGui::EndCombo();
                            }
                            break;
                        }
                        case FeatureField::Kind::Material: {
                            uint64_t id = v.is_number_unsigned() || v.is_number_integer() ? v.get<uint64_t>() : 0;
                            if (materialField(label, id)) v = id, fieldChanged = true;
                            break;
                        }
                        case FeatureField::Kind::LayerMask: {
                            uint32_t mask = v.is_number() ? v.get<uint32_t>() : 0xFFFFFFFFu;
                            if (ui::layerMask(label, mask)) v = mask, fieldChanged = true;
                            break;
                        }
                        case FeatureField::Kind::Text: {
                            char text[256];
                            const std::string cur = v.is_string() ? v.get<std::string>() : std::string();
                            std::strncpy(text, cur.c_str(), sizeof(text) - 1);
                            text[sizeof(text) - 1] = 0;
                            if (ImGui::InputText(label, text, sizeof(text))) v = std::string(text), fieldChanged = true;
                            break;
                        }
                    }
                    if (!f.tooltip.empty()) ImGui::SetItemTooltip("%s", tr(f.tooltip.c_str()));
                    ImGui::PopID();
                }
                if (fieldChanged) {
                    e.settings = values;
                    changed = true;
                }
            }
            ImGui::Unindent();
        }
        ImGui::PopID();
    }
    if (removeAt >= 0) list.erase(list.begin() + removeAt), changed = true;
    if (moveUp > 0) std::swap(list[static_cast<size_t>(moveUp)], list[static_cast<size_t>(moveUp) - 1]), changed = true;
    if (moveDown >= 0 && static_cast<size_t>(moveDown) + 1 < list.size())
        std::swap(list[static_cast<size_t>(moveDown)], list[static_cast<size_t>(moveDown) + 1]), changed = true;

    if (ui::button(tr("Add Renderer Feature"))) ImGui::OpenPopup("addFeature");
    if (ImGui::BeginPopup("addFeature")) {
        for (const FeatureType& t : registry.types()) {
            if (ImGui::Selectable((t.displayName + "##" + t.id).c_str())) {
                RendererFeatureEntry e;
                e.type = t.id;
                e.name = t.displayName;
                e.settings = registry.withDefaults(t, nlohmann::json::object());
                list.push_back(std::move(e));
                changed = true;
            }
            ImGui::SetItemTooltip("%s\n\n%s: %s", tr(t.description.c_str()), tr("From"), t.source.c_str());
        }
        ImGui::EndPopup();
    }
    for (const std::string& error : context_.editor.renderer().featureErrors()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error.c_str());
    return changed;
}

}  // namespace me::editor

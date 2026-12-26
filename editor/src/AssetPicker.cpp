// Asset fields of the inspector: a reference to a file of the project (a model, a prefab, a
// material, ...). The field knows which kinds of files it takes (FieldDesc::assetTypes, or the
// C# [AssetType] attribute); the picker lists only those, with pictures, and a drop of another
// kind of file is refused (red outline, "expects ...").
#include <algorithm>
#include <cstring>

#include <imgui_internal.h>

#include "AssetPicker.h"
#include "EditorHelpers.h"
#include "Thumbnails.h"
#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;
using ui::Icon;

bool assetTypeAllowed(uint32_t mask, AssetType type) {
    if (type == AssetType::Folder || type == AssetType::Unknown) return false;
    return mask == 0 || (mask & (1u << static_cast<uint32_t>(type))) != 0;
}

std::string assetTypesText(uint32_t mask) {
    if (mask == 0) return tr("any file");
    std::string out;
    for (uint32_t t = 1; t < 32; ++t) {
        if (!(mask & (1u << t))) continue;
        if (!out.empty()) out += " / ";
        out += assetTypeName(static_cast<AssetType>(t));
    }
    return out;
}

uint32_t assetTypesFromName(std::string_view fieldName) {
    // Fields without a declared type: a good guess from the name ("enemyPrefab", "hitSound").
    std::string n = toLowerCase(std::string(fieldName));
    auto bit = [](AssetType t) { return 1u << static_cast<uint32_t>(t); };
    if (n.find("prefab") != std::string::npos) return bit(AssetType::Prefab);
    if (n.find("material") != std::string::npos) return bit(AssetType::Material) | bit(AssetType::ShaderGraph);
    if (n.find("mesh") != std::string::npos || n.find("model") != std::string::npos) return bit(AssetType::Model);
    if (n.find("texture") != std::string::npos || n.find("icon") != std::string::npos || n.find("image") != std::string::npos)
        return bit(AssetType::Texture) | bit(AssetType::RenderTexture);
    if (n.find("scene") != std::string::npos || n.find("level") != std::string::npos) return bit(AssetType::Scene);
    // game code plays audio events (Audio/Events, package me.audio), not sound files
    if (n.find("sound") != std::string::npos || n.find("audio") != std::string::npos || n.find("music") != std::string::npos)
        return bit(AssetType::AudioEvent);
    if (n.find("font") != std::string::npos) return bit(AssetType::Font);
    if (n.find("terrain") != std::string::npos)
        return n.find("material") != std::string::npos ? bit(AssetType::TerrainMaterial) : bit(AssetType::Terrain);
    if (n.find("vfx") != std::string::npos || n.find("effect") != std::string::npos || n.find("particle") != std::string::npos)
        return bit(AssetType::VisualEffect);
    if (n.find("lightprobe") != std::string::npos) return bit(AssetType::LightProbes);
    if (n.find("flare") != std::string::npos) return bit(AssetType::LensFlare);
    if (n.find("profile") != std::string::npos || n.find("volume") != std::string::npos) return bit(AssetType::VolumeProfile);
    if (n.find("document") != std::string::npos || n.find("screen") != std::string::npos || n.find("hud") != std::string::npos ||
        n.find("menu") != std::string::npos)
        return bit(AssetType::UiDocument);
    return 0;
}

void AssetPicker::showInProject(const AssetInfo& info) {
    host_.showFolder(info.path.parent_path());
    context_.editor.selectFile(info.path);
    context_.editor.focusWindow("Content");
}

void AssetPicker::drawPicture(const AssetInfo* info, ImVec2 min, ImVec2 max, float rounding) {
    ImDrawList* d = ImGui::GetWindowDrawList();
    Thumbnails* thumbnails = host_.thumbnails();
    ImTextureRef picture;
    ImVec2 uv0, uv1;
    if (thumbnails && info && Thumbnails::supports(info->type) && thumbnails->get(*info, picture, uv0, uv1)) {
        d->AddImageRounded(picture, min, max, uv0, uv1, IM_COL32_WHITE, rounding);
        return;
    }
    const int type = info ? static_cast<int>(info->type) : 0;
    const float s = std::min(max.x - min.x, max.y - min.y);
    if (s > 24) d->AddRectFilled(min, max, (ui::assetColor(type) & 0x00FFFFFF) | 0x30000000, rounding);
    ui::drawIcon(d, ui::assetIcon(type), ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f), s * (s > 24 ? 0.55f : 0.85f), ui::assetColor(type));
}

bool AssetPicker::field(const char* id, uint64_t& value, uint32_t mask, bool readOnly) {
    bool changed = false;
    ImGui::PushID(id);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float fs = ImGui::GetFontSize();
    const float h = ImGui::GetFrameHeight();
    const float width = std::max(ImGui::CalcItemWidth(), h * 3);
    const AssetInfo* info = value ? context_.editor.assets().find(value) : nullptr;
    const std::string expects = assetTypesText(mask);

    // ---- the field: picture + name; click or the button opens the picker
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float boxW = width - h - style.ItemInnerSpacing.x;
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgActive));
    const bool clicked = ImGui::Button("##box", ImVec2(boxW, h));
    ImGui::PopStyleColor(3);
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    ImDrawList* d = ImGui::GetWindowDrawList();
    const float pic = h - 4.0f;
    drawPicture(info, ImVec2(pos.x + 2, pos.y + 2), ImVec2(pos.x + 2 + pic, pos.y + 2 + pic), ui::rounding(ui::Shape::Frame));
    std::string name;
    ImU32 nameColor = ImGui::GetColorU32(ImGuiCol_Text);
    if (!value) {
        name = trf("None ({})", expects);
        nameColor = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    } else if (!info && builtinMeshName(value)) {  // a mesh made by the engine (Entity > 3D Object)
        name = trf("{} (built-in)", tr(builtinMeshName(value)));
    } else if (!info && builtinMaterialName(value)) {  // the engine's default material
        name = trf("{} (built-in)", tr(builtinMaterialName(value)));
    } else if (RuntimeMeshes::instance().contains(value)) {  // a mesh the running game made
        name = trf("{} (made by code)", RuntimeMeshes::instance().name(value));
    } else if (!info) {
        name = trf("Missing ({})", AssetDatabase::idToString(value));
        nameColor = ui::color(ui::Role::Bad);
    } else {
        name = pathToUtf8(info->path.filename());
        if (!assetTypeAllowed(mask, info->type)) nameColor = ui::color(ui::Role::Warn);  // set before the field had a type
    }
    d->PushClipRect(pos, ImVec2(pos.x + boxW - style.FramePadding.x, pos.y + h), true);
    d->AddText(ImVec2(pos.x + pic + style.ItemInnerSpacing.x + 4, pos.y + (h - fs) * 0.5f), nameColor, name.c_str());
    d->PopClipRect();
    if (hovered && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        ImGui::BeginTooltip();
        if (info) {
            const float big = fs * 6;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(big, big));
            drawPicture(info, at, ImVec2(at.x + big, at.y + big), ui::rounding(ui::Shape::Card));
            ImGui::TextUnformatted(info->relative.c_str());
            ImGui::TextDisabled("%s", assetTypeName(info->type));
            if (!assetTypeAllowed(mask, info->type)) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", trf("This field expects: {}", expects).c_str());
        } else {
            ImGui::TextUnformatted(trf("Expects: {}", expects).c_str());
        }
        if (!readOnly) ImGui::TextDisabled("%s", tr("Click to pick, drag a file here, right-click to clear. Double-click: show in the Project window."));
        ImGui::EndTooltip();
    }
    if (hovered && info && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        showInProject(*info);
    }
    // ---- drop: only files of the right kind
    if (!readOnly && ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET", ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
            AssetId dropped;
            std::memcpy(&dropped, p->Data, sizeof(dropped));
            const AssetInfo* di = context_.editor.assets().find(dropped);
            const bool ok = di && assetTypeAllowed(mask, di->type);
            d->AddRect(ImVec2(pos.x - 1, pos.y - 1), ImVec2(pos.x + boxW + 1, pos.y + h + 1), ok ? ui::accentColor() : ui::color(ui::Role::Bad),
                       style.FrameRounding, 2.0f);
            if (!ok) ImGui::SetTooltip("%s", trf("Expects: {}", expects).c_str());
            if (ok && p->IsDelivery()) {
                value = dropped;
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (!readOnly && ImGui::BeginPopupContextItem("menu")) {
        if (ImGui::MenuItem(tr("Clear"), nullptr, false, value != 0)) {
            value = 0;
            changed = true;
        }
        if (ImGui::MenuItem(tr("Show in the Project window"), nullptr, false, info != nullptr)) {
            showInProject(*info);
        }
        if (ImGui::MenuItem(tr("Open"), nullptr, false, info != nullptr)) context_.editor.openFile(info->path);
        ImGui::EndPopup();
    }
    ImGui::SameLine(0, style.ItemInnerSpacing.x);
    const bool pick = ui::iconButton("##pick", Icon::Search, tr("Pick a file"));
    if (!readOnly && (clicked || pick)) {
        filter_.clear();
        ImGui::OpenPopup("picker");
    }

    // ---- the picker: only files of the right kind, as pictures or a list
    if (ImGui::BeginPopup("picker", ImGuiWindowFlags_NoScrollbar)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        char buf[128];
        std::strncpy(buf, filter_.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        const float pickerW = fs * 30;
        ImGui::SetNextItemWidth(pickerW - h * 2 - style.ItemSpacing.x * 2);
        const bool enter = ImGui::InputTextWithHint("##search", tr("search"), buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue);
        filter_ = buf;
        ImGui::SameLine();
        if (ui::iconButton("##grid", Icon::Grid, tr("Pictures"), grid_)) grid_ = true;
        ImGui::SameLine();
        if (ui::iconButton("##list", Icon::List, tr("List"), !grid_)) grid_ = false;
        ImGui::TextDisabled("%s", trf("Showing: {}", expects).c_str());

        std::vector<const AssetInfo*> list;
        const std::string filter = toLowerCase(filter_);
        for (const AssetInfo* a : context_.editor.assets().all()) {
            if (!assetTypeAllowed(mask, a->type)) continue;
            if (!filter.empty() && toLowerCase(a->relative).find(filter) == std::string::npos) continue;
            list.push_back(a);
        }
        std::sort(list.begin(), list.end(), [](const AssetInfo* a, const AssetInfo* b) {
            return toLowerCase(pathToUtf8(a->path.filename())) < toLowerCase(pathToUtf8(b->path.filename()));
        });
        auto choose = [&](AssetId chosen) {
            value = chosen;
            changed = true;
            ImGui::CloseCurrentPopup();
        };
        // what the engine makes itself (read-only, never files): built-in meshes, the default material
        struct Builtin {
            AssetId id;
            std::string label;
            Icon icon;
        };
        std::vector<Builtin> builtins;
        if (assetTypeAllowed(mask, AssetType::Model))
            for (BuiltinMesh m : {BuiltinMesh::Cube, BuiltinMesh::Sphere, BuiltinMesh::Plane, BuiltinMesh::Cylinder, BuiltinMesh::Capsule})
                builtins.push_back({static_cast<AssetId>(m), trf("{} (built-in)", tr(builtinMeshName(static_cast<uint64_t>(m)))), ui::assetIcon(static_cast<int>(AssetType::Model))});
        if (assetTypeAllowed(mask, AssetType::Material) || assetTypeAllowed(mask, AssetType::ShaderGraph)) {
            const AssetId lit = static_cast<AssetId>(BuiltinMaterial::DefaultLit);
            builtins.push_back({lit, trf("{} (built-in)", tr(builtinMaterialName(lit))), ui::assetIcon(static_cast<int>(AssetType::Material))});
        }
        std::erase_if(builtins, [&](const Builtin& b) { return !filter.empty() && toLowerCase(b.label).find(filter) == std::string::npos; });
        if (enter && !builtins.empty() && list.empty()) choose(builtins.front().id);
        if (enter && !list.empty()) choose(list.front()->id);

        if (ImGui::BeginChild("items", ImVec2(pickerW, fs * 20), ImGuiChildFlags_Borders)) {
            if (grid_) {
                const float tile = fs * 5.0f;
                const float cellW = tile + style.ItemSpacing.x;
                const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + style.ItemSpacing.x) / cellW));
                int column = 0;
                auto cell = [&](const AssetInfo* a, AssetId cid, const std::string& label, Icon icon = Icon::Close) {
                    if (column > 0) ImGui::SameLine();
                    ImGui::PushID(static_cast<int>(cid ^ (cid >> 32)));
                    const ImVec2 at = ImGui::GetCursorScreenPos();
                    const float textH = fs * 2.2f;
                    const bool sel = cid == value;
                    if (ImGui::Selectable("##cell", sel, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(tile, tile + textH))) choose(cid);
                    ui::logItemText(label.c_str());
                    if (a && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", a->relative.c_str());
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const float inset = fs * 0.4f;
                    if (a) drawPicture(a, ImVec2(at.x + inset, at.y + inset), ImVec2(at.x + tile - inset, at.y + tile - inset), ui::rounding(ui::Shape::Card));
                    else ui::drawIcon(dl, icon, ImVec2(at.x + tile * 0.5f, at.y + tile * 0.5f), tile * (icon == Icon::Close ? 0.3f : 0.45f),
                                      icon == Icon::Close ? ImGui::GetColorU32(ImGuiCol_TextDisabled) : ui::accentColor());
                    // the name, at most two lines
                    const ImVec4 clip(at.x, at.y + tile, at.x + tile, at.y + tile + textH);
                    dl->AddText(ImGui::GetFont(), fs, ImVec2(at.x + 2, at.y + tile), ImGui::GetColorU32(ImGuiCol_Text), label.c_str(), nullptr, tile - 4, &clip);
                    ImGui::PopID();
                    column = (column + 1) % columns;
                };
                cell(nullptr, 0, tr("None"));
                for (const Builtin& b : builtins) cell(nullptr, b.id, b.label, b.icon);
                for (const AssetInfo* a : list) cell(a, a->id, pathToUtf8(a->path.stem()));
            } else {
                const float row = fs * 1.6f;
                auto line = [&](const AssetInfo* a, AssetId cid, const std::string& label, const std::string& sub) {
                    ImGui::PushID(static_cast<int>(cid ^ (cid >> 32)));
                    const ImVec2 at = ImGui::GetCursorScreenPos();
                    if (ImGui::Selectable("##row", cid == value, ImGuiSelectableFlags_SpanAvailWidth, ImVec2(0, row))) choose(cid);
                    ui::logItemText(label.c_str());
                    drawPicture(a, ImVec2(at.x, at.y), ImVec2(at.x + row, at.y + row), ui::rounding(ui::Shape::Frame));
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    dl->AddText(ImVec2(at.x + row + 6, at.y + (row - fs) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
                    const float lw = ImGui::CalcTextSize(label.c_str()).x;
                    dl->AddText(ImVec2(at.x + row + 6 + lw + 10, at.y + (row - fs) * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), sub.c_str());
                    ImGui::PopID();
                };
                line(nullptr, 0, tr("None"), "");
                for (const Builtin& b : builtins) line(nullptr, b.id, b.label, tr("made by the engine"));
                for (const AssetInfo* a : list) line(a, a->id, pathToUtf8(a->path.filename()), a->relative);
            }
            if (list.empty() && builtins.empty()) ui::emptyState(tr("No matching files"), trf("This field takes: {}", expects).c_str(), Icon::Search);
        }
        ImGui::EndChild();
        ImGui::TextDisabled("%s", trf("{} files", list.size()).c_str());
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

}  // namespace me::editor

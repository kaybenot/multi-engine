#include "PoseLibraryWindow.h"

#include <algorithm>
#include <cstring>

#include <nlohmann/json.hpp>

#include "AnimationWindow.h"
#include "me/animation/AnimationSystem.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::anim;

PoseLibraryWindow::PoseLibraryWindow(EditorContext& context, AnimationWindow& animation) : context_(context), animation_(animation) {
    doc_.bind({
        .snapshot = [this] { return library_.toJson(); },
        .restore =
            [this](const nlohmann::json& j) {
                PoseLibrary::fromJson(j, library_);
                selected_ = std::min(selected_, static_cast<int>(library_.poses.size()) - 1);
                renaming_ = -1;
            },
        .save =
            [this](std::string* error) {
                if (path_.empty()) return false;
                if (!writePoseLibrary(path_, library_, error)) return false;
                context_.refreshAssets();
                return true;
            },
    });
    doc_.recoverable("PoseLibrary", [this] { return loaded_ ? path_ : fs::path(); });
}

fs::path PoseLibraryWindow::create(const fs::path& folder) {
    std::error_code ec;
    fs::path file = folder / "New Pose Library.poselib";
    for (int i = 2; fs::exists(file, ec); ++i) file = folder / pathFromUtf8("New Pose Library " + std::to_string(i) + ".poselib");
    std::string error;
    if (!writePoseLibrary(file, PoseLibrary{}, &error)) {
        logError("{}", error);
        return {};
    }
    return file;
}

void PoseLibraryWindow::open(const fs::path& file) {
    doc_.guard([this, file] { load(file); });
}

void PoseLibraryWindow::load(const fs::path& file) {
    path_ = file;
    std::string error;
    loaded_ = readPoseLibrary(file, library_, &error);
    error_ = error;
    selected_ = library_.poses.empty() ? -1 : 0;
    renaming_ = -1;
    doc_.opened();
}

std::shared_ptr<const Skeleton> PoseLibraryWindow::thumbnailSkeleton() const {
    // the model the Animation window poses, else the one the library was made with
    if (const uint64_t model = animation_.poseModel(); model && animation_.canPose()) return AnimationAssets::instance().skeleton(model);
    return library_.skeleton ? AnimationAssets::instance().skeleton(library_.skeleton) : nullptr;
}

void PoseLibraryWindow::drawThumbnail(const LibraryPose& pose, ImVec2 size, bool selected) {
    // the skeleton in the pose seen from the front, fitted into the box (drawn, not rendered: costs nothing)
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), ImGui::GetColorU32(selected ? ImGuiCol_Header : ImGuiCol_FrameBg), ImGui::GetStyle().FrameRounding);
    ImGui::Dummy(size);
    const auto skeleton = thumbnailSkeleton();
    if (!skeleton || skeleton->bones.empty()) {
        dl->AddText(ImVec2(at.x + 6, at.y + size.y * 0.5f - 7), ui::color(ui::Role::TextDim), "?");
        return;
    }
    std::vector<BoneTransform> local(skeleton->bones.size());
    for (size_t b = 0; b < local.size(); ++b) local[b] = skeleton->bones[b].rest;
    blendPose(*skeleton, pose, 1.0f, local);
    std::vector<Mat34> model;
    localToModel(*skeleton, local, model);
    Vec3 lo{1e9f, 1e9f, 0}, hi{-1e9f, -1e9f, 0};
    for (const Mat34& m : model) {
        const Vec3 p = m.translation();
        lo.x = std::min(lo.x, p.x), lo.y = std::min(lo.y, p.y), hi.x = std::max(hi.x, p.x), hi.y = std::max(hi.y, p.y);
    }
    const float extent = std::max({hi.x - lo.x, hi.y - lo.y, 1e-3f});
    const float scale = (std::min(size.x, size.y) - 12.0f) / extent;
    const ImVec2 center(at.x + size.x * 0.5f, at.y + size.y * 0.5f);
    auto screen = [&](Vec3 p) { return ImVec2(center.x - (p.x - (lo.x + hi.x) * 0.5f) * scale, center.y - (p.y - (lo.y + hi.y) * 0.5f) * scale); };
    std::vector<char> inPose(skeleton->bones.size(), 0);
    for (const auto& [name, t] : pose.bones)
        if (const int b = skeleton->find(name); b >= 0) inPose[static_cast<size_t>(b)] = 1;
    for (size_t b = 0; b < skeleton->bones.size(); ++b) {
        const int parent = skeleton->bones[b].parent;
        if (parent < 0) continue;
        dl->AddLine(screen(model[static_cast<size_t>(parent)].translation()), screen(model[b].translation()),
                    inPose[b] ? ui::hueColor(ui::Hue::Sky) : ui::color(ui::Role::TextDim, 0.8f), inPose[b] ? 2.0f : 1.0f);
    }
}

void PoseLibraryWindow::drawWindow(bool& open) {
    ImGui::SetNextWindowSize(ImVec2(420, 460), ImGuiCond_FirstUseEver);
    const bool visible = ImGui::Begin(doc_.title(tr("Pose Library"), "PoseLibrary").c_str(), &open);
    if (visible) {
        if (loaded_) doc_.handleShortcuts();  // the library's undo, Ctrl+S
        else context_.undo().bindNone();      // no library: nothing here is edited
        // which library
        const std::string current = loaded_ ? pathToUtf8(path_.stem()) + (doc_.dirty() ? " *" : "") : std::string(tr("(no library)"));
        ImGui::SetNextItemWidth(200);
        if (ImGui::BeginCombo("##library", current.c_str())) {
            for (const AssetInfo* info : context_.assets().all())
                if (info->path.extension() == ".poselib" && ImGui::Selectable(pathToUtf8(info->path.stem()).c_str(), info->path == path_)) this->open(info->path);
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ui::button(tr("New"))) {
            const fs::path file = create(context_.project().root / "Assets");
            if (!file.empty()) {
                context_.refreshAssets();
                this->open(file);
            }
        }
        if (loaded_) {
            ImGui::SameLine();
            ImGui::BeginDisabled(!doc_.dirty());
            if (ui::button(tr("Save"))) doc_.save();
            ImGui::EndDisabled();
        }
        if (!error_.empty()) ui::helpBox(error_.c_str(), 2);
        if (loaded_) {
            const bool canPose = animation_.canPose();
            // poses from the Animation window
            ImGui::BeginDisabled(!canPose);
            if (ui::button(tr("Add Pose"))) {
                library_.poses.push_back(capturePose("Pose " + std::to_string(library_.poses.size() + 1), *animation_.skeleton(), animation_.shownPose()));
                if (!library_.skeleton) library_.skeleton = animation_.poseModel();
                selected_ = static_cast<int>(library_.poses.size()) - 1;
                doc_.changed(tr("Add Pose"));
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", tr("Every bone as the Animation window shows it at its cursor."));
            ImGui::SameLine();
            ImGui::BeginDisabled(animation_.selectedBone() < 0);
            if (ui::button(tr("Add Selected Bones"))) {
                library_.poses.push_back(capturePose("Pose " + std::to_string(library_.poses.size() + 1), *animation_.skeleton(), animation_.shownPose(), animation_.selectedBranch()));
                if (!library_.skeleton) library_.skeleton = animation_.poseModel();
                selected_ = static_cast<int>(library_.poses.size()) - 1;
                doc_.changed(tr("Add Pose"));
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", tr("The bone selected in the Scene view and the bones below it (a hand: its fingers)."));
            ImGui::EndDisabled();
            ImGui::EndDisabled();
            if (!canPose) ui::hint(tr("Open a clip of a skinned model in the Animation window to add and insert poses."));
            // the poses
            ImGui::Separator();
            const float cell = 96.0f;
            const int columns = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / (cell + ImGui::GetStyle().ItemSpacing.x)));
            ImGui::BeginChild("##poses", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 2.2f));
            int remove = -1;
            for (int i = 0; i < static_cast<int>(library_.poses.size()); ++i) {
                LibraryPose& pose = library_.poses[static_cast<size_t>(i)];
                if (i % columns) ImGui::SameLine();
                ImGui::BeginGroup();
                ImGui::PushID(i);
                const ImVec2 at = ImGui::GetCursorScreenPos();
                drawThumbnail(pose, ImVec2(cell, cell), i == selected_);
                ImGui::SetCursorScreenPos(at);
                ImGui::InvisibleButton("##pick", ImVec2(cell, cell));
                if (ImGui::IsItemClicked()) selected_ = i;
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && canPose) animation_.insertPose(pose, weight_, false);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%zu %s", pose.name.c_str(), pose.bones.size(), tr("bones"));
                if (ImGui::BeginPopupContextItem("##menu")) {
                    if (ImGui::MenuItem(tr("Rename"))) {
                        renaming_ = i;
                        std::strncpy(rename_, pose.name.c_str(), sizeof(rename_) - 1);
                        rename_[sizeof(rename_) - 1] = 0;
                    }
                    if (ImGui::MenuItem(tr("Replace with the Current Pose"), nullptr, false, canPose)) {
                        std::vector<int> bones;
                        for (const auto& [name, t] : pose.bones)
                            if (const int b = animation_.skeleton()->find(name); b >= 0) bones.push_back(b);
                        pose = capturePose(pose.name, *animation_.skeleton(), animation_.shownPose(), bones);
                        doc_.changed(tr("Replace Pose"));
                    }
                    if (ImGui::MenuItem(tr("Delete"))) remove = i;
                    ImGui::EndPopup();
                }
                ImGui::SetNextItemWidth(cell);
                if (renaming_ == i) {
                    ImGui::SetKeyboardFocusHere();
                    if (ImGui::InputText("##name", rename_, sizeof(rename_), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
                        pose.name = rename_;
                        renaming_ = -1;
                        doc_.changed(tr("Rename Pose"));
                    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                        renaming_ = -1;
                    }
                } else {
                    ImGui::TextUnformatted(pose.name.c_str());
                }
                ImGui::PopID();
                ImGui::EndGroup();
            }
            if (library_.poses.empty()) ui::hint(tr("No poses yet: pose the model in the Animation window, then Add Pose."));
            ImGui::EndChild();
            if (remove >= 0) {
                library_.poses.erase(library_.poses.begin() + remove);
                selected_ = std::min(selected_, static_cast<int>(library_.poses.size()) - 1);
                doc_.changed(tr("Delete Pose"));
            }
            // inserting the selected pose
            const LibraryPose* pose = selected_ >= 0 && selected_ < static_cast<int>(library_.poses.size()) ? &library_.poses[static_cast<size_t>(selected_)] : nullptr;
            {
                UndoService::Ignore ignore;  // how much to insert, not the library
                ImGui::SetNextItemWidth(140);
                ImGui::SliderFloat(tr("Weight"), &weight_, 0.0f, 1.0f, "%.2f");
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How far the clip's pose at the cursor moves towards the library pose (1: all the way)."));
            ImGui::SameLine();
            ImGui::BeginDisabled(!pose || !canPose);
            if (ui::button(tr("Insert"))) animation_.insertPose(*pose, weight_, false);
            ImGui::SameLine();
            if (ui::button(tr("Insert Mirrored"))) animation_.insertPose(*pose, weight_, true);
            ImGui::EndDisabled();
        } else {
            ui::hint(tr("Choose a pose library above or make a new one (Create > Animation > Pose Library in the Project panel)."));
        }
    }
    ImGui::End();
    if (!open && doc_.dirty()) {  // closing with unsaved changes: ask first
        open = true;
        doc_.guard([&open] { open = false; });
    }
    doc_.drawGuard();
}

}  // namespace me::editor

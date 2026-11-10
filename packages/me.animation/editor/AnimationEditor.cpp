// Editor part of package me.animation: blend trees (.blendtree) - Create menu, the inspector that
// edits them (motions, thresholds / positions, a preview of the weights) and the
// animation_blendtree tool for AI assistants.
#include <algorithm>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

#include "me/animation/AnimationSystem.h"
#include "me/animation/BlendTree.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"

namespace me::editor {
namespace fs = std::filesystem;
using anim::BlendMotion;
using anim::BlendTree;
using anim::BlendTreeType;

namespace {

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::error_code ec;
    fs::path p = folder / pathFromUtf8(stem + extension);
    for (int i = 1; fs::exists(p, ec); ++i) p = folder / pathFromUtf8(stem + " " + std::to_string(i) + extension);
    return p;
}

// Clip metadata of a model (names, lengths, root velocity), as imported.
std::shared_ptr<const anim::AnimationClipSet> clipsOf(uint64_t model) { return anim::AnimationAssets::instance().clips(model, true); }

const anim::AnimationClip* clipOf(const BlendMotion& m) {
    auto set = clipsOf(m.model);
    return set ? set->find(m.clip) : nullptr;
}

// Thresholds (1D: speed) or positions (2D: X = right, Y = forward, i.e. -Z of the model) from the
// clips' root velocity, as the import measured it before making the clips "in place".
void computeFromRootVelocity(BlendTree& tree) {
    for (BlendMotion& m : tree.motions) {
        const anim::AnimationClip* c = clipOf(m);
        if (!c) continue;
        const Vec3 v = c->rootVelocity * std::fabs(m.speed);
        if (tree.type == BlendTreeType::Simple1D) {
            m.threshold = std::sqrt(v.x * v.x + v.z * v.z);
        } else {
            m.x = v.x;
            m.y = -v.z;
        }
    }
}

// Every clip of every model in a folder (animations downloaded one per file).
void addFolderClips(const AssetDatabase& assets, const fs::path& folder, BlendTree& tree) {
    std::vector<const AssetInfo*> models;
    for (const AssetInfo* info : assets.all())
        if (info->type == AssetType::Model && info->path.parent_path() == folder) models.push_back(info);
    std::sort(models.begin(), models.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
    for (const AssetInfo* info : models) {
        auto set = clipsOf(info->id);
        if (!set) continue;
        for (const anim::AnimationClip& c : set->clips) {
            const bool known = std::any_of(tree.motions.begin(), tree.motions.end(), [&](const BlendMotion& m) { return m.model == info->id && m.clip == c.name; });
            if (known) continue;
            BlendMotion m;
            m.model = info->id;
            m.clip = c.name;
            tree.motions.push_back(m);
        }
    }
}

bool save(const fs::path& path, const BlendTree& tree) {
    std::string error;
    if (writeBlendTree(path, tree, &error)) return true;
    logError("{}", error);
    return false;
}

class AnimationEditor final : public EditorPackage {
public:
    void drawCreateMenu(const fs::path& folder) override {
        ImGui::Separator();
        if (ImGui::BeginMenu(tr("Animation"))) {
            if (ImGui::MenuItem(tr("Blend Tree (1D)"))) create(folder, BlendTreeType::Simple1D);
            if (ImGui::MenuItem(tr("Blend Tree (2D)"))) create(folder, BlendTreeType::Freeform2D);
            ImGui::EndMenu();
        }
    }

    bool drawAssetInspector(const AssetInfo& info) override {
        if (info.type != AssetType::Animation) return false;
        if (path_ != info.path) {  // another file: (re)load it
            path_ = info.path;
            std::string error;
            loaded_ = readBlendTree(path_, tree_, &error);
            if (!loaded_) error_ = error;
            previewX_ = previewY_ = 0.0f;
        }
        if (!loaded_) {
            ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", error_.c_str());
            return true;
        }
        bool changed = false;
        ImGui::SeparatorText(tr("Blend Tree"));
        int type = tree_.type == BlendTreeType::Simple1D ? 0 : 1;
        const char* types[] = {tr("1D (one parameter)"), tr("2D (two parameters)")};
        if (ImGui::Combo(tr("Type"), &type, types, 2)) {
            tree_.type = type == 0 ? BlendTreeType::Simple1D : BlendTreeType::Freeform2D;
            changed = true;
        }
        changed |= inputText(tree_.type == BlendTreeType::Simple1D ? tr("Parameter") : tr("Parameter X (right)"), tree_.parameterX);
        if (tree_.type == BlendTreeType::Freeform2D) changed |= inputText(tr("Parameter Y (forward)"), tree_.parameterY);
        ImGui::TextDisabled("%s", tr("Game code: Animation.SetFloat(entity, name, value); Animation.Play(entity, thisBlendTree)."));

        ImGui::SeparatorText(tr("Motions"));
        changed |= drawMotions();
        if (ImGui::Button(tr("Add motion"))) {
            tree_.motions.push_back({});
            changed = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Add all clips in this folder"))) {
            addFolderClips(context_->assets(), path_.parent_path(), tree_);
            changed = true;
        }
        if (ImGui::Button(tr("Thresholds from root speed"))) {
            computeFromRootVelocity(tree_);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("1D: how fast each clip moved its character (m/s). 2D: where it moved (X right, Y forward). From the import, "
                                       "before the clips were made in place: give the animation files the same Rotate Y as the character."));

        ImGui::SeparatorText(tr("Preview"));
        drawPreview();
        if (changed) save(path_, tree_);
        return true;
    }

    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "animation_blendtree",
            .title = "Create / change a blend tree",
            .description =
                "Writes a .blendtree under Assets/: clips mixed by one parameter (type '1d': thresholds, e.g. idle 0 / walk 1.4 / run "
                "4 by 'Speed') or two (type '2d': positions, X = right, Y = forward, e.g. strafing). Motions name a model file and one of "
                "its clips (model_import lists clips with their rootSpeed). fromRootVelocity = true sets thresholds / positions from how "
                "fast and where each clip moved (needs the animation files imported with the character's rotateY). folderClips = a "
                "folder whose models' clips are all added. Game code plays it with Animation.Play(entity, blendTreeAssetRef) and drives "
                "it with Animation.SetFloat(entity, parameter, value). Returns the tree with every motion's clip length and root speed.",
            .input = ToolSchema()
                         .string("path", "The .blendtree, e.g. 'Assets/Models/Player/Locomotion.blendtree' (created if missing)", true)
                         .choice("type", "1d (default) or 2d", {"1d", "2d"})
                         .string("parameterX", "1D: the parameter (default 'Speed'); 2D: the horizontal one (right)")
                         .string("parameterY", "2D: the vertical parameter (forward)")
                         .property("motions",
                                   {{"type", "array"},
                                    {"description", "Replaces the motions: [{\"model\": \"Assets/.../walking.fbx\", \"clip\": \"walking\", \"threshold\": 1.4} "
                                                    "or with \"position\": [x, y]; optional \"speed\"}]"},
                                    {"items", {{"type", "object"}}}})
                         .string("folderClips", "Add every clip of the models in this folder, e.g. 'Assets/Models/Player'")
                         .boolean("fromRootVelocity", "Set thresholds / positions from the clips' root velocity"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runTool(args); },
        });
    }

private:
    ToolResult runTool(const ToolArgs& args) {
        AssetDatabase& assets = context_->assets();
        auto resolvePath = [&](const std::string& p) {
            fs::path path = pathFromUtf8(p);
            if (path.is_relative()) path = context_->project().root / path;
            return path.lexically_normal();
        };
        const fs::path path = resolvePath(args.string("path"));
        if (path.extension() != ".blendtree") throw ToolError("The path must end with .blendtree.");
        const auto rel = path.lexically_relative(assets.assetsDir().lexically_normal());
        if (rel.empty() || *rel.begin() == "..") throw ToolError("The blend tree must be under Assets/.");
        BlendTree tree;
        std::error_code ec;
        if (fs::exists(path, ec)) {
            std::string error;
            if (!readBlendTree(path, tree, &error)) throw ToolError(error);
        }
        if (args.has("type")) tree.type = args.string("type") == "2d" ? BlendTreeType::Freeform2D : BlendTreeType::Simple1D;
        if (args.has("parameterX")) tree.parameterX = args.string("parameterX");
        if (args.has("parameterY")) tree.parameterY = args.string("parameterY");
        auto modelId = [&](const std::string& ref) -> uint64_t {
            if (const AssetId id = AssetDatabase::idFromString(ref); id && assets.find(id)) return id;
            const AssetInfo* info = assets.findByPath(resolvePath(ref));
            if (!info || info->type != AssetType::Model) throw ToolError("'" + ref + "' is not a model asset.");
            return info->id;
        };
        if (args.has("motions")) {
            const nlohmann::json& list = args.get("motions");
            if (!list.is_array()) throw ToolError("motions must be an array.");
            tree.motions.clear();
            for (const nlohmann::json& mj : list) {
                if (!mj.is_object()) throw ToolError("Every motion is an object: {\"model\", \"clip\", ...}.");
                BlendMotion m;
                m.model = modelId(mj.value("model", std::string()));
                m.clip = mj.value("clip", std::string());
                m.threshold = mj.value("threshold", 0.0f);
                if (mj.contains("position") && mj["position"].is_array() && mj["position"].size() == 2) {
                    m.x = mj["position"][0].get<float>();
                    m.y = mj["position"][1].get<float>();
                }
                m.speed = mj.value("speed", 1.0f);
                tree.motions.push_back(std::move(m));
            }
        }
        if (args.has("folderClips")) {
            const fs::path folder = resolvePath(args.string("folderClips"));
            if (!fs::is_directory(folder, ec)) throw ToolError("'" + args.string("folderClips") + "' is not a folder.");
            addFolderClips(assets, folder, tree);
        }
        if (args.boolean("fromRootVelocity", false)) computeFromRootVelocity(tree);
        nlohmann::json problems = nlohmann::json::array();
        nlohmann::json motions = nlohmann::json::array();
        for (const BlendMotion& m : tree.motions) {
            const anim::AnimationClip* c = clipOf(m);
            if (!c) problems.push_back("no clip '" + m.clip + "' in " + assets.displayName(m.model));
            nlohmann::json mj{{"model", assets.find(m.model) ? assets.find(m.model)->relative : AssetDatabase::idToString(m.model)}, {"clip", m.clip}};
            if (tree.type == BlendTreeType::Simple1D) mj["threshold"] = m.threshold;
            else mj["position"] = {m.x, m.y};
            if (c) {
                mj["seconds"] = c->duration;
                mj["rootSpeed"] = std::sqrt(c->rootVelocity.x * c->rootVelocity.x + c->rootVelocity.z * c->rootVelocity.z);
            }
            motions.push_back(std::move(mj));
        }
        fs::create_directories(path.parent_path(), ec);
        std::string error;
        if (!writeBlendTree(path, tree, &error)) throw ToolError(error);
        context_->refreshAssets();
        if (path == path_) path_.clear();  // the inspector reloads it
        const AssetInfo* info = assets.findByPath(path);
        nlohmann::json out{{"path", info ? info->relative : pathToUtf8(path)},
                           {"assetId", info ? AssetDatabase::idToString(info->id) : ""},
                           {"type", tree.type == BlendTreeType::Simple1D ? "1d" : "2d"},
                           {"parameterX", tree.parameterX},
                           {"motions", motions}};
        if (tree.type == BlendTreeType::Freeform2D) out["parameterY"] = tree.parameterY;
        if (!problems.empty()) out["problems"] = problems;
        return ToolResult::json(out);
    }

    void create(const fs::path& folder, BlendTreeType type) {
        BlendTree tree;
        tree.type = type;
        if (type == BlendTreeType::Freeform2D) tree.parameterX = "X", tree.parameterY = "Y";
        const fs::path file = uniqueFile(folder, type == BlendTreeType::Simple1D ? "New Blend Tree" : "New 2D Blend Tree", ".blendtree");
        if (!save(file, tree)) return;
        context_->refreshAssets();
        context_->selectFile(file);
    }

    static bool inputText(const char* label, std::string& value) {
        char buf[64];
        std::strncpy(buf, value.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        if (!ImGui::InputText(label, buf, sizeof(buf)) && !ImGui::IsItemDeactivatedAfterEdit()) return false;
        if (value == buf) return false;
        value = buf;
        return true;
    }

    bool drawMotions() {
        bool changed = false;
        AssetDatabase& assets = context_->assets();
        const bool oneD = tree_.type == BlendTreeType::Simple1D;
        int remove = -1;
        if (!ImGui::BeginTable("##motions", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp)) return false;
        ImGui::TableSetupColumn(tr("Model"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn(tr("Clip"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn(oneD ? tr("Threshold") : tr("Position"), ImGuiTableColumnFlags_WidthStretch, oneD ? 0.6f : 1.0f);
        ImGui::TableSetupColumn(tr("Speed"), ImGuiTableColumnFlags_WidthStretch, 0.5f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 22.0f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < tree_.motions.size(); ++i) {
            BlendMotion& m = tree_.motions[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            const std::string modelName = m.model ? assets.displayName(m.model) : tr("(model)");
            if (ImGui::BeginCombo("##model", modelName.c_str())) {
                std::vector<const AssetInfo*> models;
                for (const AssetInfo* info : assets.all())
                    if (info->type == AssetType::Model) models.push_back(info);
                std::sort(models.begin(), models.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
                for (const AssetInfo* info : models)
                    if (ImGui::Selectable(info->relative.c_str(), info->id == m.model)) {
                        m.model = info->id;
                        if (auto set = clipsOf(m.model); set && !set->clips.empty() && !set->find(m.clip)) m.clip = set->clips.front().name;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            // drop a model from the Project panel on the row
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
                    AssetId id;
                    std::memcpy(&id, p->Data, sizeof(id));
                    if (const AssetInfo* info = assets.find(id); info && info->type == AssetType::Model) {
                        m.model = id;
                        if (auto set = clipsOf(m.model); set && !set->clips.empty() && !set->find(m.clip)) m.clip = set->clips.front().name;
                        changed = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            const bool missing = m.model && !clipOf(m);
            if (missing) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.45f, 0.4f, 1));
            if (ImGui::BeginCombo("##clip", m.clip.empty() ? "-" : m.clip.c_str())) {
                if (auto set = clipsOf(m.model))
                    for (const anim::AnimationClip& c : set->clips)
                        if (ImGui::Selectable(c.name.c_str(), c.name == m.clip)) {
                            m.clip = c.name;
                            changed = true;
                        }
                ImGui::EndCombo();
            }
            if (missing) {
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The model has no clip with this name."));
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (oneD) {
                ImGui::DragFloat("##t", &m.threshold, 0.01f, 0, 0, "%.2f");
            } else {
                float p[2] = {m.x, m.y};
                if (ImGui::DragFloat2("##p", p, 0.01f, 0, 0, "%.2f")) m.x = p[0], m.y = p[1];
            }
            changed |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat("##s", &m.speed, 0.01f, -4.0f, 4.0f, "%.2f");
            changed |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (remove >= 0) {
            tree_.motions.erase(tree_.motions.begin() + remove);
            changed = true;
        }
        return changed;
    }

    // The weights of the motions for a parameter value picked here (no game running needed).
    void drawPreview() {
        if (tree_.motions.empty()) {
            ImGui::TextDisabled("%s", tr("No motions yet."));
            return;
        }
        const bool oneD = tree_.type == BlendTreeType::Simple1D;
        float lo = 0, hi = 1, loY = -1, hiY = 1;
        for (const BlendMotion& m : tree_.motions) {
            lo = std::min(lo, oneD ? m.threshold : m.x);
            hi = std::max(hi, oneD ? m.threshold : m.x);
            loY = std::min(loY, m.y);
            hiY = std::max(hiY, m.y);
        }
        std::vector<float> w;
        if (oneD) {
            ImGui::SliderFloat(tree_.parameterX.c_str(), &previewX_, lo, hi, "%.2f");
            blendWeights(tree_, previewX_, 0, w);
        } else {
            // a square plot: motions as dots, the preview point dragged with the mouse
            const float size = std::min(ImGui::GetContentRegionAvail().x, 260.0f);
            const ImVec2 o = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(o, ImVec2(o.x + size, o.y + size), IM_COL32(30, 32, 36, 255));
            const float ext = std::max({std::fabs(lo), std::fabs(hi), std::fabs(loY), std::fabs(hiY), 0.5f}) * 1.15f;
            auto toScreen = [&](float x, float y) { return ImVec2(o.x + (x / ext * 0.5f + 0.5f) * size, o.y + (0.5f - y / ext * 0.5f) * size); };
            dl->AddLine(toScreen(-ext, 0), toScreen(ext, 0), IM_COL32(70, 70, 75, 255));
            dl->AddLine(toScreen(0, -ext), toScreen(0, ext), IM_COL32(70, 70, 75, 255));
            ImGui::InvisibleButton("##plot", ImVec2(size, size));
            if (ImGui::IsItemActive()) {
                const ImVec2 mp = ImGui::GetIO().MousePos;
                previewX_ = ((mp.x - o.x) / size - 0.5f) * 2.0f * ext;
                previewY_ = (0.5f - (mp.y - o.y) / size) * 2.0f * ext;
            }
            blendWeights(tree_, previewX_, previewY_, w);
            for (size_t i = 0; i < tree_.motions.size(); ++i) {
                const ImVec2 p = toScreen(tree_.motions[i].x, tree_.motions[i].y);
                dl->AddCircleFilled(p, 3.0f + 6.0f * w[i], IM_COL32(220, 110, 160, 255));
                dl->AddText(ImVec2(p.x + 6, p.y - 7), IM_COL32(200, 200, 200, 255), tree_.motions[i].clip.c_str());
            }
            dl->AddCircle(toScreen(previewX_, previewY_), 5.0f, IM_COL32(255, 220, 90, 255), 0, 2.0f);
            ImGui::Text("%s = %.2f, %s = %.2f", tree_.parameterX.c_str(), previewX_, tree_.parameterY.c_str(), previewY_);
        }
        for (size_t i = 0; i < tree_.motions.size(); ++i) {
            ImGui::ProgressBar(w[i], ImVec2(80, 0), "");
            ImGui::SameLine();
            ImGui::TextUnformatted(tree_.motions[i].clip.empty() ? "-" : tree_.motions[i].clip.c_str());
        }
    }

    fs::path path_;
    BlendTree tree_;
    bool loaded_ = false;
    std::string error_;
    float previewX_ = 0, previewY_ = 0;
};

}  // namespace

std::unique_ptr<EditorPackage> createAnimationEditor() { return std::make_unique<AnimationEditor>(); }

}  // namespace me::editor

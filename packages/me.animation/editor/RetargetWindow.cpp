#include "RetargetWindow.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "me/animation/AnimationSystem.h"
#include "me/animation/ClipTools.h"
#include "me/animation/Rig.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::anim;
using nlohmann::json;

namespace {
double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
fs::path metaOf(const fs::path& file) { return fs::path(file).concat(".meta"); }
}  // namespace

ModelRig readModelRig(const fs::path& model) {
    ModelRig rig;
    json j;
    if (!scene::readJson(metaOf(model), j) || !j.is_object()) return rig;
    rig.humanoid = Humanoid::fromJson(j.value("humanoid", json::object()));
    for (const json& c : j.value("chains", json::array()))
        if (c.is_object()) rig.chains.push_back({c.value("name", std::string()), c.value("start", std::string()), c.value("end", std::string())});
    return rig;
}

bool writeModelRig(const fs::path& model, const ModelRig& rig) {
    json j;
    scene::readJson(metaOf(model), j);  // the id and the import settings stay
    if (!j.is_object()) j = json::object();
    if (rig.humanoid.mapped()) j["humanoid"] = rig.humanoid.toJson();
    else j.erase("humanoid");
    json chains = json::array();
    for (const BoneChainDef& c : rig.chains) chains.push_back({{"name", c.name}, {"start", c.start}, {"end", c.end}});
    if (chains.empty()) j.erase("chains");
    else j["chains"] = chains;
    if (!scene::writeJson(metaOf(model), j)) return false;
    // the imported skeleton (.skel v2) carries the profile and chains too: layer mask presets and rig templates see
    // the change at once, without a reimport
    if (AssetDatabase* db = activeAssets())
        if (const AssetInfo* info = db->findByPath(model)) {
            const fs::path skelPath = db->importedPath(info->id, ".skel");
            Skeleton skeleton;
            if (fs::exists(skelPath) && readSkeleton(skelPath, skeleton)) {
                const auto loadRig = [db](uint64_t id, Rig& out, std::string& error) {
                    const AssetInfo* r = db->find(id);
                    if (!r) {
                        error = "no such asset";
                        return false;
                    }
                    return readRig(r->path, out, &error);
                };
                applyModelSettings(skeleton, j, loadRig);
                writeSkeleton(skelPath, skeleton);
            }
        }
    return true;
}

std::vector<fs::path> retargetToFiles(EditorContext& context, const RetargetProfile& profile, const std::vector<std::string>& clips, const fs::path& folder,
                                      std::vector<std::string>& errors) {
    std::vector<fs::path> written;
    AnimationAssets& assets = AnimationAssets::instance();
    auto src = assets.skeleton(profile.source), dst = assets.skeleton(profile.target);
    auto set = assets.clips(profile.source, ClipLoad::All);
    if (!src || !dst || !set) {
        errors.push_back("the source or the target has no skeleton / clips (import them)");
        return written;
    }
    std::error_code ec;
    fs::create_directories(folder, ec);
    for (const AnimationClip& c : set->clips) {
        if (!clips.empty() && std::find(clips.begin(), clips.end(), c.name) == clips.end()) continue;
        AnimationClip out;
        std::string error;
        if (!retargetClip(c, *src, *dst, profile, out, &error)) {
            errors.push_back(c.name + ": " + error);
            continue;
        }
        ClipSource source = sourceFromClip(out);
        reduceKeys(source, ReduceSettings{});
        fs::path file = folder / pathFromUtf8(c.name + ".clip");
        for (int i = 2; fs::exists(file, ec); ++i) file = folder / pathFromUtf8(c.name + " " + std::to_string(i) + ".clip");
        source.name = pathToUtf8(file.stem());
        if (!writeClipSource(file, source, &error)) {
            errors.push_back(error);
            continue;
        }
        written.push_back(file);
    }
    context.refreshAssets();
    return written;
}

RetargetWindow::RetargetWindow(EditorContext& context)
    : context_(context),
      undo_(tr("Retarget"), [this] { return profile_.toJson(); },
            [this](const json& j) {
                RetargetProfile::fromJson(j, profile_);
                dirty_ = true;
            }) {}

void RetargetWindow::openProfile(const fs::path& file) {
    std::string error;
    if (!readRetargetProfile(file, profile_, &error)) {
        logError("{}", error);
        return;
    }
    profilePath_ = file;
    sourceSkeleton_.reset();
    targetSkeleton_.reset();
    dirty_ = true;
    undo_.reset();
}

void RetargetWindow::loadRigs() {
    AssetDatabase& assets = context_.assets();
    sourceSkeleton_ = profile_.source ? AnimationAssets::instance().skeleton(profile_.source) : nullptr;
    targetSkeleton_ = profile_.target ? AnimationAssets::instance().skeleton(profile_.target) : nullptr;
    // the models' humanoid descriptions and chains from their .meta (unless the profile has its own)
    if (const AssetInfo* s = assets.find(profile_.source)) {
        const ModelRig rig = readModelRig(s->path);
        if (!profile_.sourceHumanoid.mapped()) profile_.sourceHumanoid = rig.humanoid;
        if (profile_.sourceChains.empty()) profile_.sourceChains = rig.chains;
    }
    if (const AssetInfo* t = assets.find(profile_.target)) {
        const ModelRig rig = readModelRig(t->path);
        if (!profile_.targetHumanoid.mapped()) profile_.targetHumanoid = rig.humanoid;
        if (profile_.targetChains.empty()) profile_.targetChains = rig.chains;
    }
    clips_.clear();
    if (auto set = AnimationAssets::instance().clips(profile_.source, ClipLoad::Metadata))
        for (const AnimationClip& c : set->clips) clips_.push_back(c.name);
    chosen_.assign(clips_.size(), 1);
    shown_ = 0;
}

void RetargetWindow::compute() {
    dirty_ = false;
    error_.clear();
    result_.reset();
    if (!sourceSkeleton_ || !targetSkeleton_ || clips_.empty()) return;
    auto set = AnimationAssets::instance().clips(profile_.source, ClipLoad::All);
    const AnimationClip* clip = set ? set->find(clips_[static_cast<size_t>(std::clamp(shown_, 0, static_cast<int>(clips_.size()) - 1))]) : nullptr;
    if (!clip) return;
    auto out = std::make_shared<AnimationClipSet>();
    out->clips.emplace_back();
    if (!retargetClip(*clip, *sourceSkeleton_, *targetSkeleton_, profile_, out->clips.back(), &error_)) return;
    result_ = std::move(out);
}

bool RetargetWindow::modelCombo(const char* id, uint64_t& model, bool withClips) {
    bool changed = false;
    const std::string label = model ? context_.assets().displayName(model) : std::string(tr("(pick a model)"));
    ImGui::SetNextItemWidth(260);
    if (ImGui::BeginCombo(id, label.c_str())) {
        std::vector<const AssetInfo*> models;
        for (const AssetInfo* info : context_.assets().all())
            if (info->type == AssetType::Model) models.push_back(info);
        std::sort(models.begin(), models.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
        for (const AssetInfo* info : models) {
            auto s = AnimationAssets::instance().skeleton(info->id);
            if (!s || s->bones.empty()) continue;
            if (withClips) {
                auto set = AnimationAssets::instance().clips(info->id, ClipLoad::Metadata);
                if (!set || set->clips.empty()) continue;
            }
            if (ImGui::Selectable(info->relative.c_str(), info->id == model)) model = info->id, changed = true;
        }
        ImGui::EndCombo();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
            std::memcpy(&model, p->Data, sizeof(AssetId));
            changed = true;
        }
        ImGui::EndDragDropTarget();
    }
    return changed;
}

bool RetargetWindow::boneCombo(const char* id, const Skeleton* skeleton, std::string& bone) {
    bool changed = false;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo(id, bone.empty() ? "-" : bone.c_str())) {
        if (ImGui::Selectable("-", bone.empty())) bone.clear(), changed = true;
        if (skeleton)
            for (const Bone& b : skeleton->bones)
                if (ImGui::Selectable(b.name.c_str(), b.name == bone)) bone = b.name, changed = true;
        ImGui::EndCombo();
    }
    return changed;
}

void RetargetWindow::drawWindow(bool& open) {
    ImGui::SetNextWindowSize(ImVec2(1050, 620), ImGuiCond_FirstUseEver);
    const std::string title = std::string(tr("Retarget")) + (profilePath_.empty() ? std::string() : "  -  " + pathToUtf8(profilePath_.filename())) + "###Retarget";
    if (!ImGui::Begin(title.c_str(), &open)) {
        ImGui::End();
        return;
    }
    context_.undo().bind(undo_);
    if (!initTried_) {
        initTried_ = true;
        preview_.init(context_.renderer().device(), render::defaultAssetLoader(context_.assets()), "Retarget preview");
    }
    if ((profile_.source && !sourceSkeleton_) || (profile_.target && !targetSkeleton_)) loadRigs();
    ImGui::BeginChild("##setup", ImVec2(470, 0), ImGuiChildFlags_Borders);
    drawSetup();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##preview", ImVec2(0, 0));
    drawPreview();
    ImGui::EndChild();
    ImGui::End();
}

void RetargetWindow::drawSetup() {
    // the profile
    if (ui::button(tr("Save profile..."))) {
        if (profilePath_.empty()) {
            fs::path folder = context_.assets().assetsDir() / "Animations";
            std::error_code ec;
            fs::create_directories(folder, ec);
            profilePath_ = folder / "Retarget.retarget";
            for (int i = 2; fs::exists(profilePath_, ec); ++i) profilePath_ = folder / ("Retarget " + std::to_string(i) + ".retarget");
        }
        std::string error;
        if (writeRetargetProfile(profilePath_, profile_, &error)) context_.refreshAssets();
        else logError("{}", error);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Keeps the mode, the tables and the options in a .retarget asset (double-click it to open it here)."));
    ImGui::SeparatorText(tr("Source and target"));
    uint64_t source = profile_.source, target = profile_.target;
    ImGui::TextUnformatted(tr("Source (clips)"));
    if (modelCombo("##source", source, true)) {
        profile_.source = source;
        profile_.sourceHumanoid = {};
        profile_.sourceChains.clear();
        loadRigs();
        dirty_ = true;
        undo_.changed(tr("Source"));
    }
    ImGui::TextUnformatted(tr("Target"));
    if (modelCombo("##target", target, false)) {
        profile_.target = target;
        profile_.targetHumanoid = {};
        profile_.targetChains.clear();
        loadRigs();
        dirty_ = true;
        undo_.changed(tr("Target"));
    }
    if (!clips_.empty()) {
        ImGui::TextDisabled("%s", tr("Clips (the checked ones are retargeted; click one to preview it)"));
        UndoService::Ignore ignore;
        ImGui::BeginChild("##clips", ImVec2(0, std::min(120.0f, 22.0f * static_cast<float>(clips_.size()) + 6)), ImGuiChildFlags_Borders);
        for (size_t i = 0; i < clips_.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            bool on = chosen_[i] != 0;
            if (ImGui::Checkbox("##on", &on)) chosen_[i] = on;
            ImGui::SameLine();
            if (ImGui::Selectable(clips_[i].c_str(), shown_ == static_cast<int>(i))) shown_ = static_cast<int>(i), dirty_ = true, time_ = 0.0f;
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    ImGui::SeparatorText(tr("Mode"));
    int mode = static_cast<int>(profile_.mode);
    const char* modes[] = {tr("bone names"), tr("humanoid"), tr("chains")};
    if (ImGui::Combo(tr("Mode"), &mode, modes, 3)) profile_.mode = static_cast<RetargetMode>(mode), dirty_ = true;
    if (ImGui::Checkbox(tr("Scale the hips' movement"), &profile_.scaleHips)) dirty_ = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("By the length of the legs (humanoid) or the height of the hips (bone names)."));
    if (profile_.mode == RetargetMode::Humanoid && ImGui::Checkbox(tr("Feet IK"), &profile_.footIk)) dirty_ = true;
    if (profile_.mode == RetargetMode::Humanoid && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The feet where the source's are (scaled): fewer sliding or sinking feet when the legs differ."));
    switch (profile_.mode) {
        case RetargetMode::Names: drawNames(); break;
        case RetargetMode::Humanoid: drawHumanoid(); break;
        case RetargetMode::Chains: drawChains(); break;
    }
    ImGui::SeparatorText(tr("Retarget"));
    {
        UndoService::Ignore ignore;
        char buf[256];
        std::strncpy(buf, output_.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##output", buf, sizeof(buf))) output_ = buf;
    }
    const bool ready = sourceSkeleton_ && targetSkeleton_ && !clips_.empty();
    ImGui::BeginDisabled(!ready);
    if (ui::button(tr("Retarget"), ui::Icon::None, nullptr, false, -1.0f)) {
        std::vector<std::string> chosen, errors;
        for (size_t i = 0; i < clips_.size(); ++i)
            if (chosen_[i]) chosen.push_back(clips_[i]);
        fs::path folder = pathFromUtf8(output_);
        if (folder.is_relative()) folder = context_.project().root / folder;
        const auto files = retargetToFiles(context_, profile_, chosen, folder, errors);
        report_ = trf("{} clips written to {}", files.size(), output_);
        for (const std::string& e : errors) report_ += "\n" + e;
    }
    ImGui::EndDisabled();
    if (!report_.empty()) ImGui::TextWrapped("%s", report_.c_str());
}

void RetargetWindow::drawNames() {
    if (ui::button(tr("Fill in from the names"))) {
        if (sourceSkeleton_ && targetSkeleton_) profile_.names = autoMapNames(*sourceSkeleton_, *targetSkeleton_);
        dirty_ = true;
        undo_.changed(tr("Fill in Names"));
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", trf("{} bones", profile_.names.size()).c_str());
    if (!ImGui::BeginTable("##names", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, 220))) return;
    ImGui::TableSetupColumn(tr("Source"));
    ImGui::TableSetupColumn(tr("Target"));
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 20);
    ImGui::TableHeadersRow();
    int remove = -1;
    for (size_t i = 0; i < profile_.names.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (boneCombo("##s", sourceSkeleton_.get(), profile_.names[i].first)) dirty_ = true;
        ImGui::TableNextColumn();
        if (boneCombo("##t", targetSkeleton_.get(), profile_.names[i].second)) dirty_ = true;
        ImGui::TableNextColumn();
        if (ui::smallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    ImGui::EndTable();
    if (remove >= 0) profile_.names.erase(profile_.names.begin() + remove), dirty_ = true, undo_.changed(tr("Remove Bone"));
    if (ui::button(tr("+ Bone"))) profile_.names.emplace_back(), undo_.changed(tr("Add Bone"));
}

void RetargetWindow::drawHumanoid() {
    if (ui::button(tr("Detect both"))) {
        if (sourceSkeleton_) profile_.sourceHumanoid = detectHumanoid(*sourceSkeleton_);
        if (targetSkeleton_) profile_.targetHumanoid = detectHumanoid(*targetSkeleton_);
        dirty_ = true;
        undo_.changed(tr("Detect Humanoid"));
    }
    ImGui::SameLine();
    if (ui::button(tr("Save into the models"))) {  // the descriptions go into the models' .meta
        if (const AssetInfo* s = context_.assets().find(profile_.source)) {
            ModelRig rig = readModelRig(s->path);
            rig.humanoid = profile_.sourceHumanoid;
            writeModelRig(s->path, rig);
        }
        if (const AssetInfo* t = context_.assets().find(profile_.target)) {
            ModelRig rig = readModelRig(t->path);
            rig.humanoid = profile_.targetHumanoid;
            writeModelRig(t->path, rig);
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Each model keeps its humanoid description (its .meta): every profile with it uses it."));
    ImGui::TextDisabled("%s %s   %s %s", tr("source"), profile_.sourceHumanoid.complete() ? tr("complete") : tr("incomplete"), tr("target"),
                        profile_.targetHumanoid.complete() ? tr("complete") : tr("incomplete"));
    if (!ImGui::BeginTable("##human", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, 260))) return;
    ImGui::TableSetupColumn(tr("Bone"), ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableSetupColumn(tr("Source"));
    ImGui::TableSetupColumn(tr("Target"));
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < kHumanBones; ++i) {
        const HumanBone b = static_cast<HumanBone>(i);
        ImGui::PushID(static_cast<int>(i));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const bool required = humanBoneRequired(b);
        const bool missing = required && (profile_.sourceHumanoid[b].empty() || profile_.targetHumanoid[b].empty());
        ImGui::TextColored(missing ? ui::colorVec(ui::Role::Warn) : ui::colorVec(ui::Role::Text), "%s%s", humanBoneName(b), required ? "" : " *");
        ImGui::TableNextColumn();
        if (boneCombo("##s", sourceSkeleton_.get(), profile_.sourceHumanoid[b])) dirty_ = true;
        ImGui::TableNextColumn();
        if (boneCombo("##t", targetSkeleton_.get(), profile_.targetHumanoid[b])) dirty_ = true;
        ImGui::PopID();
    }
    ImGui::EndTable();
    ui::hint(tr("* optional. Yellow: needed and not set."));
}

void RetargetWindow::drawChains() {
    auto chainList = [&](const char* id, std::vector<BoneChainDef>& chains, const Skeleton* skeleton) {
        ImGui::PushID(id);
        int remove = -1;
        for (size_t i = 0; i < chains.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            char name[48];
            std::strncpy(name, chains[i].name.c_str(), sizeof(name) - 1);
            name[sizeof(name) - 1] = 0;
            ImGui::SetNextItemWidth(90);
            if (ImGui::InputText("##n", name, sizeof(name))) chains[i].name = name, dirty_ = true;
            ImGui::SameLine();
            ImGui::BeginGroup();
            ImGui::PushItemWidth(130);
            if (boneCombo("##a", skeleton, chains[i].start)) dirty_ = true;
            ImGui::SameLine();
            if (boneCombo("##b", skeleton, chains[i].end)) dirty_ = true;
            ImGui::PopItemWidth();
            ImGui::EndGroup();
            ImGui::SameLine();
            if (ui::smallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) chains.erase(chains.begin() + remove), dirty_ = true, undo_.changed(tr("Remove Chain"));
        if (ui::smallButton(tr("+ Chain"))) chains.push_back({"Chain " + std::to_string(chains.size() + 1), {}, {}}), undo_.changed(tr("Add Chain"));
        ImGui::PopID();
    };
    ImGui::TextUnformatted(tr("Source chains (name, start bone, end bone)"));
    chainList("src", profile_.sourceChains, sourceSkeleton_.get());
    ImGui::TextUnformatted(tr("Target chains"));
    chainList("dst", profile_.targetChains, targetSkeleton_.get());
    ImGui::TextUnformatted(tr("Mapped chains"));
    int remove = -1;
    const char* rotations[] = {tr("relative"), tr("copy"), tr("off")};
    const char* translations[] = {tr("none"), tr("scaled"), tr("absolute")};
    auto chainCombo = [&](const char* id, const std::vector<BoneChainDef>& list, std::string& value) {
        ImGui::SetNextItemWidth(100);
        if (!ImGui::BeginCombo(id, value.empty() ? "-" : value.c_str())) return;
        for (const BoneChainDef& c : list)
            if (ImGui::Selectable(c.name.c_str(), c.name == value)) value = c.name, dirty_ = true;
        ImGui::EndCombo();
    };
    for (size_t i = 0; i < profile_.chains.size(); ++i) {
        ChainMap& m = profile_.chains[i];
        ImGui::PushID(static_cast<int>(i));
        chainCombo("##s", profile_.sourceChains, m.source);
        ImGui::SameLine();
        ImGui::TextUnformatted("->");
        ImGui::SameLine();
        chainCombo("##t", profile_.targetChains, m.target);
        int r = static_cast<int>(m.rotation), t = static_cast<int>(m.translation);
        ImGui::SetNextItemWidth(90);
        if (ImGui::Combo("##r", &r, rotations, 3)) m.rotation = static_cast<ChainRotation>(r), dirty_ = true;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        if (ImGui::Combo("##tr", &t, translations, 3)) m.translation = static_cast<ChainTranslation>(t), dirty_ = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("IK", &m.ik)) dirty_ = true;
        ImGui::SameLine();
        if (ui::smallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) profile_.chains.erase(profile_.chains.begin() + remove), dirty_ = true, undo_.changed(tr("Remove Chain"));
    if (ui::smallButton(tr("+ Mapping"))) profile_.chains.push_back({}), undo_.changed(tr("Add Mapping"));
    if (ui::button(tr("Save chains into the models"))) {
        if (const AssetInfo* s = context_.assets().find(profile_.source)) {
            ModelRig rig = readModelRig(s->path);
            rig.chains = profile_.sourceChains;
            writeModelRig(s->path, rig);
        }
        if (const AssetInfo* t = context_.assets().find(profile_.target)) {
            ModelRig rig = readModelRig(t->path);
            rig.chains = profile_.targetChains;
            writeModelRig(t->path, rig);
        }
    }
}

void RetargetWindow::drawPreview() {
    if (dirty_ && !ImGui::IsAnyItemActive()) compute();
    const double now = nowSeconds();
    const float dt = last_ < 0 ? 0.0f : static_cast<float>(std::min(now - last_, 0.1));
    last_ = now;
    time_ += dt;
    preview_.figures.clear();
    auto set = AnimationAssets::instance().clips(profile_.source, ClipLoad::All);
    const AnimationClip* clip = set && !clips_.empty() ? set->find(clips_[static_cast<size_t>(std::clamp(shown_, 0, static_cast<int>(clips_.size()) - 1))]) : nullptr;
    const float length = clip ? std::max(clip->duration, 1e-3f) : 1.0f;
    const float t = std::fmod(time_, length);
    float gap = 1.0f;
    if (sourceSkeleton_ && clip) {
        PosePreview::Figure f;
        f.model = profile_.source;
        f.skeleton = sourceSkeleton_;
        sampleClip(*clip, mapTracks(*clip, *sourceSkeleton_), *sourceSkeleton_, t, true, f.pose);
        std::vector<Mat34> model;
        localToModel(*sourceSkeleton_, f.pose, model);
        Vec3 mn, mx;
        if (posedBounds(*sourceSkeleton_, model, mn, mx)) gap = std::max(gap, (mx.x - mn.x) * 1.4f);
        preview_.figures.push_back(std::move(f));
    }
    if (targetSkeleton_) {
        PosePreview::Figure f;
        f.model = profile_.target;
        f.skeleton = targetSkeleton_;
        if (result_) {
            sampleClip(result_->clips.front(), mapTracks(result_->clips.front(), *targetSkeleton_), *targetSkeleton_, t, true, f.pose);
        } else {
            f.pose.resize(targetSkeleton_->bones.size());
            for (size_t i = 0; i < f.pose.size(); ++i) f.pose[i] = targetSkeleton_->bones[i].rest;
        }
        preview_.figures.push_back(std::move(f));
    }
    if (preview_.figures.size() == 2) {
        preview_.figures[0].offset = {-gap * 0.5f, 0, 0};
        preview_.figures[1].offset = {gap * 0.5f, 0, 0};
        preview_.frame({0, 0.9f, 0}, gap);
    }
    ImGui::TextDisabled("%s", tr("Left: the source playing the clip. Right: the target playing it retargeted."));
    if (!error_.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error_.c_str());
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    preview_.draw(ImVec2(avail.x, std::max(100.0f, avail.y)));
    // the skeletons on top: a model without a mesh (BVH) shows its bones
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (const PosePreview::Figure& f : preview_.figures) {
        if (!f.skeleton || f.pose.size() != f.skeleton->bones.size()) continue;
        std::vector<Mat34> model;
        localToModel(*f.skeleton, f.pose, model);
        for (size_t b = 0; b < f.skeleton->bones.size(); ++b) {
            const int p = f.skeleton->bones[b].parent;
            ImVec2 a, c;
            if (p >= 0 && preview_.project(model[static_cast<size_t>(p)].translation() + f.offset, a) && preview_.project(model[b].translation() + f.offset, c))
                dl->AddLine(a, c, ui::overlayColor(ui::Hue::Cyan, 0.78f), 2.0f);
        }
    }
}

}  // namespace me::editor

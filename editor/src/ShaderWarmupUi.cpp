// Project Settings > Rendering > Shader Warmup (docs/design/pipeline-cache.md): when game builds make
// their pipelines ahead of time, this project's pipeline cache (Library/ShaderCache) and the tools to
// try the warm-up in the editor.
#include <cstdio>
#include <format>

#include <imgui.h>

#include "MapService.h"
#include "PlayService.h"
#include "ProjectSettingsPanel.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Widgets.h"
#include "me/render/GameWarmup.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

namespace {
void help(const char* text) {  // as the other pages of Project Settings: a tooltip of the item above
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
}
}  // namespace

void ProjectSettingsPanel::updateWarmup() {
    if (!warmup_ || !warmup_->warmup()) return;
    warmup_->update(nullptr, false);
    if (warmup_->warmup()->running()) return;
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - warmupStart_).count();
    logInfo("{}", trf("Shader warm-up done in {:.2f} s", s));
    warmup_.reset();
}

bool ProjectSettingsPanel::drawShaderWarmup(ShaderWarmupSettings& w) {
    namespace fs = std::filesystem;
    bool changed = false;
    ImGui::SeparatorText(tr("Shader Warmup"));
    ui::hint(tr("Graphics drivers turn shaders into code for the player's GPU the first time they are used, which can stutter. "
                "The warm-up does it ahead of time, and the pipeline cache keeps the result on the player's disk."));
    changed |= ImGui::Checkbox(tr("At first launch"), &w.firstLaunch);
    help(tr("A \"Preparing shaders\" screen at start when the pipeline cache is empty or cannot be used (the first launch, a new graphics "
            "card or driver, a new version of the game): the engine's pipelines, the recorded keys and Always Warm. Later starts only "
            "read the cache."));
    changed |= ImGui::Checkbox(tr("On map load"), &w.onMapLoad);
    help(tr("Under every map's loading screen: the materials, shader graphs and visual effects of its scenes, cells and prefabs, then "
            "one frame drawn from the player's camera that compiles whatever else it needs."));
    changed |= ImGui::Checkbox(tr("In the background"), &w.background);
    help(tr("After start, while the game runs (no screen): the same as at first launch, on every start. A pipeline needed before it "
            "is ready is compiled at once."));
    const char* policies[] = {tr("Wait (compile at once)"), tr("Skip until ready")};
    int policy = static_cast<int>(w.missingPipeline);
    if (ImGui::Combo(tr("Missing pipeline"), &policy, policies, 2)) {
        w.missingPipeline = static_cast<MissingPipelinePolicy>(policy);
        changed = true;
    }
    help(tr("A material whose pipeline is not ready during gameplay: Wait compiles it at once (a correct picture, maybe a stutter), "
            "Skip until ready compiles it in the background and does not draw what uses it for a few frames. A material can override "
            "it (.mat \"missingPipeline\"); C#: Graphics.MissingPipelinePolicy. Visual effects always appear when ready."));
    changed |= ImGui::Checkbox(tr("Record keys in Play"), &w.recordKeys);
    help(tr("Play mode writes the material pipelines made while the game is played into ProjectSettings/PipelineKeys.txt, and the "
            "prefabs the game spawns from code into ProjectSettings/SpawnedPrefabs.txt (per map). Game builds warm them up too: the "
            "variants that cannot be known from the settings (depth and cull overrides), and the materials of the spawned prefabs with "
            "their maps."));
    const fs::path keysFile = context_.editor.project().settingsDir() / "PipelineKeys.txt";
    const size_t keys = render::readPipelineKeys(keysFile).size();
    ImGui::TextDisabled("%s", trf("Recorded keys: {}", keys).c_str());
    if (keys) {
        ImGui::SameLine();
        if (ui::smallButton(tr("Forget recorded keys"))) {
            std::error_code ec;
            fs::remove(keysFile, ec);
        }
    }
    const fs::path spawnedFile = context_.editor.project().settingsDir() / "SpawnedPrefabs.txt";
    const size_t spawned = render::readSpawnedPrefabs(spawnedFile).size();
    ImGui::TextDisabled("%s", trf("Recorded spawned prefabs: {}", spawned).c_str());
    if (spawned) {
        ImGui::SameLine();
        if (ui::smallButton(tr("Forget recorded prefabs"))) {
            std::error_code ec;
            fs::remove(spawnedFile, ec);
        }
    }
    // Always Warm: assets and folders outside maps
    ImGui::TextUnformatted(tr("Always warm"));
    help(tr("Materials, shader graphs and visual effects no map refers to (UI, ones only scripts create), or folders of them, e.g. "
            "Assets/UI. Warmed up at first launch."));
    int remove = -1;
    for (size_t i = 0; i < w.alwaysWarm.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        char buffer[260];
        std::snprintf(buffer, sizeof buffer, "%s", w.alwaysWarm[i].c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() * 2.0f);
        if (ImGui::InputText("##path", buffer, sizeof buffer)) {
            w.alwaysWarm[i] = buffer;
            changed = true;
        }
        if (ImGui::BeginDragDropTarget()) {  // an asset from the Project window
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ME_ASSET")) {
                if (const AssetInfo* info = context_.editor.assets().find(*static_cast<const AssetId*>(payload->Data))) {
                    w.alwaysWarm[i] = info->relative;
                    changed = true;
                }
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::SameLine();
        if (ui::smallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) {
        w.alwaysWarm.erase(w.alwaysWarm.begin() + remove);
        changed = true;
    }
    if (ui::smallButton(tr("Add path"))) {
        w.alwaysWarm.push_back("Assets/");
        changed = true;
    }
    int threads = static_cast<int>(w.threads);
    if (ui::sliderInt(tr("Compile threads"), &threads, 0, 16, threads == 0 ? tr("automatic") : "%d", 0, 1024)) {
        w.threads = static_cast<uint32_t>(threads);
        changed = true;
    }
    help(tr("Threads compiling pipelines in the background (0: the processor's threads less two, at most 8)."));
    int limit = static_cast<int>(w.cacheLimitMB);
    if (ui::sliderInt(tr("Cache size limit (MB)"), &limit, 16, 1024, "%d", 16)) {
        w.cacheLimitMB = static_cast<uint32_t>(limit);
        changed = true;
    }
    help(tr("A larger pipeline cache is not written: the next start begins a new one with only what it uses."));
    changed |= ImGui::Checkbox(tr("Built-in screen"), &w.builtInScreen);
    help(tr("The engine's \"Preparing shaders\" screen with a progress bar. Off: the game draws its own (C#: ShaderWarmup.IsRunning, "
            "ShaderWarmup.Progress)."));

    // this editor's cache (Library/ShaderCache) and pipelines
    rhi::Device& device = context_.editor.renderer().device();
    const rhi::PipelineCacheInfo cache = device.pipelineCacheInfo();
    const rhi::PipelineStats st = device.pipelineStats();
    ImGui::Spacing();
    const double mb = static_cast<double>(cache.savedBytes ? cache.savedBytes : cache.loadedBytes) / 1048576.0;
    ImGui::TextDisabled("%s", trf("Editor cache: {} ({:.1f} MB)", cache.status, mb).c_str());
    ImGui::TextDisabled("%s", trf("Pipelines: {} made, {} during play, {} compiling; cache hits {}, misses {}", st.created, st.duringGameplay,
                                  st.pending, st.cacheHits, st.cacheMisses)
                                  .c_str());
    ImGui::BeginDisabled(context_.play.running() || warmup_ != nullptr);
    auto startWarmup = [&](uint32_t scope, const char* label) {
        warmup_ = std::make_unique<render::GameWarmup>();
        ShaderWarmupSettings tool = w;
        tool.firstLaunch = tool.background = tool.onMapLoad = false;
        warmup_->init({&context_.editor.renderer(), &context_.maps.registry(), &context_.editor.assets(), context_.editor.project().root, keysFile, tool, true});
        warmupStart_ = std::chrono::steady_clock::now();
        warmup_->begin(scope, "", label);
    };
    using render::ShaderWarmup;
    if (ui::button(tr("Clear cache"))) device.clearPipelineCache();
    help(tr("Deletes this project's pipeline cache (Library/ShaderCache). Shaders compiled in this session stay until the editor restarts."));
    ImGui::SameLine();
    if (ui::button(tr("Warm up now")))
        startWarmup(ShaderWarmup::kEngine | ShaderWarmup::kRecorded | ShaderWarmup::kAlwaysWarm | ShaderWarmup::kLoaded, "editor");
    help(tr("Runs the warm-up of a game's first launch here (the time it takes is in the log)."));
    ImGui::SameLine();
    if (ui::button(tr("Simulate first launch"))) {
        device.clearPipelineCache();
        startWarmup(ShaderWarmup::kEngine | ShaderWarmup::kRecorded | ShaderWarmup::kAlwaysWarm, "first launch (simulated)");
    }
    help(tr("Clears the cache, then warms up as a game's first launch does. Pipelines this editor already made are not made again; "
            "restart the editor after clearing for a true cold start."));
    ImGui::EndDisabled();
    if (warmup_) ImGui::ProgressBar(warmup_->progress(), ImVec2(-1, 0), warmup_->warmup() ? warmup_->warmup()->status().c_str() : "");
    return changed;
}

}  // namespace me::editor

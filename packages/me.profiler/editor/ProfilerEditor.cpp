#include "ProfilerEditor.h"

#include <cstdio>

#include <nlohmann/json.hpp>

#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/profiler/Recorder.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

namespace {
constexpr const char* kModuleId = "me.profiler";
}

void ProfilerEditor::attach(EditorContext& context) {
    EditorPackage::attach(context);
    const auto& s = context.packageSettings(kModuleId);
    maxFrames_ = s.is_object() ? s.value("maxFrames", 600) : 600;
    if (s.is_object() && s.value("sampling", false)) profiler::Recorder::instance().setSampling(true);  // C++ sampling stays on between sessions
    cppEditor_ = s.is_object() ? s.value("cppEditor", std::string("code")) : std::string("code");
    profiler::Recorder::instance().setSource("Editor");
}

void ProfilerEditor::detach() {
    if (remoteThread_.joinable()) remoteThread_.join();
    for (auto& r : toolRecordings_) r.reply.finish(ToolResult::error("The profiler was switched off."));
    toolRecordings_.clear();
    profiler::Recorder::instance().stop();
    frameDebugger_.reset();
}

void ProfilerEditor::openFrameDebugger() {
    context_->windowOpen("FrameDebugger") = true;
    makeFrameDebugger();
}

void ProfilerEditor::makeFrameDebugger() {
    if (frameDebugger_) return;
    frameDebugger_ = std::make_unique<FrameDebuggerView>(*context_);
    // "Open in the profiler" of a pass: the Profiler window, searching for it (its GPU zones)
    frameDebugger_->onOpenProfiler = [this](const std::string&, const std::string& pass) {
        context_->windowOpen("Profiler") = true;
        context_->focusWindow("Profiler");
        std::snprintf(search_, sizeof search_, "%s", pass.c_str());
    };
}

void ProfilerEditor::openGpuPass(const std::string& track, const std::string& pass) {
    openFrameDebugger();
    pendingGpuTrack_ = track;
    pendingGpuPass_ = pass;
    frameDebugger_->requestCapture(track);  // the frame now, not the recorded one (the same passes, usually)
}

void ProfilerEditor::update(float dt) {
    if (frameDebugger_) frameDebugger_->update();
    if (frameDebugger_ && !frameDebugger_->capturing() && !pendingGpuPass_.empty()) {
        if (!frameDebugger_->selectPass(pendingGpuTrack_, pendingGpuPass_))
            logInfo("{}", trf("Frame Debugger: the pass {} is not in the new capture of {}", pendingGpuPass_, pendingGpuTrack_));
        pendingGpuPass_.clear();
    }
    if (frameDebugger_ && !frameDebugger_->capturing() && !toolCaptures_.empty()) {
        for (ToolReply& r : toolCaptures_) r.finish(ToolResult::json(frameDebugger_->summary(10)));
        toolCaptures_.clear();
    }
    handleDialogResults();
    updateRemote();
    updateToolRecordings(dt);
    if (!live_ || !profiler::Recorder::instance().recording()) return;
    refreshTimer_ += dt;
    if (refreshTimer_ < 0.25f) return;  // a copy four times a second is plenty for the UI
    refreshTimer_ = 0;
    capture_ = profiler::Recorder::instance().snapshot(false);  // C++ samples: when the recording stops
    if (followLatest_ || selected_ >= static_cast<int>(capture_.frames.size())) selected_ = static_cast<int>(capture_.frames.size()) - 1;
}

void ProfilerEditor::windows(std::vector<WindowEntry>& out) const {
    out.push_back({"Profiler", tr("Analysis"), tr("Profiler"), "Ctrl+7"});
    out.push_back({"FrameDebugger", tr("Analysis"), tr("Frame Debugger"), "Ctrl+F11"});
}

void ProfilerEditor::drawWindows() {
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_7) && !ImGui::GetIO().WantTextInput) context_->focusWindow("Profiler");
    // Ctrl+F11 anywhere: the Frame Debugger, capturing the view chosen in it
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_F11) && !ImGui::GetIO().WantTextInput) {
        openFrameDebugger();
        context_->focusWindow("FrameDebugger");
        if (!frameDebugger_->capturing()) frameDebugger_->captureTarget();
    }
    bool& profilerOpen = context_->windowOpen("Profiler");
    if (profilerOpen) drawProfiler(profilerOpen);
    bool& debuggerOpen = context_->windowOpen("FrameDebugger");
    if (debuggerOpen) {
        makeFrameDebugger();
        frameDebugger_->draw(debuggerOpen);
    } else if (frameDebugger_ && frameDebugger_->capture()) {
        frameDebugger_->close();  // closed: its capture's GPU memory goes
    }
}

void ProfilerEditor::drawPreferences() {
    ImGui::SeparatorText(tr("Profiler"));
    nlohmann::json& s = context_->packageSettings(kModuleId);
    int memory = s.is_object() ? s.value("captureMemoryMb", 1536) : 1536;
    ImGui::SetNextItemWidth(140);
    if (ImGui::DragInt(tr("Frame capture memory (MB)"), &memory, 16, 64, 16384, "%d", ImGuiSliderFlags_AlwaysClamp)) {
        s["captureMemoryMb"] = memory;
        if (frameDebugger_) frameDebugger_->setMemoryLimit(static_cast<uint64_t>(memory));
        context_->saveEditorSettings();
    }
    ui::hint(tr("GPU memory the snapshots of a Frame Debugger capture may take; above it snapshots are skipped (shown as such)."));
    ImGui::SetNextItemWidth(140);
    if (ImGui::DragInt(tr("Profiler frames kept"), &maxFrames_, 10.0f, 60, 100000, "%d", ImGuiSliderFlags_AlwaysClamp)) {
        s["maxFrames"] = maxFrames_;
        context_->saveEditorSettings();
    }
}

void ProfilerEditor::drawSceneToolbar() {
    ui::toolbarSeparator();
    if (ui::toolbarButton("##capture", ui::Icon::Camera, tr("Capture"),
                          tr("Capture this frame in the Frame Debugger: every pass and command, the textures before and after each step (Ctrl+F11)"))) {
        openFrameDebugger();
        context_->focusWindow("FrameDebugger");
        if (!frameDebugger_->capturing()) frameDebugger_->captureTarget();
    }
}

void ProfilerEditor::renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) {
    if (frameDebugger_) frameDebugger_->renderOffscreen(cmd, frameIndex);
}

std::unique_ptr<EditorPackage> createProfilerEditor() { return std::make_unique<ProfilerEditor>(); }

}  // namespace me::editor

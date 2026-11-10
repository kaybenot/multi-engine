#include "ProfilerEditor.h"

#include "me/editor/EditorContext.h"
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
    profiler::Recorder::instance().setSource("Editor");
}

void ProfilerEditor::detach() {
    for (auto& r : toolRecordings_) r.reply.finish(ToolResult::error("The profiler was switched off."));
    toolRecordings_.clear();
    profiler::Recorder::instance().stop();
    if (context_) context_->renderer().setDrawLimit(-1);
}

void ProfilerEditor::update(float dt) {
    handleDialogResults();
    updateToolRecordings(dt);
    if (!live_ || !profiler::Recorder::instance().recording()) return;
    refreshTimer_ += dt;
    if (refreshTimer_ < 0.25f) return;  // a copy four times a second is plenty for the UI
    refreshTimer_ = 0;
    capture_ = profiler::Recorder::instance().snapshot();
    if (followLatest_ || selected_ >= static_cast<int>(capture_.frames.size())) selected_ = static_cast<int>(capture_.frames.size()) - 1;
}

void ProfilerEditor::drawMenu(Menu menu) {
    if (menu != Menu::Window) return;
    if (ImGui::BeginMenu(tr("Analysis"))) {
        ImGui::MenuItem(tr("Profiler"), "Ctrl+7", &context_->windowOpen("Profiler"));
        ImGui::MenuItem(tr("Frame Debugger"), nullptr, &context_->windowOpen("FrameDebugger"));
        ImGui::EndMenu();
    }
}

void ProfilerEditor::drawWindows() {
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_7) && !ImGui::GetIO().WantTextInput) context_->focusWindow("Profiler");
    bool& profilerOpen = context_->windowOpen("Profiler");
    if (profilerOpen) drawProfiler(profilerOpen);
    bool& debuggerOpen = context_->windowOpen("FrameDebugger");
    if (debuggerOpen) drawFrameDebugger(debuggerOpen);
    if (!debuggerOpen && frameDebugging_) {  // closed: draw everything again
        frameDebugging_ = false;
        context_->renderer().setDrawLimit(-1);
    }
}

std::unique_ptr<EditorPackage> createProfilerEditor() { return std::make_unique<ProfilerEditor>(); }

}  // namespace me::editor

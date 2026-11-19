// Frame Debugger: the draw calls of the scene view's last frame. Step through them to see the
// image being built call by call (the view draws only up to the selected one).
#include <algorithm>
#include <format>

#include "ProfilerEditor.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Platform.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

void ProfilerEditor::drawFrameDebugger(bool& open) {
    ImGui::SetNextWindowSize(ImVec2(560, 520), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Frame Debugger", "FrameDebugger").c_str(), &open)) {
        ImGui::End();
        return;
    }
    ::me::editor::undoService().bindNone();  // a view of a captured frame
    render::SceneRenderer& renderer = context_->renderer();
    const render::RenderStats& stats = renderer.stats();

    if (ImGui::Checkbox(tr("Step through draw calls"), &frameDebugging_)) {
        drawLimit_ = frameDebugging_ ? static_cast<int>(stats.drawCalls) : -1;
        renderer.setDrawLimit(drawLimit_);
        selectedCall_ = drawLimit_ - 1;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The scene view draws only the calls up to the selected one."));
    ImGui::SameLine();
    ImGui::TextDisabled("%s", trf("{} draw calls, {} instances, {} triangles", stats.drawCalls, stats.instances, stats.triangles).c_str());
    if (stats.gpuMs >= 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", trf("| GPU {:.2f} ms", stats.gpuMs).c_str());
    }
    if (stats.shadowCascades || stats.shadowLights) {
        ImGui::TextDisabled("%s", trf("Shadows: {} cascades, {} lights, {} tiles drawn + {} cached, {} draw calls, {} triangles", stats.shadowCascades,
                                      stats.shadowLights, stats.shadowViews, stats.shadowViewsCached, stats.shadowDrawCalls, stats.shadowTriangles)
                                     .c_str());
        if (stats.shadowGpuMs >= 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", trf("| {:.2f} ms", stats.shadowGpuMs).c_str());
        }
    }

    // The render graph of the frame: every pass (the pipeline's and the renderer features'), what it
    // reads and writes, its GPU time, and the passes culled because nothing used their output.
    const render::RenderGraph& graph = renderer.graph();
    const render::RGStats& gs = graph.stats();
    if (ImGui::CollapsingHeader(trf("Render graph: {} passes, {} culled###rg", gs.passes, gs.culled).c_str())) {
        ImGui::TextDisabled("%s", trf("{} temporary textures in {} pooled images ({:.1f} MB), {} barriers", gs.textures, gs.pooledImages,
                                      static_cast<double>(gs.pooledBytes) / (1024.0 * 1024.0), gs.barriers)
                                     .c_str());
        if (ImGui::BeginTable("passes", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable)) {
            ImGui::TableSetupColumn(tr("Pass"));
            ImGui::TableSetupColumn(tr("Type"), ImGuiTableColumnFlags_WidthFixed, 60);
            ImGui::TableSetupColumn(tr("GPU"), ImGuiTableColumnFlags_WidthFixed, 64);
            ImGui::TableSetupColumn(tr("Reads"));
            ImGui::TableSetupColumn(tr("Writes"));
            ImGui::TableHeadersRow();
            static const char* types[] = {"Raster", "Compute", "Transfer", "Custom"};
            auto join = [](const std::vector<std::string>& v) {
                std::string out;
                for (const std::string& s : v) out += (out.empty() ? "" : ", ") + s;
                return out;
            };
            for (const render::RGPassInfo& p : graph.passInfo()) {
                ImGui::TableNextRow();
                if (p.culled) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(p.culled ? (p.name + "  " + tr("(culled)")).c_str() : p.name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(types[static_cast<int>(p.type)]);
                ImGui::TableNextColumn();
                if (p.gpuMs >= 0) ImGui::Text("%.3f ms", p.gpuMs);
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", join(p.reads).c_str());
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", join(p.writes).c_str());
                if (p.culled) ImGui::PopStyleColor();
            }
            ImGui::EndTable();
        }
    }

    if (frameDebugging_) {
        int count = static_cast<int>(stats.calls.size());
        drawLimit_ = std::clamp(drawLimit_, 0, count);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::SliderInt("##limit", &drawLimit_, 0, count, tr("%d calls drawn"))) {
            renderer.setDrawLimit(drawLimit_);
            selectedCall_ = drawLimit_ - 1;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) && ImGui::IsWindowFocused() && drawLimit_ < count) renderer.setDrawLimit(++drawLimit_);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && ImGui::IsWindowFocused() && drawLimit_ > 0) renderer.setDrawLimit(--drawLimit_);
    }

    if (ImGui::BeginTable("calls", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                          ImVec2(0, ImGui::GetContentRegionAvail().y - 80))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 36);
        ImGui::TableSetupColumn(tr("Mesh"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(tr("Instances"), ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn(tr("Triangles"), ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn(tr("First instance"), ImGuiTableColumnFlags_WidthFixed, 90);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < stats.calls.size(); ++i) {
            const render::DrawCallInfo& c = stats.calls[i];
            ImGui::TableNextRow();
            const bool drawn = !frameDebugging_ || static_cast<int>(i) < drawLimit_;
            if (!drawn) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 0.5f, 0.5f, 1));
            ImGui::TableNextColumn();
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(std::to_string(i + 1).c_str(), selectedCall_ == static_cast<int>(i), ImGuiSelectableFlags_SpanAllColumns)) {
                selectedCall_ = static_cast<int>(i);
                if (frameDebugging_) {
                    drawLimit_ = static_cast<int>(i) + 1;
                    renderer.setDrawLimit(drawLimit_);
                }
            }
            ImGui::PopID();
            ImGui::TableNextColumn();
            std::string name = c.grid ? std::string(tr("Grid (editor)")) : c.asset == 0 ? std::string(tr("Cube (built-in)")) : context_->assets().displayName(c.asset);
            if (c.material) name += "  [" + context_->assets().displayName(c.material) + "]";
            if (c.transparent && !c.grid) name += std::string("  ") + tr("(transparent)");
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%u", c.instances);
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(c.grid ? 2 : uint64_t{c.indices / 3} * c.instances));
            ImGui::TableNextColumn();
            ImGui::Text("%u", c.firstInstance);
            if (!drawn) ImGui::PopStyleColor();
        }
        ImGui::EndTable();
    }
    ImGui::TextWrapped("%s", tr("Every mesh is one instanced draw call: entities with the same model are drawn together. Many different models mean many draw calls."));
    ImGui::End();
}

}  // namespace me::editor

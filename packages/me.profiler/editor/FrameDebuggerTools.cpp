// The Frame Debugger for AI assistants (MCP tools of the editor): a captured frame as text - its
// passes with GPU times, what each wrote, the commands of a pass and the GPU state of one of them.
#include <algorithm>
#include <cmath>
#include <format>

#include <nlohmann/json.hpp>

#include "FrameDebuggerView.h"
#include "me/editor/EditorContext.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

using nlohmann::json;
using render::CaptureEventKind;

namespace {
double round3(double v) { return std::round(v * 1000.0) / 1000.0; }
}  // namespace

json FrameDebuggerView::summary(int topPasses) const {
    json out;
    if (!captureError_.empty()) return json{{"error", "nothing was captured: " + captureError_}};
    if (!capture_) return json{{"error", "no capture"}};
    out["frame"] = capture_->frameNumber;
    out["backend"] = capture_->backend + " " + capture_->tier;
    out["adapter"] = capture_->adapter;
    out["snapshots"] = capture_->snapshots.size();
    out["snapshotMB"] = round3(static_cast<double>(capture_->snapshotBytes) / (1024.0 * 1024.0));
    if (!capture_->warnings.empty()) out["warnings"] = capture_->warnings;
    json graphs = json::array();
    for (const render::CaptureGraph& g : capture_->graphs) {
        json passes = json::array();
        std::vector<const render::CapturePass*> order;
        for (const render::CapturePass& p : g.passes) order.push_back(&p);
        double total = 0;
        for (const render::CapturePass* p : order) total += std::max(0.0f, p->gpuMs);
        for (const render::CapturePass& p : g.passes) {
            json j{{"name", p.name}, {"type", static_cast<int>(p.type) == 0 ? "raster" : static_cast<int>(p.type) == 1 ? "compute" : static_cast<int>(p.type) == 2 ? "transfer" : "custom"}};
            // the renderer's groups around it ("Post-processing/Bloom") and its number among same-named passes
            std::string group;
            for (uint32_t gi = p.group; gi < g.groups.size(); gi = g.groups[gi].parent) group = g.groups[gi].name + (group.empty() ? "" : "/" + group);
            if (!group.empty()) j["group"] = group;
            if (p.occurrence) j["occurrence"] = p.occurrence + 1;
            if (p.culled) {
                j["culled"] = true;
                passes.push_back(j);
                continue;
            }
            if (p.gpuMs >= 0) j["gpuMs"] = round3(p.gpuMs);
            uint32_t draws = 0, dispatches = 0;
            for (const render::CaptureEvent& e : p.events) {
                draws += e.kind == CaptureEventKind::Draw;
                dispatches += e.kind == CaptureEventKind::Dispatch;
            }
            j["draws"] = draws;
            j["dispatches"] = dispatches;
            j["renderPasses"] = p.renderPasses.size();
            json written = json::array();
            for (uint32_t r : p.written)
                if (r < g.resources.size()) written.push_back(g.resources[r].name);
            j["writes"] = written;
            passes.push_back(j);
        }
        // the most expensive passes first, at most topPasses
        json top = json::array();
        std::vector<const render::CapturePass*> sorted = order;
        std::sort(sorted.begin(), sorted.end(), [](auto* a, auto* b) { return a->gpuMs > b->gpuMs; });
        for (size_t i = 0; i < sorted.size() && static_cast<int>(i) < topPasses; ++i)
            if (sorted[i]->gpuMs > 0) top.push_back({{"pass", sorted[i]->name}, {"gpuMs", round3(sorted[i]->gpuMs)}});
        json resources = json::array();
        for (const render::CaptureResource& r : g.resources) {
            json jr{{"name", r.name}, {"kind", r.buffer ? "buffer" : "texture"}, {"bytes", r.size}};
            if (!r.buffer) jr["size"] = std::format("{}x{}x{}", r.desc.width, r.desc.height, std::max(r.desc.layers, 1u));
            if (!r.declared) jr["external"] = true;
            resources.push_back(jr);
        }
        graphs.push_back({{"label", g.label}, {"gpuMs", round3(total)}, {"mostExpensive", top}, {"passes", passes}, {"resources", resources}});
    }
    out["graphs"] = graphs;
    return out;
}

json FrameDebuggerView::inspect(const std::string& graphLabel, const std::string& passName, int event, int maxEvents) {
    if (!capture_) return json{{"error", "no capture: call frame_capture first"}};
    if (!selectPass(graphLabel, passName)) return json{{"error", "no pass '" + passName + "' in the capture"}};
    const render::CapturePass& p = *pass();
    if (event >= 0 && event < static_cast<int>(p.events.size())) selectEvent(static_cast<uint32_t>(pass_), static_cast<uint32_t>(event));
    json out{{"pass", p.name}, {"events", p.events.size()}};
    json events = json::array();
    int shown = 0;
    // the commands the tree shows (from its model: the same texts, no walk per command)
    for (uint32_t i = 0; i < p.events.size() && shown < maxEvents; ++i) {
        const uint32_t node = tree_.findEvent(static_cast<uint32_t>(graph_), static_cast<uint32_t>(pass_), i);
        if (node >= tree_.size() || tree_.node(node).event != i) continue;
        events.push_back({{"index", i}, {"text", node < nodeText_.size() ? nodeText_[node] : eventText(p, i)}});
        ++shown;
    }
    out["path"] = tree_.path(tree_.findPass(static_cast<uint32_t>(graph_), static_cast<uint32_t>(pass_)));
    out["commands"] = events;
    json written = json::array();
    for (uint32_t snap : p.after) {
        if (snap >= capture_->snapshots.size()) continue;
        const render::CaptureSnapshot& s = capture_->snapshots[snap];
        json js{{"resource", s.resource < graph()->resources.size() ? graph()->resources[s.resource].name : std::string()}, {"bytes", s.bytes}};
        if (!s.skipped.empty()) js["skipped"] = s.skipped;
        written.push_back(js);
    }
    out["snapshotsAfter"] = written;
    if (event_ >= 0 && event_ < static_cast<int>(p.events.size())) {
        const render::CaptureState s = capture_->stateAt(p, static_cast<uint32_t>(event_));
        const rhi::Pipeline pipe = p.events[static_cast<size_t>(event_)].kind == CaptureEventKind::Dispatch ? s.computePipeline : s.graphicsPipeline;
        json state{{"command", eventText(p, static_cast<uint32_t>(event_))}};
        if (auto it = capture_->pipelines.find(pipe.value); it != capture_->pipelines.end()) {
            const rhi::PipelineInfo& pi = it->second;
            state["pipeline"] = pi.name;
            json bindings = json::array();
            for (const rhi::ShaderInfo* sh : {&pi.vertexShader, &pi.fragmentShader, &pi.computeShader})
                for (const rhi::ReflectedBinding& b : sh->reflection.bindings)
                    bindings.push_back(std::format("{}.{} {} ({}{})", b.set, b.binding, b.name, rhi::bindingKindName(b.kind), b.readOnly ? "" : ", written"));
            state["bindings"] = bindings;
            if (pi.vertexShader.reflection.hasPushConstants || pi.computeShader.reflection.hasPushConstants) state["pushConstantBytes"] = s.pushConstants.size();
        }
        if (s.inRenderPass) state["renderTarget"] = std::format("{}x{}", s.rendering.width, s.rendering.height);
        out["state"] = state;
    }
    json preview{{"resource", main_.resource < graph()->resources.size() ? graph()->resources[main_.resource].name : std::string()},
                 {"shown", main_.uiTexture != 0},
                 {"size", std::format("{}x{}", main_.preview.outputWidth(), main_.preview.outputHeight())}};
    if (main_.snapshot < capture_->snapshots.size() && !capture_->snapshots[main_.snapshot].skipped.empty())
        preview["skipped"] = capture_->snapshots[main_.snapshot].skipped;
    out["preview"] = preview;
    return out;
}

}  // namespace me::editor

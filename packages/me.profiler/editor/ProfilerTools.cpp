// The profiler's tool for AI assistants (MCP): record a few seconds of the editor (or play mode)
// and answer with a summary an AI can read: frame times, the most expensive zones, counters.
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>

#include <nlohmann/json.hpp>

#include "ProfilerEditor.h"
#include "me/editor/EditorContext.h"
#include "me/profiler/Recorder.h"

namespace me::editor {
using nlohmann::json;

namespace {

double round2(double v) { return std::round(v * 100.0) / 100.0; }

json summarizeCapture(const profiler::Capture& c, int top) {
    json out{{"source", c.source}, {"frames", c.frames.size()}};
    if (c.frames.empty()) return out;
    std::vector<double> ms;
    for (const profiler::Frame& f : c.frames) ms.push_back(f.milliseconds());
    std::vector<double> sorted = ms;
    std::sort(sorted.begin(), sorted.end());
    double sum = 0;
    for (double v : ms) sum += v;
    const double avg = sum / static_cast<double>(ms.size());
    out["frameMs"] = {{"average", round2(avg)},
                      {"min", round2(sorted.front())},
                      {"p95", round2(sorted[std::min(sorted.size() - 1, sorted.size() * 95 / 100)])},
                      {"max", round2(sorted.back())},
                      {"fps", round2(avg > 0 ? 1000.0 / avg : 0)}};
    // the most expensive zones over all frames, per frame on average
    auto stats = profiler::summarize(c, 0, c.frames.size());
    std::sort(stats.begin(), stats.end(), [](const auto& a, const auto& b) { return a.totalMs > b.totalMs; });
    const double frames = static_cast<double>(c.frames.size());
    json zones = json::array();
    for (size_t i = 0; i < stats.size() && static_cast<int>(i) < top; ++i) {
        const auto& z = stats[i];
        zones.push_back({{"zone", c.names[z.name]},
                         {"msPerFrame", round2(z.totalMs / frames)},
                         {"selfMsPerFrame", round2(z.selfMs / frames)},
                         {"callsPerFrame", round2(z.calls / frames)},
                         {"maxMs", round2(z.maxMs)}});
    }
    out["zones"] = std::move(zones);
    // counters (draw calls, triangles, GPU ms, ...): average and max
    std::map<std::string, std::pair<double, double>> counters;  // sum, max
    std::map<std::string, int> seen;
    for (const profiler::CounterValue& v : c.counters) {
        auto& [s, m] = counters[c.names[v.name]];
        s += v.value;
        m = std::max(m, v.value);
        ++seen[c.names[v.name]];
    }
    json cs = json::object();
    for (const auto& [name, sm] : counters) {
        json entry{{"average", round2(sm.first / seen[name])}, {"max", round2(sm.second)}};
        if (const int n = c.findName(name); n >= 0)
            if (const profiler::CounterInfo* info = c.counterMeta(static_cast<uint32_t>(n))) {
                entry["module"] = info->group;  // the group a package registered the metric in
                if (!info->unit.empty()) entry["unit"] = info->unit;
            }
        cs[name] = std::move(entry);
    }
    out["counters"] = std::move(cs);
    // the GPU track: passes and their label groups, per frame on average, the most expensive first
    if (!c.gpuZones.empty()) {
        std::map<std::pair<uint32_t, uint32_t>, std::pair<double, uint32_t>> byPass;  // (track, name) -> ms, depth
        for (const profiler::GpuZone& z : c.gpuZones) {
            auto& [msTotal, depth] = byPass[{z.track, z.name}];
            msTotal += static_cast<double>(z.duration()) / 1e6;
            depth = z.depth;
        }
        std::vector<std::pair<std::pair<uint32_t, uint32_t>, std::pair<double, uint32_t>>> list(byPass.begin(), byPass.end());
        std::sort(list.begin(), list.end(), [](const auto& x, const auto& y) { return x.second.first > y.second.first; });
        json passes = json::array();
        for (size_t i = 0; i < list.size() && static_cast<int>(i) < top; ++i)
            passes.push_back({{"pass", c.names[list[i].first.second]},
                              {"graph", c.names[list[i].first.first]},
                              {"labelGroup", list[i].second.second > 0},
                              {"gpuMsPerFrame", round2(list[i].second.first / frames)}});
        out["gpu"] = {{"clock", c.gpuClock}, {"passes", std::move(passes)}};
    }
    return out;
}

}  // namespace

namespace {
void registerFrameDebuggerTools(ProfilerEditor& self, ToolRegistry& tools, const std::function<FrameDebuggerView&()>& view,
                                std::vector<ToolReply>& captures) {
    (void)self;
    tools.add({
        .name = "frame_capture",
        .title = "Capture a frame (Frame Debugger)",
        .description =
            "Captures the next frame of the Scene view (or the Game view, or every render graph) in the Frame Debugger and returns "
            "it as text: every render graph pass with its type and GPU time, the most expensive passes, how many draws / "
            "dispatches / render passes each has, what it writes, and the frame's textures and buffers. Opens the Frame Debugger "
            "window on it. Use frame_debugger_inspect for the commands and GPU state of one pass.",
        .input = ToolSchema().string("view", "scene (default), game or all"),
        .readOnly = true,
        .timeoutSeconds = 30,
        .handler =
            [view, &captures](const ToolArgs& args, ToolCall& call) {
                const std::string v = args.string("view", "scene");
                view().requestCapture(v == "game" ? "Game view" : v == "all" ? "" : "Scene view");
                captures.push_back(call.defer());
                return ToolResult{};
            },
    });
    tools.add({
        .name = "frame_debugger_inspect",
        .title = "Inspect a pass of the captured frame",
        .description =
            "Selects a pass of the frame captured by frame_capture (by name, like a click in the Frame Debugger) and returns its "
            "commands (draws, dispatches, copies, render passes, with the objects they draw), the snapshots taken after it, and "
            "for one command (index from the list) the GPU state: pipeline, shader bindings with their names, render target.",
        .input = ToolSchema()
                     .string("pass", "Pass name, e.g. Opaque, Shadows, SSGI Trace")
                     .string("graph", "Graph label (Scene view, Game view); default: the first that has the pass")
                     .integer("event", "Command index to describe (default: none)")
                     .integer("max", "How many commands to list (default 60)"),
        .readOnly = true,
        .handler =
            [view](const ToolArgs& args, ToolCall&) {
                return ToolResult::json(view().inspect(args.string("graph", ""), args.string("pass", ""), static_cast<int>(args.integer("event", -1)),
                                                       static_cast<int>(std::clamp<int64_t>(args.integer("max", 60), 1, 1000))));
            },
    });
}
}  // namespace

void ProfilerEditor::registerTools(ToolRegistry& tools) {
    tools.add({
        .name = "profiler_record",
        .title = "Profile the editor / play mode",
        .description =
            "Records the editor's CPU and GPU work for a few seconds (in play mode that includes the server ticks and the "
            "clients) and returns a summary: frame times (average, p95, max), the most expensive profiler zones per frame "
            "(C# systems appear by name) and counters (draw calls, triangles, GPU ms). Use it to find what makes the game slow.",
        .input = ToolSchema().number("seconds", "How long to record (default 3, at most 30)").integer("top", "How many zones to list (default 25)"),
        .readOnly = true,
        .timeoutSeconds = 60,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                ToolRecording r;
                r.secondsLeft = static_cast<float>(std::clamp(args.number("seconds", 3.0), 0.5, 30.0));
                r.top = static_cast<int>(std::clamp<int64_t>(args.integer("top", 25), 1, 200));
                auto& recorder = profiler::Recorder::instance();
                if (!recorder.recording()) {
                    startRecording();
                    r.startedByTool = true;
                }
                r.reply = call.defer();
                toolRecordings_.push_back(std::move(r));
                return ToolResult{};
            },
    });
    registerFrameDebuggerTools(*this, tools, [this]() -> FrameDebuggerView& {
        openFrameDebugger();
        return *frameDebugger_;
    }, toolCaptures_);
}

void ProfilerEditor::updateToolRecordings(float dt) {
    for (auto it = toolRecordings_.begin(); it != toolRecordings_.end();) {
        it->secondsLeft -= dt;
        if (it->secondsLeft > 0 && !it->reply.finished()) {
            ++it;
            continue;
        }
        const bool stopNow = it->startedByTool && toolRecordings_.size() == 1;
        if (stopNow) stopRecording();
        const profiler::Capture capture = stopNow ? capture_ : profiler::Recorder::instance().snapshot();
        it->reply.finish(ToolResult::json(summarizeCapture(capture, it->top)));
        it = toolRecordings_.erase(it);
    }
}

}  // namespace me::editor

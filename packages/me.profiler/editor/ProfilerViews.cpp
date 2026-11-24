// The Profiler window's Modules view (counters grouped by the module a package registered them in,
// drawn over the recorded frames) and Memory view (GPU heaps, memory by kind and by creator, the
// largest resources by name, the C# heap, the process; snapshots on demand and their comparison).
#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <thread>

#include "ProfilerEditor.h"
#include "me/core/Performance.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/profiler/Recorder.h"
#include "me/runtime/RemoteProfiler.h"
#include "me/editor/Platform.h"
#include "me/render/SceneRenderer.h"
#include "me/rhi/Debug.h"

namespace me::editor {

namespace {

std::string formatValue(double v, const std::string& unit) {
    if (unit == "B" || unit == "B/s") {
        const char* s = unit == "B" ? "" : "/s";
        const double a = std::abs(v);
        if (a >= 1024.0 * 1024.0 * 1024.0) return std::format("{:.2f} GB{}", v / (1024.0 * 1024.0 * 1024.0), s);
        if (a >= 1024.0 * 1024.0) return std::format("{:.1f} MB{}", v / (1024.0 * 1024.0), s);
        if (a >= 1024.0) return std::format("{:.1f} KB{}", v / 1024.0, s);
        return std::format("{:.0f} B{}", v, s);
    }
    if (unit.empty()) return v == std::floor(v) ? std::format("{:.0f}", v) : std::format("{:.2f}", v);
    return std::format("{:.2f} {}", v, unit);
}

ImU32 seriesColor(size_t i) {
    static const ImU32 palette[] = {IM_COL32(90, 160, 240, 255), IM_COL32(245, 166, 35, 255), IM_COL32(126, 211, 33, 255),
                                    IM_COL32(208, 80, 90, 255),  IM_COL32(170, 110, 250, 255), IM_COL32(80, 227, 194, 255),
                                    IM_COL32(240, 220, 90, 255), IM_COL32(200, 200, 200, 255)};
    return palette[i % std::size(palette)];
}

}  // namespace

// ============================================================================ modules

void ProfilerEditor::drawModules() {
    // counters by module, in the order of first appearance
    struct Series {
        uint32_t name;
        std::string unit;
    };
    std::vector<std::pair<std::string, std::vector<Series>>> modules;
    std::vector<bool> seen(capture_.names.size(), false);
    for (const profiler::CounterValue& v : capture_.counters) {
        if (v.name >= seen.size() || seen[v.name]) continue;
        seen[v.name] = true;
        const profiler::CounterInfo* info = capture_.counterMeta(v.name);
        const std::string group = info ? info->group : std::string("Other");
        auto it = std::find_if(modules.begin(), modules.end(), [&](const auto& m) { return m.first == group; });
        if (it == modules.end()) {
            modules.push_back({group, {}});
            it = modules.end() - 1;
        }
        it->second.push_back({v.name, info ? info->unit : std::string()});
    }
    if (modules.empty()) {
        ImGui::TextDisabled("%s", tr("No counters in this recording."));
        return;
    }
    ::me::editor::ui::hint(tr("Modules are the groups packages register their metrics in (rendering, memory, physics, network, ...). "
                              "Click a module to show or hide it; click a chart to select that frame."));
    for (const auto& [group, series] : modules) {
        const bool hidden = hiddenModules_.count(group) != 0;
        ImGui::PushStyleColor(ImGuiCol_Button, hidden ? ImGui::GetStyleColorVec4(ImGuiCol_FrameBg) : ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::SmallButton(std::format("{} ({})", tr(group.c_str()), series.size()).c_str())) {
            if (hidden) hiddenModules_.erase(group);
            else hiddenModules_.insert(group);
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
    }
    ImGui::NewLine();
    const size_t frames = capture_.frames.size();
    ImGui::BeginChild("modules");
    const float width = ImGui::GetContentRegionAvail().x;
    std::vector<double> values(frames);
    for (const auto& [group, series] : modules) {
        if (hiddenModules_.count(group)) continue;
        ImGui::SeparatorText(tr(group.c_str()));
        // times of one module stack (how the frame's time splits); other units get a chart each
        std::vector<const Series*> times;
        for (const Series& s : series)
            if (s.unit == "ms") times.push_back(&s);
        auto chart = [&](const std::vector<const Series*>& list, bool stacked, const char* id) {
            const float height = stacked ? 90.0f : 54.0f;
            const ImVec2 o = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton(id, ImVec2(width, height));
            const bool hovered = ImGui::IsItemHovered();
            ImDrawList* d = ImGui::GetWindowDrawList();
            d->AddRectFilled(o, ImVec2(o.x + width, o.y + height), ImGui::GetColorU32(ImGuiCol_FrameBg));
            std::vector<std::vector<double>> v(list.size(), std::vector<double>(frames, 0.0));
            double top = 0;
            for (size_t f = 0; f < frames; ++f) {
                double sum = 0;
                for (size_t k = 0; k < list.size(); ++k) {
                    v[k][f] = capture_.counter(capture_.frames[f], list[k]->name);
                    sum = stacked ? sum + std::max(0.0, v[k][f]) : std::max(sum, v[k][f]);
                }
                top = std::max(top, sum);
            }
            if (top <= 0) top = 1;
            const float bw = width / static_cast<float>(std::max<size_t>(frames, 1));
            auto Y = [&](double x) { return o.y + height - static_cast<float>(x / top) * (height - 14.0f); };
            if (stacked) {
                for (size_t f = 0; f < frames; ++f) {
                    double acc = 0;
                    for (size_t k = 0; k < list.size(); ++k) {
                        const double x = std::max(0.0, v[k][f]);
                        if (x <= 0) continue;
                        d->AddRectFilled(ImVec2(o.x + bw * f, Y(acc + x)), ImVec2(o.x + bw * (f + 1), Y(acc)), seriesColor(k));
                        acc += x;
                    }
                }
            } else {
                for (size_t k = 0; k < list.size(); ++k)
                    for (size_t f = 1; f < frames; ++f)
                        d->AddLine(ImVec2(o.x + bw * (f - 0.5f), Y(v[k][f - 1])), ImVec2(o.x + bw * (f + 0.5f), Y(v[k][f])), seriesColor(k), 1.5f);
            }
            // the selected frame
            if (selected_ >= 0) {
                const float x = o.x + bw * (static_cast<float>(selected_) + 0.5f);
                d->AddLine(ImVec2(x, o.y), ImVec2(x, o.y + height), ImGui::GetColorU32(ImGuiCol_Text, 0.5f));
            }
            // legend: names and the selected frame's values
            float lx = o.x + 4;
            for (size_t k = 0; k < list.size(); ++k) {
                const double now = selected_ >= 0 ? v[k][static_cast<size_t>(selected_)] : 0.0;
                const std::string text = std::format("{} {}", capture_.names[list[k]->name], formatValue(now, list[k]->unit));
                d->AddRectFilled(ImVec2(lx, o.y + 4), ImVec2(lx + 8, o.y + 12), seriesColor(k));
                d->AddText(ImVec2(lx + 11, o.y + 1), ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
                lx += ImGui::CalcTextSize(text.c_str()).x + 24;
            }
            const std::string topText = formatValue(top, list.empty() ? std::string() : list[0]->unit);
            d->AddText(ImVec2(o.x + width - ImGui::CalcTextSize(topText.c_str()).x - 4, o.y + 1), ImGui::GetColorU32(ImGuiCol_TextDisabled), topText.c_str());
            if (hovered && frames > 0) {
                const size_t f = static_cast<size_t>(std::clamp((ImGui::GetMousePos().x - o.x) / bw, 0.0f, static_cast<float>(frames - 1)));
                std::string tip = trf("Frame {}", f + 1);
                for (size_t k = 0; k < list.size(); ++k) tip += std::format("\n{}: {}", capture_.names[list[k]->name], formatValue(v[k][f], list[k]->unit));
                ImGui::SetTooltip("%s", tip.c_str());
                if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    selected_ = static_cast<int>(f);
                    followLatest_ = false;
                }
            }
        };
        ImGui::PushID(group.c_str());
        if (times.size() > 1) chart(times, true, "times");
        int n = 0;
        for (const Series& s : series) {
            if (times.size() > 1 && s.unit == "ms") continue;
            ImGui::PushID(n++);
            chart({&s}, false, "chart");
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

// ============================================================================ remote

void ProfilerEditor::drawRemote() {
    ImGui::TextUnformatted(tr("A game client or dedicated server on this computer (or on the network with --remote-profiler-bind)"));
    ImGui::SetNextItemWidth(160);
    ImGui::InputText(tr("Address"), remoteHost_, sizeof remoteHost_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::InputInt(tr("Port"), &remotePort_, 0);
    ImGui::SetNextItemWidth(320);
    ImGui::InputText(tr("Token"), remoteToken_, sizeof remoteToken_, ImGuiInputTextFlags_Password);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The game prints it when it starts and writes it to Saved/remote-profiler.token"));
    const bool busy = [&] {
        std::lock_guard lock(remoteMutex_);
        return remoteBusy_;
    }();
    ImGui::BeginDisabled(busy);
    auto launch = [&](std::function<void()> work) {
        if (remoteThread_.joinable()) remoteThread_.join();
        {
            std::lock_guard lock(remoteMutex_);
            remoteBusy_ = true;
            remoteText_ = tr("Waiting for the game...");
        }
        remoteThread_ = std::thread([this, work] {
            work();
            std::lock_guard lock(remoteMutex_);
            remoteBusy_ = false;
        });
    };
    const std::string host = remoteHost_, token = remoteToken_;
    const uint16_t port = static_cast<uint16_t>(std::clamp(remotePort_, 1, 65535));
    if (ImGui::Button(tr("Statistics"))) {
        launch([this, host, port, token] {
            const nlohmann::json r = remoteProfilerRequest(host, port, token, {{"command", "stats"}, {"seconds", 5}});
            std::string text = r.value("ok", false) ? r.value("summary", std::string()) : r.value("error", std::string("?"));
            if (r.contains("stats"))
                for (const auto& [name, s] : r["stats"].items())
                    text += std::format("\n{:<28} avg {:>10.2f}  p99 {:>10.2f}  max {:>10.2f} {}", name, s.value("average", 0.0), s.value("p99", 0.0),
                                        s.value("max", 0.0), s.value("unit", std::string()));
            std::lock_guard lock(remoteMutex_);
            remoteText_ = std::move(text);
        });
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::DragFloat("##seconds", &remoteSeconds_, 0.1f, 1.0f, 60.0f, tr("%.0f s"));
    ImGui::SameLine();
    if (ImGui::Button(tr("Record"))) {
        const float seconds = remoteSeconds_;
        launch([this, host, port, token, seconds] {
            nlohmann::json r = remoteProfilerRequest(host, port, token, {{"command", "start"}});
            if (r.value("ok", false)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(seconds * 1000)));
                r = remoteProfilerRequest(host, port, token, {{"command", "stop"}}, 30000);
            }
            std::lock_guard lock(remoteMutex_);
            if (r.value("ok", false) && r.contains("capture")) {
                remoteCapture_ = r["capture"].dump();
                remoteText_ = tr("Recorded: shown in the window.");
            } else {
                remoteText_ = r.value("error", std::string("?"));
            }
        });
    }
    ImGui::EndDisabled();
    std::lock_guard lock(remoteMutex_);
    if (!remoteText_.empty()) {
        ImGui::Separator();
        ImGui::TextUnformatted(remoteText_.c_str());
    }
}

void ProfilerEditor::updateRemote() {
    std::string captureJson;
    {
        std::lock_guard lock(remoteMutex_);
        captureJson.swap(remoteCapture_);
    }
    if (captureJson.empty()) return;
    // through a file: Capture::load reads and checks every version of the format
    const std::filesystem::path file = context_->project().root / "Library" / "Profiles" / ("remote-" + profiler::localTimeText(true) + ".meprof");
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream(file, std::ios::binary | std::ios::trunc) << captureJson;
    profiler::Capture loaded;
    std::string error;
    if (!profiler::Capture::load(file, loaded, &error)) {
        std::lock_guard lock(remoteMutex_);
        remoteText_ = error;
        return;
    }
    if (profiler::Recorder::instance().recording()) stopRecording();
    capture_ = std::move(loaded);
    live_ = false;
    loadedFile_ = pathToUtf8(file.filename());
    selected_ = static_cast<int>(capture_.frames.size()) - 1;
}

// ============================================================================ samples

void ProfilerEditor::drawSamples(size_t firstFrame, size_t count) {
    if (capture_.samples.empty()) {
        ImGui::TextWrapped("%s", live_ && profiler::Recorder::instance().recording()
                                     ? tr("The samples are shown when the recording stops.")
                                     : tr("No samples: turn on C++ sampling and record. Every C++ function of the engine's threads then shows with the time it took, also where there are no zones."));
        return;
    }
    const auto stats = profiler::sampledFunctions(capture_, firstFrame, count);
    uint32_t samples = 0;
    for (const auto& s : stats) samples += s.selfSamples;
    const double ms = capture_.sampleIntervalMs;
    ImGui::TextDisabled("%s", trf("{} samples of {} threads every {:.2f} ms; time = samples x interval (per frame on average).", samples,
                                  capture_.threads.size(), ms)
                                  .c_str());
    std::vector<const profiler::FunctionStats*> order;
    for (const auto& s : stats)
        if (!search_[0] || capture_.functions[s.function].name.find(search_) != std::string::npos) order.push_back(&s);
    std::sort(order.begin(), order.end(), [](const auto* a, const auto* b) { return a->selfSamples != b->selfSamples ? a->selfSamples > b->selfSamples : a->totalSamples > b->totalSamples; });
    const double frames = static_cast<double>(std::max<size_t>(count, 1));
    ImGui::BeginChild("samples", ImVec2(0, selectedFunction_ >= 0 ? ImGui::GetContentRegionAvail().y * 0.62f : 0));
    if (ImGui::BeginTable("functions", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Function"), ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn(tr("Module"));
        ImGui::TableSetupColumn(tr("Self"));
        ImGui::TableSetupColumn(tr("Total"));
        ImGui::TableSetupColumn(tr("Samples"));
        ImGui::TableSetupColumn(tr("Mostly in zone"), ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < order.size() && i < 400; ++i) {
            const profiler::FunctionStats& s = *order[i];
            const profiler::SampledFunction& f = capture_.functions[s.function];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::Selectable(f.name.c_str(), selectedFunction_ == static_cast<int>(s.function), ImGuiSelectableFlags_SpanAllColumns))
                selectedFunction_ = static_cast<int>(s.function);
            if (ImGui::IsItemHovered() && !f.file.empty()) ImGui::SetTooltip("%s:%u", f.file.c_str(), f.line);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(f.module.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(std::format("{:.3f} ms", s.selfSamples * ms / frames).c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(std::format("{:.3f} ms", s.totalSamples * ms / frames).c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%u", s.totalSamples);
            ImGui::TableNextColumn();
            if (s.zone != UINT32_MAX)
                ImGui::TextUnformatted(std::format("{} ({:.0f}%)", capture_.names[s.zone], 100.0 * s.zoneSamples / std::max(1u, s.totalSamples)).c_str());
            else
                ImGui::TextDisabled("%s", tr("outside zones"));
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
    if (selectedFunction_ < 0 || selectedFunction_ >= static_cast<int>(capture_.functions.size())) return;
    // who calls the selected function and what it calls, from the stacks of these frames
    std::map<uint32_t, uint32_t> callers, callees;
    const uint64_t from = capture_.frames[firstFrame].start, to = capture_.frames[std::min(capture_.frames.size(), firstFrame + count) - 1].end;
    for (const profiler::Sample& s : capture_.samples) {
        if (s.time < from || s.time > to) continue;
        for (uint32_t k = 0; k < s.count; ++k) {
            if (capture_.sampleStacks[s.first + k] != static_cast<uint32_t>(selectedFunction_)) continue;
            if (k + 1 < s.count) ++callers[capture_.sampleStacks[s.first + k + 1]];
            if (k > 0) ++callees[capture_.sampleStacks[s.first + k - 1]];
            break;
        }
    }
    auto list = [&](const char* title, const std::map<uint32_t, uint32_t>& m) {
        std::vector<std::pair<uint32_t, uint32_t>> v(m.begin(), m.end());
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        ImGui::SeparatorText(title);
        for (size_t i = 0; i < v.size() && i < 12; ++i) {
            ImGui::TextUnformatted(std::format("{:8.3f} ms  ", v[i].second * ms / frames).c_str());
            ImGui::SameLine();
            if (ImGui::Selectable(std::format("{}##{}{}", capture_.functions[v[i].first].name, title, i).c_str())) selectedFunction_ = static_cast<int>(v[i].first);
        }
        if (v.empty()) ImGui::TextDisabled("%s", tr("none"));
    };
    ImGui::BeginChild("edges");
    ImGui::TextUnformatted(capture_.functions[static_cast<size_t>(selectedFunction_)].name.c_str());
    if (ImGui::BeginTable("edges", 2)) {
        ImGui::TableNextColumn();
        list(tr("Called by"), callers);
        ImGui::TableNextColumn();
        list(tr("Calls"), callees);
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

// ============================================================================ memory

void ProfilerEditor::takeMemorySnapshot() {
    MemorySnapshot snap;
    std::time_t t = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof buf, "%H:%M:%S", std::localtime(&t));
    snap.time = buf;
    rhi::Device& device = context_->renderer().device();
    snap.heaps = device.memoryHeaps();
    // every texture and buffer the device knows (with names: Frame Debugger metadata, stage 1)
    for (const auto& [texture, info] : device.debug().textures()) {
        const rhi::TextureDesc& d = info.desc;
        const bool target = (d.usage & (rhi::texture_usage::ColorAttachment | rhi::texture_usage::DepthStencilAttachment)) != 0;
        MemorySnapshot::Item item;
        item.name = info.name.empty() ? std::string(tr("(no name)")) : info.name;
        item.kind = target ? "Render targets" : "Textures";
        item.creator = info.createdAt.substr(0, info.createdAt.rfind(':'));
        item.bytes = rhi::textureBytes(d);
        item.detail = std::format("{}x{}{}{}, {} B/px", d.width, d.height, d.layers > 1 ? std::format(" x{}", d.layers) : std::string(),
                                  d.mips > 1 ? std::format(", {} mips", d.mips) : std::string(), rhi::bytesPerPixel(d.format));
        snap.items.push_back(std::move(item));
    }
    for (const auto& [buffer, info] : device.debug().buffers()) {
        const rhi::BufferDesc& d = info.desc;
        MemorySnapshot::Item item;
        item.name = info.name.empty() ? std::string(tr("(no name)")) : info.name;
        item.kind = d.memory == rhi::Memory::Upload || d.memory == rhi::Memory::Readback ? "Upload and readback"
                    : (d.usage & (rhi::buffer_usage::Vertex | rhi::buffer_usage::Index)) ? "Meshes (vertex, index)"
                                                                                          : "Buffers";
        item.creator = info.createdAt.substr(0, info.createdAt.rfind(':'));
        item.bytes = d.size;
        snap.items.push_back(std::move(item));
    }
    std::sort(snap.items.begin(), snap.items.end(), [](const auto& a, const auto& b) { return a.bytes > b.bytes; });
    for (const auto& i : snap.items) {
        snap.kinds[i.kind] += i.bytes;
        // the file that made it (its owner: the renderer, a package's renderer, a preview)
        const size_t slash = i.creator.find_last_of("/\\");
        snap.creators[slash == std::string::npos ? i.creator : i.creator.substr(slash + 1)] += i.bytes;
    }
    snap.graphPool = context_->renderer().graph().stats().pooledBytes;
    if (frameDebugger_ && frameDebugger_->capture())
        for (const auto& s : frameDebugger_->capture()->snapshots) snap.captures += s.bytes;
    snap.managedHeap = perf::value(perf::Stat::ManagedHeap);
    snap.process = perf::value(perf::Stat::ProcessMemory);
    memorySnapshots_.push_back(std::move(snap));
    if (memorySnapshots_.size() > 16) memorySnapshots_.erase(memorySnapshots_.begin());
    memoryShown_ = static_cast<int>(memorySnapshots_.size()) - 1;
}

void ProfilerEditor::drawMemory() {
    if (ui::button(tr("Take snapshot"), ui::Icon::Plus, tr("GPU heaps, every texture and buffer with its name and size, the C# heap and the process, now")))
        takeMemorySnapshot();
    ImGui::SameLine();
    // the statistics now (always on: me/core/Performance.h)
    ImGui::TextDisabled("%s", std::format("{}  GPU {} / {}   C# {}   {} {}", tr("Now:"), formatValue(perf::value(perf::Stat::GpuMemory), "B"),
                                          formatValue(perf::value(perf::Stat::GpuBudget), "B"), formatValue(perf::value(perf::Stat::ManagedHeap), "B"),
                                          tr("process"), formatValue(perf::value(perf::Stat::ProcessMemory), "B"))
                                  .c_str());
    if (memorySnapshots_.empty()) {
        ImGui::TextWrapped("%s", tr("A snapshot lists GPU memory by heap, by kind (textures, render targets, meshes, buffers) and by the code that made it, the largest resources by name, the C# heap and the process. Take two to see what changed."));
        return;
    }
    // which snapshot, and which to compare with
    ImGui::SetNextItemWidth(140);
    if (ImGui::BeginCombo("##snap", memorySnapshots_[static_cast<size_t>(memoryShown_)].time.c_str())) {
        for (size_t i = 0; i < memorySnapshots_.size(); ++i)
            if (ImGui::Selectable(memorySnapshots_[i].time.c_str(), static_cast<int>(i) == memoryShown_)) memoryShown_ = static_cast<int>(i);
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180);
    const std::string against = memoryBase_ >= 0 && memoryBase_ < static_cast<int>(memorySnapshots_.size())
                                    ? trf("compared with {}", memorySnapshots_[static_cast<size_t>(memoryBase_)].time)
                                    : std::string(tr("no comparison"));
    if (ImGui::BeginCombo("##base", against.c_str())) {
        if (ImGui::Selectable(tr("no comparison"), memoryBase_ < 0)) memoryBase_ = -1;
        for (size_t i = 0; i < memorySnapshots_.size(); ++i)
            if (static_cast<int>(i) != memoryShown_ && ImGui::Selectable(trf("compared with {}", memorySnapshots_[i].time).c_str(), static_cast<int>(i) == memoryBase_))
                memoryBase_ = static_cast<int>(i);
        ImGui::EndCombo();
    }
    const MemorySnapshot& s = memorySnapshots_[static_cast<size_t>(memoryShown_)];
    const MemorySnapshot* b = memoryBase_ >= 0 && memoryBase_ < static_cast<int>(memorySnapshots_.size()) && memoryBase_ != memoryShown_
                                  ? &memorySnapshots_[static_cast<size_t>(memoryBase_)]
                                  : nullptr;
    auto delta = [](double now, double before) {
        const double d = now - before;
        if (std::abs(d) < 0.5) return std::string();
        return (d > 0 ? "+" : "-") + formatValue(std::abs(d), "B");
    };
    ImGui::BeginChild("memory");
    if (ImGui::BeginTable("summary", b ? 3 : 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn(tr("What"));
        ImGui::TableSetupColumn(tr("Size"));
        if (b) ImGui::TableSetupColumn(tr("Change"));
        ImGui::TableHeadersRow();
        auto row = [&](const std::string& what, double now, double before, const char* tip = nullptr) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(what.c_str());
            if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(formatValue(now, "B").c_str());
            if (b) {
                ImGui::TableNextColumn();
                const std::string d = delta(now, before);
                if (!d.empty()) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(d[0] == '+' ? ImGui::GetColorU32(ImGuiCol_PlotHistogram) : ImGui::GetColorU32(ImGuiCol_PlotLines)), "%s", d.c_str());
            }
        };
        for (size_t h = 0; h < s.heaps.size(); ++h) {
            const auto& heap = s.heaps[h];
            const double before = b && h < b->heaps.size() ? static_cast<double>(b->heaps[h].used) : 0.0;
            row(trf("GPU heap {} ({}): used of {} budget", h, heap.deviceLocal ? tr("video memory") : tr("system memory"), formatValue(static_cast<double>(heap.budget), "B")),
                static_cast<double>(heap.used), before, tr("What the driver counts for this process (VK_EXT_memory_budget when the driver has it)"));
        }
        for (const auto& [kind, bytes] : s.kinds) row(tr(kind.c_str()), static_cast<double>(bytes), b && b->kinds.count(kind) ? static_cast<double>(b->kinds.at(kind)) : 0.0);
        row(tr("Render graph pool"), static_cast<double>(s.graphPool), b ? static_cast<double>(b->graphPool) : 0.0,
            tr("Transient textures of the scene views (aliased: several share one image)"));
        if (s.captures || (b && b->captures)) row(tr("Frame Debugger capture"), static_cast<double>(s.captures), b ? static_cast<double>(b->captures) : 0.0);
        row(tr("C# heap"), s.managedHeap, b ? b->managedHeap : 0.0);
        row(tr("Process"), s.process, b ? b->process : 0.0, tr("Working set: everything of the editor in system memory"));
        ImGui::EndTable();
    }
    if (ImGui::CollapsingHeader(tr("By creator (the file that made it)"))) {
        std::vector<std::pair<std::string, uint64_t>> list(s.creators.begin(), s.creators.end());
        std::sort(list.begin(), list.end(), [](const auto& x, const auto& y) { return x.second > y.second; });
        if (ImGui::BeginTable("creators", b ? 3 : 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp)) {
            for (const auto& [file, bytes] : list) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(file.empty() ? "?" : file.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(formatValue(static_cast<double>(bytes), "B").c_str());
                if (b) {
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(delta(static_cast<double>(bytes), b->creators.count(file) ? static_cast<double>(b->creators.at(file)) : 0.0).c_str());
                }
            }
            ImGui::EndTable();
        }
    }
    ImGui::SeparatorText(b ? tr("Resources that appeared, went or changed") : tr("The largest resources"));
    if (ImGui::BeginTable("items", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY,
                          ImVec2(0, ImGui::GetContentRegionAvail().y))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Name"));
        ImGui::TableSetupColumn(tr("Kind"));
        ImGui::TableSetupColumn(tr("Size"));
        ImGui::TableSetupColumn(b ? tr("Change") : tr("Details"));
        ImGui::TableSetupColumn(tr("Made at"));
        ImGui::TableHeadersRow();
        auto line = [&](const MemorySnapshot::Item& i, const std::string& change) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(i.name.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(tr(i.kind.c_str()));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(formatValue(static_cast<double>(i.bytes), "B").c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(b ? change.c_str() : i.detail.c_str());
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", i.creator.c_str());
        };
        if (!b) {
            for (size_t k = 0; k < s.items.size() && k < 200; ++k) line(s.items[k], {});
        } else {
            // by name and kind: sums (several resources can share a name)
            std::map<std::pair<std::string, std::string>, std::pair<uint64_t, uint64_t>> sums;  // (now, before)
            std::map<std::pair<std::string, std::string>, const MemorySnapshot::Item*> example;
            for (const auto& i : s.items) {
                sums[{i.name, i.kind}].first += i.bytes;
                example[{i.name, i.kind}] = &i;
            }
            for (const auto& i : b->items) {
                sums[{i.name, i.kind}].second += i.bytes;
                if (!example.count({i.name, i.kind})) example[{i.name, i.kind}] = &i;
            }
            std::vector<std::pair<std::pair<std::string, std::string>, std::pair<uint64_t, uint64_t>>> changed;
            for (const auto& e : sums)
                if (e.second.first != e.second.second) changed.push_back(e);
            std::sort(changed.begin(), changed.end(), [](const auto& x, const auto& y) {
                return std::llabs(static_cast<long long>(x.second.first) - static_cast<long long>(x.second.second)) >
                       std::llabs(static_cast<long long>(y.second.first) - static_cast<long long>(y.second.second));
            });
            for (size_t k = 0; k < changed.size() && k < 200; ++k) {
                MemorySnapshot::Item i = *example[changed[k].first];
                i.bytes = changed[k].second.first;
                const std::string what = changed[k].second.second == 0 ? std::string(tr("new")) : changed[k].second.first == 0 ? std::string(tr("gone")) : std::string();
                line(i, what.empty() ? delta(static_cast<double>(changed[k].second.first), static_cast<double>(changed[k].second.second))
                                     : what + " " + delta(static_cast<double>(changed[k].second.first), static_cast<double>(changed[k].second.second)));
            }
            if (changed.empty()) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", tr("No texture or buffer changed."));
            }
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

}  // namespace me::editor

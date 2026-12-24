// Window > Analysis > Events: the local events of each play world, live.
//
// While the window records (or a type has "pause on emit"), every play world traces its
// EventBus: each emitted event is copied with who emitted it, and dispatch notes how many
// handlers it reached. Nothing is traced (no cost) otherwise.
#include <algorithm>
#include <cstring>
#include <format>

#include <imgui_internal.h>

#include "EventsPanel.h"
#include "PlayService.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/core/Curve.h"
#include <nlohmann/json.hpp>
#include "me/core/Log.h"
#include "me/world/EventBus.h"

namespace me::editor {
namespace {

std::string_view shortTypeName(std::string_view full) {
    size_t dot = full.rfind('.');
    return dot == std::string_view::npos ? full : full.substr(dot + 1);
}

template <class T>
T load(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}

std::string formatField(const FieldDesc& f, const uint8_t* p) {
    switch (f.kind) {
        case FieldKind::Bool: return *p ? "true" : "false";
        case FieldKind::Int:
            switch (f.size) {
                case 1: return std::to_string(load<int8_t>(p));
                case 2: return std::to_string(load<int16_t>(p));
                case 4: return std::to_string(load<int32_t>(p));
                case 8: return std::to_string(load<int64_t>(p));
            }
            break;
        case FieldKind::UInt:
            switch (f.size) {
                case 1: return std::to_string(load<uint8_t>(p));
                case 2: return std::to_string(load<uint16_t>(p));
                case 4: return std::to_string(load<uint32_t>(p));
                case 8: return std::to_string(load<uint64_t>(p));
            }
            break;
        case FieldKind::Float:
            if (f.size == 4) return std::format("{:.4g}", load<float>(p));
            if (f.size == 8) return std::format("{:.6g}", load<double>(p));
            break;
        case FieldKind::Vec3:
            if (f.size == 12 || isWorldPosition(f)) return std::format("({:.2f}, {:.2f}, {:.2f})", load<float>(p), load<float>(p + 4), load<float>(p + 8));
            break;
        case FieldKind::Quat:
            if (f.size == 16) {
                float yaw, pitch, roll;
                toYawPitchRoll(load<Quat>(p), yaw, pitch, roll);
                return std::format("(yaw {:.1f}°, pitch {:.1f}°, roll {:.1f}°)", yaw * 57.29578f, pitch * 57.29578f, roll * 57.29578f);
            }
            break;
        case FieldKind::Asset:
            if (f.size == 8) return std::format("{:016x}", load<uint64_t>(p));
            break;
        case FieldKind::Curve: return "curve " + curveToJson(curveOf(load<uint64_t>(p))).dump();
        case FieldKind::String:
            return "\"" + std::string(reinterpret_cast<const char*>(p), strnlen(reinterpret_cast<const char*>(p), f.size)) + "\"";
        default: break;
    }
    std::string hex;
    for (uint32_t i = 0; i < std::min<uint32_t>(f.size, 8); ++i) hex += std::format("{:02x}", p[i]);
    return f.size > 8 ? hex + "..." : hex;
}

// "Target=12, Amount=25"
std::string summarize(const ComponentDesc& layout, const std::vector<uint8_t>& data) {
    if (data.size() != layout.size) return "?";
    std::string out;
    for (const FieldDesc& f : layout.fields) {
        if (!out.empty()) out += ", ";
        out += f.name + "=" + formatField(f, data.data() + f.offset);
        if (out.size() > 240) {
            out += " ...";
            break;
        }
    }
    return out;
}

bool containsNoCase(std::string_view text, std::string_view needle) {
    if (needle.empty()) return true;
    auto it = std::search(text.begin(), text.end(), needle.begin(), needle.end(),
                          [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    return it != text.end();
}

const char* sourceName(const char* source) { return source ? source : "C++"; }

}  // namespace

void EventsPanel::update() {
    PlayService& play = context_.play;
    if (!play.running()) return;
    const bool record = context_.editor.windowOpen("Events") && recording_;
    const bool breakpoints = !breakOn_.empty();
    const int count = play.worldCount();
    seen_.resize(static_cast<size_t>(count), 0);
    for (int i = 0; i < count; ++i) {
        World* world = play.world(i);
        if (!world) continue;
        EventBus& bus = world->events();
        if (bus.tracing() != (record || breakpoints)) bus.setTracing(record || breakpoints, static_cast<size_t>(capacity_));
        // Pause on emit: look at what this world emitted since the last check.
        uint64_t& seen = seen_[static_cast<size_t>(i)];
        if (!breakpoints || !bus.tracing()) {
            seen = bus.trace().empty() ? seen : bus.trace().back().id;
            continue;
        }
        for (auto it = bus.trace().rbegin(); it != bus.trace().rend() && it->id > seen; ++it) {
            if (it->type >= bus.typeCount() || !breakOn_.count(bus.type(it->type).hash)) continue;
            if (!play.paused()) {
                play.setPaused(true);
                logInfo("{}", trf("Paused: {} emitted {} ({}).", play.worldName(i), bus.type(it->type).layout.name, sourceName(it->source)));
            }
            world_ = i;
            selectedRecord_ = it->id;
            scrollToSelection_ = true;
            context_.editor.windowOpen("Events") = true;
            break;
        }
        if (!bus.trace().empty()) seen = bus.trace().back().id;
    }
}

void EventsPanel::draw() {
    PlayService& play = context_.play;
    // First time: next to the console (layouts saved before this window existed don't place it).
    if (ImGuiWindow* console = ImGui::FindWindowByName(windowTitle("Console", "Console").c_str()); console && console->DockId)
        ImGui::SetNextWindowDockID(console->DockId, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(980, 420), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Events", "Events").c_str(), &context_.editor.windowOpen("Events"))) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // recording, filters and breakpoints of a debugging view
    if (!play.running()) {
        ImGui::TextWrapped("%s", tr("Events appear in play mode: every event a world emits (C# [Event] structs and engine modules), "
                                    "with its fields, who emitted it and which handlers received it. Each world (the server, each "
                                    "client) has its own events."));
        ImGui::End();
        return;
    }

    // ---- toolbar: world, recording, filter
    const int worldCount = play.worldCount();
    const int worldIndex = world_ < 0 ? play.viewed() : std::min(world_, worldCount - 1);
    World* world = play.world(worldIndex);
    ImGui::SetNextItemWidth(220);
    std::string preview = world_ < 0 ? trf("{} (scene view)", play.worldName(worldIndex)) : play.worldName(worldIndex);
    if (ImGui::BeginCombo("##world", preview.c_str())) {
        if (ImGui::Selectable(tr("World shown in the scene view"), world_ < 0)) world_ = -1;
        ImGui::Separator();
        for (int i = 0; i < worldCount; ++i)
            if (ImGui::Selectable(play.worldName(i).c_str(), world_ == i)) world_ = i;
        ImGui::EndCombo();
    }
    if (!world) {
        ImGui::End();
        return;
    }
    EventBus& bus = world->events();
    ImGui::SameLine();
    if (recording_) ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Bad));
    ImGui::Checkbox(tr("Record"), &recording_);
    if (recording_) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Copy every emitted event into the log below (only while this window is open)."));
    ImGui::SameLine();
    if (ui::button(tr("Clear"))) {
        for (int i = 0; i < worldCount; ++i)
            if (World* w = play.world(i)) w->events().clearTrace();
        selectedRecord_ = 0;
    }
    ImGui::SameLine();
    ImGui::Checkbox(tr("Auto-scroll"), &autoScroll_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180);
    ImGui::InputTextWithHint("##filter", tr("Filter (event, source, values)"), filter_, sizeof(filter_));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    if (ImGui::DragInt("##capacity", &capacity_, 50.0f, 100, 100000, tr("keep %d"))) {
        capacity_ = std::clamp(capacity_, 100, 100000);
        for (int i = 0; i < worldCount; ++i)
            if (World* w = play.world(i); w && w->events().tracing()) w->events().setTracing(true, static_cast<size_t>(capacity_));
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How many of the newest events each world keeps in the log."));
    ImGui::SameLine();
    ImGui::TextDisabled("%s", trf("frame {}  |  {} types  |  {} pending", bus.frame(), bus.typeCount(), bus.pending()).c_str());

    // types sorted by name
    std::vector<uint32_t> types(bus.typeCount());
    for (uint32_t i = 0; i < types.size(); ++i) types[i] = i;
    std::sort(types.begin(), types.end(), [&](uint32_t a, uint32_t b) { return bus.type(a).layout.name < bus.type(b).layout.name; });
    int32_t selectedType = selectedType_ ? bus.findHash(selectedType_) : -1;

    if (!ImGui::BeginTable("events_layout", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0, 0))) {
        ImGui::End();
        return;
    }
    ImGui::TableSetupColumn("types", ImGuiTableColumnFlags_WidthStretch, 0.38f);
    ImGui::TableSetupColumn("log", ImGuiTableColumnFlags_WidthStretch, 0.62f);
    ImGui::TableNextRow();

    // =========================================================== left: types, subscribers, send
    ImGui::TableNextColumn();
    if (ImGui::BeginChild("types_panel", ImVec2(0, 0))) {
        const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit |
                                      ImGuiTableFlags_ScrollY;
        const float typesHeight = selectedType >= 0 ? ImGui::GetContentRegionAvail().y * 0.45f : 0.0f;
        if (ImGui::BeginTable("types", 5, flags, ImVec2(0, typesHeight))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn(tr("Log"));
            ImGui::TableSetupColumn(tr("Pause"));
            ImGui::TableSetupColumn(tr("Event"), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(tr("Last frame"), ImGuiTableColumnFlags_WidthFixed, 72.0f);
            ImGui::TableSetupColumn(tr("Handlers"), ImGuiTableColumnFlags_WidthFixed, 72.0f);
            ImGui::TableHeadersRow();
            if (types.empty()) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(2);
                ImGui::TextDisabled("%s", tr("(no event types in this world)"));
            }
            for (uint32_t t : types) {
                const EventBus::TypeInfo& info = bus.type(t);
                ImGui::TableNextRow();
                ImGui::PushID(static_cast<int>(info.hash));
                ImGui::TableNextColumn();
                bool shown = !hidden_.count(info.hash);
                if (ImGui::Checkbox("##show", &shown)) shown ? (void)hidden_.erase(info.hash) : (void)hidden_.insert(info.hash);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Show this event in the log"));
                ImGui::TableNextColumn();
                bool pause = breakOn_.count(info.hash) != 0;
                if (ImGui::Checkbox("##break", &pause)) pause ? (void)breakOn_.insert(info.hash) : (void)breakOn_.erase(info.hash);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Pause play mode when this event is emitted (in any world)"));
                ImGui::TableNextColumn();
                const std::string label = std::string(shortTypeName(info.layout.name));
                if (ImGui::Selectable(label.c_str(), selectedType == static_cast<int32_t>(t)))
                    selectedType_ = selectedType == static_cast<int32_t>(t) ? 0 : info.hash;
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", trf("{}\n{} bytes, {} emitted since start\nClick: show only this event and its details", info.layout.name,
                                                info.layout.size, info.stats.emitted)
                                                .c_str());
                ImGui::TableNextColumn();
                if (info.stats.emittedLastFrame) ImGui::Text("%u", info.stats.emittedLastFrame);
                else ImGui::TextDisabled("0");
                ImGui::TableNextColumn();
                size_t handlers = 0, readers = 0;
                bus.forEachSubscriber([&](const EventBus::Subscriber& s) {
                    if (s.type == t) ++(s.reader ? readers : handlers);
                });
                if (readers) ImGui::Text("%zu + %zu R", handlers, readers);
                else ImGui::Text("%zu", handlers);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        if (selectedType >= 0) {
            const uint32_t t = static_cast<uint32_t>(selectedType);
            const EventBus::TypeInfo& info = bus.type(t);
            ImGui::Separator();
            ImGui::TextUnformatted(info.layout.name.c_str());
            ImGui::TextDisabled("%s", trf("{} bytes  |  emitted: {} (this frame {}, last frame {})  |  delivered: {}", info.layout.size, info.stats.emitted,
                                          info.stats.emittedThisFrame, info.stats.emittedLastFrame, info.stats.dispatched)
                                          .c_str());
            if (ImGui::BeginChild("type_details", ImVec2(0, 0))) {
                // who listens
                ImGui::SeparatorText(tr("Handlers and readers"));
                int listed = 0;
                if (ImGui::BeginTable("subs", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                    bus.forEachSubscriber([&](const EventBus::Subscriber& s) {
                        if (s.type != t) return;
                        ++listed;
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(s.name.c_str());
                        ImGui::TableNextColumn();
                        if (s.reader) ImGui::TextDisabled("%s", tr("reads (pull)"));
                        else ImGui::Text("%s", trf("{} calls", s.calls).c_str());
                        ImGui::TableNextColumn();
                        if (!s.reader && s.calls && s.seconds > 0)
                            ImGui::TextDisabled("%s", trf("{:.1f} us avg (while recording)", s.seconds * 1e6 / static_cast<double>(s.calls)).c_str());
                    });
                    ImGui::EndTable();
                }
                if (!listed) ui::hint(tr("Nobody handles or reads this event in this world."));

                // send one by hand
                ImGui::SeparatorText(tr("Send"));
                auto& draft = draft_[info.hash];
                if (draft.size() != info.layout.size) {
                    draft = info.layout.defaults;
                    draft.resize(info.layout.size, 0);
                }
                context_.componentFields(info.layout, draft.data(), false);
                if (ui::button(tr("Emit"))) {
                    bus.emit(t, draft.data(), "Editor");
                    bus.dispatch();  // handlers run now, also while paused
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", tr("Emits this event in the selected world with the values above, as if game code did it."));
                ImGui::SameLine();
                if (ui::button(tr("Reset values"))) draft.clear();
            }
            ImGui::EndChild();
        }
    }
    ImGui::EndChild();

    // =========================================================== right: log + details
    ImGui::TableNextColumn();
    const auto& trace = bus.trace();
    const std::string_view filter = filter_;
    std::vector<const EventBus::TraceRecord*> rows;
    rows.reserve(trace.size());
    for (const auto& r : trace) {
        if (r.type >= bus.typeCount()) continue;
        const EventBus::TypeInfo& info = bus.type(r.type);
        if (hidden_.count(info.hash)) continue;
        if (selectedType >= 0 && r.type != static_cast<uint32_t>(selectedType)) continue;
        if (!filter.empty() && !containsNoCase(info.layout.name, filter) && !containsNoCase(sourceName(r.source), filter) &&
            !containsNoCase(summarize(info.layout, r.data), filter))
            continue;
        rows.push_back(&r);
    }
    const EventBus::TraceRecord* selected = nullptr;
    for (const auto* r : rows)
        if (r->id == selectedRecord_) selected = r;

    const float detailsHeight = selected ? std::max(140.0f, ImGui::GetContentRegionAvail().y * 0.35f) : 0.0f;
    if (!bus.tracing() && trace.empty()) {
        ui::hint(tr("Not recording. Turn on Record to see the events of this world."));
    } else if (ImGui::BeginTable("log", 5,
                                 ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV |
                                     ImGuiTableFlags_SizingFixedFit,
                                 ImVec2(0, selected ? -detailsHeight : 0))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Frame"), ImGuiTableColumnFlags_WidthFixed, 56.0f);
        ImGui::TableSetupColumn(tr("Event"), ImGuiTableColumnFlags_WidthFixed, 150.0f);
        ImGui::TableSetupColumn(tr("Emitted by"), ImGuiTableColumnFlags_WidthFixed, 210.0f);
        ImGui::TableSetupColumn(tr("Handlers"), ImGuiTableColumnFlags_WidthFixed, 64.0f);
        ImGui::TableSetupColumn(tr("Values"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()));
        int scrollTo = -1;
        if (scrollToSelection_)
            for (size_t i = 0; i < rows.size(); ++i)
                if (rows[i]->id == selectedRecord_) scrollTo = static_cast<int>(i);
        if (scrollTo >= 0) clipper.IncludeItemByIndex(scrollTo);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const EventBus::TraceRecord& r = *rows[static_cast<size_t>(i)];
                const EventBus::TypeInfo& info = bus.type(r.type);
                ImGui::TableNextRow();
                ImGui::PushID(static_cast<int>(r.id));
                ImGui::TableNextColumn();
                if (ImGui::Selectable(std::to_string(r.frame).c_str(), r.id == selectedRecord_,
                                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap))
                    selectedRecord_ = r.id == selectedRecord_ ? 0 : r.id;
                if (i == scrollTo) ImGui::SetScrollHereY(0.5f);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(std::string(shortTypeName(info.layout.name)).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(sourceName(r.source));
                ImGui::TableNextColumn();
                if (!r.dispatched) ImGui::TextDisabled("%s", tr("queued"));
                else if (r.handlers == 0) {
                    ImGui::TextColored(ui::colorVec(ui::Role::Warn), "0");
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("No handler received it (systems that Read<T>() it are not counted)."));
                } else {
                    ImGui::Text("%u", r.handlers);
                }
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(summarize(info.layout, r.data).c_str());
                ImGui::PopID();
            }
        }
        if (autoScroll_ && scrollTo < 0 && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20) ImGui::SetScrollHereY(1.0f);
        scrollToSelection_ = false;
        ImGui::EndTable();
    }

    if (selected) {
        const EventBus::TypeInfo& info = bus.type(selected->type);
        if (ImGui::BeginChild("record", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
            ImGui::TextUnformatted(info.layout.name.c_str());
            ImGui::TextDisabled("%s", trf("frame {}  |  #{} of this type  |  emitted by {}  |  {}", selected->frame, selected->seq,
                                          sourceName(selected->source),
                                          selected->dispatched ? trf("delivered to {} handlers", selected->handlers) : std::string(tr("not delivered yet")))
                                          .c_str());
            if (selected->data.size() == info.layout.size) {
                std::vector<uint8_t> copy = selected->data;  // shown read-only
                context_.componentFields(info.layout, copy.data(), true);
                if (ui::button(tr("Copy to Send"))) {
                    draft_[info.hash] = selected->data;
                    selectedType_ = info.hash;
                }
                ImGui::SameLine();
                if (ui::button(tr("Emit again"))) {
                    bus.emit(selected->type, selected->data.data(), "Editor");
                    bus.dispatch();
                }
            } else {
                ui::hint(tr("(recorded with an older layout of this event)"));
            }
        }
        ImGui::EndChild();
    }
    ImGui::EndTable();
    ImGui::End();
}

}  // namespace me::editor

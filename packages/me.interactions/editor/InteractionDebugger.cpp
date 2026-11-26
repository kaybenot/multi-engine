// The Interaction Debugger (package me.interactions): in play mode, one group's time axes — the server's and every
// player's (its delay and tier) — with the interactions on them (the contact on the server's axis, the moment the judge
// saw it on its own), the players' inputs, the actions' runs; every resolution with its policy, the judge's view and the
// reason; the judges' predictions. A session can be recorded to a file and opened again (Saved/InteractionSessions).
#include "InteractionDebugger.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>

#include <nlohmann/json.hpp>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/editor/Widgets.h"
#include "me/interactions/Interactions.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/PlaySession.h"
#include "me/runtime/Project.h"

#ifdef ME_INTERACTIONS_ACTIONS
#include "me/actions/Actions.h"
#endif

namespace me::editor {

namespace fs = std::filesystem;
using nlohmann::json;
using namespace me::interactions;

namespace {
const char* policyText(uint8_t p) { return p == 0 ? "TargetView" : p == 1 ? "SourceView" : "ServerTime"; }
ImU32 outcomeColor(uint32_t outcome) {
    static const ImU32 colors[] = {IM_COL32(140, 140, 140, 255), IM_COL32(230, 90, 80, 255), IM_COL32(90, 170, 240, 255),
                                   IM_COL32(120, 210, 120, 255), IM_COL32(230, 200, 80, 255), IM_COL32(200, 120, 220, 255)};
    return colors[outcome % std::size(colors)];
}
}  // namespace

InteractionDebugger::InteractionDebugger(EditorContext& context) : context_(context) {}

// ---------------------------------------------------------------- capture

void InteractionDebugger::record() {
    if (!replay_ && recording_ && context_.playSession()) capture();
}

void InteractionDebugger::capture() {
    PlaySession* session = context_.playSession();
    if (!session) return;
    MapInstance* instance = session->server().defaultInstance();
    if (!instance) return;
    const InteractionsServer* server = InteractionsServer::of(*instance);
    Frame f;
    f.now = instance->netNow();
    if (server) {
        const auto& log = server->log();
        for (size_t i = 0; i < log.size(); ++i) {
            const LogEntry& e = log[i];
            if (e.context.id <= lastLogged_) continue;
            Resolution r;
            r.id = e.context.id;
            r.type = e.context.type;
            r.policy = static_cast<uint8_t>(e.context.policy);
            r.source = e.context.source;
            r.target = e.context.target;
            r.judge = e.context.judge;
            r.group = e.context.group;
            r.contact = e.context.contact;
            r.judgeTime = e.context.judgeTime;
            r.resolvedAt = e.resolvedAt;
            r.inputsComplete = e.context.inputsComplete;
            r.sourceInterrupted = e.context.sourceInterrupted;
            r.afterView = e.context.sourceInterruptedAfterView;
            r.outcome = e.result.outcome;
            r.reason = e.result.reason;
#ifdef ME_INTERACTIONS_ACTIONS
            // the judge's own action when it saw the contact (the target's at TargetView): its phase and open windows
            if (auto* actions = actions::ActionsServerSystem::of(*instance)) {
                const EntityId own = r.policy == 0 ? r.target : r.source;
                if (const actions::ActionRecord* run = actions->timeline().at(own, r.judgeTime); run && run->def) {
                    r.phase = r.judgeTime - run->start;
                    const auto& tags = actions::ActionLibrary::instance().tags();
                    for (const actions::ActionTrack& t : run->def->tracks)
                        for (const actions::PhaseRange& range : t.ranges)
                            if (r.phase >= range.begin && r.phase < range.end && t.tagIndex >= 0 && static_cast<size_t>(t.tagIndex) < tags.size())
                                r.windows += std::format("{}{} {:.0f}-{:.0f} ms", r.windows.empty() ? "" : ", ", tags[static_cast<size_t>(t.tagIndex)],
                                                 range.begin * 1e-3, range.end * 1e-3);
                }
            }
#endif
            resolutions_.push_back(r);
            lastLogged_ = std::max(lastLogged_, r.id);
        }
    }
    // the players: their inputs (the server's copy), delays and tiers of the selected group
    for (ClientId c : instance->clients()) {
        PlayerFrame p;
        p.client = c;
        p.tier = static_cast<uint8_t>(instance->viewTier(c, group_));
        p.delay = instance->viewOffset(c, group_, f.now);
        p.lagMs = instance->inputLag(c).ms;
        if (const InputBuffer* in = instance->inputs(c)) {
            p.watermark = in->watermark();
            in->forEachInRange(lastInputTime_ + 1, f.now, [&](const InputEvent& e) {
                if (e.channel < kInputChannelEngine) inputs_.push_back({c, e.time, e.channel});
            });
        }
        f.players.push_back(p);
    }
    lastInputTime_ = f.now;
    // the clients' predictions
    for (int i = 0; i < session->clientCount(); ++i)
        if (const InteractionsClient* ic = InteractionsClient::of(session->client(i))) {
            const auto& s = ic->stats();
            f.predictions.push_back({session->client(i).id(), s.judged, s.predicted, s.matched, s.corrected, s.late});
        }
    frames_.push_back(std::move(f));
    // a few minutes at most
    while (frames_.size() > 60 * 120) frames_.erase(frames_.begin(), frames_.begin() + 600);
    if (resolutions_.size() > 20000) resolutions_.erase(resolutions_.begin(), resolutions_.begin() + 2000);
    if (inputs_.size() > 50000) inputs_.erase(inputs_.begin(), inputs_.begin() + 5000);
}

// ---------------------------------------------------------------- sessions

fs::path InteractionDebugger::sessionFolder() const { return context_.project().root / "Saved" / "InteractionSessions"; }

bool InteractionDebugger::save() {
    json out;
    out["version"] = 1;
    json res = json::array();
    for (const Resolution& r : resolutions_)
        res.push_back({{"id", r.id}, {"type", r.type}, {"policy", r.policy}, {"source", r.source}, {"target", r.target}, {"judge", r.judge},
                       {"group", r.group}, {"contact", r.contact}, {"judgeTime", r.judgeTime}, {"resolvedAt", r.resolvedAt},
                       {"inputsComplete", r.inputsComplete}, {"sourceInterrupted", r.sourceInterrupted}, {"afterView", r.afterView},
                       {"outcome", r.outcome}, {"reason", r.reason}, {"phase", r.phase}, {"windows", r.windows}});
    out["resolutions"] = res;
    json in = json::array();
    for (const InputMark& m : inputs_) in.push_back({m.client, m.time, m.channel});
    out["inputs"] = in;
    json frames = json::array();
    for (const Frame& f : frames_) {
        json players = json::array();
        for (const PlayerFrame& p : f.players) players.push_back({p.client, p.tier, p.delay, p.lagMs, p.watermark});
        frames.push_back({{"now", f.now}, {"players", players}});
    }
    out["frames"] = frames;
    std::error_code ec;
    fs::create_directories(sessionFolder(), ec);
    const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const fs::path file = sessionFolder() / ("session-" + std::to_string(stamp) + ".json");
    std::ofstream f(file);
    if (!f) return false;
    f << out.dump();
    message_ = trf("Saved {}", pathToUtf8(file.filename()));
    return true;
}

bool InteractionDebugger::open(const fs::path& file) {
    std::ifstream f(file);
    const json in = json::parse(f, nullptr, false);
    if (!in.is_object()) return false;
    recording_ = false;
    replay_ = true;
    resolutions_.clear();
    inputs_.clear();
    frames_.clear();
    for (const json& r : in.value("resolutions", json::array())) {
        Resolution x;
        x.id = r.value("id", 0ull);
        x.type = r.value("type", 0u);
        x.policy = r.value("policy", uint8_t{0});
        x.source = r.value("source", 0u);
        x.target = r.value("target", 0u);
        x.judge = r.value("judge", 0u);
        x.group = r.value("group", 0u);
        x.contact = r.value("contact", int64_t{0});
        x.judgeTime = r.value("judgeTime", int64_t{0});
        x.resolvedAt = r.value("resolvedAt", int64_t{0});
        x.inputsComplete = r.value("inputsComplete", true);
        x.sourceInterrupted = r.value("sourceInterrupted", false);
        x.afterView = r.value("afterView", false);
        x.outcome = r.value("outcome", 0u);
        x.reason = r.value("reason", 0u);
        x.phase = r.value("phase", int64_t{-1});
        x.windows = r.value("windows", std::string());
        resolutions_.push_back(x);
    }
    for (const json& m : in.value("inputs", json::array()))
        if (m.is_array() && m.size() == 3) inputs_.push_back({m[0].get<ClientId>(), m[1].get<NetTime>(), m[2].get<uint16_t>()});
    for (const json& fr : in.value("frames", json::array())) {
        Frame x;
        x.now = fr.value("now", int64_t{0});
        for (const json& p : fr.value("players", json::array()))
            if (p.is_array() && p.size() == 5) x.players.push_back({p[0].get<ClientId>(), p[1].get<uint8_t>(), p[2].get<NetTime>(), p[3].get<float>(), p[4].get<NetTime>()});
        frames_.push_back(std::move(x));
    }
    cursor_ = frames_.empty() ? 0 : static_cast<int>(frames_.size()) - 1;
    message_ = trf("Opened {}", pathToUtf8(file.filename()));
    return true;
}

// ---------------------------------------------------------------- the window

void InteractionDebugger::drawWindow(bool& open) {
    if (!ImGui::Begin(windowTitle("Interaction Debugger", "InteractionDebugger").c_str(), &open)) {
        ImGui::End();
        return;
    }
    undoService().bindNone();
    PlaySession* session = context_.playSession();
    // toolbar
    if (ImGui::Checkbox(tr("Record"), &recording_) && recording_) replay_ = false;
    ImGui::SameLine();
    if (ImGui::Button(tr("Clear"))) {
        resolutions_.clear();
        inputs_.clear();
        frames_.clear();
        replay_ = false;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Save session"))) save();
    ImGui::SameLine();
    if (ImGui::BeginCombo("##open", tr("Open session..."))) {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(sessionFolder(), ec))
            if (entry.path().extension() == ".json" && ImGui::Selectable(pathToUtf8(entry.path().filename()).c_str())) this->open(entry.path());
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    {
        UndoService::Ignore ignore;
        ImGui::SliderFloat(tr("Window"), &spanSeconds_, 0.5f, 10.0f, "%.1f s");
    }
    if (!message_.empty()) ImGui::TextDisabled("%s", message_.c_str());
    if (!session && !replay_) {
        ImGui::TextDisabled("%s", tr("Start play mode (package me.interactions on), or open a recorded session."));
        ImGui::End();
        return;
    }
    // the group: one of the instance's
    if (session && !replay_) {
        if (MapInstance* instance = session->server().defaultInstance(); instance && instance->groups()) {
            const auto& groups = instance->groups()->groups();
            std::string label = group_ ? trf("group {}", group_) : std::string(tr("(no group)"));
            if (ImGui::BeginCombo(tr("Group"), label.c_str())) {
                for (const NetGroup& g : groups)
                    if (ImGui::Selectable(trf("group {} ({} members)", g.id, g.members.size()).c_str(), g.id == group_)) group_ = g.id;
                ImGui::EndCombo();
            }
            if (group_ == 0 && !groups.empty()) group_ = groups.front().id;
        }
    }
    if (frames_.empty()) {
        ImGui::TextDisabled("%s", tr("Nothing recorded yet."));
        ImGui::End();
        return;
    }
    if (replay_) {
        UndoService::Ignore ignore;
        ImGui::SliderInt(tr("Replay"), &cursor_, 0, static_cast<int>(frames_.size()) - 1);
    } else {
        cursor_ = static_cast<int>(frames_.size()) - 1;
    }
    drawTimeline(frames_[static_cast<size_t>(std::clamp(cursor_, 0, static_cast<int>(frames_.size()) - 1))]);
    drawTable();
    ImGui::End();
}

void InteractionDebugger::drawTimeline(const Frame& f) {
    // lanes: the server's axis on top, then every player's own clock; time grows to the right, `now` at the edge
    const float laneH = 26.0f, labelW = 190.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = std::max(100.0f, ImGui::GetContentRegionAvail().x - labelW);
    const NetTime span = secondsToNetTime(spanSeconds_);
    const NetTime from = f.now - span;
    auto xOf = [&](NetTime t) { return origin.x + labelW + static_cast<float>(t - from) / static_cast<float>(span) * width; };
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const size_t lanes = 1 + f.players.size();
    dl->AddRectFilled(origin, ImVec2(origin.x + labelW + width, origin.y + laneH * static_cast<float>(lanes)), IM_COL32(28, 28, 32, 255));
    // the server's lane
    dl->AddText(ImVec2(origin.x + 4, origin.y + 5), IM_COL32(220, 220, 220, 255), tr("server"));
    for (const Resolution& r : resolutions_) {
        if (r.contact < from || r.contact > f.now || (group_ && r.group && r.group != group_)) continue;
        const float x = xOf(r.contact);
        dl->AddCircleFilled(ImVec2(x, origin.y + laneH * 0.5f), 4.0f, outcomeColor(r.outcome));
        // to the moment the judge saw it, on its own lane
        for (size_t i = 0; i < f.players.size(); ++i)
            if (f.players[i].client == r.judge && r.judgeTime >= from) {
                const float y = origin.y + laneH * (static_cast<float>(i) + 1.5f);
                dl->AddLine(ImVec2(x, origin.y + laneH * 0.5f), ImVec2(xOf(r.judgeTime), y), IM_COL32(200, 200, 200, 90));
                dl->AddTriangleFilled(ImVec2(xOf(r.judgeTime), y - 6), ImVec2(xOf(r.judgeTime) - 5, y + 4), ImVec2(xOf(r.judgeTime) + 5, y + 4),
                                      outcomeColor(r.outcome));
            }
    }
    // the players' lanes: delay, tier, watermark, inputs
    for (size_t i = 0; i < f.players.size(); ++i) {
        const PlayerFrame& p = f.players[i];
        const float y = origin.y + laneH * static_cast<float>(i + 1);
        dl->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + labelW + width, y), IM_COL32(60, 60, 66, 255));
        const char* tier = p.tier == 1 ? "Engaged" : p.tier == 2 ? "Observing" : "-";
        dl->AddText(ImVec2(origin.x + 4, y + 5), IM_COL32(220, 220, 220, 255),
                    trf("player {}: {} {:.0f} ms, lag {:.0f}", p.client, tier, p.delay * 1e-3, p.lagMs).c_str());
        // what it shows of the group: the server's axis shifted by its delay
        dl->AddRectFilled(ImVec2(xOf(f.now - p.delay), y + 2), ImVec2(xOf(f.now), y + 5), IM_COL32(90, 140, 220, 120));
        if (p.watermark != kNoNetTime && p.watermark >= from) dl->AddLine(ImVec2(xOf(p.watermark), y + 2), ImVec2(xOf(p.watermark), y + laneH - 2), IM_COL32(120, 220, 120, 200), 2.0f);
        for (const InputMark& m : inputs_)
            if (m.client == p.client && m.time >= from && m.time <= f.now)
                dl->AddLine(ImVec2(xOf(m.time), y + laneH - 10), ImVec2(xOf(m.time), y + laneH - 2), IM_COL32(240, 200, 90, 255), 2.0f);
    }
    ImGui::Dummy(ImVec2(labelW + width, laneH * static_cast<float>(lanes) + 4));
    ImGui::TextDisabled("%s", tr("Dots: contacts on the server's axis (colour: outcome); triangles: the moment the judge saw it on its own clock; "
                                 "blue: how far behind it showed the group; green: its inputs' watermark; yellow: its inputs."));
    // predictions per client
    for (const Prediction& p : f.predictions)
        ImGui::Text("%s", trf("player {}: judged {}, predicted {}, matched {}, corrected {}, late {}", p.client, p.judged, p.predicted, p.matched,
                              p.corrected, p.late).c_str());
}

void InteractionDebugger::drawTable() {
    if (!ImGui::BeginTable("##resolutions", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp,
                           ImVec2(0, 0)))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    for (const char* h : {"#", "type", "policy", "source -> target", "judge", "view", "outcome", "why"}) ImGui::TableSetupColumn(tr(h));
    ImGui::TableHeadersRow();
    for (auto it = resolutions_.rbegin(); it != resolutions_.rend(); ++it) {
        const Resolution& r = *it;
        if (group_ && r.group && r.group != group_) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("%llu", static_cast<unsigned long long>(r.id));
        ImGui::TableNextColumn();
        ImGui::Text("%u", r.type);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(policyText(r.policy));
        ImGui::TableNextColumn();
        ImGui::Text("%u -> %u", r.source, r.target);
        ImGui::TableNextColumn();
        if (r.judge) ImGui::Text("%s", trf("player {}", r.judge).c_str());
        else ImGui::TextDisabled("%s", tr("server"));
        ImGui::TableNextColumn();
        ImGui::Text("%s", trf("+{:.0f} ms", (r.judgeTime - r.contact) * 1e-3).c_str());
        ImGui::TableNextColumn();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(outcomeColor(r.outcome)), "%u", r.outcome);
        ImGui::TableNextColumn();
        // "judge: player 2, view time T, phase 34 ms, window_a 0-80 ms -> outcome X (reason)"
        std::string why = r.judge ? trf("judge: player {}, saw it at {:.3f} s (+{:.0f} ms)", r.judge, netTimeToSeconds(r.judgeTime), (r.judgeTime - r.contact) * 1e-3)
                                  : trf("server time {:.3f} s", netTimeToSeconds(r.contact));
        if (r.phase >= 0) why += trf(", phase {:.0f} ms", r.phase * 1e-3);
        if (!r.windows.empty()) why += ", " + r.windows;
        if (!r.inputsComplete) why += tr(", at the limit (inputs missing)");
        if (r.sourceInterrupted) why += r.afterView ? tr(", source interrupted after the contact") : tr(", source interrupted before the contact");
        why += trf(" -> {} (reason {}), waited {:.0f} ms", r.outcome, r.reason, (r.resolvedAt - r.contact) * 1e-3);
        ImGui::TextUnformatted(why.c_str());
    }
    ImGui::EndTable();
}

}  // namespace me::editor

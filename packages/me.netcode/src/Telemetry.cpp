// MapInstance: rate limits and validators of the input stream, and the telemetry of players
// (docs/design/realtime-interactions.md, stage 8). Nothing here runs per tick: the numbers are kept by the input
// buffers and the receive code; this only reads them when asked.
#include <algorithm>
#include <cmath>

#include <nlohmann/json.hpp>

#include "me/replication/MapInstance.h"

namespace me {

void MapInstance::setInputRate(uint16_t channel, float perSecond, float burst) {
    if (channel >= kInputChannelEngine) return;
    burst = std::max(1.0f, burst);
    auto it = std::find_if(channelRates_.begin(), channelRates_.end(), [&](const ChannelRate& c) { return c.channel == channel; });
    if (it != channelRates_.end()) *it = {channel, perSecond, burst};
    else channelRates_.push_back({channel, perSecond, burst});
    for (auto& [id, m] : members_)
        if (m.inputs) m.inputs->setChannelRate(channel, perSecond, burst);
}

bool MapInstance::rejectInput(ClientId client, uint32_t seq) {
    Member* m = member(client);
    if (!m || !m->inputs || !m->inputs->reject(seq)) return false;
    std::erase_if(m->newInputs, [&](const InputEvent& e) { return e.seq == seq; });
    return true;
}

void MapInstance::countJudged(ClientId client, bool atLimit) {
    Member* m = member(client);
    if (!m) return;
    ++m->judged;
    if (atLimit) ++m->judgedAtLimit;
}

bool MapInstance::telemetry(ClientId client, PlayerTelemetry& out) const {
    auto it = members_.find(client);
    if (it == members_.end()) return false;
    const Member& m = it->second;
    out = PlayerTelemetry{};
    out.client = client;
    TransportStats ts;
    if (host_.transportStats(client, ts)) {
        out.rttMs = ts.roundTripMs;
        out.rttJitterMs = ts.jitterMs;
        out.lossPercent = ts.lossPercent;
    }
    out.inputLagMs = m.lag.ms;
    out.inputJitterMs = m.lag.jitterMs;
    if (m.inputs) {
        const InputBuffer::Stats& s = m.inputs->stats();
        out.inputs = s.received;
        out.duplicates = s.duplicates;
        out.gaps = s.gaps;
        out.lostInputs = s.lostEvents;
        out.clamped = s.clamped;
        out.rateLimited = s.rateLimited;
        out.rejected = s.rejected;
        out.maxAheadMs = static_cast<float>(s.maxAhead) * 1e-3f;
        const ClockRateCheck& c = m.inputs->clockRate();
        out.clockRate = c.rate;
        out.fastClockWindows = c.fastWindows;
        out.fastClock = c.suspected;
    }
    out.offsetsLimited = m.offsetsLimited;
    out.judged = m.judged;
    out.judgedAtLimit = m.judgedAtLimit;
    out.commandsHeld = m.commandsHeld;
    out.drivenSteps = m.drivenSteps;
    out.snapshotBudget = m.budget.started() ? m.budget.bytes() : host_.snapshotBudget(client, settings_.snapshotBudgetBytes);
    out.snapshotLossPercent = m.budget.loss() * 100.0f;
    out.entities = static_cast<uint32_t>(m.known.size());
    out.simplified = m.simplifiedCount;
    out.crowdInterval = m.simplifiedCount ? m.crowdInterval : 0;
    out.spawnsWaiting = static_cast<uint32_t>(m.waiting.size());
    return true;
}

void MapInstance::forEachTelemetry(const std::function<void(const PlayerTelemetry&)>& f) const {
    PlayerTelemetry t;
    for (const auto& [id, m] : members_)
        if (telemetry(id, t)) f(t);
}

nlohmann::json MapInstance::telemetryJson() const {
    using nlohmann::json;
    json players = json::array();
    std::vector<float> rtt, lag;
    uint64_t clamped = 0, rateLimited = 0, rejected = 0, offsetsLimited = 0, gaps = 0, judged = 0, atLimit = 0, held = 0;
    json suspects = json::array();
    forEachTelemetry([&](const PlayerTelemetry& t) {
        players.push_back({{"client", t.client},
                           {"rttMs", t.rttMs},
                           {"rttJitterMs", t.rttJitterMs},
                           {"lossPercent", t.lossPercent},
                           {"inputLagMs", t.inputLagMs},
                           {"inputJitterMs", t.inputJitterMs},
                           {"inputs", t.inputs},
                           {"duplicates", t.duplicates},
                           {"gaps", t.gaps},
                           {"lostInputs", t.lostInputs},
                           {"clamped", t.clamped},
                           {"rateLimited", t.rateLimited},
                           {"rejected", t.rejected},
                           {"offsetsLimited", t.offsetsLimited},
                           {"clockRate", std::round(t.clockRate * 10000.0) / 10000.0},
                           {"fastClockWindows", t.fastClockWindows},
                           {"fastClock", t.fastClock},
                           {"maxAheadMs", t.maxAheadMs},
                           {"judged", t.judged},
                           {"judgedAtLimit", t.judgedAtLimit},
                           {"commandsHeld", t.commandsHeld},
                           {"drivenSteps", t.drivenSteps},
                           {"snapshotBudget", t.snapshotBudget},
                           {"snapshotLossPercent", t.snapshotLossPercent},
                           {"entities", t.entities},
                           {"simplified", t.simplified},
                           {"crowdInterval", t.crowdInterval},
                           {"spawnsWaiting", t.spawnsWaiting}});
        if (t.rttMs > 0.0f) rtt.push_back(t.rttMs);
        if (t.inputs > 0) lag.push_back(t.inputLagMs);
        clamped += t.clamped;
        rateLimited += t.rateLimited;
        rejected += t.rejected;
        offsetsLimited += t.offsetsLimited;
        gaps += t.gaps;
        judged += t.judged;
        atLimit += t.judgedAtLimit;
        held += t.commandsHeld;
        if (t.fastClock || t.offsetsLimited > 0 || t.rejected > 0) suspects.push_back(t.client);
    });
    auto summary = [](std::vector<float>& v) {
        if (v.empty()) return json{{"mean", 0}, {"p95", 0}, {"max", 0}};
        std::sort(v.begin(), v.end());
        double sum = 0.0;
        for (float x : v) sum += x;
        const size_t p95 = std::min(v.size() - 1, static_cast<size_t>(std::ceil(0.95 * static_cast<double>(v.size()))) - 1);
        return json{{"mean", sum / static_cast<double>(v.size())}, {"p95", v[p95]}, {"max", v.back()}};
    };
    return {{"instance", name()},
            {"tick", tick_},
            {"players", std::move(players)},
            {"aggregate",
             {{"players", members_.size()},
              {"rttMs", summary(rtt)},
              {"inputLagMs", summary(lag)},
              {"clamped", clamped},
              {"rateLimited", rateLimited},
              {"rejected", rejected},
              {"offsetsLimited", offsetsLimited},
              {"gaps", gaps},
              {"judged", judged},
              {"judgedAtLimit", atLimit},
              {"commandsHeld", held},
              {"suspects", std::move(suspects)}}}};
}

}  // namespace me

#include "me/netcode/NetworkSettings.h"

#include <algorithm>
#include <cmath>
#include <fstream>

#include "me/core/Json.h"
#include "me/replication/ClientHost.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/ProjectSettings.h"
#include "me/world/Builtins.h"

namespace me {
using nlohmann::json;

namespace {
// Not a judgement about games: network time counts microseconds, and a tick must be many of them.
constexpr uint32_t kMaxTickRate = 10000;
}  // namespace

const char* localServerLoopName(LocalServerLoop loop) {
    switch (loop) {
        case LocalServerLoop::Thread: return "thread";
        case LocalServerLoop::AfterCommands: return "afterCommands";
        default: return "frame";
    }
}

bool localServerLoopFromName(std::string_view name, LocalServerLoop& out) {
    if (name == "frame") out = LocalServerLoop::Frame;
    else if (name == "thread") out = LocalServerLoop::Thread;
    else if (name == "afterCommands") out = LocalServerLoop::AfterCommands;
    else return false;
    return true;
}

json NetworkSettings::write() const {
    json priorities = json::object();
    for (const auto& [component, priority] : crowd.priorities) priorities[component] = priority;
    return {{"port", port},
            {"tickRate", tickRate},
            {"interestRadius", interestRadius},
            {"positionRange", positionRange},
            {"positionPrecision", positionPrecision},
            {"maxClients", maxClients},
            {"snapshotBudgetBytes", snapshotBudgetBytes},
            {"adaptiveBudget",
             {{"enabled", adaptiveBudget.enabled},
              {"minKilobytesPerSecond", adaptiveBudget.minKilobytesPerSecond},
              {"maxKilobytesPerSecond", adaptiveBudget.maxKilobytesPerSecond}}},
            {"interpolationDelay", interpolationDelay},
            {"sleepCells", sleepCells},
            {"simulationCellSize", simulationCellSize},
            {"sleepDelay", sleepDelay},
            {"farTickInterval", farTickInterval},
            {"instanceThreads", instanceThreads},
            {"emptyInstanceTickInterval", emptyInstanceTickInterval},
            {"helloTimeout", helloTimeout},
            {"authTimeout", authTimeout},
            {"maxPendingConnections", maxPendingConnections},
            {"realtime",
             {{"enabled", realtime.enabled},
              {"inputSendRate", realtime.inputSendRate},
              {"maxInputAgeMs", realtime.maxInputAgeMs},
              {"inputFutureMs", realtime.inputFutureMs},
              {"inputRatePerSecond", realtime.inputRatePerSecond},
              {"inputRateBurst", realtime.inputRateBurst},
              {"commandsWaitForInputs", realtime.commandsWaitForInputs}}},
            {"security",
             {{"rpcsPerSecond", security.rpcsPerSecond},
              {"rpcBurst", security.rpcBurst},
              {"kilobytesPerSecond", security.kilobytesPerSecond},
              {"maxStrikes", security.maxStrikes},
              {"maxConnectionsPerAddress", security.maxConnectionsPerAddress},
              {"maxMessageKilobytes", security.maxMessageKilobytes},
              {"encryption", security.encryption},
              {"maxRewindMs", security.maxRewindMs}}},
            {"crowd",
             {{"deltaCompression", crowd.deltaCompression},
              {"fullRateDistance", crowd.fullRateDistance},
              {"farSendInterval", crowd.farSendInterval},
              {"priorities", priorities},
              {"simplifyDistance", crowd.simplifyDistance},
              {"simplifiedInterval", crowd.simplifiedInterval},
              {"simplifiedPrecision", crowd.simplifiedPrecision},
              {"lookComponents", crowd.lookComponents}}},
            {"spawns",
             {{"spread", spawns.spread},
              {"startKilobytesPerSecond", spawns.startKilobytesPerSecond},
              {"maxKilobytesPerSecond", spawns.maxKilobytesPerSecond}}},
            {"local",
             {{"tickRate", local.tickRate},
              {"maxFriends", local.maxFriends},
              {"interpolationTicks", local.interpolationTicks},
              {"snapshotBudgetBytes", local.snapshotBudgetBytes},
              {"mapPort", local.mapPort},
              {"serverLoop", localServerLoopName(local.serverLoop)},
              {"rendezvous", local.rendezvous},
              {"relay", local.relay}}},
            {"webSocket", {{"enabled", webSocket.enabled}, {"port", webSocket.port}, {"allowedOrigins", webSocket.allowedOrigins}}}};
}

void NetworkSettings::read(const json& j) {
    jsonRead(j, "port", port);
    jsonRead(j, "tickRate", tickRate);
    jsonRead(j, "interestRadius", interestRadius);
    jsonRead(j, "positionRange", positionRange);
    jsonRead(j, "positionPrecision", positionPrecision);
    jsonRead(j, "maxClients", maxClients);
    jsonRead(j, "snapshotBudgetBytes", snapshotBudgetBytes);
    jsonRead(j, "interpolationDelay", interpolationDelay);
    jsonRead(j, "sleepCells", sleepCells);
    jsonRead(j, "simulationCellSize", simulationCellSize);
    jsonRead(j, "sleepDelay", sleepDelay);
    jsonRead(j, "farTickInterval", farTickInterval);
    jsonRead(j, "instanceThreads", instanceThreads);
    jsonRead(j, "emptyInstanceTickInterval", emptyInstanceTickInterval);
    jsonRead(j, "helloTimeout", helloTimeout);
    jsonRead(j, "authTimeout", authTimeout);
    jsonRead(j, "maxPendingConnections", maxPendingConnections);
    if (auto it = j.find("realtime"); it != j.end() && it->is_object()) {
        jsonRead(*it, "enabled", realtime.enabled);
        jsonRead(*it, "inputSendRate", realtime.inputSendRate);
        jsonRead(*it, "maxInputAgeMs", realtime.maxInputAgeMs);
        jsonRead(*it, "inputFutureMs", realtime.inputFutureMs);
        jsonRead(*it, "inputRatePerSecond", realtime.inputRatePerSecond);
        jsonRead(*it, "inputRateBurst", realtime.inputRateBurst);
        jsonRead(*it, "commandsWaitForInputs", realtime.commandsWaitForInputs);
    }
    realtime.inputSendRate = std::max(1.0f, realtime.inputSendRate);
    realtime.maxInputAgeMs = std::max(1.0f, realtime.maxInputAgeMs);
    realtime.inputFutureMs = std::max(0.0f, realtime.inputFutureMs);
    realtime.inputRatePerSecond = std::max(0.0f, realtime.inputRatePerSecond);
    realtime.inputRateBurst = std::max(1.0f, realtime.inputRateBurst);
    if (auto it = j.find("security"); it != j.end() && it->is_object()) {
        jsonRead(*it, "rpcsPerSecond", security.rpcsPerSecond);
        jsonRead(*it, "rpcBurst", security.rpcBurst);
        jsonRead(*it, "kilobytesPerSecond", security.kilobytesPerSecond);
        jsonRead(*it, "maxStrikes", security.maxStrikes);
        jsonRead(*it, "maxConnectionsPerAddress", security.maxConnectionsPerAddress);
        jsonRead(*it, "maxMessageKilobytes", security.maxMessageKilobytes);
        jsonRead(*it, "encryption", security.encryption);
        jsonRead(*it, "maxRewindMs", security.maxRewindMs);
    }
    security.maxRewindMs = std::max(0.0f, security.maxRewindMs);
    security.rpcsPerSecond = std::max(0.0f, security.rpcsPerSecond);
    security.rpcBurst = std::max(1.0f, security.rpcBurst);
    security.kilobytesPerSecond = std::max(0.0f, security.kilobytesPerSecond);
    security.maxStrikes = std::max(0.0f, security.maxStrikes);
    security.maxMessageKilobytes = std::max<uint32_t>(1, security.maxMessageKilobytes);
    if (auto it = j.find("adaptiveBudget"); it != j.end() && it->is_object()) {
        jsonRead(*it, "enabled", adaptiveBudget.enabled);
        jsonRead(*it, "minKilobytesPerSecond", adaptiveBudget.minKilobytesPerSecond);
        jsonRead(*it, "maxKilobytesPerSecond", adaptiveBudget.maxKilobytesPerSecond);
    }
    adaptiveBudget.minKilobytesPerSecond = std::max(0.0f, adaptiveBudget.minKilobytesPerSecond);
    adaptiveBudget.maxKilobytesPerSecond = std::max(0.0f, adaptiveBudget.maxKilobytesPerSecond);
    if (auto it = j.find("crowd"); it != j.end() && it->is_object()) {
        jsonRead(*it, "simplifyDistance", crowd.simplifyDistance);
        jsonRead(*it, "simplifiedInterval", crowd.simplifiedInterval);
        jsonRead(*it, "simplifiedPrecision", crowd.simplifiedPrecision);
        if (auto look = it->find("lookComponents"); look != it->end() && look->is_array()) {
            crowd.lookComponents.clear();
            for (const json& name : *look)
                if (name.is_string() && !name.get<std::string>().empty()) crowd.lookComponents.push_back(name.get<std::string>());
        }
        jsonRead(*it, "deltaCompression", crowd.deltaCompression);
        jsonRead(*it, "fullRateDistance", crowd.fullRateDistance);
        jsonRead(*it, "farSendInterval", crowd.farSendInterval);
        if (auto p = it->find("priorities"); p != it->end() && p->is_object()) {
            crowd.priorities.clear();
            for (auto e = p->begin(); e != p->end(); ++e)
                if (e->is_number() && !e.key().empty()) crowd.priorities.emplace_back(e.key(), e->get<float>());
        }
    }
    crowd.fullRateDistance = std::max(0.0f, crowd.fullRateDistance);
    crowd.farSendInterval = std::max<uint32_t>(1, crowd.farSendInterval);
    crowd.simplifyDistance = std::max(0.0f, crowd.simplifyDistance);
    crowd.simplifiedInterval = std::max<uint32_t>(1, crowd.simplifiedInterval);
    crowd.simplifiedPrecision = std::max(0.001f, crowd.simplifiedPrecision);
    for (auto& [component, priority] : crowd.priorities) priority = std::isfinite(priority) ? std::max(priority, 0.0001f) : 1.0f;
    if (auto it = j.find("spawns"); it != j.end() && it->is_object()) {
        jsonRead(*it, "spread", spawns.spread);
        jsonRead(*it, "startKilobytesPerSecond", spawns.startKilobytesPerSecond);
        jsonRead(*it, "maxKilobytesPerSecond", spawns.maxKilobytesPerSecond);
    }
    spawns.startKilobytesPerSecond = std::max(1.0f, spawns.startKilobytesPerSecond);
    spawns.maxKilobytesPerSecond = std::max(0.0f, spawns.maxKilobytesPerSecond);
    if (auto it = j.find("local"); it != j.end() && it->is_object()) {
        jsonRead(*it, "tickRate", local.tickRate);
        jsonRead(*it, "maxFriends", local.maxFriends);
        jsonRead(*it, "interpolationTicks", local.interpolationTicks);
        jsonRead(*it, "snapshotBudgetBytes", local.snapshotBudgetBytes);
        jsonRead(*it, "mapPort", local.mapPort);
        if (auto loop = it->find("serverLoop"); loop != it->end() && loop->is_string())
            localServerLoopFromName(loop->get<std::string>(), local.serverLoop);  // an unknown name keeps the default
        jsonRead(*it, "rendezvous", local.rendezvous);
        jsonRead(*it, "relay", local.relay);
    }
    if (auto it = j.find("webSocket"); it != j.end() && it->is_object()) {
        jsonRead(*it, "enabled", webSocket.enabled);
        jsonRead(*it, "port", webSocket.port);
        webSocket.allowedOrigins.clear();
        if (auto o = it->find("allowedOrigins"); o != it->end() && o->is_array())
            for (const json& origin : *o)
                if (origin.is_string() && !origin.get<std::string>().empty()) webSocket.allowedOrigins.push_back(origin.get<std::string>());
    }
    if (webSocket.port == 0) webSocket.port = 7778;
    local.tickRate = std::clamp<uint32_t>(local.tickRate, 1, kMaxTickRate);
    local.interpolationTicks = std::max(0.0f, local.interpolationTicks);
    if (local.snapshotBudgetBytes != 0) local.snapshotBudgetBytes = std::max<uint32_t>(200, local.snapshotBudgetBytes);
    if (port == 0) port = 7777;
    tickRate = std::clamp<uint32_t>(tickRate, 1, kMaxTickRate);
    interestRadius = std::max(1.0f, interestRadius);
    positionRange = std::max(1.0f, positionRange);
    positionPrecision = std::max(0.00001f, positionPrecision);
    maxClients = std::max<uint32_t>(1, maxClients);
    if (snapshotBudgetBytes != 0) snapshotBudgetBytes = std::max<uint32_t>(200, snapshotBudgetBytes);
    interpolationDelay = std::max(0.0f, interpolationDelay);
    simulationCellSize = std::max(1.0f, simulationCellSize);
    sleepDelay = std::max(0.0f, sleepDelay);
    farTickInterval = std::max<uint32_t>(1, farTickInterval);
    emptyInstanceTickInterval = std::max<uint32_t>(1, emptyInstanceTickInterval);
    helloTimeout = std::max(1.0f, helloTimeout);
    authTimeout = std::max(1.0f, authTimeout);
    maxPendingConnections = std::max<uint32_t>(1, maxPendingConnections);
}

json PredictionSettings::write() const {
    return {{"enabled", enabled},
            {"correctionThreshold", correctionThreshold},
            {"correctionSmoothing", correctionSmoothing},
            {"snapDistance", snapDistance}};
}

void PredictionSettings::read(const json& j) {
    jsonRead(j, "enabled", enabled);
    jsonRead(j, "correctionThreshold", correctionThreshold);
    jsonRead(j, "correctionSmoothing", correctionSmoothing);
    jsonRead(j, "snapDistance", snapDistance);
    correctionThreshold = std::max(0.0f, correctionThreshold);
    correctionSmoothing = std::max(0.0f, correctionSmoothing);
    snapDistance = std::max(0.0f, snapDistance);
}

namespace {
// How far the player of a local game stays behind its server: none when the server ticks right after their
// commands (they draw the newest tick), otherwise Local > interpolation ticks.
float localInterpolationDelay(const NetworkSettings& network) {
    if (network.local.serverLoop == LocalServerLoop::AfterCommands) return 0.0f;
    return network.local.interpolationTicks / static_cast<float>(network.local.tickRate);
}
}  // namespace

ServerSettings serverSettings(const ProjectSettings& settings, bool local) {
    const NetworkSettings& network = settings.get<NetworkSettings>();
    ServerSettings s;
    s.tickRate = local ? network.local.tickRate : network.tickRate;
    s.interestRadius = network.interestRadius;
    // a local game: the player in memory and the friends of host co-op
    s.maxClients = !local ? network.maxClients : network.local.maxFriends == 0 ? UINT32_MAX : std::max(network.local.maxFriends, network.local.maxFriends + 1);
    s.snapshotBudgetBytes = local ? network.local.snapshotBudgetBytes : network.snapshotBudgetBytes;
    s.simulation.sleep = network.sleepCells;
    s.simulation.cellSize = network.simulationCellSize;
    s.simulation.sleepDelay = network.sleepDelay;
    s.simulation.farTickInterval = network.farTickInterval;
    s.instanceThreads = network.instanceThreads;
    s.emptyTickInterval = network.emptyInstanceTickInterval;
    s.helloTimeout = network.helloTimeout;
    s.authTimeout = network.authTimeout;
    s.maxPendingConnections = network.maxPendingConnections;
    s.maxInputAgeMs = network.realtime.maxInputAgeMs;
    s.inputFutureMs = network.realtime.inputFutureMs;
    s.inputRatePerSecond = network.realtime.inputRatePerSecond;
    s.inputRateBurst = network.realtime.inputRateBurst;
    s.commandsWaitForInputs = network.realtime.commandsWaitForInputs;
    s.crowd.deltaCompression = network.crowd.deltaCompression;
    s.crowd.fullRateDistance = network.crowd.fullRateDistance;
    s.crowd.farSendInterval = network.crowd.farSendInterval;
    s.crowd.priorities = network.crowd.priorities;
    s.crowd.simplifyDistance = network.crowd.simplifyDistance;
    s.crowd.simplifiedInterval = network.crowd.simplifiedInterval;
    s.crowd.simplifiedPrecision = network.crowd.simplifiedPrecision;
    s.crowd.lookComponents = network.crowd.lookComponents;
    s.adaptiveBudget = {network.adaptiveBudget.enabled, network.adaptiveBudget.minKilobytesPerSecond, network.adaptiveBudget.maxKilobytesPerSecond};
    s.spawns = {network.spawns.spread, network.spawns.startKilobytesPerSecond, network.spawns.maxKilobytesPerSecond};
    s.limits.rpcsPerSecond = network.security.rpcsPerSecond;
    s.limits.rpcBurst = network.security.rpcBurst;
    s.limits.bytesPerSecond = network.security.kilobytesPerSecond * 1024.0f;
    s.limits.bytesBurst = std::max(64.0f * 1024.0f, s.limits.bytesPerSecond * 4.0f);  // a few seconds' worth
    s.limits.maxStrikes = network.security.maxStrikes;
    s.lagCompensation.interpolationDelay = local ? localInterpolationDelay(network) : network.interpolationDelay;
    s.lagCompensation.maxRewindMs = network.security.maxRewindMs;
    const LoadingScreenSettings& loading = settings.player.loadingScreen;
    s.loadingAnswerTimeout = loading.answerTimeout;
    s.loadingTimeout = loading.loadingTimeout;
    s.workTickShare = loading.tickShare;
    return s;
}

PositionEncoding positionEncoding(const ProjectSettings& settings) {
    const NetworkSettings& network = settings.get<NetworkSettings>();
    return {network.positionRange, network.positionPrecision};
}

ClientSettings clientSettings(const ProjectSettings& settings, bool local) {
    const NetworkSettings& network = settings.get<NetworkSettings>();
    const PredictionSettings& prediction = settings.get<PredictionSettings>();
    ClientSettings c;
    c.interpolationDelay = local ? localInterpolationDelay(network) : network.interpolationDelay;
    c.predictCharacter = prediction.enabled;
    c.correctionThreshold = prediction.correctionThreshold;
    c.correctionSmoothing = prediction.correctionSmoothing;
    c.snapDistance = prediction.snapDistance;
    c.realtime = network.realtime.enabled;
    c.inputSendRate = network.realtime.inputSendRate;
    return c;
}

// ---------------------------------------------------------------- client.json / server.json

void parseHostPort(const std::string& text, std::string& host, uint16_t& port) {
    std::string name = text, number;
    if (const auto close = text.find(']'); text.starts_with("[") && close != std::string::npos) {  // [IPv6] or [IPv6]:port
        name = text.substr(1, close - 1);
        if (text.size() > close + 1 && text[close + 1] == ':') number = text.substr(close + 2);
    } else if (const auto colon = text.rfind(':'); colon != std::string::npos && text.find(':') == colon) {  // two colons: an IPv6 address alone
        name = text.substr(0, colon);
        number = text.substr(colon + 1);
    }
    if (!name.empty()) host = name;
    const int p = std::atoi(number.c_str());
    if (p > 0 && p < 65536) port = static_cast<uint16_t>(p);
}

std::string formatHostPort(const std::string& host, uint16_t port) {
    const bool v6 = host.find(':') != std::string::npos;
    return (v6 ? "[" + host + "]" : host) + ":" + std::to_string(port);
}

std::string takeServerKey(std::string& address) {
    const auto hash = address.find('#');
    if (hash == std::string::npos) return {};
    std::string key = address.substr(hash + 1);
    address.resize(hash);
    return key;
}

namespace {
bool readObject(const std::filesystem::path& file, json& out, std::string* error) {
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return false;
    std::ifstream in(file);
    out = json::parse(in, nullptr, false, true);  // comments allowed: people edit these files
    if (!out.is_object()) {
        if (error) *error = file.filename().string() + ": not a JSON object";
        return false;
    }
    return true;
}
}  // namespace

bool readClientConnectionFile(const std::filesystem::path& file, ClientConnectionFile& inOut, std::string* error) {
    json j;
    if (!readObject(file, j, error)) return false;
    ClientConnectionFile c = inOut;
    if (j.contains("server") && j["server"].is_string()) {
        std::string address = j["server"].get<std::string>();
        if (std::string key = takeServerKey(address); !key.empty()) c.serverKey = key;
        parseHostPort(address, c.host, c.port);
    }
    if (j.contains("serverKey") && j["serverKey"].is_string()) c.serverKey = j["serverKey"].get<std::string>();
    inOut = c;
    return true;
}

bool readServerListenFile(const std::filesystem::path& file, ServerListenFile& inOut, std::string* error) {
    json j;
    if (!readObject(file, j, error)) return false;
    ServerListenFile s = inOut;
    if (j.contains("port") && j["port"].is_number_integer()) {
        const int p = j["port"].get<int>();
        if (p > 0 && p < 65536) s.port = static_cast<uint16_t>(p);
    }
    if (j.contains("bind") && j["bind"].is_string()) s.bind = j["bind"].get<std::string>();
    if (s.bind == "0.0.0.0" || s.bind == "::" || s.bind == "*") s.bind.clear();
    inOut = s;
    return true;
}

json clientConnectionJson(const ClientConnectionFile& c) {
    json j{{"server", formatHostPort(c.host, c.port)}};
    if (!c.serverKey.empty()) j["serverKey"] = c.serverKey;
    return j;
}

json serverListenJson(const ServerListenFile& s) { return {{"port", s.port}, {"bind", s.bind.empty() ? std::string("0.0.0.0") : s.bind}}; }

}  // namespace me

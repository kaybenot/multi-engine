#include "me/netcode/NetworkSettings.h"

#include <algorithm>

#include "me/core/Json.h"
#include "me/replication/ClientHost.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/ProjectSettings.h"

namespace me {
using nlohmann::json;

json NetworkSettings::write() const {
    return {{"port", port},
            {"tickRate", tickRate},
            {"interestRadius", interestRadius},
            {"maxClients", maxClients},
            {"snapshotBudgetBytes", snapshotBudgetBytes},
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
            {"local", {{"tickRate", local.tickRate}, {"interpolationTicks", local.interpolationTicks}, {"snapshotBudgetBytes", local.snapshotBudgetBytes}}}};
}

void NetworkSettings::read(const json& j) {
    jsonRead(j, "port", port);
    jsonRead(j, "tickRate", tickRate);
    jsonRead(j, "interestRadius", interestRadius);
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
    if (auto it = j.find("local"); it != j.end() && it->is_object()) {
        jsonRead(*it, "tickRate", local.tickRate);
        jsonRead(*it, "interpolationTicks", local.interpolationTicks);
        jsonRead(*it, "snapshotBudgetBytes", local.snapshotBudgetBytes);
    }
    local.tickRate = std::clamp<uint32_t>(local.tickRate, 1, 240);
    local.interpolationTicks = std::clamp(local.interpolationTicks, 0.0f, 20.0f);
    if (local.snapshotBudgetBytes != 0) local.snapshotBudgetBytes = std::clamp<uint32_t>(local.snapshotBudgetBytes, 200, 1u << 24);
    if (port == 0) port = 7777;
    tickRate = std::clamp<uint32_t>(tickRate, 1, 240);
    interestRadius = std::max(1.0f, interestRadius);
    maxClients = std::max<uint32_t>(1, maxClients);
    snapshotBudgetBytes = std::clamp<uint32_t>(snapshotBudgetBytes, 200, 60000);
    interpolationDelay = std::clamp(interpolationDelay, 0.0f, 1.0f);
    simulationCellSize = std::clamp(simulationCellSize, 8.0f, 4096.0f);
    sleepDelay = std::clamp(sleepDelay, 0.0f, 3600.0f);
    farTickInterval = std::clamp<uint32_t>(farTickInterval, 1, 600);
    instanceThreads = std::min<uint32_t>(instanceThreads, 256);
    emptyInstanceTickInterval = std::clamp<uint32_t>(emptyInstanceTickInterval, 1, 600);
    helloTimeout = std::clamp(helloTimeout, 1.0f, 600.0f);
    authTimeout = std::clamp(authTimeout, 1.0f, 600.0f);
    maxPendingConnections = std::clamp<uint32_t>(maxPendingConnections, 1, 100000);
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

ServerSettings serverSettings(const ProjectSettings& settings, bool local) {
    const NetworkSettings& network = settings.get<NetworkSettings>();
    ServerSettings s;
    s.tickRate = local ? network.local.tickRate : network.tickRate;
    s.interestRadius = network.interestRadius;
    s.maxClients = network.maxClients;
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
    return s;
}

ClientSettings clientSettings(const ProjectSettings& settings, bool local) {
    const NetworkSettings& network = settings.get<NetworkSettings>();
    const PredictionSettings& prediction = settings.get<PredictionSettings>();
    ClientSettings c;
    c.interpolationDelay = local ? network.local.interpolationTicks / static_cast<float>(network.local.tickRate) : network.interpolationDelay;
    c.predictCharacter = prediction.enabled;
    c.correctionThreshold = prediction.correctionThreshold;
    c.correctionSmoothing = prediction.correctionSmoothing;
    c.snapDistance = prediction.snapDistance;
    return c;
}

}  // namespace me

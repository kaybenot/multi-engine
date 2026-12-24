// MapInstance: the budget of a player that follows its connection, and far members of crowds sent simplified
// (docs/design/crowd-replication.md, sections 8 and 9). The rest of the replication is in MapInstance.cpp.
#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "me/netcode/NetComponents.h"
#include "me/replication/MapInstance.h"
#include "me/world/Builtins.h"

namespace me {

uint32_t MapInstance::budgetOf(Member& m, size_t reliableBytes) {
    const uint32_t start = host_.snapshotBudget(m.id, settings_.snapshotBudgetBytes);
    const ServerSettings::Adaptive& adaptive = settings_.adaptiveBudget;
    if (start == 0 || !adaptive.enabled) {
        m.budget.reset();
        return start;
    }
    if (!m.budget.started()) {
        const float ticks = static_cast<float>(settings_.tickRate);
        auto perTick = [&](float kilobytes) { return static_cast<uint32_t>(std::clamp(kilobytes * 1024.0f / ticks, 0.0f, 4e9f)); };
        AdaptiveBudget::Limits limits;
        limits.tickRate = settings_.tickRate;
        // a budget set by hand outside the range widens it
        limits.minBytes = std::min(start, std::max<uint32_t>(200, perTick(adaptive.minKilobytesPerSecond)));
        limits.maxBytes = adaptive.maxKilobytesPerSecond > 0.0f ? std::max(start, perTick(adaptive.maxKilobytesPerSecond)) : 0;
        m.budget.start(start, limits);
    }
    m.budget.update(tick_);
    // spawns and other reliable state of this tick take the same way: they leave less for the snapshot
    const uint32_t bytes = m.budget.bytes();
    return bytes - static_cast<uint32_t>(std::min<size_t>(reliableBytes, bytes / 2));
}

bool MapInstance::simplifiedFor(const Member& m, EntityId e, float distSq, bool now) const {
    if (crowdMemberId_ == kInvalidComponent) return false;
    const auto* member = static_cast<const CrowdMember*>(world_.get(crowdMemberId_, e));
    if (!member) return false;
    const float distance = member->distance > 0.0f ? member->distance : settings_.crowd.simplifyDistance;
    if (!(distance > 0.0f)) return false;
    const float border = now ? distance : distance * 1.1f;  // not back and forth for somebody walking along the border
    if (distSq <= border * border || !world_.has(transformId_, e)) return false;
    // the player's own, what lag compensation rewinds and what a group shows closely: in full
    if (world_.owner(e) == m.id) return false;
    if (historyShapeId_ != kInvalidComponent && world_.has(historyShapeId_, e)) return false;
    return !groups_ || groups_->groupOf(e) == 0;
}

void MapInstance::crowdDue(const Member& m, EntityId e, EntityView& view, float distSq, std::vector<CrowdDue>& due) const {
    const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
    const float precision = settings_.crowd.simplifiedPrecision;
    // the client has it (and nothing newer is on its way)
    if (view.crowdHas && view.crowdLast == view.crowdAcked && proto::crowdPoseHolds(view.crowdAcked, t->position, t->rotation, precision)) return;
    const Tick waited = tick_ - view.crowdSent;
    // Just simplified: the client shows it further and further back until it is an interval behind; its places come
    // less and less often meanwhile, so there is always a next one to go to.
    uint32_t interval = m.crowdInterval;
    if (view.simplifiedSince != 0) interval = std::min<uint32_t>(interval, 2 + (tick_ - view.simplifiedSince) / 3);
    const proto::CrowdPose pose = proto::crowdPose(t->position, t->rotation, precision);
    if (waited < interval) {
        // Everybody in a cell goes in the same tick (short gaps between entity numbers), every cell in its own.
        const proto::CrowdCell cell = proto::crowdCell(pose);
        const uint64_t phase = static_cast<uint64_t>(cell.x) * 73856093u ^ static_cast<uint64_t>(cell.z) * 19349663u;
        if ((tick_ + static_cast<uint32_t>(phase % m.crowdInterval)) % m.crowdInterval != 0) return;
    }
    due.push_back({e, &view, pose, distSq});
}

std::vector<MapInstance::CrowdSheet> MapInstance::makeCrowdSheets(std::vector<CrowdDue>& due) const {
    std::vector<CrowdSheet> sheets;
    if (due.empty()) return sheets;
    std::sort(due.begin(), due.end(), [](const CrowdDue& a, const CrowdDue& b) {
        const proto::CrowdCell ca = proto::crowdCell(a.pose), cb = proto::crowdCell(b.pose);
        if (ca.x != cb.x) return ca.x < cb.x;
        if (ca.z != cb.z) return ca.z < cb.z;
        return a.entity < b.entity;
    });
    for (const CrowdDue& d : due) {
        if (sheets.empty() || sheets.back().members.size() >= proto::kCrowdSheetMembers ||
            !(proto::crowdCell(sheets.back().members.front().pose) == proto::crowdCell(d.pose))) {
            sheets.emplace_back();
            sheets.back().distSq = d.distSq;
        }
        CrowdSheet& s = sheets.back();
        s.members.push_back({d.entity, d.pose});
        s.views.push_back(d.view);
        s.waited = std::max(s.waited, tick_ - d.view->crowdSent);
        s.distSq = std::min(s.distSq, d.distSq);
    }
    for (CrowdSheet& s : sheets) proto::writeCrowdSheet(s.bits, s.members);
    std::sort(sheets.begin(), sheets.end(), [](const CrowdSheet& a, const CrowdSheet& b) {
        return a.waited != b.waited ? a.waited > b.waited : a.distSq < b.distSq;
    });
    return sheets;
}

}  // namespace me

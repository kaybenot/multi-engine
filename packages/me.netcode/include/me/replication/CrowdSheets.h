#pragma once
// Far members of a crowd in one record per place instead of one per entity (docs/design/crowd-replication.md, section 9).
#include <cstdint>
#include <functional>
#include <vector>

#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/net/BitStream.h"

namespace me::proto {

// A pose in whole steps of the crowd's precision: positions from the world's origin (any distance), the heading in
// 1 / 2^kCrowdYawBits turns. Both sides compute the same position from it.
struct CrowdPose {
    int64_t x = 0, y = 0, z = 0;
    uint32_t yaw = 0;
    bool operator==(const CrowdPose&) const = default;
};
inline constexpr int kCrowdCellBits = 8;  // a sheet covers 2^8 x 2^8 steps on the ground (25.6 m at 0.1 m)
inline constexpr int kCrowdYawBits = 6;
inline constexpr size_t kCrowdSheetMembers = 64;  // more in one place: several sheets, so a small budget sends some

CrowdPose crowdPose(const WorldPosition& position, const Quat& rotation, float precision);
WorldPosition crowdPosition(const CrowdPose& p, float precision);
Quat crowdRotation(const CrowdPose& p);
// Whether the pose a client has still stands for this one: within 3/4 of a step and of a heading step. (Rounding alone
// would flip back and forth for somebody who stands on the border of two steps.)
bool crowdPoseHolds(const CrowdPose& has, const WorldPosition& position, const Quat& rotation, float precision);

struct CrowdCell {
    int64_t x = 0, z = 0;
    bool operator==(const CrowdCell&) const = default;
};
inline CrowdCell crowdCell(const CrowdPose& p) { return {p.x >> kCrowdCellBits, p.z >> kCrowdCellBits}; }

struct CrowdEntry {
    EntityId entity = kInvalidEntity;
    CrowdPose pose;
};
// One sheet: members of one cell, sorted by entity, at least one. Members cost about 4 bytes each: the gap to the entity
// before (its bits chosen for the sheet), the place in the cell, the height over the lowest member, the heading.
void writeCrowdSheet(BitWriter& w, const std::vector<CrowdEntry>& members);
// Calls f for every member. False (and the reader failed) for malformed data.
bool readCrowdSheet(BitReader& r, const std::function<void(const CrowdEntry&)>& f);

}  // namespace me::proto

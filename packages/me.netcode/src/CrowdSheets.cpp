#include "me/replication/CrowdSheets.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace me::proto {

namespace {

constexpr double kTurn = 6.283185307179586;
constexpr uint32_t kYawSteps = 1u << kCrowdYawBits;

double headingOf(const Quat& q) {
    float yaw = 0.0f, pitch = 0.0f, roll = 0.0f;
    toYawPitchRoll(q, yaw, pitch, roll);
    return std::isfinite(yaw) ? static_cast<double>(yaw) : 0.0;
}

int64_t steps(float v, float precision) {
    const double s = static_cast<double>(v) / static_cast<double>(precision);
    return std::isfinite(s) ? static_cast<int64_t>(std::llround(std::clamp(s, -1e15, 1e15))) : 0;
}

// A number in groups of `group` bits, each with a bit that says whether another follows.
int packedBits(uint64_t v, int group) {
    const int length = std::max(1, static_cast<int>(std::bit_width(v)));
    return (length + group - 1) / group * (group + 1);
}
void writePacked(BitWriter& w, uint64_t v, int group) {
    const uint64_t mask = (uint64_t{1} << group) - 1;
    do {
        const uint64_t part = v & mask;
        v >>= group;
        w.writeBool(v != 0);
        w.writeBits(part, group);
    } while (v != 0);
}
uint64_t readPacked(BitReader& r, int group) {
    uint64_t v = 0;
    for (int shift = 0; shift < 64; shift += group) {
        const bool more = r.readBool();
        v |= r.readBits(group) << shift;
        if (!more || !r.ok()) return v;
    }
    r.fail();
    return 0;
}

}  // namespace

CrowdPose crowdPose(Vec3 position, const Quat& rotation, float precision) {
    CrowdPose p;
    p.x = steps(position.x, precision);
    p.y = steps(position.y, precision);
    p.z = steps(position.z, precision);
    p.yaw = static_cast<uint32_t>(std::llround(headingOf(rotation) / kTurn * kYawSteps)) & (kYawSteps - 1);
    return p;
}

Vec3 crowdPosition(const CrowdPose& p, float precision) {
    const double s = precision;
    return {static_cast<float>(static_cast<double>(p.x) * s), static_cast<float>(static_cast<double>(p.y) * s),
            static_cast<float>(static_cast<double>(p.z) * s)};
}

Quat crowdRotation(const CrowdPose& p) { return quatFromYawPitchRoll(static_cast<float>(p.yaw * kTurn / kYawSteps)); }

bool crowdPoseHolds(const CrowdPose& has, Vec3 position, const Quat& rotation, float precision) {
    const double s = precision;
    auto within = [&](int64_t q, float v) { return std::abs(static_cast<double>(v) / s - static_cast<double>(q)) <= 0.75; };
    if (!within(has.x, position.x) || !within(has.y, position.y) || !within(has.z, position.z)) return false;
    const double turned = headingOf(rotation) / kTurn * kYawSteps - static_cast<double>(has.yaw);
    return std::abs(std::remainder(turned, static_cast<double>(kYawSteps))) <= 0.75;
}

void writeCrowdSheet(BitWriter& w, const std::vector<CrowdEntry>& members) {
    const CrowdCell cell = crowdCell(members.front().pose);
    int64_t low = members.front().pose.y, high = low;
    size_t cost[9] = {};
    for (size_t i = 0; i < members.size(); ++i) {
        low = std::min(low, members[i].pose.y);
        high = std::max(high, members[i].pose.y);
        if (i > 0)
            for (int group = 1; group <= 8; ++group) cost[group] += static_cast<size_t>(packedBits(members[i].entity - members[i - 1].entity - 1, group));
    }
    int group = 1;
    for (int g = 2; g <= 8; ++g)
        if (cost[g] < cost[group]) group = g;
    const int heightBits = static_cast<int>(std::bit_width(static_cast<uint64_t>(high - low)));
    w.writeVarInt(cell.x);
    w.writeVarInt(cell.z);
    w.writeVarInt(low);
    w.writeVarUInt(members.size());
    w.writeBits(static_cast<uint64_t>(group - 1), 3);
    w.writeBits(static_cast<uint64_t>(heightBits), 6);
    constexpr int64_t mask = (int64_t{1} << kCrowdCellBits) - 1;
    for (size_t i = 0; i < members.size(); ++i) {
        const CrowdEntry& m = members[i];
        if (i == 0) w.writeVarUInt(m.entity);
        else writePacked(w, m.entity - members[i - 1].entity - 1, group);
        w.writeBits(static_cast<uint64_t>(m.pose.x & mask), kCrowdCellBits);
        w.writeBits(static_cast<uint64_t>(m.pose.z & mask), kCrowdCellBits);
        w.writeBits(static_cast<uint64_t>(m.pose.y - low), heightBits);
        w.writeBits(m.pose.yaw, kCrowdYawBits);
    }
}

bool readCrowdSheet(BitReader& r, const std::function<void(const CrowdEntry&)>& f) {
    const int64_t cellX = r.readVarInt(), cellZ = r.readVarInt(), low = r.readVarInt();
    const uint64_t count = r.readVarUInt();
    const int group = static_cast<int>(r.readBits(3)) + 1;
    const int heightBits = static_cast<int>(r.readBits(6));
    constexpr int64_t most = int64_t{1} << 52;  // (steps are far below: see steps())
    if (!r.ok() || count == 0 || count > kCrowdSheetMembers || heightBits > 52 || std::max({std::abs(cellX), std::abs(cellZ)}) > most >> kCrowdCellBits ||
        std::abs(low) > most) {
        r.fail();
        return false;
    }
    uint64_t entity = 0;
    for (uint64_t i = 0; i < count; ++i) {
        CrowdEntry m;
        entity = i == 0 ? r.readVarUInt() : entity + readPacked(r, group) + 1;
        m.pose.x = cellX * (int64_t{1} << kCrowdCellBits) + static_cast<int64_t>(r.readBits(kCrowdCellBits));
        m.pose.z = cellZ * (int64_t{1} << kCrowdCellBits) + static_cast<int64_t>(r.readBits(kCrowdCellBits));
        m.pose.y = low + static_cast<int64_t>(r.readBits(heightBits));
        m.pose.yaw = static_cast<uint32_t>(r.readBits(kCrowdYawBits));
        if (!r.ok() || entity == 0 || entity > UINT32_MAX) {
            r.fail();
            return false;
        }
        m.entity = static_cast<EntityId>(entity);
        f(m);
    }
    return true;
}

}  // namespace me::proto

// The root motion of actions moving the CharacterController (rootMotion.drive; me/netcode/MoveDrive.h): what drives a
// character in one movement step, from the timeline of its actions alone, so the server and the owner's prediction
// compute the same.
#include <algorithm>
#include <cmath>

#include "me/actions/Actions.h"

namespace me::actions {

namespace {

// A vector of the drive's space (x right, y up, -z forward) turned by a yaw around +Y: forward (0, 0, -1) becomes
// the engine's forward (-sin yaw, 0, -cos yaw).
Vec3 turn(Vec3 v, float yaw) {
    const float c = std::cos(yaw), s = std::sin(yaw);
    return {v.x * c + v.z * s, v.y, -v.x * s + v.z * c};
}

float directionYaw(const ActionDrive& drive, const ActionRecord& run, float facing) {
    switch (drive.direction) {
        case ActionDrive::Direction::Param: return paramDirection(run.param);
        case ActionDrive::Direction::Start: return run.yaw;
        case ActionDrive::Direction::Facing: return facing;
        case ActionDrive::Direction::World: return 0.0f;
    }
    return run.yaw;
}

}  // namespace

bool evaluateDrive(const ActionTimeline& timeline, const MoveDriveQuery& q, DriveMemo& memo, MoveDrive& out) {
    out = MoveDrive{};
    if (q.to <= q.from || q.dt <= 0.0f) return false;
    // the run that is the entity's action at the end of the window (a newer run cuts an older one short)
    const ActionRecord* run = timeline.startedBy(q.entity, q.to - 1);
    if (!run || !run->def || !run->def->drive.enabled) return false;
    if (q.from >= run->end) return false;  // it ended (or was interrupted) before this window
    // The owner's client: the server moved past the run's start with every input seen and did not enter it (its game
    // code did not start it): the prediction was rejected.
    if (q.confirmedFinal && q.confirmedTime != kNoNetTime && q.confirmedTime > run->start && q.confirmed.run != run->start) return false;

    const ActionDef& def = *run->def;
    const ActionDrive& drive = def.drive;
    // The first step of the run (or the first one after the server learned of it late): its direction is fixed now,
    // and impulses from before this window fire at once (a late start does not lose them).
    const bool entering = memo.run != run->start;
    if (entering) {
        memo.run = run->start;
        memo.yaw = directionYaw(drive, *run, q.before.yaw);
    }
    const NetTime p0 = entering ? 0 : std::max<NetTime>(0, q.from - run->start);
    const NetTime p1 = std::min(q.to, run->end) - run->start;
    const NetTime m0 = std::max<NetTime>(0, q.from - run->start);  // the curve: only this window's part of it

    // impulses whose phase is in [p0, p1): each exactly once (in order: a "set" one replaces what came before)
    bool anyImpulse = false;
    for (const ActionImpulse& i : drive.impulses) {
        if (i.time < p0 || i.time >= p1) continue;
        const Vec3 v = turn(i.velocity, memo.yaw);
        if (i.set || !anyImpulse) {
            out.impulse = v;
            out.impulseSet = i.set;
        } else {
            out.impulse = out.impulse + v;
        }
        anyImpulse = true;
    }
    if (anyImpulse) out.flags |= MoveDrive::Impulse;

    // the drive's range: the curve's movement in the part of the window inside it, as a velocity over the whole step
    const NetTime a = std::max(m0, drive.range.begin), b = std::min(p1, drive.range.end);
    if (b > a) {
        Vec3 delta;
        float yaw = 0.0f;
        def.rootMotionDelta(a, b, delta, yaw);
        const Vec3 world = turn(delta, memo.yaw);
        if (drive.horizontal) {
            out.flags |= MoveDrive::Horizontal;
            out.velocity.x = world.x / q.dt;
            out.velocity.z = world.z / q.dt;
            out.control = drive.control;
        }
        if (drive.vertical) {
            out.flags |= MoveDrive::Vertical;
            out.velocity.y = world.y / q.dt;
        }
        if (!drive.jump) out.flags |= MoveDrive::NoJump;
        out.gravityScale = drive.gravity;
    }
    return out.active();
}

}  // namespace me::actions

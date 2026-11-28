#pragma once
// Movement a character's step takes from a package (me.actions: the root motion of an action moves the
// CharacterController - a dash, a launch, a knockback), on the server and in the owner's prediction alike.
//
// Every movement command covers a window of network time: [the previous command's time, its own time). Before the
// step, the host asks the provider what drives the character in that window (MoveIntent::drive). The provider reads
// only things both sides agree on (the timeline of actions, the window, the state before the step) and a small memo
// the step passes on to the next one (which run of an action it entered, the direction it took at its start). The
// server sends the memo with every CharacterAck and the client replays from it, so a late start (the server learned
// of it after the window of its first step) costs at most one correction and fires its impulses exactly once.
//
// The types live here, the hook in ClientHost / MapInstance (setMoveDriveProvider), the implementation in the package
// that knows what drives (me.actions): me.physics does not know actions, me.netcode does not know either.
#include <cmath>
#include <cstdint>
#include <functional>

#include "me/core/Types.h"
#include "me/netcode/NetTime.h"
#include "me/physics/PhysicsWorld.h"

namespace me {

// What a step has passed on: the run of an action it drives (its start; 0: none) and the direction it took when it
// entered it (yaw, radians: "facing" / "start" directions are fixed then).
struct DriveMemo {
    NetTime run = 0;
    float yaw = 0.0f;
    bool operator==(const DriveMemo& o) const { return run == o.run && yaw == o.yaw; }
    bool operator!=(const DriveMemo& o) const { return !(*this == o); }
    // The same run, its direction within 0.01 rad: the two sides' yaws of "facing" may differ in the last bits (the
    // position's error catches what such a difference moves). The client corrects its prediction only when not.
    bool agrees(const DriveMemo& o) const {
        constexpr float kTwoPi = 6.2831853f;
        return run == o.run && std::abs(std::remainder(yaw - o.yaw, kTwoPi)) <= 0.01f;
    }
};

struct MoveDriveQuery {
    EntityId entity = kInvalidEntity;
    NetTime from = 0;      // the step's window of network time [from, to)
    NetTime to = 0;
    float dt = 0.0f;       // the physics step (velocity = distance / dt)
    CharacterState before;  // the character before the step (its yaw: direction "facing")
    // On the owner's client: what the server confirmed last (its newest CharacterAck): every step up to that time,
    // and the memo after it. confirmedFinal: the server's game code had seen every input up to that time when it moved
    // the step (ServerSettings::commandsWaitForInputs), so a run the prediction started before it that the server's
    // memo does not show was not started there (rejected): the provider leaves it out. Without confirmedFinal the server
    // may still start it late (the memo then enters it at its next step: the replay does the same).
    // kNoNetTime on the server.
    NetTime confirmedTime = kNoNetTime;
    DriveMemo confirmed;
    bool confirmedFinal = false;
};

// Where a step's window starts: the previous command's time; one step back for the first command (or after a gap
// of more than a quarter of a second: a respawn, a hitch). The server and the client compute it the same way.
inline NetTime driveWindowStart(NetTime previous, NetTime to) {
    constexpr NetTime kStep = static_cast<NetTime>(1e6 / kCommandRate + 0.5);
    if (previous == kNoNetTime || previous <= 0 || previous >= to || to - previous > 250 * kNetMillisecond) return to - kStep;
    return previous;
}

// Fills `drive` for the step and updates `memo` (it holds the memo after the previous step). False: nothing drives
// the character in this window (drive left empty).
using MoveDriveProvider = std::function<bool(const MoveDriveQuery& query, DriveMemo& memo, MoveDrive& drive)>;

}  // namespace me

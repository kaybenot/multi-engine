#pragma once
// The animator's state machine without poses: which state plays, its normalized time, the
// cross-fade to the next one, the events passed. The server runs it for every Animator (gameplay
// events, the replicated state); clients run it only for their local entities (and otherwise
// follow the state the server sends). Deterministic for the same parameters and time steps.
#include <cstdint>
#include <functional>
#include <vector>

#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimatorController.h"

namespace me::anim {

struct MachineState {
    int state = -1;          // -1: not started (the first step enters the default state)
    float time = 0.0f;       // normalized time of the state (loops count up: 2.3 = third cycle)
    int next = -1;           // the state being faded to (-1: none)
    float nextTime = 0.0f;
    float fade = 0.0f, fadeDuration = 0.0f;  // seconds into / of the cross-fade
    bool inertialFade = false;  // the fade to `next` is inertialized: poses show `next` only (Inertialization.h)
    uint32_t transitions = 0;   // counts fades started (the pose system notices new ones)
    std::vector<float> consumed;  // per controller parameter: the trigger count already used
};

struct MachineStep {
    struct Event {
        int state = 0;
        int event = 0;  // index into the state's events
    };
    std::vector<Event> events;  // passed during this step (both server and cosmetic ones)
    bool entered = false;       // a transition started (to `next`) or the default state was entered
    int enteredState = -1;
    float enterFade = 0.0f;
};

// Seconds of one cycle of a state at speed 1 (its clip, or its blend tree with the current
// parameters). Must be > 0.
using StateLength = std::function<float(int state)>;

// Advances by dt seconds (the Animator's speed already applied). evaluateTransitions = false
// only moves time (clients following the server).
void stepMachine(const AnimatorController& controller, const AnimationParameters* params, MachineState& m, float dt,
                 const StateLength& length, bool evaluateTransitions, MachineStep& out);

// Starts a cross-fade to `state` (what a client does when the server's state changes); the
// duration comes from the matching transition (current -> state, or any -> state).
void enterState(const AnimatorController& controller, MachineState& m, int state, float fallbackFade = 0.25f);

}  // namespace me::anim

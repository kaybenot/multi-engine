#include "me/animation/StateMachine.h"

#include <algorithm>
#include <cmath>

namespace me::anim {

namespace {

float paramValue(const AnimatorController& c, const AnimationParameters* params, uint32_t hash) {
    const AnimatorParameter* p = c.findParameter(hash);
    const float fallback = p ? p->defaultValue : 0.0f;
    return params ? params->get(hash, fallback) : fallback;
}

int paramIndex(const AnimatorController& c, uint32_t hash) {
    for (size_t i = 0; i < c.parameters.size(); ++i)
        if (c.parameters[i].hash == hash) return static_cast<int>(i);
    return -1;
}

bool conditionsHold(const AnimatorController& c, const AnimatorTransition& t, const AnimationParameters* params, const MachineState& m) {
    for (const AnimatorCondition& cond : t.conditions) {
        const float v = paramValue(c, params, cond.hash);
        bool ok = false;
        switch (cond.op) {
            case ConditionOp::Greater: ok = v > cond.value; break;
            case ConditionOp::Less: ok = v < cond.value; break;
            case ConditionOp::Equal: ok = std::fabs(v - cond.value) < 1e-4f; break;
            case ConditionOp::NotEqual: ok = std::fabs(v - cond.value) >= 1e-4f; break;
            case ConditionOp::True: ok = v != 0.0f; break;
            case ConditionOp::False: ok = v == 0.0f; break;
            case ConditionOp::Triggered: {
                const int i = paramIndex(c, cond.hash);
                ok = i >= 0 && static_cast<size_t>(i) < m.consumed.size() && v != m.consumed[static_cast<size_t>(i)];
                break;
            }
        }
        if (!ok) return false;
    }
    return true;
}

// Events of `state` between normalized times t0 (exclusive) and t1 (inclusive).
void passEvents(const AnimatorController& c, int state, float t0, float t1, MachineStep& out) {
    if (state < 0 || t1 <= t0) return;
    const AnimatorStateDef& s = c.states[static_cast<size_t>(state)];
    for (size_t e = 0; e < s.events.size(); ++e) {
        const float te = std::clamp(s.events[e].time, 0.0f, 1.0f);
        // every cycle crossed: the event at te + k (a state that does not loop has only cycle 0)
        const float last = s.loop ? std::floor(t1) : 0.0f;
        for (float k = std::floor(t0); k <= last; k += 1.0f) {
            const float at = te + k;
            if (at > t0 && at <= t1) out.events.push_back({state, static_cast<int>(e)});
        }
    }
}

float advance(const AnimatorController& c, int state, float time, float dt, const StateLength& length, MachineStep& out) {
    const AnimatorStateDef& s = c.states[static_cast<size_t>(state)];
    const float len = std::max(length(state), 1e-3f);
    float t = time + dt * s.speed / len;
    if (!s.loop) t = std::min(t, 1.0f);
    passEvents(c, state, time, t, out);
    return t;
}

}  // namespace

void enterState(const AnimatorController& c, MachineState& m, int state, float fallbackFade) {
    if (state < 0 || static_cast<size_t>(state) >= c.states.size()) return;
    if (m.state < 0) {
        m.state = state;
        m.time = 0.0f;
        m.next = -1;
        return;
    }
    float fade = fallbackFade;
    bool found = false, crossFade = false;
    for (int pass = 0; pass < 2 && !found; ++pass)  // current -> state first, then any -> state
        for (const AnimatorTransition& t : c.transitions)
            if (t.to == state && (pass == 0 ? t.from == m.state : t.from < 0)) {
                fade = t.duration;
                crossFade = t.crossFade;
                found = true;
                break;
            }
    m.next = state;
    m.nextTime = 0.0f;
    m.fade = 0.0f;
    m.fadeDuration = fade;
    m.inertialFade = !crossFade;
    ++m.transitions;
    if (fade <= 0.0f) {
        m.state = state;
        m.time = 0.0f;
        m.next = -1;
    }
}

void stepMachine(const AnimatorController& c, const AnimationParameters* params, MachineState& m, float dt, const StateLength& length,
                 bool evaluateTransitions, MachineStep& out) {
    out = MachineStep{};
    if (c.states.empty()) return;
    if (m.consumed.size() != c.parameters.size()) {  // new machine: triggers set before it started do not count
        m.consumed.resize(c.parameters.size());
        for (size_t i = 0; i < c.parameters.size(); ++i) m.consumed[i] = paramValue(c, params, c.parameters[i].hash);
    }
    if (m.state < 0 || static_cast<size_t>(m.state) >= c.states.size()) {
        MachineState fresh;
        fresh.state = std::clamp(c.defaultState, 0, static_cast<int>(c.states.size()) - 1);
        fresh.transitions = m.transitions;
        fresh.consumed = std::move(m.consumed);
        m = std::move(fresh);
        out.entered = true;
        out.enteredState = m.state;
        passEvents(c, m.state, -1e-6f, 0.0f, out);  // events at time 0
    }
    if (m.next >= static_cast<int>(c.states.size())) m.next = -1;

    // time
    m.time = advance(c, m.state, m.time, dt, length, out);
    if (m.next >= 0) {
        m.nextTime = advance(c, m.next, m.nextTime, dt, length, out);
        m.fade += dt;
        if (m.fade >= m.fadeDuration) {
            m.state = m.next;
            m.time = m.nextTime;
            m.next = -1;
        }
    }
    if (!evaluateTransitions || m.next >= 0) return;  // no interruptions while fading

    // transitions: from any state first, then from the current one (the first that holds wins)
    for (int pass = 0; pass < 2; ++pass)
        for (const AnimatorTransition& t : c.transitions) {
            if ((pass == 0) != (t.from < 0)) continue;
            if (pass == 1 && t.from != m.state) continue;
            if (t.to == m.state && t.from < 0) continue;  // "any" never re-enters the state it is in
            if (t.exitTime >= 0.0f && m.time < t.exitTime) continue;
            if (!conditionsHold(c, t, params, m)) continue;
            for (const AnimatorCondition& cond : t.conditions)  // triggers are used up
                if (cond.op == ConditionOp::Triggered)
                    if (const int i = paramIndex(c, cond.hash); i >= 0) m.consumed[static_cast<size_t>(i)] = paramValue(c, params, cond.hash);
            m.next = t.to;
            m.nextTime = 0.0f;
            m.fade = 0.0f;
            m.fadeDuration = t.duration;
            m.inertialFade = !t.crossFade;
            ++m.transitions;
            out.entered = true;
            out.enteredState = t.to;
            out.enterFade = t.duration;
            passEvents(c, t.to, -1e-6f, 0.0f, out);
            if (t.duration <= 0.0f) {
                m.state = t.to;
                m.time = 0.0f;
                m.next = -1;
            }
            return;
        }
}

}  // namespace me::anim

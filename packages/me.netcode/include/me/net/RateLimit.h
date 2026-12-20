#pragma once
// Small counters the server uses against clients that flood it (docs/design/network-security.md).
#include <algorithm>

namespace me {

// A token bucket: `rate` tokens a second, at most `burst` saved up. take() spends them if there are enough.
// rate <= 0: no limit.
struct TokenBucket {
    float rate = 0.0f;
    float burst = 1.0f;
    double tokens = 0.0;
    double updated = -1.0;  // seconds of the clock given to take(); < 0: full at the first take

    void reset(float perSecond, float atOnce) {
        rate = perSecond;
        burst = std::max(1.0f, atOnce);
        updated = -1.0;
    }
    bool take(double amount, double now) {
        if (rate <= 0.0f) return true;
        if (updated < 0.0) tokens = burst;
        else tokens = std::min<double>(burst, tokens + std::max(0.0, now - updated) * rate);
        updated = now;
        if (tokens < amount) return false;
        tokens -= amount;
        return true;
    }
};

// Points for bad behaviour that fade at `decay` a second; add() says when they reached `limit` (limit <= 0: never).
struct StrikeCounter {
    float limit = 0.0f;
    float decay = 1.0f;
    double points = 0.0;
    double updated = 0.0;

    bool add(double amount, double now) {
        points = std::max(0.0, points - std::max(0.0, now - updated) * decay) + amount;
        updated = now;
        return limit > 0.0f && points >= limit;
    }
};

}  // namespace me

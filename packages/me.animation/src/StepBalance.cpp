#include "me/animation/StepBalance.h"

#include <algorithm>
#include <cmath>

#include "me/core/Math.h"

namespace me::anim {

namespace {

constexpr float kSettling = 8.0f;  // 1/s: how fast the hips come to rest over the foot that stays, once caught

Vec3 flat(Vec3 v) { return {v.x, 0, v.z}; }
float flatLength(Vec3 v) { return std::sqrt(v.x * v.x + v.z * v.z); }

// The point of the line between two feet that is nearest to p (all flat).
Vec3 nearestOnLine(Vec3 a, Vec3 b, Vec3 p) {
    const Vec3 along = b - a;
    const float l = lengthSq(along);
    return l < 1e-10f ? a : a + along * std::clamp(dot(p - a, along) / l, 0.0f, 1.0f);
}

}  // namespace

float StepBalance::omega() const { return std::sqrt(std::max(settings_.gravity, 0.1f) / std::max(height_, 0.05f)); }

void StepBalance::start(const StepSettings& settings, Vec3 hips, Vec3 velocity, const Vec3 feet[2], const Vec3 stance[2]) {
    settings_ = settings;
    settings_.time = std::max(settings_.time, 0.02f);
    phase_ = Phase::Stepping;
    hips_ = hips;
    velocity_ = flat(velocity);
    for (int i = 0; i < 2; ++i) foot_[i] = feet[i], stance_[i] = flat(stance[i]);
    middle_ = (stance_[0] + stance_[1]) * 0.5f;
    ground_ = std::min(feet[0].y, feet[1].y);  // (a foot may be in the air: the clip walks)
    height_ = std::max(hips.y - ground_, 0.05f);
    swing_ = -1, steps_ = 0, keep_ = -1;
}

void StepBalance::push(Vec3 change) {
    velocity_ = velocity_ + flat(change);
    keep_ = -1;
}

void StepBalance::follow(Vec3 hips, float slack) {
    const Vec3 off = flat(hips - hips_);
    const float distance = flatLength(off);
    if (distance <= slack) return;
    const Vec3 way = off * (1.0f / distance);
    if (const float into = dot(velocity_, way); into < 0.0f) {
        // something holds the body back (a wall): it is where it is, and does not go on into it
        hips_ = hips_ + off;
        velocity_ = velocity_ - way * into;
        keep_ = -1;
    } else {
        hips_ = hips_ + way * (distance - slack);
    }
}

Vec3 StepBalance::foot(int side) const {
    if (side != swing_) return foot_[side];
    const float t = std::clamp(progress_, 0.0f, 1.0f), smooth = t * t * (3.0f - 2.0f * t);
    Vec3 at = lerp(from_, to_, smooth);
    at.y += std::sin(t * 3.14159265f) * settings_.lift;
    return at;
}

// The feet brake the body when they push beyond the capture point, on the side it moves to. They can only push where they stand.
Vec3 StepBalance::pressure(Vec3 capture, Vec3& nearest) const {
    const Vec3 a = flat(foot_[swing_ == 0 ? 1 : 0]), b = flat(foot_[swing_ == 1 ? 0 : 1]);
    nearest = nearestOnLine(a, b, capture);
    const Vec3 wanted = capture + (capture - flat(hips_) - middle_);
    const Vec3 on = nearestOnLine(a, b, wanted), beyond = wanted - on;
    const float distance = flatLength(beyond);
    return distance > settings_.sole ? on + beyond * (settings_.sole / distance) : wanted;
}

// Where the foot of a side should land in `remaining` seconds, with the other one holding on as well as it can.
StepBalance::Landing StepBalance::landing(int side, float remaining) const {
    const float w = omega(), grow = std::exp(w * remaining);
    const Vec3 other = flat(foot_[1 - side]), body = flat(hips_) + middle_, capture = body + velocity_ * (1.0f / w);
    Vec3 push = capture - other;
    if (const float d = flatLength(push); d > settings_.sole) push = push * (settings_.sole / d);
    push = other + push;
    const Vec3 later = push + (capture - push) * grow;  // an inverted pendulum: the capture point runs away from the feet
    const Vec3 bodyLater = push + (body - push) * std::cosh(w * remaining) + velocity_ * (std::sinh(w * remaining) / w);

    Landing out;
    out.place = later + (stance_[side] - middle_);
    // not through the other leg
    if (const Vec3 apart = stance_[side] - stance_[1 - side]; lengthSq(apart) > 1e-8f) {
        const Vec3 outward = normalize(apart);
        const float gap = dot(out.place - other, outward), least = flatLength(apart) * 0.6f;
        if (gap < least) out.place = out.place + outward * (least - gap);
    }
    const Vec3 far = out.place - bodyLater;
    if (const float d = flatLength(far); d > settings_.reach) out.place = bodyLater + far * (settings_.reach / d);
    out.left = flatLength(later - nearestOnLine(other, out.place, later));
    return out;
}

bool StepBalance::find(Vec3 wanted, int side, const Ground& ground, Vec3& place) const {
    const Vec3 stands = foot_[1 - side];
    for (const float part : {1.0f, 0.75f, 0.5f, 0.25f}) {  // over an edge: as far as there is something to stand on
        const Vec3 to = lerp(flat(foot_[side]), flat(wanted), part) + Vec3{0, stands.y, 0};
        if (!ground) {
            place = to;
            return true;
        }
        if (ground(hips_, to, place) && std::fabs(place.y - stands.y) < settings_.leg * 0.5f) return true;
    }
    return false;
}

void StepBalance::begin(int side, Vec3 to, const Ground& ground) {
    Vec3 place;
    if (!find(to, side, ground, place)) return;  // stays: the body may still come back, or falls
    swing_ = side;
    progress_ = 0.0f;
    from_ = foot_[side];
    to_ = place;
    ++steps_;
}

StepBalance::Phase StepBalance::update(float dt, const Ground& ground) {
    if (phase_ != Phase::Stepping || dt <= 0.0f) return phase_;
    const float w = omega();
    // the body falls away from where the feet push (small steps: the pendulum is fast)
    const int parts = std::clamp(static_cast<int>(std::ceil(dt * 120.0f)), 1, 32);
    for (int i = 0; i < parts; ++i) {
        const float h = dt / static_cast<float>(parts);
        if (keep_ >= 0) {  // caught: no pendulum any more, the legs carry the body over the foot that stays
            const Vec3 off = flat(foot_[keep_]) - stance_[keep_] - flat(hips_);
            velocity_ = (velocity_ + off * (kSettling * kSettling * h)) * (1.0f / (1.0f + 2.0f * kSettling * h));
            hips_ = hips_ + velocity_ * h;
            continue;
        }
        const Vec3 body = flat(hips_) + middle_;
        Vec3 nearest;
        const Vec3 push = pressure(body + velocity_ * (1.0f / w), nearest);
        velocity_ = velocity_ + (body - push) * (w * w * h);
        hips_ = hips_ + velocity_ * h;
    }

    if (swing_ >= 0) {
        progress_ += dt / settings_.time;
        if (progress_ < 0.7f && keep_ < 0) {  // on its way: still time to land elsewhere
            Vec3 place;
            if (find(landing(swing_, (1.0f - progress_) * settings_.time).place, swing_, ground, place)) to_ = place;
        }
        if (progress_ >= 1.0f) {
            foot_[swing_] = to_;
            swing_ = -1;
        }
    }

    const Vec3 body = flat(hips_) + middle_, capture = body + velocity_ * (1.0f / w);
    Vec3 nearest;
    pressure(capture, nearest);
    const float off = flatLength(capture - nearest);
    if (keep_ >= 0) {
        const float away = flatLength(foot_[keep_] - flat(hips_) - stance_[keep_]);
        if (swing_ < 0 && away < 0.02f && flatLength(velocity_) < 0.1f) phase_ = Phase::Standing;
    } else if (swing_ < 0) {
        const Landing choice[2] = {landing(0, settings_.time), landing(1, settings_.time)};
        if (off > settings_.sole * 0.9f) {
            // the foot after whose step less is left; both the same (a push forwards): the one further behind
            const float behind = flatLength(capture - flat(foot_[0])) - flatLength(capture - flat(foot_[1]));
            const float difference = choice[0].left - choice[1].left;
            const int side = std::fabs(difference) > 0.02f ? (difference < 0.0f ? 0 : 1) : (behind > 0.0f ? 0 : 1);
            if (choice[side].left > settings_.reach) phase_ = Phase::Fallen;
            else begin(side, choice[side].place, ground);
        } else if (const float left = flatLength(foot_[0] - flat(hips_) - stance_[0]), right = flatLength(foot_[1] - flat(hips_) - stance_[1]);
                   std::max(left, right) > settings_.reach) {
            begin(left > right ? 0 : 1, choice[left > right ? 0 : 1].place, ground);  // legs too far apart to stand on: the one that lags comes along
        } else if (flatLength(velocity_) < 0.2f) {
            // caught: the body comes to rest over the nearer foot, and the other one joins it
            keep_ = left < right ? 0 : 1;
            const int other = 1 - keep_;
            const Vec3 home = flat(foot_[keep_]) - stance_[keep_] + stance_[other];
            if (flatLength(foot_[other] - home) > settings_.sole) begin(other, home, ground);
        }
    }
    // more than a leg from the feet: nothing holds it any more
    if (keep_ < 0 && off > settings_.leg + settings_.reach) phase_ = Phase::Fallen;

    // the height: the ground under the feet, and what the legs reach from there
    float low = 1e30f, legs = 1e30f;
    for (int i = 0; i < 2; ++i) {
        if (i == swing_) continue;
        low = std::min(low, foot_[i].y);
        const float side = std::min(flatLength(foot_[i] - flat(hips_) - stance_[i]), settings_.leg * 0.95f);
        legs = std::min(legs, foot_[i].y + height_ - (settings_.leg - std::sqrt(settings_.leg * settings_.leg - side * side)));
    }
    const float blend = 1.0f - std::exp(-12.0f * dt);
    ground_ += (low - ground_) * blend;
    hips_.y += (std::min(low + height_, legs) - hips_.y) * blend;
    return phase_;
}

}  // namespace me::anim

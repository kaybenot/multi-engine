// ClientHost: prediction of the client's own character (see the comment in ClientHost.h).
#include <algorithm>
#include <cmath>

#include "me/core/Log.h"
#include "me/replication/ClientHost.h"

namespace me {

using proto::Msg;

namespace {
constexpr size_t kMaxUnconfirmed = 256;  // ~4 s of commands; older ones cannot be replayed
constexpr int kMaxStepsPerFrame = 8;     // after a long hitch, skip time rather than spiral

MoveIntent intentOf(const proto::MoveCommand& c) {
    MoveIntent i{proto::axisValue(c.x), proto::axisValue(c.z), (c.buttons & proto::kButtonJump) != 0};
    if (c.buttons & proto::kButtonFacing) i.hasFacing = true, i.facing = proto::yawValue(c.facing);
    return i;
}
}  // namespace

void ClientHost::setMoveIntent(float x, float z, bool jump, const float* facing) {
    intentX_ = std::isfinite(x) ? x : 0.0f;
    intentZ_ = std::isfinite(z) ? z : 0.0f;
    hasFacing_ = facing && std::isfinite(*facing);
    facing_ = hasFacing_ ? *facing : 0.0f;
    if (jump) jumpRequested_ = true;  // kept until a step uses it (frames and steps do not line up)
}

EntityId ClientHost::findOwnCharacter() const {
    if (characterId_ == kInvalidComponent || id_ == kNoClient) return kInvalidEntity;
    for (EntityId e : world_.entitiesWith(characterId_))
        if (world_.owner(e) == id_ && world_.has(transformId_, e)) return e;
    return kInvalidEntity;
}

void ClientHost::readCharacterAck(BitReader& r) {
    CharacterAck a;
    a.entity = static_cast<EntityId>(r.readVarUInt());
    a.command = r.readU32();
    float v[10];
    for (float& f : v) f = r.readFloat();
    a.state.grounded = r.readBool();
    a.time = r.readVarInt();
    a.memo.run = r.readVarInt();
    a.memo.yaw = r.readFloat();
    a.final = r.readBool();
    if (!r.ok()) return;
    a.state.position = {v[0], v[1], v[2]};
    a.state.position.rest = {v[7], v[8], v[9]};
    a.state.velocity = {v[3], v[4], v[5]};
    a.state.yaw = v[6];
    // Unreliable: an older ack can arrive after a newer one.
    if (ack_.pending && a.entity == ack_.entity && a.command < ack_.command) return;
    if (a.entity == predicted_ && a.command < lastAckedCommand_) return;
    a.pending = true;
    ack_ = a;
}

void ClientHost::showPredicted() {
    for (const auto& [e, pose] : shownPoses_) showPose(e, pose);
    if (predicted_ == kInvalidEntity || !hasPredictedPose_ || !world_.alive(predicted_)) return;
    if (auto* t = static_cast<Transform*>(world_.get(transformId_, predicted_))) {
        t->position = predictedPose_.position;
        t->rotation = predictedPose_.rotation;
    }
    if (auto* cc = static_cast<CharacterController*>(world_.get(characterId_, predicted_))) {
        cc->velocity = current_.velocity;
        cc->grounded = current_.grounded ? 1u : 0u;
        cc->move = {intentX_, 0.0f, intentZ_};
    }
}

void ClientHost::predict(float dt) {
    if (serverStill()) return;  // the server stands still: no commands, the character waits too
    if (!physics_) {  // no physics module: the server moves nothing, there is nothing to predict
        predicted_ = kInvalidEntity;
        ack_.pending = false;
        return;
    }
    // Collision shapes around us, placed where we see them (other players, moving bodies).
    const EntityId own = settings_.predictCharacter ? findOwnCharacter() : kInvalidEntity;
    const PhysicsWorld::PoseSource pose = [this](EntityId e, Transform& t) { return sampleTransform(e, t); };
    physics_->sync(world_, dt, &pose, own);

    if (own != predicted_) {  // spawned, respawned, despawned
        predicted_ = own;
        steps_.clear();
        commandAccumulator_ = 0.0;
        lastStepTime_ = 0;
        driveMemo_ = {};
        confirmedTime_ = kNoNetTime;
        confirmedMemo_ = {};
        confirmedFinal_ = false;
        renderOffset_ = {};
        hasPredictedPose_ = false;
        lastAckedCommand_ = 0;
        if (own != kInvalidEntity) {
            const auto* t = static_cast<const Transform*>(world_.get(transformId_, own));
            CharacterState start;
            start.position = t->position;
            start.yaw = yawOf(t->rotation);
            physics_->setCharacterState(own, start);
            previous_ = current_ = physics_->characterState(own);
        }
    }
    if (predicted_ == kInvalidEntity || !physics_->hasCharacter(predicted_)) {
        ack_.pending = false;
        return;
    }
    const auto* params = static_cast<const CharacterController*>(world_.get(characterId_, predicted_));

    reconcile();

    // Fixed steps: the same size the server uses for every command. Each has its own time: the frame's network time
    // minus what is left of the accumulator after it (rising), so a command's window [previous, its time) holds what
    // game code did this frame at netNow (an action it started) in the next frame's first step, on both sides.
    commandAccumulator_ += dt;
    int stepsNow = 0;
    while (commandAccumulator_ >= kCommandDt && stepsNow < kMaxStepsPerFrame) {
        commandAccumulator_ -= kCommandDt;
        proto::MoveCommand cmd;
        cmd.sequence = nextCommand_++;
        cmd.x = proto::quantizeAxis(intentX_);
        cmd.z = proto::quantizeAxis(intentZ_);
        cmd.buttons = static_cast<uint8_t>((jumpRequested_ ? proto::kButtonJump : 0) | (hasFacing_ ? proto::kButtonFacing : 0));
        cmd.facing = hasFacing_ ? proto::quantizeYaw(facing_) : 0;
        cmd.time = 0;
        if (clock_.synced()) {
            cmd.time = netNow_ - secondsToNetTime(std::max(0.0, commandAccumulator_));
            if (lastStepTime_ > 0 && cmd.time <= lastStepTime_) cmd.time = lastStepTime_ + 1;
        }
        jumpRequested_ = false;
        previous_ = current_;
        bool driven = false;
        current_ = predictStep(*params, cmd, lastStepTime_, driveMemo_, &driven);
        if (cmd.time != 0) lastStepTime_ = cmd.time;
        if (driven) ++predictionStats_.drivenSteps;
        steps_.push_back({cmd, current_, time_, driveMemo_});
        ++stepsNow;
    }
    if (stepsNow == kMaxStepsPerFrame) commandAccumulator_ = 0.0;
    while (steps_.size() > kMaxUnconfirmed) steps_.pop_front();

    // Send the newest commands; each goes out in several packets, so a lost one costs nothing.
    if (stepsNow > 0 && !steps_.empty()) {
        const size_t count = std::min<size_t>(proto::kMaxCommandsPerMessage, steps_.size());
        const size_t first = steps_.size() - count;
        proto::writeMsg(outUnreliable_, Msg::Input);
        outUnreliable_.writeU8(static_cast<uint8_t>(count));
        outUnreliable_.writeU32(steps_[first].command.sequence);
        for (size_t i = first; i < steps_.size(); ++i) {
            outUnreliable_.writeU8(static_cast<uint8_t>(steps_[i].command.x));
            outUnreliable_.writeU8(static_cast<uint8_t>(steps_[i].command.z));
            outUnreliable_.writeU8(steps_[i].command.buttons);
            if (steps_[i].command.buttons & proto::kButtonFacing) outUnreliable_.writeU16(steps_[i].command.facing);
            outUnreliable_.writeVarInt(steps_[i].command.time);
        }
        predictionStats_.commandsSent += static_cast<uint64_t>(stepsNow);
        commandsSent_ = true;
    }
    predictionStats_.unacknowledged = static_cast<uint32_t>(steps_.size());

    // Pose to show: between the last two steps (frames and steps do not line up), plus what is
    // left of the last correction.
    renderOffset_ = renderOffset_ * std::exp(-settings_.correctionSmoothing * dt);
    if (lengthSq(renderOffset_) < 1e-8f) renderOffset_ = {};
    const float alpha = static_cast<float>(std::clamp(commandAccumulator_ / kCommandDt, 0.0, 1.0));
    const auto* t = static_cast<const Transform*>(world_.get(transformId_, predicted_));
    predictedPose_ = *t;
    predictedPose_.position = lerp(previous_.position, current_.position, alpha) + renderOffset_;
    predictedPose_.rotation = quatFromYawPitchRoll(lerpAngle(previous_.yaw, current_.yaw, alpha));
    hasPredictedPose_ = true;
    showPredicted();
}

CharacterState ClientHost::predictStep(const CharacterController& params, const proto::MoveCommand& command, NetTime previousTime,
                                       DriveMemo& memo, bool* driven) {
    MoveIntent intent = intentOf(command);
    bool isDriven = false;
    if (driveProvider_ && command.time != 0) {
        MoveDriveQuery q;
        q.entity = predicted_;
        q.from = driveWindowStart(previousTime, command.time);
        q.to = command.time;
        q.dt = kCommandDt;
        q.before = physics_->characterState(predicted_);
        q.confirmedTime = confirmedTime_;
        q.confirmed = confirmedMemo_;
        q.confirmedFinal = confirmedFinal_;
        isDriven = driveProvider_(q, memo, intent.drive);
    }
    if (driven) *driven = isDriven;
    return physics_->moveCharacter(predicted_, params, intent, kCommandDt);
}

void ClientHost::resetPrediction() {
    predicted_ = kInvalidEntity;
    steps_.clear();
    ack_ = CharacterAck{};
    hasPredictedPose_ = false;
    renderOffset_ = {};
    commandAccumulator_ = 0.0;
    lastAckedCommand_ = 0;  // command numbers keep growing: the new instance accepts them
    lastStepTime_ = 0;      // another instance, another clock
    driveMemo_ = {};
    confirmedTime_ = kNoNetTime;
    confirmedMemo_ = {};
    confirmedFinal_ = false;
}

void ClientHost::reconcile() {
    if (!ack_.pending) return;
    ack_.pending = false;
    if (ack_.entity != predicted_ || ack_.command < lastAckedCommand_) return;
    lastAckedCommand_ = ack_.command;
    if (ack_.command == 0) return;  // the server has not used any of our commands yet

    // What did we predict for that command?
    const PredictedStep* mine = nullptr;
    for (const auto& s : steps_)
        if (s.command.sequence == ack_.command) {
            mine = &s;
            break;
        }
    if (mine) {  // the round trip of this command (its confirmation rides on the next snapshot)
        const float rtt = static_cast<float>((time_ - mine->sentAt) * 1000.0);
        float& smoothed = predictionStats_.roundTripMs;
        smoothed = smoothed <= 0.0f ? rtt : smoothed + (rtt - smoothed) * 0.1f;
    }
    float error = mine ? std::sqrt(distanceSq(mine->after.position, ack_.state.position)) : 1e9f;
    float velocityError = mine ? std::sqrt(distanceSq(mine->after.velocity, ack_.state.velocity)) : 1e9f;
    // what drives the character (MoveDrive.h): the server's memo after that command, and whether it was final
    const bool memoDiffers = mine && !mine->memo.agrees(ack_.memo);
    if (ack_.time != 0) {
        confirmedTime_ = ack_.time;
        confirmedMemo_ = ack_.memo;
        confirmedFinal_ = ack_.final;
    }
    while (!steps_.empty() && steps_.front().command.sequence <= ack_.command) steps_.pop_front();
    if (error <= settings_.correctionThreshold && velocityError <= 0.25f && !memoDiffers) return;  // we were right

    // Wrong (pushed by something, blocked by another player, teleported, an action it started or did not start, ...):
    // start from the server's state and replay what the server has not processed yet, from its memo and time.
    const auto* params = static_cast<const CharacterController*>(world_.get(characterId_, predicted_));
    const WorldPosition shownBefore = current_.position;
    physics_->setCharacterState(predicted_, ack_.state);
    previous_ = current_ = ack_.state;
    DriveMemo memo = ack_.memo;
    NetTime previousTime = ack_.time;
    for (auto& s : steps_) {
        previous_ = current_;
        current_ = predictStep(*params, s.command, previousTime, memo);
        if (s.command.time != 0) previousTime = s.command.time;
        s.after = current_;
        s.memo = memo;
    }
    driveMemo_ = memo;
    renderOffset_ = renderOffset_ + (shownBefore - current_.position);
    if (lengthSq(renderOffset_) > settings_.snapDistance * settings_.snapDistance) renderOffset_ = {};
    ++predictionStats_.corrections;
    predictionStats_.lastError = mine ? error : 0.0f;
}

}  // namespace me
